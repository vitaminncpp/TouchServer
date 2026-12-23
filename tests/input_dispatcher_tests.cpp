#include <touchdroid/input_dispatcher.hpp>
#include <touchdroid/input_worker.hpp>
#include <future>
#include <iostream>
#include <limits>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace touchdroid::receiver;
using namespace std::chrono_literals;

void check(bool ok, const char* label) {
    if (!ok) throw std::runtime_error(label);
}

struct Event {
    std::string kind;
    std::int32_t a{};
    std::int32_t b{};
};

struct RecordingSink final : InputSink {
    std::vector<Event> events;
    std::vector<std::uint32_t> released_buttons;
    std::vector<std::uint8_t> released_keys;
    std::set<std::uint8_t> local_keys{0x04}; // Unrelated local key 'A' — must never be touched.
    std::int32_t total_x{};
    std::int32_t total_y{};
    std::int32_t total_sx{};
    std::int32_t total_sy{};
    bool fail_pointer{};
    bool fail_button_down{};
    bool fail_button_up{};
    bool fail_key_down{};
    bool fail_text{};
    std::promise<void>* released{};

    bool move_pointer(std::int32_t dx, std::int32_t dy) override {
        if (fail_pointer) return false;
        total_x += dx;
        total_y += dy;
        events.push_back({"move", dx, dy});
        return true;
    }
    bool scroll(std::int32_t dsx, std::int32_t dsy) override {
        total_sx += dsx;
        total_sy += dsy;
        events.push_back({"scroll", dsx, dsy});
        return true;
    }
    bool button(std::uint32_t btn, bool down) override {
        if (down && fail_button_down) return false;
        if (!down && fail_button_up) return false;
        events.push_back({down ? "btn_down" : "btn_up", static_cast<std::int32_t>(btn), 0});
        return true;
    }
    bool key(std::uint8_t usage, bool down) override {
        if (down && fail_key_down) return false;
        events.push_back({down ? "key_down" : "key_up", usage, 0});
        return true;
    }
    bool text(std::string_view utf8) override {
        if (fail_text) return false;
        events.push_back({"text", static_cast<std::int32_t>(utf8.size()), 0});
        return true;
    }
    bool shortcut(std::uint32_t action) override {
        events.push_back({"shortcut", static_cast<std::int32_t>(action), 0});
        return true;
    }
    bool media(std::uint32_t action) override {
        events.push_back({"media", static_cast<std::int32_t>(action), 0});
        return true;
    }
    void release_button(std::uint32_t btn) noexcept override {
        released_buttons.push_back(btn);
        if (released && released_buttons.size() == 1) released->set_value();
    }
    void release_key(std::uint8_t usage) noexcept override {
        released_keys.push_back(usage);
    }
};

constexpr std::uint32_t all_grants = session::feature_all;
constexpr std::int32_t px(std::int32_t pixels) { return pixels * 256; }

