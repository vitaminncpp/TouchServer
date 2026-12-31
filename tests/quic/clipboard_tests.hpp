#pragma once
#include "input_tests.hpp"

namespace touchdroid::windows::network::clip_test {
using namespace input_test_detail;
using probe::require;
using Status = receiver::ClipboardStatus;
constexpr auto maximum = receiver::max_clipboard_bytes;

struct Store {
    std::atomic<bool> blocked{};
    std::atomic<unsigned> calls{};
    std::string text{"synthetic"};
    Status status{Status::success};
};

struct Backend final : receiver::ClipboardBackend {
    std::shared_ptr<Store> store;
    explicit Backend(std::shared_ptr<Store> s) : store(std::move(s)) {}
    receiver::ClipboardResult read(receiver::ClipboardGate const&) override {
        ++store->calls;
        // Model a Windows owner ignoring cancellation during delayed rendering.
        auto until = Quic::Clock::now() + 15s;
        while (store->blocked && Quic::Clock::now() < until) std::this_thread::sleep_for(1ms);
        if (store->text.empty()) return {Status::unavailable, {}};
        return {store->status, store->text};
    }
    Status write(std::string_view text, receiver::ClipboardGate const& gate) override {
        ++store->calls;
        if (!gate()) return Status::failed;
        store->text.assign(text);
        return Status::success;
    }
};

struct Rig : InputRig {
    std::shared_ptr<Store> store{std::make_shared<Store>()};
    SessionClient phone;
    explicit Rig(unsigned grants = 127, unsigned features = 127, bool ipv6 = false)
        : InputRig(ipv6), phone(desktop.profile->device_id(), ipv6) {
        hooks.clipboard_worker = std::make_shared<receiver::ClipboardWorker>();
        hooks.clipboard_backend_factory = [s = store] { return std::make_unique<Backend>(s); };
        service = std::make_unique<Quic>(*desktop.profile, window, "Clipboard-PC", [] {}, hooks);
        seed(phone.identity, grants);
        auto ready = admit(phone, features);
        require(ready.features() == features && ready.grants() == (grants & features), "clipboard grants");
    }
    ~Rig() { store->blocked = false; service.reset(); }

