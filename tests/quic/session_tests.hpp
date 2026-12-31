#pragma once
#include "listener_internal.hpp"
#include <touchdroid/codec.hpp>
#include <touchdroid/session.hpp>
#include <touchdroid/windows_input.hpp>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace touchdroid::windows::network {
namespace session_test_detail {
namespace proto = touchdroid::protocol;
namespace sess = touchdroid::receiver::session;

struct SessionClient {
    probe::Identity identity;
    bssl::UniquePtr<SSL_CTX> ctx;
    probe::Socket udp;
    sockaddr_storage remote_addr{};
    ngtcp2_path path{};
    probe::Authentication auth;
    bssl::UniquePtr<SSL> tls;
    std::unique_ptr<ngtcp2_conn, decltype(&ngtcp2_conn_del)> conn{nullptr, ngtcp2_conn_del};
    bool confirmed{};
    bool closed{};
    bool app_close_set{};
    std::uint64_t app_close_code{};
    std::uint64_t remote_datagram_limit{};
    bool stream0_opened{};
    bool stream2_opened{};
    bool stream4_opened{};
    int stream4_open_error{};
    bool replenish_clipboard{true};
    bool drop_clip_packet{};
    bool dropped_clip_packet{};
    std::size_t clip_bytes{};
    std::string rx4;
    proto::StreamReader reader4{4};
    std::uint64_t remote_max_streams_uni{};
    std::uint64_t remote_max_streams_bidi{};
    std::uint64_t control_credit{8192};
    bool replenish_control{true};

    struct OutStream {
        std::string buf;
        std::size_t off{};
        bool fin{};
        bool reset{};
    };
    std::map<int64_t, OutStream> tx;
    std::string rx0;
    proto::StreamReader reader0{0};
    std::vector<std::string> pending_datagrams;

    SessionClient(probe::Pin expected_desktop, bool ipv6 = false, bool provide_cert = true)
        : ctx(probe::context(false, provide_cert ? &identity : nullptr)),
          auth{{}, nullptr, identity, expected_desktop},
          tls(SSL_new(ctx.get())) {
        probe::require(tls != nullptr, "session client TLS");
        udp.bind_local(ipv6);
        auth.ref = {[](ngtcp2_crypto_conn_ref* ref) {
            return static_cast<probe::Authentication*>(ref->user_data)->connection;
        }, &auth};
        SSL_set_app_data(tls.get(), &auth.ref);
    }

    SessionClient(probe::Identity const& existing, probe::Pin expected_desktop, bool ipv6 = false)
        : ctx(probe::context(false, &existing)),
          auth{{}, nullptr, existing, expected_desktop},
          tls(SSL_new(ctx.get())) {
        identity.pin = existing.pin;
        probe::require(tls != nullptr, "session client TLS");
        udp.bind_local(ipv6);
        auth.ref = {[](ngtcp2_crypto_conn_ref* ref) {
            return static_cast<probe::Authentication*>(ref->user_data)->connection;
        }, &auth};
        SSL_set_app_data(tls.get(), &auth.ref);
    }

    static ngtcp2_callbacks make_callbacks() {
        ngtcp2_callbacks cb{};
        cb.client_initial = ngtcp2_crypto_client_initial_cb;
        cb.recv_crypto_data = ngtcp2_crypto_recv_crypto_data_cb;
        cb.encrypt = ngtcp2_crypto_encrypt_cb;
        cb.decrypt = ngtcp2_crypto_decrypt_cb;
        cb.hp_mask = ngtcp2_crypto_hp_mask_cb;
        cb.recv_retry = ngtcp2_crypto_recv_retry_cb;
        cb.update_key = ngtcp2_crypto_update_key_cb;
        cb.delete_crypto_aead_ctx = ngtcp2_crypto_delete_crypto_aead_ctx_cb;
        cb.delete_crypto_cipher_ctx = ngtcp2_crypto_delete_crypto_cipher_ctx_cb;
        cb.version_negotiation = ngtcp2_crypto_version_negotiation_cb;
        cb.get_path_challenge_data2 = ngtcp2_crypto_get_path_challenge_data2_cb;
        cb.rand = [](uint8_t* out, size_t n, const ngtcp2_rand_ctx*) { RAND_bytes(out, n); };
        cb.get_new_connection_id2 = [](ngtcp2_conn*, ngtcp2_cid* id,
                ngtcp2_stateless_reset_token* token, size_t n, void*) {
            id->datalen = n;
            return RAND_bytes(id->data, n) && RAND_bytes(token->data, sizeof(token->data))
                ? 0 : NGTCP2_ERR_CALLBACK_FAILURE;
        };
        cb.handshake_confirmed = [](ngtcp2_conn* c, void* user) {
            auto& self = *static_cast<SessionClient*>(user);
            self.confirmed = true;
            auto tp = ngtcp2_conn_get_remote_transport_params2(c);
            if (tp) {
                self.remote_datagram_limit = tp->max_datagram_frame_size;
                self.remote_max_streams_uni = tp->initial_max_streams_uni;
                self.remote_max_streams_bidi = tp->initial_max_streams_bidi;
            }
            return 0;
        };
        cb.recv_stream_data = [](ngtcp2_conn* c, uint32_t, int64_t id, uint64_t,
                                 const uint8_t* data, size_t size, void* user, void*) {
            auto& self = *static_cast<SessionClient*>(user);
            if (id == 0 && size > 0) {
                self.rx0.append(reinterpret_cast<char const*>(data), size);
                if (self.replenish_control) ngtcp2_conn_extend_max_stream_offset(c, 0, size);
                ngtcp2_conn_extend_max_offset(c, size);
            } else if (id == 4 && size > 0) {
                self.rx4.append(reinterpret_cast<char const*>(data), size);
                self.clip_bytes += size;
                if (self.replenish_clipboard) ngtcp2_conn_extend_max_stream_offset(c, 4, size);
                ngtcp2_conn_extend_max_offset(c, size);
            }
            return 0;
        };
        return cb;
    }

    void connect_to(Socket& server_sock, std::string_view alpn = probe::control) {
        connect_to(server_sock.local, alpn);
    }

