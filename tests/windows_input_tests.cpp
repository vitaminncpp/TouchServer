#include <touchdroid/input_dispatcher.hpp>
#include <touchdroid/input_worker.hpp>
#include <touchdroid/windows_input.hpp>

#include <chrono>
#include <cstdint>
#include <iostream>
#include <limits>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace touchdroid::receiver;
using namespace touchdroid::windows;
using namespace std::chrono_literals;

void check(bool ok, const char* msg) {
    if (!ok) throw std::runtime_error(msg);
}

constexpr std::uint32_t all_input = session::feature_input; // 31
constexpr std::int32_t px(std::int32_t p) { return p * 256; }

struct FakeOs {
    std::vector<INPUT> calls;
    std::vector<unsigned> batch_sizes;
    std::set<int> local_down_vks;
    bool interactive{true};
    RepeatSettings repeat{250ms, 50ms};
    bool fail_all{};
    std::size_t fail_at_call{std::numeric_limits<std::size_t>::max()};
    unsigned fail_return_count{};
    std::function<void(std::size_t call_idx, INPUT const& ev)> on_call;
    bool failure_notified{};
    bool unresolved_notified{};
    std::uint64_t failure_code_notified{};

    WindowsInputBackend backend() {
        WindowsInputBackend b;
        b.send_input = [this](unsigned count, INPUT* inputs, int cb_size) -> unsigned {
            check(cb_size == static_cast<int>(sizeof(INPUT)), "sizeof(INPUT) mismatch");
            const std::size_t idx = batch_sizes.size();
            batch_sizes.push_back(count);
            unsigned inserted = count;
            if (fail_all) {
                inserted = 0;
            } else if (idx == fail_at_call) {
                inserted = (fail_return_count < count) ? fail_return_count : count;
            }
            for (unsigned i = 0; i < inserted; ++i) {
                calls.push_back(inputs[i]);
                if (on_call) on_call(idx, inputs[i]);
            }
            return inserted;
        };
        b.is_vk_down = [this](int vk) -> bool {
            return local_down_vks.count(vk) != 0;
        };
        b.repeat_settings = [this] { return repeat; };
        b.is_interactive = [this] { return interactive; };
        b.on_local_failure = [this](bool unresolved, std::uint64_t code) {
            failure_notified = true;
            unresolved_notified = unresolved;
            failure_code_notified = code;
        };
        return b;
    }

    std::int64_t total_dx() const {
        std::int64_t s = 0;
        for (auto const& ev : calls)
            if (ev.type == INPUT_MOUSE && (ev.mi.dwFlags & MOUSEEVENTF_MOVE)) s += ev.mi.dx;
        return s;
    }
    std::int64_t total_wheel_x() const {
        std::int64_t s = 0;
        for (auto const& ev : calls)
            if (ev.type == INPUT_MOUSE && (ev.mi.dwFlags & MOUSEEVENTF_HWHEEL))
                s += static_cast<std::int32_t>(ev.mi.mouseData);
        return s;
    }
    std::int64_t total_wheel_y() const {
        std::int64_t s = 0;
        for (auto const& ev : calls)
            if (ev.type == INPUT_MOUSE && (ev.mi.dwFlags & MOUSEEVENTF_WHEEL))
                s += static_cast<std::int32_t>(ev.mi.mouseData);
        return s;
    }
    void clear() {
        calls.clear();
        batch_sizes.clear();
    }
};

void test_hid_mappings() {
    unsigned supported_count = 0;
    for (unsigned u = 0x04; u <= 0x73; ++u) {
        auto m = lookup_hid_key(static_cast<std::uint8_t>(u));
        if (u == 0x66 || u == 0x67) {
            check(!m.supported, "0x66 Power and 0x67 KP= must be rejected");
        } else {
            check(m.supported, "expected supported HID usage");
            check(m.vk != 0, "supported usage must have VK");
            if (!m.use_vk) check(m.scan != 0, "scancode usage must have scan code");
            ++supported_count;
        }
    }
    for (unsigned u = 0xE0; u <= 0xE7; ++u) {
        auto m = lookup_hid_key(static_cast<std::uint8_t>(u));
        check(m.supported && m.is_modifier && !m.repeatable, "modifier mapping");
        ++supported_count;
    }
    check(supported_count == 118, "118 supported of 120 valid HID usages");
    check(!lookup_hid_key(0x00).supported && !lookup_hid_key(0x03).supported &&
          !lookup_hid_key(0x74).supported && !lookup_hid_key(0xDF).supported &&
          !lookup_hid_key(0xE8).supported, "out-of-range HID rejected");

    // Verify key special flags: navigation, KP Enter, modifiers, Pause, PrintScreen, F24.
    check(lookup_hid_key(0x50).extended && lookup_hid_key(0x50).scan == 0x4B, "Left Arrow extended");
    check(lookup_hid_key(0x58).extended && lookup_hid_key(0x58).scan == 0x1C, "KP Enter extended");
    check(!lookup_hid_key(0x28).extended && lookup_hid_key(0x28).scan == 0x1C, "Main Enter non-extended");
    check(!lookup_hid_key(0xE0).extended && lookup_hid_key(0xE4).extended, "L vs R Ctrl extended");
    check(!lookup_hid_key(0xE2).extended && lookup_hid_key(0xE6).extended, "L vs R Alt extended");
    check(lookup_hid_key(0xE3).extended && lookup_hid_key(0xE7).extended, "L/R Win extended");
    check(lookup_hid_key(0x46).use_vk && lookup_hid_key(0x46).vk == VK_SNAPSHOT &&
          lookup_hid_key(0x46).extended, "PrintScreen VK_SNAPSHOT extended");
    check(lookup_hid_key(0x48).use_vk && lookup_hid_key(0x48).vk == VK_PAUSE &&
          !lookup_hid_key(0x48).repeatable, "Pause VK_PAUSE");
    check(lookup_hid_key(0x53).extended && lookup_hid_key(0x53).vk == VK_NUMLOCK, "NumLock extended");
    check(lookup_hid_key(0x73).scan == 0x76 && lookup_hid_key(0x73).vk == VK_F24, "F24 scan 0x76");

    // Unsupported HID key (0x66 Power) with attached movement must reject BEFORE any movement!
    FakeOs os;
    WindowsInputSink sink(os.backend());
    InputDispatcher disp(sink);
    OrderedOp op{};
    op.kind = OpKind::key;
    op.end = {1, 1, px(15), px(10), 0, 0, 1};
    op.usage = 0x66;
    op.state = input::state_down;
    auto res = disp.dispatch_ordered({}, op, all_input);
    check(res.status == DispatchResult::Status::close &&
          res.close_code == session::close_malformed &&
          os.calls.empty(), "unsupported key rejected before movement");
}