    void wait(std::function<bool()> done, std::chrono::milliseconds limit = 4s) {
        pump_until({&phone}, [&] { return phone.closed || done(); }, limit);
        require(done(), "clipboard condition timed out or unexpectedly closed");
    }
    void closed_with(std::uint64_t code) {
        wait([&] { return phone.closed; });
        require(phone.app_close_set && phone.app_close_code == code && !service->session_occupied(),
                "clipboard close reason and slot cleanup");
    }
    void ping() {
        proto::v1::Ping ping;
        ping.set_nonce(123);
        phone.queue_stream(0, ping, proto::Stage::active);
        bool pong{};
        wait([&] {
            if (!pong) {
                auto msg = phone.pop(proto::Stage::active);
                if (msg && std::holds_alternative<proto::v1::Pong>(*msg))
                    pong = std::get<proto::v1::Pong>(*msg).nonce() == 123;
            }
            return pong;
        });
    }
    static void read(SessionClient& client, std::uint64_t id, bool fin = false) {
        proto::v1::Read request;
        request.set_request(id);
        client.queue_stream(4, request, proto::Stage::active, fin);
    }
    void write(std::uint64_t id, std::string const& text) {
        proto::v1::Write request;
        request.set_request(id);
        request.set_text(text);
        phone.queue_stream(4, request, proto::Stage::active);
    }
    void reply(SessionClient& client, std::uint64_t id, bool is_read, unsigned status,
               std::string_view text = {}) {
        std::optional<proto::v1::Result> result;
        pump_until({&client}, [&] {
            if (!result) result = client.pop_clip(id, is_read);
            return client.closed || result.has_value();
        }, 12s);
        require(result.has_value(), is_read ? "missing read result" : "missing write result");
        require(result->request() == id && result->status() == status &&
                result->has_text() && result->text() == text, "clipboard Result id/status/text");
    }
    void concurrent_input(int epoch) {
        phone.queue_datagram(encode_motion_dgram(epoch, 1, 256, 0));
        wait([&] { return recorder.total_x == epoch; });
        auto count = recorder.events.size();
        proto::v1::Text t;
        auto end = t.mutable_end();
        end->set_epoch(epoch); end->set_seq(1); end->set_x(256); end->set_y(0);
        end->set_scroll_x(0); end->set_scroll_y(0); end->set_time_us(1);
        t.set_text("ok");
        phone.queue_stream(2, t, proto::Stage::active);
        wait([&] { return recorder.events.size() > count && recorder.events.back().kind == "text"; });
        ping();
    }
};

inline void roundtrip(bool ipv6) {
    Rig r(127, 127, ipv6);
    auto& p = r.phone;
    std::string text(maximum - 4, 'a');
    text += "\xf0\x9f\x98\x80";
    r.write(1, text);
    r.reply(p, 1, false, 0);
    Rig::read(p, 2);
    r.reply(p, 2, true, 0, text);
    r.write(3, "");
    r.reply(p, 3, false, 0);
    Rig::read(p, 4);
    r.reply(p, 4, true, 2);
}

inline void grants() {
    for (unsigned mask : {0u, 32u, 64u, 96u}) {
        Rig r(mask);
        auto& p = r.phone;
        Rig::read(p, 1);
        r.reply(p, 1, true, mask & 32 ? 0 : 1, mask & 32 ? "synthetic" : "");
        r.write(2, "new");
        r.reply(p, 2, false, mask & 64 ? 0 : 1);
        require(r.store->calls == ((mask >> 5) & 1) + ((mask >> 6) & 1), "grant gates OS calls");
        r.ping();
    }
    Rig r(127, 63);
    r.write(1, "denied");
    r.reply(r.phone, 1, false, 1);
    require(!r.store->calls, "unnegotiated write");
    Rig::read(r.phone, 2);
    r.reply(r.phone, 2, true, 0, "synthetic");
}

inline void errors() {
    Rig r;
    r.store->text.assign(maximum + 1, 'x');
    Rig::read(r.phone, 1);
    r.reply(r.phone, 1, true, 3);
    r.store->status = Status::failed;
    Rig::read(r.phone, 2);
    r.reply(r.phone, 2, true, 4);
    r.store->status = Status::unavailable;
    Rig::read(r.phone, 3);
    r.reply(r.phone, 3, true, 2);
    r.ping();
}

inline void malformed() {
    for (int i = 0; i < 7; ++i) {
        Rig r;
        auto& p = r.phone;
        if (i == 0) Rig::read(p, 2);
        if (i == 1) { Rig::read(p, 1); Rig::read(p, 2); }
        if (i == 2) Rig::read(p, 1, true);
        if (i == 3) {
            r.store->blocked = true;
            Rig::read(p, 1);
            r.wait([&] { return r.store->calls == 1; });
            p.reset_stream(4);
        }
        if (i == 4 || i == 5) {
            proto::v1::Write w;
            w.set_request(1);
            w.set_text(i == 4 ? std::string("a\0b", 3) : std::string(maximum + 1, 'x'));
            proto::v1::Envelope env;
            env.set_kind(31);
            env.set_body(w.SerializeAsString());
            std::string frame;
            for (int shift = 24; shift >= 0; shift -= 8)
                frame.push_back(static_cast<char>(env.ByteSizeLong() >> shift));
            require(env.AppendToString(&frame), "raw malformed write");
            p.queue_raw(4, frame);
        }
        if (i == 6) {
            Rig::read(p, 1);
            r.reply(p, 1, true, 0, "synthetic");
            Rig::read(p, 1);
        }
        r.closed_with(sess::close_malformed);
        if (i == 4 || i == 5) require(!r.store->calls && !p.clip_bytes, "reject before OS");
    }
    Rig r(127, 31);
    require(!accepts_clipboard_stream(true, 31, false) &&
            !accepts_clipboard_stream(false, 127, false), "application stream guard");
    Rig::read(r.phone, 1);
    r.ping();
    require(!r.phone.stream4_opened && r.phone.stream4_open_error == NGTCP2_ERR_STREAM_ID_BLOCKED &&
            !r.store->calls, "transport blocks unnegotiated stream");
}

inline void timeout() {
    for (bool blocked : {true, false}) {
        Rig r;
        auto& p = r.phone;
        r.store->blocked = blocked;
        r.store->text.assign(maximum, 'z');
        p.replenish_clipboard = false;
        Rig::read(p, 1);
        r.wait([&] { return blocked ? r.store->calls == 1 : p.clip_bytes == p.control_credit; });
        for (int ms : {1900, 3800, 5700, 7600, 9500, 9999}) {
            r.elapsed_ms = ms;
            r.ping();
        }
        r.elapsed_ms = 10000;
        r.closed_with(sess::close_timeout);
        if (!blocked) continue;
        SessionClient other(r.desktop.profile->device_id());
        r.seed(other.identity, 127);
        r.admit(other);
        Rig::read(other, 1);
        r.reply(other, 1, true, 2);
        r.store->blocked = false;
        require(r.hooks.clipboard_worker->wait_idle(2s), "late call finished");
        r.store->text = "fresh";
        Rig::read(other, 2);
        r.reply(other, 2, true, 0, "fresh");
    }
}

inline void revoke() {
    for (bool blocked : {true, false}) {
        for (auto code : {sess::close_revoked, sess::close_forbidden, sess::close_paused}) {
            Rig r;
            auto& p = r.phone;
            r.store->blocked = blocked;
            r.store->text.assign(maximum, 'x');
            p.replenish_clipboard = false;
            Rig::read(p, 1);
            r.wait([&] { return blocked ? r.store->calls == 1 : p.clip_bytes == p.control_credit; });
            auto before = p.clip_bytes;
            if (code == sess::close_revoked) r.service->close_session_if_peer(p.identity.pin, code);
            else if (code == sess::close_forbidden)
                r.service->close_session_if_grants_changed(p.identity.pin, 31);
            else r.available = false;
            r.closed_with(code);
            require(p.clip_bytes == before, "no disclosure after close");
            r.available = true;
            SessionClient other(r.desktop.profile->device_id());
            r.seed(other.identity, 127);
            r.admit(other);
            r.store->blocked = false;
            require(r.hooks.clipboard_worker->wait_idle(2s), "cancelled work retired");
            r.store->text = "other";
            Rig::read(other, 1);
            r.reply(other, 1, true, 0, "other");
        }
    }
}

inline void transfer(bool loss) {
    Rig r;
    auto& p = r.phone;
    r.store->text.assign(maximum, 'z');
    p.drop_clip_packet = loss;
    r.store->blocked = !loss;
    Rig::read(p, 1);
    r.wait([&] { return r.store->calls == 1; });
    if (!loss) {
        r.concurrent_input(1);
        r.store->blocked = false;
    }
    r.wait([&] { return p.clip_bytes > 0; });
    if (!loss) r.concurrent_input(2);
    else r.ping();
    require(p.clip_bytes < maximum, "control before transfer completes");
    r.reply(p, 1, true, 0, r.store->text);
    require(!loss || p.dropped_clip_packet, "dropped large data packet");
    r.write(2, "after");
    r.reply(p, 2, false, 0);
}

inline void run(std::string_view name) {
    if (name == "clip-roundtrip" || name == "clip-ipv6") roundtrip(name == "clip-ipv6");
    else if (name == "clip-grants") grants();
    else if (name == "clip-errors") errors();
    else if (name == "clip-protocol") malformed();
    else if (name == "clip-timeout") timeout();
    else if (name == "clip-revoke") revoke();
    else if (name == "clip-isolation" || name == "clip-retransmit") transfer(name == "clip-retransmit");
    else require(false, "unknown clipboard test");
}
} // namespace touchdroid::windows::network::clip_test