void test_packet_loss() {
    RecordingSink sink;
    InputDispatcher disp(sink);
    auto t0 = InputDispatcher::Clock::now();

    // Packet 1: +5 px
    check(disp.submit_motion({1, 1, px(5), 0, 0, 0, 1}, all_grants).status == DispatchResult::Status::ok, "pkt 1");
    check(disp.flush_pending_motion(all_grants).status == DispatchResult::Status::ok, "flush 1");
    // Packet 2 (12 px) LOST.
    // Packet 3: cumulative 16 px -> delta +11 px
    check(disp.submit_motion({1, 3, px(16), 0, 0, 0, 3}, all_grants).status == DispatchResult::Status::ok, "pkt 3");
    check(disp.flush_pending_motion(all_grants).status == DispatchResult::Status::ok, "flush 3");

    // Button down arrives carrying final total 22 px -> apply +6 BEFORE button down!
    OrderedOp btn{};
    btn.kind = OpKind::button;
    btn.end = {1, 4, px(22), 0, 0, 0, 4};
    btn.button = 1;
    btn.state = input::state_down;
    check(disp.dispatch_ordered(t0, btn, all_grants).status == DispatchResult::Status::ok, "button");
    check(disp.epoch() == 2 && disp.last_seq() == 0 && disp.last_x() == 0, "epoch advanced");

    // Late duplicate datagram for closed epoch 1 (seq 2, 12 px) -> dropped, zero motion!
    auto late = disp.submit_motion({1, 2, px(12), 0, 0, 0, 2}, all_grants);
    check(late.status == DispatchResult::Status::dropped, "late duplicate dropped");
    check(disp.flush_pending_motion(all_grants).status == DispatchResult::Status::ok, "flush empty");

    check(sink.total_x == 22 && sink.events.size() == 4, "exact +22 px and 4 events");
    check(sink.events[0].kind == "move" && sink.events[0].a == 5, "+5");
    check(sink.events[1].kind == "move" && sink.events[1].a == 11, "+11");
    check(sink.events[2].kind == "move" && sink.events[2].a == 6, "+6 before button");
    check(sink.events[3].kind == "btn_down" && sink.events[3].a == 1, "button after +6");
    disp.cleanup();
    check(sink.released_buttons.size() == 1 && sink.released_buttons[0] == 1, "button released once");
}

void test_fractions() {
    RecordingSink sink;
    InputDispatcher disp(sink);
    auto t0 = InputDispatcher::Clock::now();

    // Epoch 1: +150/256 px, +70/120 scroll -> 0 emitted, remainders preserved!
    OrderedOp cp1{};
    cp1.kind = OpKind::checkpoint;
    cp1.end = {1, 1, 150, -150, 70, -70, 1};
    check(disp.dispatch_ordered(t0, cp1, all_grants).status == DispatchResult::Status::ok, "cp1");
    check(sink.events.empty() && disp.rem_x() == 150 && disp.rem_y() == -150 &&
          disp.rem_scroll_x() == 70 && disp.rem_scroll_y() == -70, "remainders preserved");

    // Epoch 2: +150/256 px (total 300 -> emit +1, rem +44), +70/120 scroll (total 140 -> emit +1, rem +20).
    OrderedOp cp2{};
    cp2.kind = OpKind::checkpoint;
    cp2.end = {2, 1, 150, -150, 70, -70, 2};
    check(disp.dispatch_ordered(t0, cp2, all_grants).status == DispatchResult::Status::ok, "cp2");
    check(sink.total_x == 1 && sink.total_y == -1 && disp.rem_x() == 44 && disp.rem_y() == -44, "pointer fraction");
    check(sink.total_sx == 1 && sink.total_sy == -1 && disp.rem_scroll_x() == 20 && disp.rem_scroll_y() == -20, "scroll fraction");

    // Opposite sign cancels remainder cleanly.
    OrderedOp cp3{};
    cp3.kind = OpKind::checkpoint;
    cp3.end = {3, 1, -44, 44, -20, 20, 3};
    check(disp.dispatch_ordered(t0, cp3, all_grants).status == DispatchResult::Status::ok, "cp3");
    check(disp.rem_x() == 0 && disp.rem_y() == 0 && disp.rem_scroll_x() == 0 && disp.rem_scroll_y() == 0, "exact zero");
}