void test_pointer_scroll_buttons() {
    FakeOs os;
    WindowsInputSink sink(os.backend());
    InputDispatcher disp(sink);
    InputDispatcher::Time t0{};

    // Relative movement + separate H/V scroll axes (both signs).
    check(sink.move_pointer(12, -7), "move");
    check(os.calls.size() == 1 && os.calls[0].mi.dx == 12 && os.calls[0].mi.dy == -7 &&
          os.calls[0].mi.dwFlags == MOUSEEVENTF_MOVE, "relative move flags");

    os.clear();
    check(sink.scroll(2, -3), "scroll both axes");
    check(os.calls.size() == 2 &&
          os.calls[0].mi.dwFlags == MOUSEEVENTF_HWHEEL &&
          static_cast<std::int32_t>(os.calls[0].mi.mouseData) == 240 &&
          os.calls[1].mi.dwFlags == MOUSEEVENTF_WHEEL &&
          static_cast<std::int32_t>(os.calls[1].mi.mouseData) == -360,
          "separate H/V wheel events with exact 120-unit scaling");

    // Extreme scroll delta splitting safely (no overflow, every chunk <= max_wheel_delta_chunk).
    os.clear();
    check(sink.scroll(1000, -1000), "large scroll");
    check(os.total_wheel_x() == 120000 && os.total_wheel_y() == -120000, "exact large scroll total");
    for (auto const& ev : os.calls) {
        const auto d = static_cast<std::int32_t>(ev.mi.mouseData);
        check(d >= -max_wheel_delta_chunk && d <= max_wheel_delta_chunk, "wheel chunk bounded");
    }
    // Single-event submissions even for large scroll.
    for (unsigned sz : os.batch_sizes) check(sz == 1, "scroll submitted 1 event at a time");

    // All 5 mouse buttons down & up, verifying XBUTTON1 and XBUTTON2.
    os.clear();
    std::uint64_t ep = 1;
    for (std::uint32_t btn = 1; btn <= 5; ++btn) {
        OrderedOp d{}; d.kind = OpKind::button; d.end.epoch = ep++; d.button = btn; d.state = input::state_down;
        OrderedOp u{}; u.kind = OpKind::button; u.end.epoch = ep++; u.button = btn; u.state = input::state_up;
        check(disp.dispatch_ordered(t0, d, all_input).status == DispatchResult::Status::ok, "btn down");
        check(disp.dispatch_ordered(t0, u, all_input).status == DispatchResult::Status::ok, "btn up");
    }
    check(os.calls.size() == 10, "10 button events");
    check(os.calls[0].mi.dwFlags == MOUSEEVENTF_LEFTDOWN && os.calls[1].mi.dwFlags == MOUSEEVENTF_LEFTUP, "btn1");
    check(os.calls[2].mi.dwFlags == MOUSEEVENTF_RIGHTDOWN && os.calls[3].mi.dwFlags == MOUSEEVENTF_RIGHTUP, "btn2");
    check(os.calls[4].mi.dwFlags == MOUSEEVENTF_MIDDLEDOWN && os.calls[5].mi.dwFlags == MOUSEEVENTF_MIDDLEUP, "btn3");
    check(os.calls[6].mi.dwFlags == MOUSEEVENTF_XDOWN && os.calls[6].mi.mouseData == XBUTTON1 &&
          os.calls[7].mi.dwFlags == MOUSEEVENTF_XUP && os.calls[7].mi.mouseData == XBUTTON1, "btn4 X1");
    check(os.calls[8].mi.dwFlags == MOUSEEVENTF_XDOWN && os.calls[8].mi.mouseData == XBUTTON2 &&
          os.calls[9].mi.dwFlags == MOUSEEVENTF_XUP && os.calls[9].mi.mouseData == XBUTTON2, "btn5 X2");
    check(sink.owned_buttons() == 0, "no leftover owned buttons");

    // Fractional scroll carry across epochs into Windows wheel units.
    os.clear();
    OrderedOp cp1{}; cp1.kind = OpKind::checkpoint; cp1.end = {ep++, 1, 0, 0, 60, -60, 1};
    OrderedOp cp2{}; cp2.kind = OpKind::checkpoint; cp2.end = {ep++, 1, 0, 0, 60, -60, 2};
    check(disp.dispatch_ordered(t0, cp1, all_input).status == DispatchResult::Status::ok, "scroll frac 1");
    check(os.calls.empty(), "half detent held in remainder");
    check(disp.dispatch_ordered(t0, cp2, all_input).status == DispatchResult::Status::ok, "scroll frac 2");
    check(os.total_wheel_x() == 120 && os.total_wheel_y() == -120, "fractional detent emitted");
}

