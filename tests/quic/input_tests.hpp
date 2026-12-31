#pragma once
#include "session_tests.hpp"
#include <touchdroid/input_dispatcher.hpp>
#include <touchdroid/windows_input.hpp>
#include <future>
#include <set>
#include <string>
#include <vector>

namespace touchdroid::windows::network {
namespace input_test_detail {
using namespace session_test_detail;
namespace proto = touchdroid::protocol;
namespace sess = touchdroid::receiver::session;

struct QuicEvent {
    std::string kind;
    std::int32_t a{};
    std::int32_t b{};
};

struct QuicRecordingSink final : receiver::InputSink {
    std::vector<QuicEvent> events;
    std::vector<std::uint32_t> released_buttons;
    std::vector<std::uint8_t> released_keys;
    std::int32_t total_x{};
    bool fail_key_down{};

    bool move_pointer(std::int32_t dx, std::int32_t dy) override {
        total_x += dx;
        events.push_back({"move", dx, dy});
        return true;
    }
    bool scroll(std::int32_t dsx, std::int32_t dsy) override {
        events.push_back({"scroll", dsx, dsy});
        return true;
    }
    bool button(std::uint32_t btn, bool down) override {
        events.push_back({down ? "btn_down" : "btn_up", static_cast<std::int32_t>(btn), 0});
        return true;
    }
    bool key(std::uint8_t usage, bool down) override {
        if (down && fail_key_down) return false;
        events.push_back({down ? "key_down" : "key_up", usage, 0});
        return true;
    }
    bool text(std::string_view utf8) override {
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
    }
    void release_key(std::uint8_t usage) noexcept override {
        released_keys.push_back(usage);
    }
};

struct ProxySink final : receiver::InputSink {
    QuicRecordingSink& target;
    explicit ProxySink(QuicRecordingSink& t) : target(t) {}
    bool move_pointer(std::int32_t dx, std::int32_t dy) override { return target.move_pointer(dx, dy); }
    bool scroll(std::int32_t sx, std::int32_t sy) override { return target.scroll(sx, sy); }
    bool button(std::uint32_t b, bool d) override { return target.button(b, d); }
    bool key(std::uint8_t u, bool d) override { return target.key(u, d); }
    bool text(std::string_view t) override { return target.text(t); }
    bool shortcut(std::uint32_t a) override { return target.shortcut(a); }
    bool media(std::uint32_t a) override { return target.media(a); }
    void release_button(std::uint32_t b) noexcept override { target.release_button(b); }
    void release_key(std::uint8_t u) noexcept override { target.release_key(u); }
};

inline std::string encode_motion_dgram(std::uint64_t epoch, std::uint64_t seq,
                                       std::int32_t x, std::int32_t y, std::uint64_t time_us = 1) {
    proto::v1::Motion m;
    m.set_epoch(epoch);
    m.set_seq(seq);
    m.set_x(x);
    m.set_y(y);
    m.set_scroll_x(0);
    m.set_scroll_y(0);
    m.set_time_us(time_us);
    auto pkt = proto::encode(m, proto::Context{proto::Party::android, proto::Stage::active});
    probe::require(pkt.has_value() && pkt->channel == proto::Channel::motion, "encode motion datagram");
    return pkt->bytes;
}

struct InputRig {
    TestIdentity desktop;
    Socket sock;
    pairing::Window window;
    QuicRecordingSink recorder;
    Quic::ControlHooks hooks;
    std::atomic<std::int64_t> elapsed_ms{};
    std::atomic<bool> available{true};
    std::function<void()> after_input;
    std::atomic<unsigned> applied{};
    std::unique_ptr<Quic> service;