    void connect_to(Address const& destination, std::string_view alpn = probe::control) {
        remote_addr = destination.value;
        path = {udp.endpoint(),
                {reinterpret_cast<sockaddr*>(&remote_addr), static_cast<ngtcp2_socklen>(destination.length())},
                nullptr};
        probe::require(connect(udp.handle, path.remote.addr, path.remote.addrlen) == 0, "connect UDP");
        u_long nonblocking = 1;
        probe::require(ioctlsocket(udp.handle, FIONBIO, &nonblocking) == 0, "nonblocking UDP");

        auto original = probe::random_id(), client_id = probe::random_id();
        ngtcp2_settings settings;
        ngtcp2_settings_default(&settings);
        settings.initial_ts = probe::now();
        ngtcp2_transport_params params;
        ngtcp2_transport_params_default(&params);
        params.initial_max_data = 16384;
        params.initial_max_stream_data_bidi_local = control_credit;
        params.initial_max_stream_data_bidi_remote = 8192;
        params.initial_max_streams_bidi = 2;
        params.initial_max_streams_uni = 1;
        params.max_datagram_frame_size = 260;

        SSL_set_connect_state(tls.get());
        uint8_t wire[32];
        wire[0] = static_cast<uint8_t>(alpn.size());
        std::memcpy(wire + 1, alpn.data(), alpn.size());
        probe::require(SSL_set_alpn_protos(tls.get(), wire, wire[0] + 1) == 0, "ALPN offer");

        auto cb = make_callbacks();
        auto rc = ngtcp2_conn_client_new(&auth.connection, &original, &client_id, &path,
            NGTCP2_PROTO_VER_V1, &cb, &settings, &params, nullptr, this);
        probe::require(rc == 0, "client conn new");
        conn.reset(auth.connection);
        ngtcp2_conn_set_tls_native_handle(conn.get(), tls.get());
    }

    void queue_stream(int64_t sid, proto::Message const& msg, proto::Stage stage, bool fin = false) {
        auto pkt = proto::encode(msg, proto::Context{proto::Party::android, stage});
        probe::require(pkt.has_value(), "encode client message");
        queue_raw(sid, pkt->bytes, fin);
    }

    void queue_raw(int64_t sid, std::string const& bytes, bool fin = false) {
        auto& s = tx[sid];
        if (sid == 4) {
            // Keep client request addresses stable across back-to-back writes.
            if (s.buf.empty()) s.buf.reserve(2 * receiver::ClipboardTx::max_frame);
            probe::require(s.buf.size() + bytes.size() <= s.buf.capacity(), "clipboard fixture capacity");
        }
        s.buf.append(bytes);
        if (fin) s.fin = true;
    }

    void reset_stream(int64_t sid) {
        tx[sid].reset = true;
    }

    void queue_datagram(std::string bytes) {
        pending_datagrams.push_back(std::move(bytes));
    }

    void queue_hello(std::string const& name, std::uint32_t features, std::uint32_t minor = 0) {
        proto::v1::Hello hello;
        hello.set_minor(minor);
        hello.set_name(name);
        hello.set_features(features);
        queue_stream(0, hello, proto::Stage::hello);
    }

    // Encodes Hello directly onto stream 0 bypassing client-side compatibility filtering,
    // so tests can exercise desktop rejection of missing mandatory bits and minor != 0.
    void queue_hello_raw(std::string const& name, std::uint32_t features, std::uint32_t minor = 0) {
        proto::v1::Hello hello;
        hello.set_minor(minor);
        hello.set_name(name);
        hello.set_features(features);
        std::string body;
        probe::require(hello.SerializeToString(&body), "serialize raw Hello body");
        proto::v1::Envelope env;
        env.set_kind(static_cast<std::uint32_t>(proto::Kind::Hello));
        env.set_body(body);
        const auto len = env.ByteSizeLong();
        std::string frame;
        for (int shift : {24, 16, 8, 0}) frame.push_back(static_cast<char>((len >> shift) & 255));
        probe::require(env.AppendToString(&frame), "serialize raw Hello envelope");
        queue_raw(0, frame);
    }

    void tick(std::size_t max_chunk = 1350) {
        if (closed) return;
        auto ts = probe::now();
        auto c = conn.get();
        if (ngtcp2_conn_get_expiry2(c) <= ts) ngtcp2_conn_handle_expiry(c, ts);

        if (confirmed) {
            if (!stream0_opened && (tx.count(0))) {
                int64_t sid = -1;
                if (ngtcp2_conn_open_bidi_stream(c, &sid, nullptr) == 0 && sid == 0)
                    stream0_opened = true;
            }
            if (!stream2_opened && tx.count(2)) {
                int64_t sid = -1;
                if (ngtcp2_conn_open_uni_stream(c, &sid, nullptr) == 0 && sid == 2)
                    stream2_opened = true;
            }
            if (!stream4_opened && tx.count(4)) {
                int64_t sid = -1;
                stream4_open_error = ngtcp2_conn_open_bidi_stream(c, &sid, nullptr);
                if (stream4_open_error == 0 && sid == 4) {
                    stream4_opened = true;
                    if (replenish_clipboard) {
                        ngtcp2_conn_extend_max_stream_offset(c, 4, 256 * 1024);
                        ngtcp2_conn_extend_max_offset(c, 256 * 1024);
                    }
                }
            }
            for (auto& [sid, s] : tx) {
                if (s.reset) {
                    s.reset = false;
                    ngtcp2_conn_shutdown_stream(c, 0, sid, 0);
                }
            }
        }

        uint8_t out[1350];
        ngtcp2_pkt_info info{};
        for (int i = 0; i < 6; ++i) {
            ngtcp2_ssize n = 0;
            bool sent_something = false;

            if (confirmed && !pending_datagrams.empty()) {
                int accepted = 0;
                auto const& d = pending_datagrams.front();
                n = ngtcp2_conn_write_datagram(c, nullptr, &info, out, sizeof(out), &accepted,
                    0, 0, reinterpret_cast<uint8_t const*>(d.data()), d.size(), ts);
                if (n > 0) {
                    send(udp.handle, reinterpret_cast<char*>(out), static_cast<int>(n), 0);
                    sent_something = true;
                }
                if (accepted) pending_datagrams.erase(pending_datagrams.begin());
                if (n > 0) continue;
            }

            if (confirmed) {
                for (auto& [sid, s] : tx) {
                    bool opened = (sid == 0 && stream0_opened) || (sid == 2 && stream2_opened) ||
                                  (sid == 4 && stream4_opened);
                    if (!opened || (s.off >= s.buf.size() && !s.fin)) continue;
                    std::size_t avail = (std::min)(s.buf.size() - s.off, max_chunk);
                    uint32_t wflags = (s.fin && s.off + avail == s.buf.size())
                        ? NGTCP2_WRITE_STREAM_FLAG_FIN : NGTCP2_WRITE_STREAM_FLAG_NONE;
                    ngtcp2_ssize written = -1;
                    n = ngtcp2_conn_write_stream(c, nullptr, &info, out, sizeof(out), &written,
                        wflags, sid,
                        avail ? reinterpret_cast<uint8_t const*>(s.buf.data() + s.off) : nullptr,
                        avail, ts);
                    if (written > 0) s.off += static_cast<std::size_t>(written);
                    if (s.fin && s.off == s.buf.size() && written >= 0) s.fin = false;
                    if (n > 0) {
                        send(udp.handle, reinterpret_cast<char*>(out), static_cast<int>(n), 0);
                        sent_something = true;
                        break;
                    }
                }
                if (sent_something) continue;
            }

            n = ngtcp2_conn_write_pkt(c, nullptr, &info, out, sizeof(out), ts);
            if (n <= 0) break;
            send(udp.handle, reinterpret_cast<char*>(out), static_cast<int>(n), 0);
        }
        ngtcp2_conn_update_pkt_tx_time(c, ts);
    }