void test_utf8_and_text() {
    std::vector<std::uint16_t> out;
    // Valid: ASCII, Latin accent, combining mark (e + U+0301), Cyrillic, CJK, emoji (U+1F600).
    check(decode_utf8_to_utf16("Hello", out) && out.size() == 5, "ASCII");
    check(decode_utf8_to_utf16("\xC3\xA9", out) && out.size() == 1 && out[0] == 0x00E9, "2-byte");
    check(decode_utf8_to_utf16("e\xCC\x81", out) && out.size() == 2 && out[0] == 'e' && out[1] == 0x0301, "combining");
    check(decode_utf8_to_utf16("\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82", out) && out.size() == 6, "Cyrillic");
    check(decode_utf8_to_utf16("\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E", out) && out.size() == 3, "CJK");
    check(decode_utf8_to_utf16("\xF0\x9F\x98\x80", out) && out.size() == 2 &&
          out[0] == 0xD83D && out[1] == 0xDE00, "surrogate pair");
    // Boundary sizes: 1 byte, 4096 bytes OK; 0 and 4097 rejected.
    check(decode_utf8_to_utf16("x", out), "1 byte");
    check(decode_utf8_to_utf16(std::string(4096, 'a'), out) && out.size() == 4096, "4096 bytes");
    check(!decode_utf8_to_utf16("", out), "empty");
    check(!decode_utf8_to_utf16(std::string(4097, 'a'), out), "4097 bytes");
    // Malformed UTF-8.
    check(!decode_utf8_to_utf16(std::string("a\0b", 3), out), "embedded NUL");
    check(!decode_utf8_to_utf16("\xC0\xAF", out), "overlong 2-byte");
    check(!decode_utf8_to_utf16("\xE0\x80\xAF", out), "overlong 3-byte");
    check(!decode_utf8_to_utf16("\xF0\x80\x80\xAF", out), "overlong 4-byte");
    check(!decode_utf8_to_utf16("\xED\xA0\x80", out), "UTF-8 surrogate U+D800");
    check(!decode_utf8_to_utf16("\xF4\x90\x80\x80", out), "code point > U+10FFFF");
    check(!decode_utf8_to_utf16("\xC3", out), "truncated 2-byte");
    check(!decode_utf8_to_utf16("\x80", out), "stray continuation");

    // Malformed UTF-8 with attached movement rejected before movement.
    {
        FakeOs os;
        WindowsInputSink sink(os.backend());
        InputDispatcher disp(sink);
        OrderedOp txt{};
        txt.kind = OpKind::text;
        txt.end = {1, 1, px(12), 0, 0, 0, 1};
        txt.text = "ok\xED\xA0\x80";
        auto res = disp.dispatch_ordered({}, txt, all_input);
        check(res.status == DispatchResult::Status::close &&
              res.close_code == session::close_malformed &&
              os.calls.empty(), "malformed utf8 rejected before movement");
    }

    // Surrogate pair short insertion counts: test EVERY short count 0, 1, 2, 3!
    const std::string emoji = "\xF0\x9F\x98\x80"; // D83D DE00
    for (unsigned short_count = 0; short_count < 4; ++short_count) {
        FakeOs os;
        os.fail_at_call = 0;
        os.fail_return_count = short_count;
        WindowsInputSink sink(os.backend());
        InputDispatcher disp(sink);
        OrderedOp txt{};
        txt.kind = OpKind::text;
        txt.end = {1, 0, 0, 0, 0, 0, 1};
        txt.text = emoji;
        auto res = disp.dispatch_ordered({}, txt, all_input);
        check(res.status == DispatchResult::Status::close &&
              res.close_code == session::close_failure, "short surrogate closes with 9");
        // Verify exact compensating UP events were emitted during cleanup.
        std::vector<std::uint16_t> ups;
        for (std::size_t i = short_count; i < os.calls.size(); ++i) {
            check((os.calls[i].ki.dwFlags & (KEYEVENTF_UNICODE | KEYEVENTF_KEYUP)) ==
                  (KEYEVENTF_UNICODE | KEYEVENTF_KEYUP), "cleanup sends unicode up");
            ups.push_back(os.calls[i].ki.wScan);
        }
        if (short_count == 0) check(ups.empty(), "0 inserted -> 0 ups");
        if (short_count == 1) check(ups == std::vector<std::uint16_t>{0xD83D}, "1 inserted -> hi up");
        if (short_count == 2) check(ups == std::vector<std::uint16_t>{0xDE00, 0xD83D}, "2 inserted -> lo,hi up");
        if (short_count == 3) check(ups == std::vector<std::uint16_t>{0xDE00}, "3 inserted -> lo up");
        check(sink.owned_unicode_count() == 0 && !sink.has_unresolved_releases(), "unicode cleaned");
    }

    // BMP short insertion count 1 -> releases exact BMP unit.
    {
        FakeOs os;
        os.fail_at_call = 0;
        os.fail_return_count = 1;
        WindowsInputSink sink(os.backend());
        InputDispatcher disp(sink);
        OrderedOp txt{}; txt.kind = OpKind::text; txt.end.epoch = 1; txt.text = "Z";
        auto res = disp.dispatch_ordered({}, txt, all_input);
        check(res.close_code == session::close_failure && os.calls.size() == 2 &&
              os.calls[1].ki.wScan == 'Z' && (os.calls[1].ki.dwFlags & KEYEVENTF_KEYUP),
              "BMP short count 1 releases unit");
    }

    // Held command modifier rejects literal text before movement.
    {
        FakeOs os;
        WindowsInputSink sink(os.backend());
        InputDispatcher disp(sink);
        OrderedOp ctrl{}; ctrl.kind = OpKind::key; ctrl.end.epoch = 1; ctrl.usage = 0xE0; ctrl.state = input::state_down;
        check(disp.dispatch_ordered({}, ctrl, all_input).status == DispatchResult::Status::ok, "ctrl down");
        os.clear();
        OrderedOp txt{}; txt.kind = OpKind::text; txt.end = {2, 1, px(9), 0, 0, 0, 2}; txt.text = "c";
        auto res = disp.dispatch_ordered({}, txt, all_input);
        check(res.status == DispatchResult::Status::close && res.close_code == session::close_failure &&
              os.total_dx() == 0, "text refused while ctrl held");
    }
}