void test_coalescing() {
    RecordingSink sink;
    InputDispatcher disp(sink);
    auto t0 = InputDispatcher::Clock::now();

    // Multiple samples coalesce to newest.
    check(disp.submit_motion({1, 1, px(2), 0, 0, 0, 1}, all_grants).status == DispatchResult::Status::ok, "s1");
    check(disp.submit_motion({1, 2, px(7), 0, 0, 0, 2}, all_grants).status == DispatchResult::Status::ok, "s2");
    check(disp.submit_motion({1, 2, px(99), 0, 0, 0, 2}, all_grants).status == DispatchResult::Status::dropped, "dup dropped");
    check(disp.submit_motion({1, 1, px(99), 0, 0, 0, 1}, all_grants).status == DispatchResult::Status::dropped, "stale dropped");
    check(disp.submit_motion({1, 0, px(99), 0, 0, 0, 0}, all_grants).status == DispatchResult::Status::dropped, "seq0 dropped");
    check(disp.submit_motion({2, 1, px(99), 0, 0, 0, 3}, all_grants).status == DispatchResult::Status::dropped, "future epoch dropped");
    check(disp.coalesced_motion() == 1 && disp.dropped_motion() == 4, "coalesced/dropped counts");

    // Flush emits single coalesced move of +7 px.
    check(disp.flush_pending_motion(all_grants).status == DispatchResult::Status::ok, "flush coalesced");
    check(sink.events.size() == 1 && sink.events[0].a == 7, "single +7 move");

    // Denied pointer grant drops motion datagrams.
    check(disp.submit_motion({1, 5, px(10), 0, 0, 0, 5}, all_grants ^ session::feature_pointer).status ==
          DispatchResult::Status::dropped, "pointer denied drops motion");

    // Denied pointer grant rejects nonzero totals on reliable op with zero effects.
    OrderedOp cp{};
    cp.kind = OpKind::checkpoint;
    cp.end = {1, 5, px(10), 0, 0, 0, 5};
    auto res = disp.dispatch_ordered(t0, cp, all_grants ^ session::feature_pointer);
    check(res.status == DispatchResult::Status::close && res.close_code == session::close_forbidden &&
          sink.total_x == 7, "denied pointer closes without effect");
}