    explicit InputRig(bool ipv6 = false) : sock(loopback(ipv6), 0) {
        probe::require(sock.port() != 0, "bind input rig socket");
        hooks.implemented_features = sess::feature_all;
        hooks.network_generation = 1;
        hooks.now = [this] { return Quic::Time{} + std::chrono::milliseconds(elapsed_ms.load()); };
        hooks.can_admit = [this] { return available.load(); };
        hooks.on_simulated_input = [this](auto, auto const&, auto) {
            ++applied;
            if (after_input) after_input();
        };
        hooks.input_sink_factory = [this](std::uint64_t) {
            return std::make_unique<ProxySink>(recorder);
        };
        service = std::make_unique<Quic>(*desktop.profile, window, "Studio-PC", [] {}, hooks);
    }

    void seed(probe::Identity const& phone, unsigned grants = 31) {
        probe::require(desktop.profile->save(phone.pin, {"Pixel 9", grants}), "seed peer");
    }

    void pump_until(std::vector<SessionClient*> clients, std::function<bool()> done,
                    std::chrono::milliseconds limit = 3000ms) {
        auto deadline = std::chrono::steady_clock::now() + limit;
        while (!done() && std::chrono::steady_clock::now() < deadline) {
            for (auto* c : clients) c->tick();
            service->pump(sock);
            probe::require(service->wait_input_idle(2s), "input batch completed");
            for (auto* c : clients) c->recv_all();
            std::this_thread::sleep_for(1ms);
        }
    }