void test_shortcuts_and_media() {
    // All 6 shortcuts without held Ctrl: Ctrl down, target down, target up, Ctrl up.
    const std::uint16_t expected_letters[] = {'C', 'V', 'X', 'Z', 'Y', 'A'};
    for (std::uint32_t act = 1; act <= 6; ++act) {
        FakeOs os;
        WindowsInputSink sink(os.backend());
        InputDispatcher disp(sink);
        OrderedOp sc{}; sc.kind = OpKind::shortcut; sc.end.epoch = 1; sc.action = act;
        check(disp.dispatch_ordered({}, sc, all_input).status == DispatchResult::Status::ok, "shortcut ok");
        check(os.calls.size() == 4, "4 events per shortcut");
        check(os.calls[0].ki.wScan == 0x1D && !(os.calls[0].ki.dwFlags & KEYEVENTF_KEYUP), "ctrl down");
        check(os.calls[1].ki.wVk == expected_letters[act - 1] && os.calls[1].ki.dwFlags == 0, "logical letter down");
        check(os.calls[2].ki.wVk == expected_letters[act - 1] && os.calls[2].ki.dwFlags == KEYEVENTF_KEYUP, "letter up first");
        check(os.calls[3].ki.wScan == 0x1D && (os.calls[3].ki.dwFlags & KEYEVENTF_KEYUP), "ctrl up last");
        for (unsigned sz : os.batch_sizes) check(sz == 1, "single event per chord transition");
    }

    // Preserve session-owned Ctrl (0xE0): only target down & up emitted!
    {
        FakeOs os;
        WindowsInputSink sink(os.backend());
        InputDispatcher disp(sink);
        OrderedOp ctrl{}; ctrl.kind = OpKind::key; ctrl.end.epoch = 1; ctrl.usage = 0xE0; ctrl.state = input::state_down;
        check(disp.dispatch_ordered({}, ctrl, all_input).status == DispatchResult::Status::ok, "ctrl down");
        os.clear();
        OrderedOp sc{}; sc.kind = OpKind::shortcut; sc.end.epoch = 2; sc.action = 1;
        check(disp.dispatch_ordered({}, sc, all_input).status == DispatchResult::Status::ok, "copy with owned ctrl");
        check(os.calls.size() == 2 && os.calls[0].ki.wVk == 'C' && os.calls[1].ki.wVk == 'C',
              "owned ctrl preserved without extra press/release");
        check(disp.held_keys().count(0xE0) == 1 && sink.owned_key_count() == 1, "ctrl still owned");
    }

    // Conflicting modifier (Shift) session-owned rejects shortcut before movement.
    {
        FakeOs os;
        WindowsInputSink sink(os.backend());
        InputDispatcher disp(sink);
        OrderedOp sh{}; sh.kind = OpKind::key; sh.end.epoch = 1; sh.usage = 0xE1; sh.state = input::state_down;
        check(disp.dispatch_ordered({}, sh, all_input).status == DispatchResult::Status::ok, "shift down");
        os.clear();
        OrderedOp sc{}; sc.kind = OpKind::shortcut; sc.end = {2, 1, px(5), 0, 0, 0, 2}; sc.action = 1;
        auto res = disp.dispatch_ordered({}, sc, all_input);
        check(res.close_code == session::close_failure && os.total_dx() == 0, "shift conflict rejects before move");
    }

    // All 7 media actions: 1 extended VK down + 1 up each.
    const std::uint16_t expected_vks[] = {
        VK_MEDIA_PLAY_PAUSE, VK_MEDIA_NEXT_TRACK, VK_MEDIA_PREV_TRACK, VK_MEDIA_STOP,
        VK_VOLUME_UP, VK_VOLUME_DOWN, VK_VOLUME_MUTE
    };
    for (std::uint32_t act = 1; act <= 7; ++act) {
        FakeOs os;
        WindowsInputSink sink(os.backend());
        InputDispatcher disp(sink);
        OrderedOp m{}; m.kind = OpKind::media; m.end.epoch = 1; m.action = act;
        check(disp.dispatch_ordered({}, m, all_input).status == DispatchResult::Status::ok, "media ok");
        check(os.calls.size() == 2 &&
              os.calls[0].ki.wVk == expected_vks[act - 1] &&
              (os.calls[0].ki.dwFlags & KEYEVENTF_EXTENDEDKEY) &&
              !(os.calls[0].ki.dwFlags & KEYEVENTF_KEYUP) &&
              os.calls[1].ki.wVk == expected_vks[act - 1] &&
              (os.calls[1].ki.dwFlags & (KEYEVENTF_EXTENDEDKEY | KEYEVENTF_KEYUP)) ==
                  (KEYEVENTF_EXTENDEDKEY | KEYEVENTF_KEYUP),
              "exact single media press/release");
    }
}