void test_validation() {
    auto t0 = InputDispatcher::Clock::now();

    // No-motion transition (seq=0, totals=0) succeeds.
    {
        RecordingSink sink;
        InputDispatcher disp(sink);
        OrderedOp sc{};
        sc.kind = OpKind::shortcut;
        sc.end = {1, 0, 0, 0, 0, 0, 1};
        sc.action = 1;
        check(disp.dispatch_ordered(t0, sc, all_grants).status == DispatchResult::Status::ok, "no-motion shortcut");
        check(sink.events.size() == 1 && sink.events[0].kind == "shortcut" && disp.epoch() == 2, "executed + epoch 2");
    }
    // Unequal totals at equal sequence -> rejected with zero partial effects.
    {
        RecordingSink sink;
        InputDispatcher disp(sink);
        check(disp.submit_motion({1, 3, px(10), 0, 0, 0, 1}, all_grants).status == DispatchResult::Status::ok, "m3");
        check(disp.flush_pending_motion(all_grants).status == DispatchResult::Status::ok, "f3");
        OrderedOp btn{};
        btn.kind = OpKind::button;
        btn.end = {1, 3, px(11), 0, 0, 0, 2};
        btn.button = 1; btn.state = input::state_down;
        auto res = disp.dispatch_ordered(t0, btn, all_grants);
        check(res.status == DispatchResult::Status::close && res.close_code == session::close_malformed &&
              sink.events.size() == 1 && sink.total_x == 10, "unequal totals rejected without partial effect");
    }
    // Unequal totals at pending (unflushed) seq -> rejected without flushing pending motion!
    {
        RecordingSink sink;
        InputDispatcher disp(sink);
        check(disp.submit_motion({1, 3, px(10), 0, 0, 0, 1}, all_grants).status == DispatchResult::Status::ok, "m3");
        OrderedOp btn{};
        btn.kind = OpKind::button;
        btn.end = {1, 3, px(11), 0, 0, 0, 2};
        btn.button = 1; btn.state = input::state_down;
        auto res = disp.dispatch_ordered(t0, btn, all_grants);
        check(res.status == DispatchResult::Status::close && res.close_code == session::close_malformed &&
              sink.events.empty(), "pending mismatch rejected with zero effects");
    }
    // Final seq behind applied -> rejected.
    {
        RecordingSink sink;
        InputDispatcher disp(sink);
        check(disp.submit_motion({1, 5, px(10), 0, 0, 0, 1}, all_grants).status == DispatchResult::Status::ok, "m5");
        check(disp.flush_pending_motion(all_grants).status == DispatchResult::Status::ok, "f5");
        OrderedOp cp{};
        cp.kind = OpKind::checkpoint;
        cp.end = {1, 4, px(10), 0, 0, 0, 2};
        auto res = disp.dispatch_ordered(t0, cp, all_grants);
        check(res.status == DispatchResult::Status::close && res.close_code == session::close_malformed, "seq behind");
    }
    // Duplicate down & unmatched up -> rejected.
    {
        RecordingSink sink;
        InputDispatcher disp(sink);
        OrderedOp down{};
        down.kind = OpKind::button; down.end = {1, 0, 0, 0, 0, 0, 1};
        down.button = 1; down.state = input::state_down;
        check(disp.dispatch_ordered(t0, down, all_grants).status == DispatchResult::Status::ok, "first down");
        down.end.epoch = 2;
        auto res = disp.dispatch_ordered(t0, down, all_grants);
        check(res.status == DispatchResult::Status::close && res.close_code == session::close_malformed &&
              sink.released_buttons.size() == 1 && sink.released_buttons[0] == 1, "dup button down");
    }
    {
        RecordingSink sink;
        InputDispatcher disp(sink);
        OrderedOp up{};
        up.kind = OpKind::key; up.end = {1, 0, 0, 0, 0, 0, 1};
        up.usage = 0xE0; up.state = input::state_up;
        auto res = disp.dispatch_ordered(t0, up, all_grants);
        check(res.status == DispatchResult::Status::close && res.close_code == session::close_malformed &&
              sink.events.empty(), "unmatched key up");
    }
    // Granted bit disabled for each reliable op -> close_forbidden without effect.
    {
        RecordingSink sink;
        InputDispatcher disp(sink);
        OrderedOp txt{};
        txt.kind = OpKind::text; txt.end = {1, 0, 0, 0, 0, 0, 1}; txt.text = "hi";
        auto res = disp.dispatch_ordered(t0, txt, all_grants ^ session::feature_keyboard);
        check(res.status == DispatchResult::Status::close && res.close_code == session::close_forbidden &&
              sink.events.empty(), "text denied");
    }
}