    void recv_all() {
        if (closed) return;
        char packet[2048];
        for (;;) {
            int size = recv(udp.handle, packet, sizeof(packet), 0);
            if (size == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK) break;
            if (size <= 0) { closed = true; break; }
            if (drop_clip_packet && !dropped_clip_packet && clip_bytes && size > 1000) {
                dropped_clip_packet = true;
                continue;
            }
            ngtcp2_pkt_info info{};
            auto rc = ngtcp2_conn_read_pkt(conn.get(), &path, &info,
                reinterpret_cast<uint8_t const*>(packet), size, probe::now());
            if (rc == NGTCP2_ERR_DRAINING || rc == NGTCP2_ERR_CLOSING || rc == NGTCP2_ERR_CRYPTO) {
                auto err = ngtcp2_conn_get_ccerr2(conn.get());
                if (err && err->type == NGTCP2_CCERR_TYPE_APPLICATION) {
                    app_close_set = true;
                    app_close_code = err->error_code;
                }
                closed = true;
                break;
            }
            if (rc != 0) { closed = true; break; }
        }
    }

    std::optional<proto::v1::Result> pop_clip(std::uint64_t id, bool read) {
        if (rx4.empty()) return {};
        std::string_view view(rx4);
        auto ev = reader4.consume(view, {proto::Party::desktop, proto::Stage::active,
                                        proto::PendingClipboard{id, read}});
        rx4.erase(0, rx4.size() - view.size());
        if (ev.status == proto::Status::incomplete) return {};
        probe::require(ev.status == proto::Status::delivered &&
                       std::holds_alternative<proto::v1::Result>(ev.message), "valid clipboard reply");
        return std::move(std::get<proto::v1::Result>(ev.message));
    }

    std::optional<proto::Message> pop(proto::Stage stage) {
        if (rx0.empty()) return std::nullopt;
        std::string_view view(rx0);
        auto ev = reader0.consume(view, proto::Context{proto::Party::desktop, stage});
        // The reader retains a partial prefix/body. Never feed those bytes twice.
        rx0.erase(0, rx0.size() - view.size());
        if (ev.status == proto::Status::incomplete) return std::nullopt;
        probe::require(ev.status == proto::Status::delivered, "expected delivered server frame");
        return ev.message;
    }
};

struct SessionRig {
    TestIdentity desktop;
    Socket sock;
    pairing::Window window;
    Quic::ControlHooks hooks;
    std::atomic<unsigned> changes{0};
    std::atomic<unsigned> sim_inputs{0};
    std::atomic<unsigned> releases{0};
    std::atomic<unsigned> clip_cancels{0};
    std::atomic<bool> can_admit{true};
    std::atomic<std::uint64_t> deny_code{sess::close_paused};
    Quic::Time fake_now{Quic::Clock::now()};
    bool use_fake_clock{};
    std::unique_ptr<Quic> service;

    SessionRig(bool ipv6 = false, std::uint32_t impl_features = sess::feature_all,
               bool fake_clock = false)
        : sock(loopback(ipv6), 0), use_fake_clock(fake_clock) {
        probe::require(sock.port() != 0, "bind session rig socket");
        hooks.implemented_features = impl_features;
        hooks.network_generation = 1;
        if (fake_clock) hooks.now = [this] { return fake_now; };
        hooks.can_admit = [this] { return can_admit.load(); };
        hooks.ineligible_code = [this] { return deny_code.load(); };
        hooks.session_changed = [this] { ++changes; };
        hooks.on_simulated_input = [this](std::uint64_t, protocol::DeviceId const&, std::uint32_t) {
            ++sim_inputs;
        };
        hooks.on_release_owned = [this](std::uint64_t) { ++releases; };
        hooks.on_cancel_clipboard = [this](std::uint64_t) { ++clip_cancels; };
        service = std::make_unique<Quic>(*desktop.profile, window, "Studio-PC", [] {}, hooks);
    }

    void seed(probe::Identity const& phone, unsigned grants = 31, std::string name = "Pixel 9") {
        probe::require(desktop.profile->save(phone.pin, {std::move(name), grants}), "seed peer");
    }

    void pump_until(std::vector<SessionClient*> clients, std::function<bool()> done,
                    std::chrono::milliseconds limit = 3000ms, std::size_t max_chunk = 1350) {
        auto deadline = std::chrono::steady_clock::now() + limit;
        while (!done() && std::chrono::steady_clock::now() < deadline) {
            for (auto* c : clients) c->tick(max_chunk);
            service->pump(sock);
            for (auto* c : clients) c->recv_all();
            std::this_thread::sleep_for(1ms);
        }
    }