void test_partial_and_cleanup() {
    // Fail every individual step of shortcut (0=ctrl_down, 1=target_down, 2=target_up, 3=ctrl_up).
    for (std::size_t fail_step = 0; fail_step < 4; ++fail_step) {
        FakeOs os;
        os.fail_at_call = fail_step;
        os.fail_return_count = 0;
        WindowsInputSink sink(os.backend());
        InputDispatcher disp(sink);
        OrderedOp sc{}; sc.kind = OpKind::shortcut; sc.end.epoch = 1; sc.action = 1;
        auto res = disp.dispatch_ordered({}, sc, all_input);
        check(res.status == DispatchResult::Status::close && res.close_code == session::close_failure,
              "shortcut step failure closes with 9");
        if (fail_step == 0) {
            check(os.calls.empty() && !sink.has_unresolved_releases(), "ctrl down fail -> nothing released");
        } else if (fail_step == 1) {
            // Ctrl was down; cleanup must release Ctrl once.
            check(os.calls.size() == 2 && os.calls[1].ki.wScan == 0x1D &&
                  (os.calls[1].ki.dwFlags & KEYEVENTF_KEYUP) && !sink.has_unresolved_releases(),
                  "target down fail -> ctrl released");
        } else {
            // Up failed -> remains tracked as unresolved and reported once!
            check(sink.has_unresolved_releases() && os.failure_notified && os.unresolved_notified,
                  "failed up reported as unresolved");
        }
    }

    // Ordinary key released before modifier on cleanup.
    {
        FakeOs os;
        WindowsInputSink sink(os.backend());
        InputDispatcher disp(sink);
        OrderedOp mod{}; mod.kind = OpKind::key; mod.end.epoch = 1; mod.usage = 0xE0; mod.state = input::state_down;
        OrderedOp key{}; key.kind = OpKind::key; key.end.epoch = 2; key.usage = 0x04; key.state = input::state_down;
        check(disp.dispatch_ordered({}, mod, all_input).status == DispatchResult::Status::ok, "mod down");
        check(disp.dispatch_ordered({}, key, all_input).status == DispatchResult::Status::ok, "key down");
        os.clear();
        disp.cleanup();
        check(os.calls.size() == 2 &&
              os.calls[0].ki.wScan == 0x1E && (os.calls[0].ki.dwFlags & KEYEVENTF_KEYUP) &&
              os.calls[1].ki.wScan == 0x1D && (os.calls[1].ki.dwFlags & KEYEVENTF_KEYUP),
              "ordinary key A released before modifier Ctrl");
    }

    // Release failure keeps unresolved state open and does not replay or synthesize global reset.
    {
        FakeOs os;
        WindowsInputSink sink(os.backend());
        InputDispatcher disp(sink);
        OrderedOp btn{}; btn.kind = OpKind::button; btn.end.epoch = 1; btn.button = 1; btn.state = input::state_down;
        check(disp.dispatch_ordered({}, btn, all_input).status == DispatchResult::Status::ok, "btn down");
        os.fail_all = true;
        disp.cleanup();
        check(sink.has_unresolved_releases() && sink.owned_buttons() == 1 &&
              os.failure_notified && os.unresolved_notified,
              "failed release stays tracked and reports unresolved");
    }
}

void test_conflicts_and_lock() {
    // Locally held button refused before movement.
    {
        FakeOs os;
        os.local_down_vks.insert(VK_LBUTTON);
        WindowsInputSink sink(os.backend());
        InputDispatcher disp(sink);
        OrderedOp b{}; b.kind = OpKind::button; b.end = {1, 1, px(10), 0, 0, 0, 1};
        b.button = 1; b.state = input::state_down;
        auto res = disp.dispatch_ordered({}, b, all_input);
        check(res.close_code == session::close_failure && os.calls.empty(), "local button conflict");
    }
    // Locally held key (including keypad alt_vk) refused before movement.
    {
        FakeOs os;
        os.local_down_vks.insert(VK_END); // alt_vk of KP 1 (0x59)
        WindowsInputSink sink(os.backend());
        InputDispatcher disp(sink);
        OrderedOp k{}; k.kind = OpKind::key; k.end = {1, 1, px(10), 0, 0, 0, 1};
        k.usage = 0x59; k.state = input::state_down;
        auto res = disp.dispatch_ordered({}, k, all_input);
        check(res.close_code == session::close_failure && os.calls.empty(), "local keypad conflict");
    }
    // Locally held Ctrl refused for shortcut before movement.
    {
        FakeOs os;
        os.local_down_vks.insert(VK_LCONTROL);
        WindowsInputSink sink(os.backend());
        InputDispatcher disp(sink);
        OrderedOp sc{}; sc.kind = OpKind::shortcut; sc.end = {1, 1, px(10), 0, 0, 0, 1}; sc.action = 1;
        auto res = disp.dispatch_ordered({}, sc, all_input);
        check(res.close_code == session::close_failure && os.calls.empty(), "local ctrl shortcut conflict");
    }
    // Desktop locked refuses before movement with close_paused (code 4).
    {
        FakeOs os;
        os.interactive = false;
        WindowsInputSink sink(os.backend());
        InputDispatcher disp(sink);
        OrderedOp b{}; b.kind = OpKind::button; b.end = {1, 1, px(10), 0, 0, 0, 1};
        b.button = 1; b.state = input::state_down;
        auto res = disp.dispatch_ordered({}, b, all_input);
        check(res.close_code == session::close_paused && os.calls.empty(), "locked desktop refused");
    }
}