void test_watchdog() {
    RecordingSink sink;
    InputDispatcher disp(sink);
    auto t0 = InputDispatcher::Clock::now();

    // Hold Left Ctrl (0xE0) and Left button (1).
    OrderedOp ctrl{};
    ctrl.kind = OpKind::key; ctrl.end = {1, 0, 0, 0, 0, 0, 1};
    ctrl.usage = 0xE0; ctrl.state = input::state_down;
    check(disp.dispatch_ordered(t0, ctrl, all_grants).status == DispatchResult::Status::ok, "ctrl down");
    check(disp.watchdog_active(), "watchdog started on first down");

    OrderedOp btn{};
    btn.kind = OpKind::button; btn.end = {2, 0, 0, 0, 0, 0, 2};
    btn.button = 1; btn.state = input::state_down;
    check(disp.dispatch_ordered(t0 + 100ms, btn, all_grants).status == DispatchResult::Status::ok, "btn down");

    // Matching Held snapshots every 250ms renew the watchdog past 1 second.
    std::uint64_t next_epoch = 3;
    for (auto delta : {250ms, 500ms, 750ms, 1000ms, 1250ms}) {
        OrderedOp held{};
        held.kind = OpKind::held;
        held.end = {next_epoch++, 0, 0, 0, 0, 0, 3};
        held.held_buttons = 1u;
        held.held_keys = {0xE0};
        check(disp.dispatch_ordered(t0 + delta, held, all_grants).status == DispatchResult::Status::ok, "held renew");
    }
    auto renewed_at = t0 + 1250ms;

    // Motion datagrams must NOT renew the watchdog!
    check(disp.submit_motion({next_epoch, 1, px(4), 0, 0, 0, 4}, all_grants).status == DispatchResult::Status::ok, "motion");
    check(disp.flush_pending_motion(all_grants).status == DispatchResult::Status::ok, "flush motion");

    check(disp.tick(renewed_at + 999ms).status == DispatchResult::Status::ok, "999ms not expired");
    auto exp = disp.tick(renewed_at + 1000ms);
    check(exp.status == DispatchResult::Status::close && exp.close_code == session::close_timeout, "1000ms expired");
    check(sink.released_buttons == std::vector<std::uint32_t>{1}, "left button released once");
    check(sink.released_keys == std::vector<std::uint8_t>{0xE0}, "ctrl released once");
    check(sink.local_keys.count(0x04) == 1, "unrelated local key untouched");

    // Double cleanup is a no-op.
    disp.cleanup();
    check(sink.released_buttons.size() == 1 && sink.released_keys.size() == 1, "cleanup exactly once");

    // Last release cancels watchdog cleanly.
    {
        RecordingSink s2;
        InputDispatcher d2(s2);
        OrderedOp kdown{};
        kdown.kind = OpKind::key; kdown.end = {1, 0, 0, 0, 0, 0, 1};
        kdown.usage = 0xE0; kdown.state = input::state_down;
        check(d2.dispatch_ordered(t0, kdown, all_grants).status == DispatchResult::Status::ok, "kdown");
        check(d2.watchdog_active(), "watchdog on");
        OrderedOp kup{};
        kup.kind = OpKind::key; kup.end = {2, 0, 0, 0, 0, 0, 2};
        kup.usage = 0xE0; kup.state = input::state_up;
        check(d2.dispatch_ordered(t0 + 100ms, kup, all_grants).status == DispatchResult::Status::ok, "kup");
        check(!d2.watchdog_active() && !d2.has_held(), "watchdog canceled on last release");
        check(d2.tick(t0 + 5s).status == DispatchResult::Status::ok, "no timeout after release");
    }
}