    proto::v1::Ready admit(SessionClient& client, std::string const& name = "Pixel 9",
                           std::uint32_t features = sess::feature_all) {
        client.connect_to(sock);
        client.queue_hello(name, features);
        std::optional<proto::Message> ready;
        pump_until({&client}, [&] {
            if (!ready) ready = client.pop(proto::Stage::ready);
            return ready.has_value() || client.closed;
        });
        probe::require(ready && std::holds_alternative<proto::v1::Ready>(*ready), "expected Ready");
        probe::require(client.remote_datagram_limit >= sess::min_datagram_limit, "DATAGRAM >= 260");
        return std::get<proto::v1::Ready>(*ready);
    }
};

inline void test_admission_ok(bool ipv6) {
    SessionRig rig(ipv6);
    SessionClient phone(rig.desktop.profile->device_id(), ipv6);
    rig.seed(phone.identity, 31, "Pixel 9");
    auto ready = rig.admit(phone, "Pixel 9", 127);
    probe::require(ready.minor() == 0 && ready.name() == "Studio-PC" &&
        ready.session().size() == 16 && ready.features() == 127 && ready.grants() == 31,
        "Ready payload matches 127/31");
    auto snap = rig.service->session_snapshot();
    probe::require(snap.occupied() && snap.state == receiver::SessionState::connected &&
        snap.peer_id == phone.identity.pin && snap.peer_label == "Pixel 9" &&
        snap.features == 127 && snap.grants == 31 && !snap.rtt_ms.has_value(),
        "initial session snapshot has no RTT yet");

    // Client Ping -> server Pong echoing nonce promptly.
    proto::v1::Ping ping;
    ping.set_nonce(77);
    phone.queue_stream(0, ping, proto::Stage::active);
    std::optional<proto::Message> reply;
    rig.pump_until({&phone}, [&] {
        reply = phone.pop(proto::Stage::active);
        return reply.has_value();
    });
    probe::require(reply && std::holds_alternative<proto::v1::Pong>(*reply) &&
        std::get<proto::v1::Pong>(*reply).nonce() == 77, "Pong echoes nonce 77");

    // Disconnect cleanly with Stop{0} and verify single cleanup.
    rig.service->close_session(sess::close_normal);
    rig.pump_until({&phone}, [&] { return phone.closed; });
    probe::require(phone.closed && phone.app_close_set && phone.app_close_code == 0, "close code 0");
    probe::require(!rig.service->session_occupied() && rig.releases == 1 && rig.clip_cancels == 1,
        "cleanup ran exactly once");
}

inline void test_matrix() {
    // Default live implemented_features == 0 rejects tdp/1 with code 1.
    {
        SessionRig live_rig(false, 0);
        SessionClient phone(live_rig.desktop.profile->device_id());
        live_rig.seed(phone.identity, 31);
        phone.connect_to(live_rig.sock);
        phone.queue_hello("Pixel 9", 127);
        live_rig.pump_until({&phone}, [&] { return phone.closed; });
        probe::require(phone.closed && phone.app_close_set && phone.app_close_code == sess::close_incompatible,
            "live mode without handlers rejects with code 1");
    }
    // 3/3 minimum peer and desktop.
    {
        SessionRig rig(false, 3);
        SessionClient phone(rig.desktop.profile->device_id());
        rig.seed(phone.identity, 127);
        auto ready = rig.admit(phone, "MinPhone", 3);
        probe::require(ready.features() == 3 && ready.grants() == 3, "3/3 negotiated");
    }
    // Unknown feature bits ignored.
    {
        SessionRig rig;
        SessionClient phone(rig.desktop.profile->device_id());
        rig.seed(phone.identity, 31);
        auto ready = rig.admit(phone, "FuturePhone", 0xFFFFFF80u | 127u);
        probe::require(ready.features() == 127 && ready.grants() == 31, "unknown bits ignored");
    }
    // Missing mandatory bits and wrong minor version -> code 1.
    for (std::uint32_t bad : {0u, 1u, 2u}) {
        SessionRig rig;
        SessionClient phone(rig.desktop.profile->device_id());
        rig.seed(phone.identity, 31);
        phone.connect_to(rig.sock);
        phone.queue_hello_raw("BadPhone", bad);
        rig.pump_until({&phone}, [&] { return phone.closed; });
        probe::require(phone.closed && phone.app_close_set && phone.app_close_code == sess::close_incompatible,
            "missing mandatory bits rejected with code 1");
    }
    {
        SessionRig rig;
        SessionClient phone(rig.desktop.profile->device_id());
        rig.seed(phone.identity, 31);
        phone.connect_to(rig.sock);
        phone.queue_hello_raw("FutureMinor", 127, 1);
        rig.pump_until({&phone}, [&] { return phone.closed; });
        probe::require(phone.closed && phone.app_close_set && phone.app_close_code == sess::close_incompatible,
            "wrong minor version rejected with code 1");
    }
    // Zero effective grants admitted, occupies slot, rejects ordered input with code 5, allows Ping/Pong.
    {
        SessionRig rig;
        SessionClient phone(rig.desktop.profile->device_id());
        rig.seed(phone.identity, 0);
        auto ready = rig.admit(phone, "NoPermPhone", 127);
        probe::require(ready.features() == 127 && ready.grants() == 0 && rig.service->session_occupied(),
            "zero grants admitted and occupies slot");
        proto::v1::Ping ping;
        ping.set_nonce(5);
        phone.queue_stream(0, ping, proto::Stage::active);
        std::optional<proto::Message> pong;
        rig.pump_until({&phone}, [&] { pong = phone.pop(proto::Stage::active); return pong.has_value(); });
        probe::require(pong && std::holds_alternative<proto::v1::Pong>(*pong), "control works with zero grants");

        proto::v1::Shortcut sc;
        auto* m = sc.mutable_end();
        m->set_epoch(1); m->set_seq(1); m->set_x(0); m->set_y(0); m->set_scroll_x(0); m->set_scroll_y(0); m->set_time_us(1);
        sc.set_action(1);
        phone.queue_stream(2, sc, proto::Stage::active);
        rig.pump_until({&phone}, [&] { return phone.closed; });
        probe::require(phone.closed && phone.app_close_set && phone.app_close_code == sess::close_forbidden &&
            rig.sim_inputs == 0, "forbidden command closed with code 5 and zero effects");
    }
}

inline void test_race() {
    SessionRig rig;
    SessionClient p1(rig.desktop.profile->device_id());
    SessionClient p2(rig.desktop.profile->device_id());
    rig.seed(p1.identity, 31, "Winner");
    rig.seed(p2.identity, 31, "Challenger");

    // Admit p1 first.
    auto ready1 = rig.admit(p1, "Winner", 127);
    probe::require(ready1.session().size() == 16, "winner Ready");

    // Race p2 (different pin) -> busy code 3.
    p2.connect_to(rig.sock);
    p2.queue_hello("Challenger", 127);
    rig.pump_until({&p1, &p2}, [&] { return p2.closed; });
    probe::require(p2.closed && p2.app_close_set && p2.app_close_code == sess::close_busy,
        "competing peer gets busy code 3");

    // Race duplicate connection from same pin (p1's identity) -> busy code 3.
    SessionClient p1_dup(p1.identity, rig.desktop.profile->device_id());
    p1_dup.connect_to(rig.sock);
    p1_dup.queue_hello("WinnerDup", 127);
    rig.pump_until({&p1, &p1_dup}, [&] { return p1_dup.closed; });
    probe::require(p1_dup.closed && p1_dup.app_close_set && p1_dup.app_close_code == sess::close_busy,
        "duplicate connection from same pin gets busy code 3");

    // Winner keeps answering Ping/Pong undisturbed!
    proto::v1::Ping ping;
    ping.set_nonce(123);
    p1.queue_stream(0, ping, proto::Stage::active);
    std::optional<proto::Message> pong;
    rig.pump_until({&p1}, [&] { pong = p1.pop(proto::Stage::active); return pong.has_value(); });
    probe::require(pong && std::holds_alternative<proto::v1::Pong>(*pong) &&
        std::get<proto::v1::Pong>(*pong).nonce() == 123, "winner undisturbed");
}

inline void test_framing() {
    // Split prefix/body byte-by-byte + coalesced Ping after Hello.
    {
        SessionRig rig;
        SessionClient phone(rig.desktop.profile->device_id());
        rig.seed(phone.identity, 31);
        phone.connect_to(rig.sock);
        proto::v1::Hello hello;
        hello.set_minor(0); hello.set_name("SplitPhone"); hello.set_features(127);
        auto h_pkt = proto::encode(hello, proto::Context{proto::Party::android, proto::Stage::hello});
        proto::v1::Ping ping; ping.set_nonce(9);
        auto p_pkt = proto::encode(ping, proto::Context{proto::Party::android, proto::Stage::active});
        phone.queue_raw(0, h_pkt->bytes + p_pkt->bytes);
        std::optional<proto::Message> ready;
        rig.pump_until({&phone}, [&] {
            if (!ready) ready = phone.pop(proto::Stage::ready);
            return ready.has_value() || phone.closed;
        }, 3000ms, 1); // 1-byte chunks!
        probe::require(ready && std::holds_alternative<proto::v1::Ready>(*ready),
            "split byte-by-byte Hello succeeded");
        std::optional<proto::Message> pong;
        rig.pump_until({&phone}, [&] {
            pong = phone.pop(proto::Stage::active);
            return pong.has_value();
        });
        probe::require(pong && std::holds_alternative<proto::v1::Pong>(*pong) &&
            std::get<proto::v1::Pong>(*pong).nonce() == 9, "coalesced Ping answered");
    }
    // Duplicate Hello -> code 6.
    {
        SessionRig rig;
        SessionClient phone(rig.desktop.profile->device_id());
        rig.seed(phone.identity, 31);
        rig.admit(phone);
        phone.queue_hello("Dup", 127);
        rig.pump_until({&phone}, [&] { return phone.closed; });
        probe::require(phone.closed && phone.app_close_set && phone.app_close_code == sess::close_malformed,
            "duplicate Hello closes with code 6");
    }
    // Early command on stream 0 before Hello -> code 6.
    {
        SessionRig rig;
        SessionClient phone(rig.desktop.profile->device_id());
        rig.seed(phone.identity, 31);
        phone.connect_to(rig.sock);
        proto::v1::Ping early; early.set_nonce(1);
        phone.queue_stream(0, early, proto::Stage::active);
        rig.pump_until({&phone}, [&] { return phone.closed; });
        probe::require(phone.closed && phone.app_close_set && phone.app_close_code == sess::close_malformed,
            "early Ping before Hello closes with code 6");
    }
    // FIN on stream 0 -> code 6.
    {
        SessionRig rig;
        SessionClient phone(rig.desktop.profile->device_id());
        rig.seed(phone.identity, 31);
        rig.admit(phone);
        proto::v1::Ping ping; ping.set_nonce(1);
        phone.queue_stream(0, ping, proto::Stage::active, true);
        rig.pump_until({&phone}, [&] { return phone.closed; });
        probe::require(phone.closed && phone.app_close_set && phone.app_close_code == sess::close_malformed,
            "FIN on stream 0 closes with code 6");
    }
    // Stream 0 flow-control replenishment beyond initial 4,100-byte window (send 500 Pings = 5,000 bytes).
    {
        SessionRig rig;
        SessionClient phone(rig.desktop.profile->device_id());
        rig.seed(phone.identity, 31);
        rig.admit(phone);
        for (std::uint64_t i = 1; i <= 500; ++i) {
            proto::v1::Ping ping; ping.set_nonce(i);
            phone.queue_stream(0, ping, proto::Stage::active);
        }
        unsigned pongs = 0;
        rig.pump_until({&phone}, [&] {
            while (auto m = phone.pop(proto::Stage::active)) {
                if (std::holds_alternative<proto::v1::Pong>(*m)) ++pongs;
            }
            return pongs >= 500 || phone.closed;
        }, 5000ms);
        probe::require(pongs == 500 && !phone.closed, "stream 0 survived > 4100 bytes");
    }
}

inline void test_liveness_and_datagrams() {
    // Fake clock: 2s ping, 4s unresponsive, 6s ping, recovery at 7.9s, timeout at 8s, RTT measured.
    {
        SessionRig rig(false, sess::feature_all, true);
        SessionClient phone(rig.desktop.profile->device_id());
        rig.seed(phone.identity, 31);
        rig.admit(phone);

        rig.fake_now += 2s;
        std::optional<proto::Message> p1;
        rig.pump_until({&phone}, [&] { p1 = phone.pop(proto::Stage::active); return p1.has_value(); });
        probe::require(p1 && std::holds_alternative<proto::v1::Ping>(*p1), "Ping at 2s");
        auto nonce1 = std::get<proto::v1::Ping>(*p1).nonce();

        // Reply after 37ms -> RTT == 37ms.
        rig.fake_now += 37ms;
        proto::v1::Pong pong1; pong1.set_nonce(nonce1);
        phone.queue_stream(0, pong1, proto::Stage::active);
        rig.pump_until({&phone}, [&] { return rig.service->session_snapshot().rtt_ms.has_value(); });
        probe::require(rig.service->session_snapshot().rtt_ms == 37u, "matched RTT == 37ms");

        // Advance to 4s -> Unresponsive + Ping.
        rig.fake_now += 4s;
        rig.pump_until({&phone}, [&] {
            return rig.service->session_snapshot().state == receiver::SessionState::unresponsive;
        });
        probe::require(rig.service->session_snapshot().input_suspended(), "suspended at 4s");

        // Valid inbound message at 7.5s recovers same session!
        rig.fake_now += 3500ms;
        proto::v1::Ping recover; recover.set_nonce(555);
        phone.queue_stream(0, recover, proto::Stage::active);
        rig.pump_until({&phone}, [&] {
            return rig.service->session_snapshot().state == receiver::SessionState::connected;
        });

        // Advance 8s without reply -> close code 7.
        rig.fake_now += 8s;
        rig.pump_until({&phone}, [&] { return phone.closed; });
        probe::require(phone.closed && phone.app_close_set && phone.app_close_code == sess::close_timeout,
            "8s silence closes with code 7");
    }
    // 5s Hello-to-Ready deadline; slow peer owns NO slot.
    {
        SessionRig rig(false, sess::feature_all, true);
        SessionClient slow(rig.desktop.profile->device_id());
        rig.seed(slow.identity, 31);
        slow.connect_to(rig.sock);
        rig.pump_until({&slow}, [&] { return slow.confirmed; });
        probe::require(!rig.service->session_occupied(), "slow peer waiting for Hello owns no slot");
        rig.fake_now += 5s;
        rig.pump_until({&slow}, [&] { return slow.closed; });
        probe::require(slow.closed && slow.app_close_set && slow.app_close_code == sess::close_timeout,
            "5s admission deadline closes with code 7");
    }
    // Malformed datagrams dropped without timer refresh; 64 closes with code 6.
    {
        SessionRig rig(false, sess::feature_all, true);
        SessionClient phone(rig.desktop.profile->device_id());
        rig.seed(phone.identity, 31);
        rig.admit(phone);
        for (int i = 0; i < 63; ++i) phone.queue_datagram("\x08\x14\xFF");
        rig.pump_until({&phone}, [&] { return phone.pending_datagrams.empty(); });
        rig.pump_until({&phone}, [&] { return false; }, 30ms);
        probe::require(!phone.closed && rig.sim_inputs == 0, "63 malformed datagrams dropped without effect");
        phone.queue_datagram("\x08\x14\xFF");
        rig.pump_until({&phone}, [&] { return phone.closed; });
        probe::require(phone.closed && phone.app_close_set && phone.app_close_code == sess::close_malformed,
            "64th malformed datagram closes with code 6");
    }
}

inline void test_silence(std::string_view test) {
    SessionRig rig(false, sess::feature_all, true);
    SessionClient phone(rig.desktop.profile->device_id());
    rig.seed(phone.identity);
    rig.admit(phone);
    const auto generation = rig.service->session_snapshot().generation;

    if (test == "session-expiry-cleanup") {
        // Drive the timer directly, without receiving another packet.
        rig.fake_now += 8s;
        rig.service->pump(rig.sock);
    } else {
        rig.fake_now += 4s;
        rig.service->pump(rig.sock);
        probe::require(rig.service->session_snapshot().input_suspended(), "suspended before recovery");
        proto::v1::Ping ping;
        ping.set_nonce(99);
        phone.queue_stream(0, ping, proto::Stage::active);
        phone.tick();
        probe::require(phone.tx.at(0).off == phone.tx.at(0).buf.size(), "Ping submitted before pump");
        rig.fake_now += test == "session-just-before" ? 3999ms : 4000ms;
    }

    if (test == "session-just-before") {
        bool echoed = false;
        rig.pump_until({&phone}, [&] {
            while (auto m = phone.pop(proto::Stage::active)) {
                auto pong = std::get_if<proto::v1::Pong>(&*m);
                if (pong && pong->nonce() == 99) echoed = true;
            }
            return echoed || phone.closed;
        });
        auto view = rig.service->session_snapshot();
        probe::require(echoed && !phone.closed && view.generation == generation &&
            view.state == receiver::SessionState::connected, "7999ms Ping recovers same session");
        return;
    }
    rig.pump_until({&phone}, [&] { return phone.closed; });
    probe::require(phone.closed && phone.app_close_set && phone.app_close_code == sess::close_timeout,
        "8000ms timeout wins over pending traffic");
    probe::require(!rig.service->session_occupied() && rig.sim_inputs == 0, "expired generation inactive");
    rig.service.reset();
    probe::require(rig.releases == 1 && rig.clip_cancels == 1, "expire and destroy clean up exactly once");
}

inline void test_ready_credit(bool partial) {
    SessionRig rig(false, sess::feature_all, true);
    SessionClient phone(rig.desktop.profile->device_id());
    rig.seed(phone.identity);
    phone.control_credit = partial ? 4 : 0;
    phone.replenish_control = false;
    phone.connect_to(rig.sock);
    phone.queue_hello("Phone", 127);
    rig.pump_until({&phone}, [&] {
        return phone.closed || (rig.service->session_occupied() && phone.rx0.size() == phone.control_credit);
    });
    probe::require(!phone.closed && rig.service->session_occupied() && phone.rx0.size() == phone.control_credit,
        "Ready waiting for receive credit with slot reserved");
    probe::require(!rig.service->session_snapshot().occupied() && rig.changes == 0 &&
        ngtcp2_conn_get_streams_uni_left2(phone.conn.get()) == 0 &&
        ngtcp2_conn_get_streams_bidi_left2(phone.conn.get()) == 0, "no Connected or data streams before Ready");

    if (partial) {
        rig.fake_now += 4999ms;
        probe::require(ngtcp2_conn_extend_max_stream_offset(phone.conn.get(), 0, 8192) == 0, "open credit");
        std::optional<proto::Message> ready;
        rig.pump_until({&phone}, [&] {
            if (!ready) ready = phone.pop(proto::Stage::ready);
            return phone.closed || (ready && ngtcp2_conn_get_streams_uni_left2(phone.conn.get()) &&
                ngtcp2_conn_get_streams_bidi_left2(phone.conn.get()));
        });
        probe::require(!phone.closed && ready && std::holds_alternative<proto::v1::Ready>(*ready) &&
            rig.service->session_snapshot().occupied() && rig.changes == 1 &&
            ngtcp2_conn_get_streams_uni_left2(phone.conn.get()) == 1 &&
            ngtcp2_conn_get_streams_bidi_left2(phone.conn.get()) == 1, "complete Ready commits once");
    } else {
        rig.fake_now += 5s;
        rig.pump_until({&phone}, [&] { return phone.closed; });
        probe::require(phone.closed && phone.app_close_set && phone.app_close_code == sess::close_timeout &&
            phone.rx0.empty() && !rig.service->session_occupied() && !rig.releases && !rig.clip_cancels,
            "blocked Ready times out without activating or cleaning up a fictitious session");
        SessionClient retry(phone.identity, rig.desktop.profile->device_id());
        rig.admit(retry);
    }
}

inline void test_invalid_control(bool reset) {
    SessionRig rig;
    SessionClient phone(rig.desktop.profile->device_id());
    rig.seed(phone.identity);
    auto ready = rig.admit(phone);
    if (reset) {
        phone.reset_stream(0);
    } else {
        auto frame = proto::encode(ready, proto::Context{proto::Party::desktop, proto::Stage::ready});
        probe::require(frame.has_value(), "encode wrong-direction Ready");
        phone.queue_raw(0, frame->bytes);
    }
    rig.pump_until({&phone}, [&] { return phone.closed; });
    probe::require(phone.closed && phone.app_close_set && phone.app_close_code == sess::close_malformed &&
        rig.releases == 1 && rig.clip_cancels == 1, "invalid control stream closes and cleans up once");
}

inline void test_termination_and_identity() {
    // Pause closes with code 4, Forget closes with code 8, grant edit closes with code 5,
    // editing an unrelated peer leaves active controller intact!
    {
        SessionRig rig;
        SessionClient active(rig.desktop.profile->device_id());
        SessionClient other(rig.desktop.profile->device_id());
        rig.seed(active.identity, 31, "Active");
        rig.seed(other.identity, 31, "Other");
        rig.admit(active);

        // Editing unrelated peer leaves active intact.
        probe::require(rig.desktop.profile->save(other.identity.pin, {"Other", 3}), "edit unrelated");
        rig.service->close_session_if_grants_changed(other.identity.pin, 3);
        rig.pump_until({&active}, [&] { return false; }, 30ms);
        probe::require(!active.closed && rig.service->session_occupied(), "unrelated edit keeps session");

        // Changing active peer grants closes with code 5.
        probe::require(rig.desktop.profile->save(active.identity.pin, {"Active", 3}), "edit active grants");
        rig.pump_until({&active}, [&] { return active.closed; });
        probe::require(active.closed && active.app_close_set && active.app_close_code == sess::close_forbidden &&
            rig.releases == 1 && rig.clip_cancels == 1, "grant edit closes with code 5 and cleans up once");
    }
    // Pause closes with code 4.
    {
        SessionRig rig;
        SessionClient phone(rig.desktop.profile->device_id());
        rig.seed(phone.identity, 31);
        rig.admit(phone);
        rig.can_admit = false;
        rig.deny_code = sess::close_paused;
        rig.pump_until({&phone}, [&] { return phone.closed; });
        probe::require(phone.closed && phone.app_close_set && phone.app_close_code == sess::close_paused,
            "pause closes with code 4");
    }
    // Forget closes with code 8.
    {
        SessionRig rig;
        SessionClient phone(rig.desktop.profile->device_id());
        rig.seed(phone.identity, 31);
        rig.admit(phone);
        probe::require(rig.desktop.profile->forget(phone.identity.pin), "forget active");
        rig.pump_until({&phone}, [&] { return phone.closed; });
        probe::require(phone.closed && phone.app_close_set && phone.app_close_code == sess::close_revoked,
            "forget closes with code 8");
    }
    // Certificate renewal under same key preserves trust and admits fresh handshake.
    {
        SessionRig rig;
        SessionClient phone(rig.desktop.profile->device_id());
        rig.seed(phone.identity, 31);
        auto old_cert = rig.desktop.profile->certificate();
        probe::require(rig.desktop.profile->renew() && rig.desktop.profile->certificate() != old_cert, "renew");
        auto r1 = rig.admit(phone);
        rig.service->close_session(sess::close_normal);
        rig.pump_until({&phone}, [&] { return phone.closed; });
        // Reconnect with new session ID.
        SessionClient phone2(phone.identity, rig.desktop.profile->device_id());
        auto r2 = rig.admit(phone2);
        probe::require(r1.session() != r2.session(), "fresh session ID on reconnect");
    }
}

} // namespace session_test_detail