void test_final_gate() {
    for (auto kind : {OpKind::button, OpKind::text}) {
        FakeOs os;
        auto backend = os.backend();
        InputWorker* active{};
        unsigned reads{};
        backend.is_interactive = [&] {
            if (++reads == 2) active->cancel(session::close_paused);
            return true;
        };
        WindowsInputSink sink(std::move(backend));
        InputWorker worker(sink, {all_input, [] { return InputWorker::Time{}; }});
        active = &worker;
        OrderedOp op{};
        op.kind = kind; op.end.epoch = 1; op.button = 1; op.state = 1; op.text = "x";
        check(!worker.enqueue(op, {}, kind == OpKind::text ? session::feature_keyboard : session::feature_buttons),
              "queue before cancellation");
        worker.publish();
        check(worker.wait_idle(1s) && worker.poll({}) == session::close_paused &&
              reads == 2 && os.batch_sizes.empty(), "cancellation during last eligibility query suppresses insertion");
    }
}

void test_late_conflict() {
    for (auto kind : {OpKind::button, OpKind::key, OpKind::text, OpKind::shortcut, OpKind::media}) {
        FakeOs os;
        os.on_call = [&](std::size_t i, INPUT const&) {
            if (i == 0) os.local_down_vks.insert(kind == OpKind::key ? 'A' :
                kind == OpKind::button ? VK_LBUTTON : kind == OpKind::shortcut ? 'C' :
                kind == OpKind::media ? VK_MEDIA_PLAY_PAUSE : VK_LCONTROL);
        };
        WindowsInputSink sink(os.backend());
        InputDispatcher disp(sink);
        OrderedOp op{};
        op.kind = kind; op.end = {1, 1, px(1), 0, 0, 0}; op.button = 1; op.state = 1;
        op.usage = 4; op.text = "x"; op.action = 1;
        auto result = disp.dispatch_ordered({}, op, all_input);
        disp.cleanup();
        check(result.close_code == session::close_failure && os.total_dx() == 1 &&
              os.calls.size() == 1 && sink.owned_key_count() == 0 && !sink.owned_buttons(),
              "press during motion cannot be claimed or released by the receiver");
    }
    FakeOs os;
    os.on_call = [&](std::size_t i, INPUT const&) { if (i == 0) os.local_down_vks.insert('C'); };
    WindowsInputSink sink(os.backend());
    InputDispatcher disp(sink);
    OrderedOp op{}; op.kind = OpKind::shortcut; op.action = 1; op.end.epoch = 1;
    check(disp.dispatch_ordered({}, op, all_input).close_code == session::close_failure &&
          os.calls.size() == 2 && os.calls[1].ki.wScan == 0x1D &&
          (os.calls[1].ki.dwFlags & KEYEVENTF_KEYUP), "conflict after temporary Ctrl releases only Ctrl");
}

void test_native_alias() {
    for (unsigned first : {0x31u, 0x32u}) {
        FakeOs os;
        WindowsInputSink sink(os.backend());
        InputDispatcher disp(sink);
        OrderedOp key{}; key.kind = OpKind::key; key.state = 1; key.usage = first; key.end.epoch = 1;
        check(disp.dispatch_ordered({}, key, all_input).status == DispatchResult::Status::ok, "first physical down");
        key.usage = first == 0x31 ? 0x32 : 0x31;
        key.end = {2, 1, px(4), 0, 0, 0};
        auto res = disp.dispatch_ordered({}, key, all_input);
        check(res.close_code == session::close_failure && os.calls.size() == 2 && os.total_dx() == 0 &&
              os.calls[0].ki.wScan == 0x2B && os.calls[1].ki.wScan == 0x2B &&
              (os.calls[1].ki.dwFlags & KEYEVENTF_KEYUP) && !sink.owned_key_count(),
              "alias rejected before movement and released once");
    }
}

void test_layouts() {
    // Physical Y on QWERTZ is Z. Physical Q on AZERTY is A.
    struct Case { unsigned usage, scan, vk, action; };
    for (auto entry : {Case{0x1D, 0x2C, 'Z', 4}, Case{0x1C, 0x15, 'Z', 4},
                       Case{0x1D, 0x2C, 'Y', 5}, Case{0x14, 0x10, 'A', 6}}) {
        FakeOs os;
        auto backend = os.backend();
        backend.layout_vk = [&](KeyMapping const& m) -> unsigned {
            return m.scan == entry.scan ? entry.vk : m.vk;
        };
        WindowsInputSink sink(std::move(backend));
        InputDispatcher disp(sink);
        OrderedOp sc{}; sc.kind = OpKind::shortcut; sc.end.epoch = 1; sc.action = entry.action;
        check(disp.dispatch_ordered({}, sc, all_input).status == DispatchResult::Status::ok &&
              os.calls.size() == 4 && os.calls[1].ki.wVk == entry.vk && os.calls[1].ki.dwFlags == 0,
              "shortcut follows virtual letter");
        OrderedOp key{}; key.kind = OpKind::key; key.end.epoch = 2; key.state = 1; key.usage = entry.usage;
        check(disp.dispatch_ordered({}, key, all_input).status == DispatchResult::Status::ok &&
              os.calls.back().ki.wScan == entry.scan && os.calls.back().ki.dwFlags == KEYEVENTF_SCANCODE,
              "raw HID preserves physical position");
        sc.end = {3, 1, px(7), 0, 0, 0};
        check(disp.dispatch_ordered({}, sc, all_input).close_code == session::close_failure &&
              os.total_dx() == 0 && os.calls.size() == 6, "layout-resolved held shortcut conflict");
    }
}