void test_safety_failures() {
    auto t0 = InputDispatcher::Clock::now();

    // Inconsistent Held snapshot closes with code 7 and releases owned inputs.
    {
        RecordingSink sink;
        InputDispatcher disp(sink);
        OrderedOp down{};
        down.kind = OpKind::button; down.end = {1, 0, 0, 0, 0, 0, 1};
        down.button = 1; down.state = input::state_down;
        check(disp.dispatch_ordered(t0, down, all_grants).status == DispatchResult::Status::ok, "btn down");
        OrderedOp bad_held{};
        bad_held.kind = OpKind::held; bad_held.end = {2, 0, 0, 0, 0, 0, 2};
        bad_held.held_buttons = 3u; // mismatch (claims button 2 too)
        auto res = disp.dispatch_ordered(t0 + 100ms, bad_held, all_grants);
        check(res.status == DispatchResult::Status::close && res.close_code == session::close_timeout &&
              sink.released_buttons == std::vector<std::uint32_t>{1}, "inconsistent Held closes and releases owned only");
    }
    // Hold a button, then fill a batch without publishing it to the input worker.
    {
        RecordingSink sink;
        InputWorker worker(sink, {all_grants, [=] { return t0; }});
        OrderedOp down{};
        down.kind = OpKind::button; down.end = {1, 0, 0, 0, 0, 0, 1};
        down.button = 1; down.state = input::state_down;
        check(!worker.enqueue(down, t0, session::feature_buttons), "btn down");
        worker.publish();
        check(worker.wait_idle(1s), "down applied");
        for (std::size_t i = 0; i < input::max_reliable_queue; ++i) {
            OrderedOp cp{}; cp.kind = OpKind::checkpoint; cp.end = {2 + i, 0, 0, 0, 0, 0, 1};
            check(!worker.enqueue(cp, t0, session::feature_pointer), "enqueue within bound");
        }
        OrderedOp extra{}; extra.kind = OpKind::checkpoint; extra.end = {100, 0, 0, 0, 0, 0, 1};
        auto res = worker.enqueue(extra, t0, session::feature_pointer);
        check(res == session::close_failure && worker.wait_idle(1s) &&
              sink.released_buttons == std::vector<std::uint32_t>{1}, "overload closes and releases once");
    }
    // Partial injection failure: button up fails -> button stays tracked and released on cleanup!
    {
        RecordingSink sink;
        InputDispatcher disp(sink);
        OrderedOp down{};
        down.kind = OpKind::button; down.end = {1, 0, 0, 0, 0, 0, 1};
        down.button = 2; down.state = input::state_down;
        check(disp.dispatch_ordered(t0, down, all_grants).status == DispatchResult::Status::ok, "right down");
        sink.fail_button_up = true;
        OrderedOp up{};
        up.kind = OpKind::button; up.end = {2, 0, 0, 0, 0, 0, 2};
        up.button = 2; up.state = input::state_up;
        auto res = disp.dispatch_ordered(t0 + 50ms, up, all_grants);
        check(res.status == DispatchResult::Status::close && res.close_code == session::close_failure &&
              sink.released_buttons == std::vector<std::uint32_t>{2}, "failed up still released in cleanup");
    }
}
void test_deadlines() {
    const InputDispatcher::Time t0{};
    for (auto age : {99ms, 100ms, 101ms}) {
        RecordingSink sink;
        auto now = t0;
        InputWorker worker(sink, {all_grants, [&] { return now; }});
        OrderedOp op{};
        op.kind = OpKind::media;
        op.end.epoch = 1;
        op.action = 1;
        check(!worker.enqueue(op, t0, session::feature_media), "enqueue at t0");
        now += age;
        worker.publish();
        check(worker.wait_idle(1s), "age test finished");
        if (age < 100ms) check(!worker.poll(now) && sink.events.size() == 1, "99ms allowed");
        else check(worker.poll(now) == session::close_failure && sink.events.empty(), "stale action discarded");
    }
    RecordingSink sink;
    InputDispatcher dispatcher(sink);
    OrderedOp down{};
    down.kind = OpKind::button;
    down.end.epoch = 1;
    down.button = 1;
    down.state = 1;
    check(dispatcher.dispatch_ordered(t0, down, all_grants).status == DispatchResult::Status::ok, "first down");
    OrderedOp held{};
    held.kind = OpKind::held;
    held.end.epoch = 2;
    held.held_buttons = 1;
    auto res = dispatcher.dispatch_ordered(t0 + 1s, held, all_grants);
    check(res.close_code == session::close_timeout && sink.released_buttons.size() == 1,
        "expiry beats matching Held even without a preceding tick");

    RecordingSink queued_sink;
    auto now = t0;
    InputWorker worker(queued_sink, {all_grants, [&] { return now; }});
    check(!worker.enqueue(down, now, session::feature_pointer), "queue first down");
    worker.publish();
    check(worker.wait_idle(1s) && queued_sink.events.size() == 1, "worker owns button");
    now += 999ms;
    check(!worker.enqueue(held, now, session::feature_pointer), "Held arrives just before expiry");
    now += 1ms;
    worker.publish();
    check(worker.wait_idle(1s) && worker.poll(now) == session::close_timeout &&
        queued_sink.released_buttons == std::vector<std::uint32_t>{1},
        "queued Held cannot renew at dispatch deadline");
}