struct SessionTest {
    static void test_local_stop() {
        using namespace session_test_detail;
        TestIdentity host;
        auto platform = std::make_shared<TestPlatform>();
        std::atomic<bool> entered{}, release{};
        // Block the network worker outside its mutex, including while the
        // caller requests a peer edit and shutdown. No real peer is needed.
        Listener listener(host.profile, [&] {
            entered = true;
            auto until = std::chrono::steady_clock::now() + 4s;
            while (!release && std::chrono::steady_clock::now() < until)
                std::this_thread::sleep_for(2ms);
        }, platform);
        auto until = std::chrono::steady_clock::now() + 3s;
        while (!entered && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(2ms);
        probe::require(entered, "listener blocked");
        auto start = std::chrono::steady_clock::now();
        auto ticket = listener.request_block(Profile::Id{42}, sess::close_forbidden);
        listener.request_stop(sess::close_paused);
        listener.wait_for_command(ticket);
        Link link;
        PairingView pair;
        receiver::SessionView peer;
        InputHealth health;
        listener.snapshot_into(link, pair, peer, health);
        auto elapsed = std::chrono::steady_clock::now() - start;
        release = true;
        listener.stop_and_collect(sess::close_paused);
        probe::require(ticket && elapsed < 1s && !peer.occupied() && !platform->announced,
                       "local cancellation is independent of a stalled worker");
    }

    static void test_input_lifecycle(std::string_view test) {
        using namespace session_test_detail;
        TestIdentity host;
        auto platform = std::make_shared<TestPlatform>();
        platform->available = true;
        SessionClient phone(host.profile->device_id());
        probe::require(host.profile->save(phone.identity.pin, {"Phone", 31}), "seed input peer");
        std::atomic<unsigned> checks{}, downs{}, ups{}, failures{};
        SessionConfig config;
        config.implemented_features = sess::feature_input;
        config.on_input_failure = [&](bool unresolved, std::uint64_t) {
            if (unresolved) ++failures;
        };
        config.input_sink_factory = [&](std::uint64_t) {
            WindowsInputBackend backend;
            backend.is_interactive = [&] {
                const auto attempt = ++checks;
                if (test == "session-locked") return false;
                if (test == "session-lock-ready") return attempt == 1;
                return true;
            };
            backend.is_vk_down = [](int) { return false; };
            backend.send_input = [&](unsigned count, INPUT* inputs, int) -> unsigned {
                if (inputs->mi.dwFlags == MOUSEEVENTF_LEFTUP) {
                    ++ups;
                    std::this_thread::sleep_for(50ms);
                    return 0; // A failed release must reach the owner even on shutdown.
                }
                ++downs;
                return count;
            };
            return std::make_unique<WindowsInputSink>(std::move(backend));
        };
        auto listener = std::unique_ptr<Listener>(new Listener(host.profile, [] {}, platform, config));
        auto deadline = std::chrono::steady_clock::now() + 3s;
        while (!platform->announced && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(5ms);
        probe::require(platform->announced, "listener ready");
        auto addr = loopback(false);
        reinterpret_cast<sockaddr_in*>(&addr.value)->sin_port = htons(default_port);
        phone.connect_to(addr);
        auto wait = [&](auto done) {
            auto end = std::chrono::steady_clock::now() + 3s;
            while (!done() && std::chrono::steady_clock::now() < end) {
                phone.tick();
                phone.recv_all();
                std::this_thread::sleep_for(1ms);
            }
            return done();
        };
        probe::require(wait([&] { return phone.confirmed; }), "TLS complete");
        phone.queue_hello("Phone", 31);
        probe::require(wait([&] { return phone.closed || !phone.rx0.empty(); }), "admission response");
        if (test != "session-pause-health") {
            probe::require(wait([&] { return phone.closed; }) && phone.app_close_set &&
                phone.app_close_code == sess::close_paused, "lock closes with code 4");
            // A complete Stop may precede the QUIC close if no Ready bytes
            // were staged. Backpressure may also leave the stream empty.
            if (!phone.rx0.empty()) {
                auto message = phone.pop(proto::Stage::ready);
                auto stop = message ? std::get_if<proto::v1::Stop>(&*message) : nullptr;
                probe::require(stop && stop->reason() == sess::close_paused && phone.rx0.empty(),
                    "locked peer can receive only Stop(4), never Ready");
            }
            probe::require(!listener->session_snapshot().occupied() && !downs && !ups,
                "locked desktop has no session or input");
            return;
        }
        auto ready = phone.pop(proto::Stage::ready);
        probe::require(ready && std::holds_alternative<proto::v1::Ready>(*ready), "unlocked admission");
        proto::v1::Button down;
        auto* m = down.mutable_end();
        m->set_epoch(1); m->set_seq(0); m->set_x(0); m->set_y(0);
        m->set_scroll_x(0); m->set_scroll_y(0); m->set_time_us(1);
        down.set_button(1); down.set_state(1);
        phone.queue_stream(2, down, proto::Stage::active);
        probe::require(wait([&] { return downs != 0; }), "held button");
        auto final = listener->stop_and_collect(sess::close_paused);
        probe::require(final.has_failure && final.unresolved_release && final.close_code == sess::close_paused &&
            failures == 1 && downs == 1 && ups == 1, "pause collected the delayed failure before return");
        listener->stop_for_pause();
        probe::require(listener->input_health().unresolved_release && ups == 1, "idempotent stop retains health");
    }

    static void test_worker(bool pause) {
        using namespace session_test_detail;
        TestIdentity host;
        auto platform = std::make_shared<TestPlatform>();
        platform->available = true;
        SessionClient a(host.profile->device_id()), b(host.profile->device_id(), true);
        probe::require(host.profile->save(a.identity.pin, {"A", 31}) &&
            host.profile->save(b.identity.pin, {"B", 31}), "seed competing peers");
        SessionConfig config;
        config.implemented_features = sess::feature_all;
        std::atomic<unsigned> releases{0}, cancels{0};
        config.on_release_owned = [&](std::uint64_t) { ++releases; };
        config.on_cancel_clipboard = [&](std::uint64_t) { ++cancels; };
        auto listener = std::unique_ptr<Listener>(new Listener(host.profile, [] {}, platform, config));
        auto deadline = std::chrono::steady_clock::now() + 3s;
        while (!platform->announced && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(5ms);
        probe::require(platform->announced && !platform->busy, "listener ready");
        auto v4 = loopback(false), v6 = loopback(true);
        reinterpret_cast<sockaddr_in*>(&v4.value)->sin_port = htons(default_port);
        reinterpret_cast<sockaddr_in6*>(&v6.value)->sin6_port = htons(default_port);
        a.connect_to(v4);
        b.connect_to(v6);
        auto wait = [&](auto done) {
            auto end = std::chrono::steady_clock::now() + 3s;
            while (!done() && std::chrono::steady_clock::now() < end) {
                a.tick();
                b.tick();
                a.recv_all();
                b.recv_all();
                std::this_thread::sleep_for(1ms);
            }
            return done();
        };
        probe::require(wait([&] { return a.confirmed && b.confirmed; }), "dual handshake");
        a.queue_hello("A", 127);
        b.queue_hello("B", 127);
        probe::require(wait([&] {
            return (a.closed != b.closed) && platform->busy && listener->session_snapshot().occupied() &&
                !(a.closed ? b : a).rx0.empty();
        }), "one owner and autonomous DNS-SD busy");
        auto& winner = a.closed ? b : a;
        auto& loser = a.closed ? a : b;
        auto ready = winner.pop(proto::Stage::ready);
        probe::require(ready && std::holds_alternative<proto::v1::Ready>(*ready) &&
            listener->session_snapshot().peer_id == winner.identity.pin &&
            loser.app_close_set && loser.app_close_code == sess::close_busy, "one Ready and one busy");
        proto::v1::Ping ping;
        ping.set_nonce(789);
        winner.queue_stream(0, ping, proto::Stage::active);
        probe::require(wait([&] { return !winner.rx0.empty(); }), "winner remains responsive");
        auto pong = winner.pop(proto::Stage::active);
        probe::require(pong && std::holds_alternative<proto::v1::Pong>(*pong) &&
            std::get<proto::v1::Pong>(*pong).nonce() == 789, "winner Pong");

        if (pause) {
            // Exercise the same worker shutdown as WinUI pause, lock and suspend.
            listener->stop_for_pause();
            listener.reset();
            probe::require(wait([&] { return winner.closed; }) && !platform->announced,
                "pause withdraws discovery and closes the controller");
        } else {
            listener->disconnect_session();
            probe::require(wait([&] {
                return winner.closed && !platform->busy && platform->announced &&
                    !listener->session_snapshot().occupied();
            }), "local disconnect restores ready");
        }
        probe::require(winner.app_close_set &&
            winner.app_close_code == (pause ? sess::close_paused : sess::close_normal) &&
            releases == 1 && cancels == 1, "shutdown reason preserved and cleanup once");
    }

    static void run(std::string_view test) {
        using namespace session_test_detail;
        if (test == "session-local-stop") test_local_stop();
        else if (test == "session-ok") { test_admission_ok(false); test_admission_ok(true); }
        else if (test == "session-matrix") test_matrix();
        else if (test == "session-race") test_race();
        else if (test == "session-framing") test_framing();
        else if (test == "session-liveness") test_liveness_and_datagrams();
        else if (test == "session-termination") test_termination_and_identity();
        else if (test == "session-locked" || test == "session-lock-ready" || test == "session-pause-health")
            test_input_lifecycle(test);
        else if (test == "session-worker" || test == "session-pause-reset")
            test_worker(test == "session-pause-reset");
        else if (test == "session-just-before" || test == "session-deadline" ||
                 test == "session-expiry-cleanup") test_silence(test);
        else if (test == "session-zero-credit" || test == "session-partial-credit")
            test_ready_credit(test == "session-partial-credit");
        else if (test == "session-reset" || test == "session-direction")
            test_invalid_control(test == "session-reset");
        else throw std::runtime_error("unknown session test");
    }
};
} // namespace touchdroid::windows::network