void test_batched_text() {
    // Charge 2 ms per desktop eligibility query, independent of machine speed.
    // A per-character query would exceed the worker deadline well before 4096.
    for (bool cancel : {false, true}) {
        FakeOs os;
        auto backend = os.backend();
        InputWorker::Time now{};
        backend.is_interactive = [&] { now += 2ms; return true; };
        WindowsInputSink sink(std::move(backend));
        InputWorker worker(sink, {all_input, [&] { return now; }});
        os.on_call = [&](std::size_t, INPUT const&) {
            if (cancel && os.calls.size() == 1) worker.cancel(session::close_paused);
        };
        OrderedOp text{};
        text.kind = OpKind::text; text.end.epoch = 1;
        text.text.assign(input::max_text_bytes, 'x');
        check(!worker.enqueue(text, {}, session::feature_keyboard), "maximum text admitted");
        worker.publish();
        check(worker.wait_idle(2s), "text worker completed");
        if (cancel) {
            check(worker.poll(now) == session::close_paused && os.batch_sizes.size() == 1 &&
                  os.calls.size() <= 256, "cancel stops at next bounded batch");
        } else {
            check(!worker.poll(now) && os.calls.size() == 8192 && now.time_since_epoch() < input::max_queue_age,
                  "4096 bytes inserted completely under realistic query costs");
        }
        for (std::size_t i = 0; i < os.calls.size(); ++i) {
            auto const& k = os.calls[i].ki;
            const DWORD flags = KEYEVENTF_UNICODE | (i % 2 ? KEYEVENTF_KEYUP : 0);
            check(k.wScan == 'x' && k.dwFlags == flags,
                  "exact ordered Unicode pairs");
        }
    }

    FakeOs os;
    WindowsInputSink sink(os.backend());
    const std::string emoji = "\xF0\x9F\x98\x80";
    check(sink.text(std::string(127, 'x') + emoji + "y") &&
          os.batch_sizes == std::vector<unsigned>{254, 6} &&
          os.calls[254].ki.wScan == 0xD83D && os.calls[255].ki.wScan == 0xDE00,
          "keep supplementary character together at a batch boundary");

    for (unsigned inserted = 0; inserted < 8; ++inserted) {
        FakeOs partial;
        partial.fail_at_call = 0; partial.fail_return_count = inserted;
        WindowsInputSink adapter(partial.backend());
        check(!adapter.text("a" + emoji + "z"), "mixed partial batch rejected");
        const unsigned outstanding[] = {0, 1, 0, 1, 2, 1, 0, 1};
        check(adapter.owned_unicode_count() == outstanding[inserted], "only unmatched units retained");
        adapter.finish_cleanup();
        check(partial.calls.size() == inserted + outstanding[inserted] &&
              !adapter.owned_unicode_count(), "mixed partial batch released without replay");
    }
}

void test_smoothing() {
    // Loss trace with smoothing ON: 5, 12(lost), 16, Button ending at 22 -> exact +22, final +6 before button down!
    {
        FakeOs os;
        InputDispatcher::Time now{};
        WindowsInputSink sink(os.backend());
        InputWorker::Policy pol;
        pol.grants = all_input;
        pol.now = [&] { return now; };
        pol.initial_smoothing = true;
        pol.smooth_interval = 8ms;
        InputWorker worker(sink, std::move(pol));

        worker.motion({1, 1, px(5), 0, 0, 0, 1});
        worker.publish();
        check(worker.wait_idle(1s), "pkt1");
        const auto after1 = os.total_dx();
        check(after1 > 0 && after1 < 5, "partial smooth step emitted");

        worker.motion({1, 3, px(16), 0, 0, 0, 3});
        worker.publish();
        check(worker.wait_idle(1s), "pkt3");
        const auto before_btn = os.total_dx();
        check(before_btn > after1 && before_btn < 16, "residual still buffered");

        OrderedOp btn{}; btn.kind = OpKind::button; btn.end = {1, 4, px(22), 0, 0, 0, 4};
        btn.button = 1; btn.state = input::state_down;
        check(!worker.enqueue(btn, now, session::feature_buttons), "enqueue btn");
        worker.publish();
        check(worker.wait_idle(1s), "btn applied");
        check(os.total_dx() == 22, "exact +22 total");
        // Verify last move before btn_down is the final +6 px.
        check(os.calls.size() >= 2, "calls exist");
        auto const& btn_ev = os.calls.back();
        auto const& last_move = os.calls[os.calls.size() - 2];
        check(btn_ev.type == INPUT_MOUSE && btn_ev.mi.dwFlags == MOUSEEVENTF_LEFTDOWN, "last is btn down");
        check(last_move.type == INPUT_MOUSE && last_move.mi.dx == 6, "final +6 immediately before button");

        // Late duplicate for epoch 1 produces zero movement.
        const auto count_before = os.calls.size();
        worker.motion({1, 2, px(12), 0, 0, 0, 2});
        worker.publish();
        check(worker.wait_idle(1s) && os.calls.size() == count_before, "late dup zero motion");
    }

    // Turning smoothing OFF flushes authorized residual; zero-delta Checkpoint flushes residual.
    {
        FakeOs os;
        InputDispatcher::Time now{};
        WindowsInputSink sink(os.backend());
        InputWorker::Policy pol;
        pol.grants = all_input;
        pol.now = [&] { return now; };
        pol.initial_smoothing = true;
        pol.smooth_interval = 8ms;
        InputWorker worker(sink, std::move(pol));

        worker.motion({1, 1, px(20), 0, 0, 0, 1});
        worker.publish();
        check(worker.wait_idle(1s) && os.total_dx() < 20, "residual active");
        worker.set_smoothing(false);
        check(worker.wait_idle(1s) && os.total_dx() == 20, "turning off flushes residual");

        // Re-enable, send motion, flush via zero-delta Checkpoint.
        worker.set_smoothing(true);
        worker.motion({1, 2, px(30), 0, 0, 0, 2});
        worker.publish();
        check(worker.wait_idle(1s) && os.total_dx() < 30, "residual active again");
        OrderedOp cp{}; cp.kind = OpKind::checkpoint; cp.end = {1, 2, px(30), 0, 0, 0, 2};
        check(!worker.enqueue(cp, now, session::feature_pointer), "cp");
        worker.publish();
        check(worker.wait_idle(1s) && os.total_dx() == 30, "checkpoint flushes residual");
    }

    // Cancellation discards residual without emitting it.
    {
        FakeOs os;
        InputDispatcher::Time now{};
        WindowsInputSink sink(os.backend());
        InputWorker::Policy pol;
        pol.grants = all_input;
        pol.now = [&] { return now; };
        pol.initial_smoothing = true;
        pol.smooth_interval = 8ms;
        InputWorker worker(sink, std::move(pol));

        worker.motion({1, 1, px(100), 0, 0, 0, 1});
        worker.publish();
        check(worker.wait_idle(1s), "initial step");
        const auto at_cancel = os.total_dx();
        check(at_cancel < 100, "residual remains");
        worker.cancel(session::close_paused);
        now += 100ms;
        check(worker.wait_idle(1s) && os.total_dx() == at_cancel, "cancel discards residual");
    }
}