    proto::v1::Ready admit(SessionClient& phone, std::uint32_t features = sess::feature_all) {
        phone.connect_to(sock);
        phone.queue_hello("Pixel 9", features);
        std::optional<proto::Message> ready;
        pump_until({&phone}, [&] {
            if (!ready) ready = phone.pop(proto::Stage::ready);
            return ready.has_value() || phone.closed;
        });
        probe::require(ready && std::holds_alternative<proto::v1::Ready>(*ready), "Ready");
        return std::get<proto::v1::Ready>(*ready);
    }
};

inline void test_quic_packet_loss(bool ipv6 = false) {
    InputRig rig(ipv6);
    SessionClient phone(rig.desktop.profile->device_id(), ipv6);
    rig.seed(phone.identity, 31);
    rig.admit(phone);

    // Send 5 px, skip 12 px, send 16 px.
    phone.queue_datagram(encode_motion_dgram(1, 1, 5 * 256, 0, 1));
    rig.pump_until({&phone}, [&] { return rig.recorder.events.size() >= 1; });
    phone.queue_datagram(encode_motion_dgram(1, 3, 16 * 256, 0, 3));
    rig.pump_until({&phone}, [&] { return rig.recorder.events.size() >= 2; });

    // Button down with final 22 px -> +6 px MUST precede btn_down!
    proto::v1::Button btn;
    auto* end = btn.mutable_end();
    end->set_epoch(1); end->set_seq(4); end->set_x(22 * 256); end->set_y(0);
    end->set_scroll_x(0); end->set_scroll_y(0); end->set_time_us(4);
    btn.set_button(1); btn.set_state(1);
    phone.queue_stream(2, btn, proto::Stage::active);
    rig.pump_until({&phone}, [&] { return rig.recorder.events.size() >= 4; });

    // Late duplicate datagram for epoch 1 (seq 2, 12 px) -> zero motion!
    phone.queue_datagram(encode_motion_dgram(1, 2, 12 * 256, 0, 2));
    rig.pump_until({&phone}, [&] { return phone.pending_datagrams.empty(); });
    rig.pump_until({&phone}, [&] { return false; }, 30ms);

    probe::require(rig.recorder.total_x == 22 && rig.recorder.events.size() == 4, "exact +22 px");
    probe::require(rig.recorder.events[0].kind == "move" && rig.recorder.events[0].a == 5, "+5");
    probe::require(rig.recorder.events[1].kind == "move" && rig.recorder.events[1].a == 11, "+11");
    probe::require(rig.recorder.events[2].kind == "move" && rig.recorder.events[2].a == 6, "+6 before button");
    probe::require(rig.recorder.events[3].kind == "btn_down" && rig.recorder.events[3].a == 1, "btn_down after +6");
}

inline void test_quic_hold_watchdog() {
    InputRig rig;
    SessionClient phone(rig.desktop.profile->device_id());
    rig.seed(phone.identity, 31);
    rig.admit(phone);

    // Hold Ctrl (0xE0) and Left button (1).
    proto::v1::Key ctrl;
    auto* e1 = ctrl.mutable_end();
    e1->set_epoch(1); e1->set_seq(0); e1->set_x(0); e1->set_y(0); e1->set_scroll_x(0); e1->set_scroll_y(0); e1->set_time_us(1);
    ctrl.set_usage(0xE0); ctrl.set_state(1);
    phone.queue_stream(2, ctrl, proto::Stage::active);
    rig.pump_until({&phone}, [&] { return rig.recorder.events.size() >= 1; });

    proto::v1::Button btn;
    auto* e2 = btn.mutable_end();
    e2->set_epoch(2); e2->set_seq(0); e2->set_x(0); e2->set_y(0); e2->set_scroll_x(0); e2->set_scroll_y(0); e2->set_time_us(2);
    btn.set_button(1); btn.set_state(1);
    phone.queue_stream(2, btn, proto::Stage::active);
    rig.pump_until({&phone}, [&] { return rig.recorder.events.size() >= 2; });

    // Renew with matching Held snapshot at 500ms.
    rig.elapsed_ms += 500;
    proto::v1::Held held;
    auto* e3 = held.mutable_end();
    e3->set_epoch(3); e3->set_seq(0); e3->set_x(0); e3->set_y(0); e3->set_scroll_x(0); e3->set_scroll_y(0); e3->set_time_us(3);
    held.set_buttons(1);
    held.set_keys(std::string(1, static_cast<char>(0xE0)));
    phone.queue_stream(2, held, proto::Stage::active);
    rig.pump_until({&phone}, [&] { return phone.tx[2].off == phone.tx[2].buf.size(); });
    rig.pump_until({&phone}, [&] { return false; }, 30ms);

    // Motion & Ping must NOT renew the 1s hold watchdog!
    rig.elapsed_ms += 700;
    phone.queue_datagram(encode_motion_dgram(4, 1, 256, 0, 4));
    proto::v1::Ping ping; ping.set_nonce(99);
    phone.queue_stream(0, ping, proto::Stage::active);
    rig.pump_until({&phone}, [&] { return rig.recorder.events.size() >= 3; });
    probe::require(!phone.closed, "still open at 700ms after renew");

    // Advance past 1s since Held renewal -> closes with code 7 and releases both once!
    rig.elapsed_ms += 350;
    rig.pump_until({&phone}, [&] { return phone.closed; });
    probe::require(phone.closed && phone.app_close_set && phone.app_close_code == sess::close_timeout,
        "hold watchdog closed with code 7");
    probe::require(rig.recorder.released_buttons == std::vector<std::uint32_t>{1}, "left button released once");
    probe::require(rig.recorder.released_keys == std::vector<std::uint8_t>{0xE0}, "ctrl released once");
}

inline void test_quic_invalid_and_injection_fail() {
    // Duplicate down closes with code 6 and releases once.
    {
        InputRig rig;
        SessionClient phone(rig.desktop.profile->device_id());
        rig.seed(phone.identity, 31);
        rig.admit(phone);
        proto::v1::Button b1;
        auto* e1 = b1.mutable_end();
        e1->set_epoch(1); e1->set_seq(0); e1->set_x(0); e1->set_y(0); e1->set_scroll_x(0); e1->set_scroll_y(0); e1->set_time_us(1);
        b1.set_button(1); b1.set_state(1);
        phone.queue_stream(2, b1, proto::Stage::active);
        rig.pump_until({&phone}, [&] { return rig.recorder.events.size() >= 1; });

        proto::v1::Button dup;
        auto* e2 = dup.mutable_end();
        e2->set_epoch(2); e2->set_seq(0); e2->set_x(0); e2->set_y(0); e2->set_scroll_x(0); e2->set_scroll_y(0); e2->set_time_us(2);
        dup.set_button(1); dup.set_state(1);
        phone.queue_stream(2, dup, proto::Stage::active);
        rig.pump_until({&phone}, [&] { return phone.closed; });
        probe::require(phone.closed && phone.app_close_set && phone.app_close_code == sess::close_malformed &&
            rig.recorder.released_buttons == std::vector<std::uint32_t>{1},
            "duplicate down closes with code 6 and releases once");
    }
    // Partial injection failure closes with code 9 and releases previously held button once.
    {
        InputRig rig;
        SessionClient phone(rig.desktop.profile->device_id());
        rig.seed(phone.identity, 31);
        rig.admit(phone);
        proto::v1::Button b1;
        auto* e1 = b1.mutable_end();
        e1->set_epoch(1); e1->set_seq(0); e1->set_x(0); e1->set_y(0); e1->set_scroll_x(0); e1->set_scroll_y(0); e1->set_time_us(1);
        b1.set_button(1); b1.set_state(1);
        phone.queue_stream(2, b1, proto::Stage::active);
        rig.pump_until({&phone}, [&] { return rig.recorder.events.size() >= 1; });

        rig.recorder.fail_key_down = true;
        proto::v1::Key k;
        auto* e2 = k.mutable_end();
        e2->set_epoch(2); e2->set_seq(0); e2->set_x(0); e2->set_y(0); e2->set_scroll_x(0); e2->set_scroll_y(0); e2->set_time_us(2);
        k.set_usage(0x04); k.set_state(1);
        phone.queue_stream(2, k, proto::Stage::active);
        rig.pump_until({&phone}, [&] { return phone.closed; });
        probe::require(phone.closed && phone.app_close_set && phone.app_close_code == sess::close_failure &&
            rig.recorder.released_buttons == std::vector<std::uint32_t>{1} &&
            rig.recorder.released_keys.empty(),
            "injection failure closes with code 9 and releases only previously held button");
    }
}

inline void set_end(proto::v1::Motion* m, std::uint64_t epoch, int pixels = 0) {
    m->set_epoch(epoch);
    m->set_seq(pixels ? 1 : 0);
    m->set_x(pixels * 256);
    m->set_y(0);
    m->set_scroll_x(0);
    m->set_scroll_y(0);
    m->set_time_us(1);
}

inline void queue_down(SessionClient& phone) {
    proto::v1::Button down;
    set_end(down.mutable_end(), 1);
    down.set_button(1);
    down.set_state(1);
    phone.queue_stream(2, down, proto::Stage::active);
}

inline void queue_media(SessionClient& phone, unsigned epoch, int pixels = 0) {
    proto::v1::Media media;
    set_end(media.mutable_end(), epoch, pixels);
    media.set_action(1);
    phone.queue_stream(2, media, proto::Stage::active);
}

inline void test_permissions(bool negotiated) {
    for (int action = 0; action < 4; ++action) {
        InputRig rig;
        SessionClient phone(rig.desktop.profile->device_id());
        rig.seed(phone.identity, negotiated ? 31 : 3);
        auto ready = rig.admit(phone, negotiated ? 3 : 127);
        probe::require(ready.grants() == 3, "pointer and buttons only");
        if (action == 0) {
            queue_media(phone, 1, 5);
        } else if (action == 1) {
            proto::v1::Shortcut shortcut;
            set_end(shortcut.mutable_end(), 1, 5);
            shortcut.set_action(1);
            phone.queue_stream(2, shortcut, proto::Stage::active);
        } else if (action == 2) {
            proto::v1::Key key;
            set_end(key.mutable_end(), 1, 5);
            key.set_usage(4);
            key.set_state(1);
            phone.queue_stream(2, key, proto::Stage::active);
        } else {
            proto::v1::Text text;
            set_end(text.mutable_end(), 1, 5);
            text.set_text("test");
            phone.queue_stream(2, text, proto::Stage::active);
        }
        rig.pump_until({&phone}, [&] { return phone.closed; });
        probe::require(phone.app_close_set && phone.app_close_code == sess::close_forbidden &&
            rig.recorder.events.empty() && !rig.applied, "denied action also rejects its final motion");
    }
}

inline void test_batch(std::string_view test) {
    InputRig rig;
    SessionClient phone(rig.desktop.profile->device_id());
    rig.seed(phone.identity);
    rig.admit(phone);
    const bool pause = test == "input-paused";
    const bool stall = test == "input-stall";
    const bool edit = test == "input-edit";
    const auto expected = pause ? sess::close_paused : stall ? sess::close_timeout :
        edit ? sess::close_forbidden : sess::close_failure;
    rig.after_input = [&] {
        if (pause) rig.available = false;
        else if (edit) {
            probe::require(rig.desktop.profile->save(phone.identity.pin, {"Pixel 9", 3}), "change grants");
        } else rig.elapsed_ms += stall ? 1100 : 120;
    };
    // Deliver multiple frames in the same stream read. The first successful
    // action changes policy or time before another operation may run.
    if (test == "input-slow") {
        for (unsigned i = 1; i <= 8; ++i) queue_media(phone, i);
    } else {
        queue_down(phone);
        queue_media(phone, 2, 5);
    }
    rig.pump_until({&phone}, [&] { return phone.closed; });
    probe::require(phone.app_close_set && phone.app_close_code == expected && rig.applied == 1 &&
        rig.recorder.events.size() == 1 && rig.recorder.total_x == 0, "second operation cancelled before movement");
    probe::require(rig.recorder.released_buttons.size() == (test == "input-slow" ? 0u : 1u),
        "only the owned button is released");
}

inline void test_held_interruption(bool reset) {
    InputRig rig;
    SessionClient phone(rig.desktop.profile->device_id());
    rig.seed(phone.identity);
    rig.admit(phone);
    queue_down(phone);
    rig.pump_until({&phone}, [&] { return rig.applied == 1; });
    if (reset) {
        phone.reset_stream(2);
    } else {
        proto::v1::Held held;
        set_end(held.mutable_end(), 2);
        held.set_buttons(1);
        held.set_keys("");
        phone.queue_stream(2, held, proto::Stage::active);
        phone.tick();
        rig.elapsed_ms = 1000;
    }
    rig.pump_until({&phone}, [&] { return phone.closed; });
    probe::require(phone.app_close_set && phone.app_close_code ==
        (reset ? sess::close_malformed : sess::close_timeout) && rig.applied == 1 &&
        rig.recorder.released_buttons == std::vector<std::uint32_t>{1}, "exact expiry or reset releases once");
}

inline void test_coalesced_batch() {
    InputRig rig;
    SessionClient phone(rig.desktop.profile->device_id());
    rig.seed(phone.identity);
    rig.admit(phone);
    for (int i : {1, 3, 2, 4})
        phone.queue_datagram(encode_motion_dgram(1, i, i * 256, 0));
    // ngtcp2 may pace a burst over several writes. Keep the receiver idle
    // until the sender has actually submitted all four packets.
    auto send_until = [&](auto sent) {
        auto deadline = std::chrono::steady_clock::now() + 1s;
        while (!sent() && std::chrono::steady_clock::now() < deadline) {
            phone.tick();
            if (!sent()) std::this_thread::sleep_for(1ms);
        }
        probe::require(sent(), "burst submitted before receiver pump");
    };
    send_until([&] { return phone.pending_datagrams.empty(); });
    rig.pump_until({&phone}, [&] { return rig.applied > 0; });
    probe::require(rig.recorder.events.size() == 1 && rig.recorder.total_x == 4, "latest motion only");
    proto::v1::Button down;
    set_end(down.mutable_end(), 1, 6);
    down.mutable_end()->set_seq(5);
    down.set_button(1);
    down.set_state(1);
    phone.queue_stream(2, down, proto::Stage::active);
    send_until([&] { return phone.tx.at(2).off == phone.tx.at(2).buf.size(); });
    phone.queue_datagram(encode_motion_dgram(2, 1, 256, 0));
    send_until([&] { return phone.pending_datagrams.empty(); });
    rig.pump_until({&phone}, [&] { return rig.recorder.events.size() >= 4; });
    auto const& e = rig.recorder.events;
    probe::require(e.size() == 4 && e[1].kind == "move" && e[1].a == 2 &&
        e[2].kind == "btn_down" && e[3].kind == "move" && e[3].a == 1,
        "coalescing respects the button boundary");
}

inline void test_control_during_input() {
    std::promise<void> started, resume;
    auto ready = started.get_future();
    auto gate = resume.get_future();
    InputRig rig;
    SessionClient phone(rig.desktop.profile->device_id());
    rig.seed(phone.identity);
    rig.admit(phone);
    rig.after_input = [&] {
        started.set_value();
        gate.wait_for(3s);
    };
    queue_down(phone);
    auto until = std::chrono::steady_clock::now() + 1s;
    while (ready.wait_for(1ms) != std::future_status::ready && std::chrono::steady_clock::now() < until) {
        phone.tick();
        rig.service->pump(rig.sock);
        phone.recv_all();
    }
    probe::require(ready.wait_for(0ms) == std::future_status::ready, "input worker running");
    proto::v1::Ping ping;
    ping.set_nonce(113);
    phone.queue_stream(0, ping, proto::Stage::active);
    std::optional<proto::Message> pong;
    while (!pong && std::chrono::steady_clock::now() < until) {
        phone.tick();
        rig.service->pump(rig.sock);
        phone.recv_all();
        pong = phone.pop(proto::Stage::active);
        std::this_thread::sleep_for(1ms);
    }
    resume.set_value();
    probe::require(pong && std::holds_alternative<proto::v1::Pong>(*pong) &&
        std::get<proto::v1::Pong>(*pong).nonce() == 113, "blocked input cannot block heartbeats");
    probe::require(rig.service->wait_input_idle(1s), "worker resumed");
}

inline void test_win_features_and_zero_motion_button() {
    TestIdentity desktop;
    Socket sock(loopback(false), 0);
    probe::require(sock.port() != 0, "bind win features socket");
    pairing::Window window;
    std::mutex mu;
    std::vector<INPUT> calls;
    Quic::ControlHooks hooks;
    hooks.implemented_features = sess::feature_input; // 31; clipboard bits 32 & 64 must stay clear!
    hooks.network_generation = 1;
    hooks.input_sink_factory = [&](std::uint64_t) {
        WindowsInputBackend b;
        b.send_input = [&](unsigned count, INPUT* inputs, int) -> unsigned {
            std::lock_guard lock(mu);
            for (unsigned i = 0; i < count; ++i) calls.push_back(inputs[i]);
            return count;
        };
        b.is_vk_down = [](int) { return false; };
        b.is_interactive = [] { return true; };
        return std::make_unique<WindowsInputSink>(std::move(b));
    };
    auto service = std::make_unique<Quic>(*desktop.profile, window, "Win-PC", [] {}, hooks);
    auto pump_until = [&](SessionClient& phone, std::function<bool()> done) {
        auto deadline = std::chrono::steady_clock::now() + 3000ms;
        while (!done() && std::chrono::steady_clock::now() < deadline) {
            phone.tick();
            service->pump(sock);
            probe::require(service->wait_input_idle(2s), "win idle");
            phone.recv_all();
            std::this_thread::sleep_for(1ms);
        }
    };

    // Case 1: Saved 127 + Hello 127 -> Ready advertises features=31, grants=31 (no clipboard).
    {
        SessionClient phone(desktop.profile->device_id());
        probe::require(desktop.profile->save(phone.identity.pin, {"P1", 127}), "seed 127");
        phone.connect_to(sock);
        phone.queue_hello("P1", 127);
        std::optional<proto::Message> ready;
        pump_until(phone, [&] { if (!ready) ready = phone.pop(proto::Stage::ready); return ready.has_value() || phone.closed; });
        probe::require(ready && std::holds_alternative<proto::v1::Ready>(*ready), "Ready 1");
        auto const& r = std::get<proto::v1::Ready>(*ready);
        probe::require(r.features() == 31u && r.grants() == 31u, "Phase 10 max mask is 31");
        service->close_session(sess::close_normal);
        pump_until(phone, [&] { return phone.closed; });
    }

    // Case 2: Pointer grant disabled (buttons only = 2) still allows authorized button with zero motion.
    {
        { std::lock_guard lock(mu); calls.clear(); }
        SessionClient phone(desktop.profile->device_id());
        probe::require(desktop.profile->save(phone.identity.pin, {"P2", sess::feature_buttons}), "seed buttons only");
        phone.connect_to(sock);
        phone.queue_hello("P2", sess::feature_input);
        std::optional<proto::Message> ready;
        pump_until(phone, [&] { if (!ready) ready = phone.pop(proto::Stage::ready); return ready.has_value() || phone.closed; });
        probe::require(ready && std::holds_alternative<proto::v1::Ready>(*ready), "Ready 2");
        probe::require(std::get<proto::v1::Ready>(*ready).grants() == sess::feature_buttons, "buttons only grant");
        queue_down(phone);
        pump_until(phone, [&] {
            std::lock_guard lock(mu);
            return calls.size() >= 1 || phone.closed;
        });
        std::lock_guard lock(mu);
        probe::require(!phone.closed && calls.size() == 1 && calls[0].mi.dwFlags == MOUSEEVENTF_LEFTDOWN,
                       "zero-motion button succeeds without pointer grant");
        service->close_session(sess::close_normal);
    }
}

inline void test_win_pipeline_smoothing_and_failure() {
    TestIdentity desktop;
    Socket sock(loopback(false), 0);
    probe::require(sock.port() != 0, "bind win pipeline socket");
    pairing::Window window;
    std::mutex mu;
    std::vector<INPUT> calls;
    std::atomic<bool> fail_next{false};
    std::atomic<bool> fail_cleanup{false};
    std::atomic<bool> unresolved_seen{false};
    std::atomic<std::uint64_t> fail_code_seen{0};
    std::atomic<std::int64_t> elapsed_ms{0};
    Quic::ControlHooks hooks;
    hooks.implemented_features = sess::feature_input;
    hooks.network_generation = 1;
    hooks.initial_smoothing = true;
    hooks.now = [&] { return Quic::Time{} + std::chrono::milliseconds(elapsed_ms.load()); };
    hooks.on_input_failure = [&](bool unresolved, std::uint64_t code) {
        unresolved_seen.store(unresolved);
        fail_code_seen.store(code);
    };
    hooks.input_sink_factory = [&](std::uint64_t) {
        WindowsInputBackend b;
        b.send_input = [&](unsigned count, INPUT* inputs, int) -> unsigned {
            if (fail_next.load()) return 0;
            if (fail_cleanup.load() && (inputs[0].mi.dwFlags & MOUSEEVENTF_LEFTUP)) return 0;
            std::lock_guard lock(mu);
            for (unsigned i = 0; i < count; ++i) calls.push_back(inputs[i]);
            return count;
        };
        b.is_vk_down = [](int) { return false; };
        b.is_interactive = [] { return true; };
        return std::make_unique<WindowsInputSink>(std::move(b));
    };
    auto service = std::make_unique<Quic>(*desktop.profile, window, "Win-PC", [] {}, hooks);
    auto pump_until = [&](SessionClient& phone, std::function<bool()> done) {
        auto deadline = std::chrono::steady_clock::now() + 3000ms;
        while (!done() && std::chrono::steady_clock::now() < deadline) {
            phone.tick();
            service->pump(sock);
            probe::require(service->wait_input_idle(2s), "pipeline idle");
            phone.recv_all();
            std::this_thread::sleep_for(1ms);
        }
    };

    SessionClient phone(desktop.profile->device_id());
    probe::require(desktop.profile->save(phone.identity.pin, {"P3", 31}), "seed 31");
    phone.connect_to(sock);
    phone.queue_hello("P3", 31);
    std::optional<proto::Message> ready;
    pump_until(phone, [&] { if (!ready) ready = phone.pop(proto::Stage::ready); return ready.has_value() || phone.closed; });
    probe::require(ready && std::holds_alternative<proto::v1::Ready>(*ready), "Ready 3");

    // Smoothed loss trace over real QUIC: +5, skip 12, +16, Button@22.
    phone.queue_datagram(encode_motion_dgram(1, 1, 5 * 256, 0, 1));
    pump_until(phone, [&] { std::lock_guard lock(mu); return !calls.empty(); });
    phone.queue_datagram(encode_motion_dgram(1, 3, 16 * 256, 0, 3));
    pump_until(phone, [&] { std::lock_guard lock(mu); return calls.size() >= 2; });
    proto::v1::Button btn;
    auto* end = btn.mutable_end();
    end->set_epoch(1); end->set_seq(4); end->set_x(22 * 256); end->set_y(0);
    end->set_scroll_x(0); end->set_scroll_y(0); end->set_time_us(4);
    btn.set_button(1); btn.set_state(1);
    phone.queue_stream(2, btn, proto::Stage::active);
    pump_until(phone, [&] {
        std::lock_guard lock(mu);
        return !calls.empty() && calls.back().mi.dwFlags == MOUSEEVENTF_LEFTDOWN;
    });
    {
        std::lock_guard lock(mu);
        std::int64_t total_x = 0;
        for (auto const& ev : calls)
            if (ev.type == INPUT_MOUSE && (ev.mi.dwFlags & MOUSEEVENTF_MOVE)) total_x += ev.mi.dx;
        probe::require(total_x == 22, "QUIC smoothed exact +22");
    }

    // Inject failure + failed cleanup release -> code 9 and unresolved_seen!
    fail_next.store(true);
    fail_cleanup.store(true);
    proto::v1::Key k;
    set_end(k.mutable_end(), 2);
    k.set_usage(0x04); k.set_state(1);
    phone.queue_stream(2, k, proto::Stage::active);
    pump_until(phone, [&] { return phone.closed; });
    probe::require(phone.closed && phone.app_close_set && phone.app_close_code == sess::close_failure &&
                   unresolved_seen.load() && fail_code_seen.load() == sess::close_failure,
                   "QUIC partial failure closes with 9 and reports unresolved release");
}
} // namespace input_test_detail

struct InputTest {
    static void run(std::string_view test) {
        using namespace input_test_detail;
        if (test == "input-loss") test_quic_packet_loss();
        else if (test == "input-watchdog") test_quic_hold_watchdog();
        else if (test == "input-safety") test_quic_invalid_and_injection_fail();
        else if (test == "input-ipv6") test_quic_packet_loss(true);
        else if (test == "input-negotiated" || test == "input-grant-denied")
            test_permissions(test == "input-negotiated");
        else if (test == "input-exact" || test == "input-reset") test_held_interruption(test == "input-reset");
        else if (test == "input-stall" || test == "input-paused" || test == "input-slow" ||
                 test == "input-edit") test_batch(test);
        else if (test == "input-coalescing") test_coalesced_batch();
        else if (test == "input-control") test_control_during_input();
        else if (test == "input-win-features") test_win_features_and_zero_motion_button();
        else if (test == "input-win-pipeline") test_win_pipeline_smoothing_and_failure();
        else throw std::runtime_error("unknown input test");
    }
};
} // namespace touchdroid::windows::network