void test_idle_watchdog() {
    // Supply no clock, traffic or poll calls. The consumer must wake itself.
    std::promise<void> released;
    auto signal = released.get_future();
    RecordingSink sink;
    sink.released = &released;
    InputWorker worker(sink, {all_grants});
    OrderedOp down{};
    down.kind = OpKind::button;
    down.end.epoch = 1;
    down.button = 1;
    down.state = input::state_down;
    const auto start = InputDispatcher::Clock::now();
    check(!worker.enqueue(down, start, session::feature_buttons), "queue idle down");
    worker.publish();
    check(signal.wait_for(3s) == std::future_status::ready, "idle watchdog releases without polling");
    const auto end = InputDispatcher::Clock::now();
    check(end >= start + 1s && worker.wait_idle(1s) && worker.poll(end) == session::close_timeout &&
        sink.released_buttons == std::vector<std::uint32_t>{1}, "idle timeout releases once");
}

void test_interruption() {
    // A host pause can occur between movement, scroll and the final button down.
    for (int steps : {1, 2}) {
        RecordingSink sink;
        InputWorker::Policy policy;
        policy.grants = all_grants;
        policy.now = [] { return InputDispatcher::Time{}; };
        policy.cancelled = [&]() -> InputWorker::Reason {
            if (sink.events.size() == static_cast<std::size_t>(steps)) return session::close_paused;
            return std::nullopt;
        };
        InputWorker worker(sink, std::move(policy));
        OrderedOp down{};
        down.kind = OpKind::button;
        down.end = {1, 1, px(1), 0, 120, 0};
        down.button = 1;
        down.state = input::state_down;
        check(!worker.enqueue(down, {}, session::feature_buttons), "queue composite button down");
        worker.publish();
        check(worker.wait_idle(1s) && worker.poll({}) == session::close_paused &&
            sink.events.size() == static_cast<std::size_t>(steps) && sink.total_x == 1 &&
            sink.total_sx == steps - 1 && sink.released_buttons.empty(),
            "pause prevents all remaining effects within the same command");
    }
}

void test_extremes() {
    RecordingSink sink;
    InputDispatcher disp(sink);
    std::int64_t x{}, y{}, sx{}, sy{};
    std::uint32_t seed = 12345;
    auto sample = [&] {
        seed = 1664525u * seed + 1013904223u;
        return static_cast<std::int32_t>(seed);
    };
    for (std::uint64_t epoch = 1; epoch <= 256; ++epoch) {
        disp.submit_motion({epoch, 1, INT32_MIN, INT32_MAX, INT32_MIN, INT32_MAX}, all_grants);
        disp.flush_pending_motion(all_grants);
        disp.submit_motion({epoch, 2, INT32_MAX, INT32_MIN, INT32_MAX, INT32_MIN}, all_grants);
        disp.flush_pending_motion(all_grants);
        OrderedOp cp{};
        cp.end = {epoch, UINT64_MAX, sample(), sample(), sample(), sample()};
        check(disp.dispatch_ordered({}, cp, all_grants).status == DispatchResult::Status::ok, "signed extremes");
        x += cp.end.x; y += cp.end.y; sx += cp.end.scroll_x; sy += cp.end.scroll_y;
    }
    check(x == 256LL * sink.total_x + disp.rem_x() && y == 256LL * sink.total_y + disp.rem_y() &&
          sx == 120LL * sink.total_sx + disp.rem_scroll_x() && sy == 120LL * sink.total_sy + disp.rem_scroll_y(),
          "signed movement and scrolling conserved over 256 epochs");
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const std::string_view name(argv[1]);
    try {
        if (name == "loss") test_packet_loss();
        else if (name == "fractions") test_fractions();
        else if (name == "coalescing") test_coalescing();
        else if (name == "validation") test_validation();
        else if (name == "watchdog") test_watchdog();
        else if (name == "safety") test_safety_failures();
        else if (name == "deadlines") test_deadlines();
        else if (name == "idle") test_idle_watchdog();
        else if (name == "interruption") test_interruption();
        else if (name == "extremes") test_extremes();
        else return 2;
    } catch (const std::exception& error) {
        std::cerr << "Failed input check: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