void test_key_repeat() {
    FakeOs os;
    InputDispatcher::Time now{};
    WindowsInputSink sink(os.backend());
    InputWorker::Policy pol;
    pol.grants = all_input;
    pol.now = [&] { return now; };
    InputWorker worker(sink, std::move(pol));

    // Hold 'A' (0x04): 250ms delay, 50ms interval.
    OrderedOp down{}; down.kind = OpKind::key; down.end.epoch = 1; down.usage = 0x04; down.state = input::state_down;
    check(!worker.enqueue(down, now, session::feature_keyboard), "down");
    worker.publish();
    check(worker.wait_idle(1s) && os.calls.size() == 1, "initial down");

    // At 249ms: no repeat yet.
    now += 249ms;
    worker.poll(now);
    check(worker.wait_idle(1s) && os.calls.size() == 1, "no repeat before delay");

    // At 250ms: first repeat.
    now += 1ms;
    worker.poll(now);
    check(worker.wait_idle(1s) && os.calls.size() == 2, "first repeat at 250ms");

    // At 300ms: second repeat.
    now += 50ms;
    worker.poll(now);
    check(worker.wait_idle(1s) && os.calls.size() == 3, "second repeat at 300ms");

    // Repeat must NOT renew hold watchdog: at 1000ms, watchdog expires and releases 'A' ONCE!
    now += 700ms;
    check(worker.poll(now) == session::close_timeout, "watchdog expires despite repeats");
    check(worker.wait_idle(1s), "cleanup done");
    const auto& last = os.calls.back();
    check((last.ki.dwFlags & KEYEVENTF_KEYUP) && last.ki.wScan == 0x1E, "single release on expiry");
    check(!sink.has_unresolved_releases() && sink.owned_key_count() == 0, "clean release");

    // Modifiers must NOT repeat.
    {
        FakeOs os2;
        InputDispatcher::Time now2{};
        WindowsInputSink sink2(os2.backend());
        InputWorker::Policy pol2;
        pol2.grants = all_input;
        pol2.now = [&] { return now2; };
        InputWorker worker2(sink2, std::move(pol2));
        OrderedOp mod{}; mod.kind = OpKind::key; mod.end.epoch = 1; mod.usage = 0xE0; mod.state = input::state_down;
        check(!worker2.enqueue(mod, now2, session::feature_keyboard), "mod down");
        worker2.publish();
        check(worker2.wait_idle(1s) && os2.calls.size() == 1, "single mod down");
        now2 += 400ms;
        worker2.poll(now2);
        check(worker2.wait_idle(1s) && os2.calls.size() == 1, "modifier never repeats");
    }
}

void test_cancellation_gate() {
    FakeOs os;
    std::atomic<bool> cancel_flag{false};
    os.on_call = [&](std::size_t idx, INPUT const&) {
        if (idx == 0) cancel_flag.store(true); // Cancel right after first chunk of multi-chunk scroll.
    };
    WindowsInputSink sink(os.backend());
    InputWorker::Policy pol;
    pol.grants = all_input;
    pol.cancelled = [&]() -> InputWorker::Reason {
        return cancel_flag.load() ? InputWorker::Reason{session::close_paused} : std::nullopt;
    };
    InputWorker worker(sink, std::move(pol));

    // Scroll 1000 detents (~4 chunks). Gate fires right after chunk 0 -> chunks 1..3 suppressed!
    OrderedOp cp{}; cp.kind = OpKind::checkpoint; cp.end = {1, 1, 0, 0, 1000 * 120, 0, 1};
    check(!worker.enqueue(cp, InputDispatcher::Clock::now(), session::feature_pointer), "enqueue scroll");
    worker.publish();
    check(worker.wait_idle(1s) && os.calls.size() == 1, "remaining scroll chunks suppressed");
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const std::string_view name(argv[1]);
    try {
        if (name == "hid") test_hid_mappings();
        else if (name == "pointer") test_pointer_scroll_buttons();
        else if (name == "text") test_utf8_and_text();
        else if (name == "shortcuts") test_shortcuts_and_media();
        else if (name == "partial") test_partial_and_cleanup();
        else if (name == "conflicts") test_conflicts_and_lock();
        else if (name == "smoothing") test_smoothing();
        else if (name == "repeat") test_key_repeat();
        else if (name == "gate") test_cancellation_gate();
        else if (name == "final_gate") test_final_gate();
        else if (name == "late_conflict") test_late_conflict();
        else if (name == "alias") test_native_alias();
        else if (name == "layouts") test_layouts();
        else if (name == "batch") test_batched_text();
        else return 2;
    } catch (std::exception const& err) {
        std::cerr << "Failed windows input check: " << err.what() << '\n';
        return 1;
    }
    return 0;
}
