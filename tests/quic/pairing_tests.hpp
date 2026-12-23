#pragma once
#include "listener_internal.hpp"
#include "pin_peer.h"
#include <touchdroid/codec.hpp>
#include <touchdroid/pairing.hpp>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace proto = touchdroid::protocol;
namespace pair_ns = touchdroid::windows::pairing;

namespace touchdroid::windows::network {
namespace pairing_test_detail {

struct PairClient {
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
    std::string rx_buffer;
    std::string tx_buffer;
    std::size_t tx_offset{};
    bool tx_fin{};
    proto::StreamReader reader{0};
    bool stream_opened{};

    PairClient(probe::Pin expected_desktop, bool ipv6 = false)
        : ctx(probe::context(false, &identity)),
          auth{{}, nullptr, identity, expected_desktop},
          tls(SSL_new(ctx.get())) {
        probe::require(tls != nullptr, "client TLS");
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
        cb.handshake_confirmed = [](ngtcp2_conn*, void* user) {
            static_cast<PairClient*>(user)->confirmed = true;
            return 0;
        };
        cb.recv_stream_data = [](ngtcp2_conn*, uint32_t, int64_t id, uint64_t,
                                 const uint8_t* data, size_t size, void* user, void*) {
            if (id == 0 && size > 0) {
                static_cast<PairClient*>(user)->rx_buffer.append(
                    reinterpret_cast<char const*>(data), size);
            }
            return 0;
        };
        return cb;
    }

    void connect_to(Socket& server_sock, std::string_view alpn = probe::pairing) {
        remote_addr = server_sock.local.value;
        path = {udp.endpoint(),
                {reinterpret_cast<sockaddr*>(&remote_addr), static_cast<ngtcp2_socklen>(server_sock.local.length())},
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
        params.initial_max_data = 8192;
        params.initial_max_stream_data_bidi_local = 4096;
        params.initial_max_stream_data_bidi_remote = 4096;
        params.initial_max_streams_bidi = 1;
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

    void queue(proto::Message const& msg, proto::Stage stage, bool fin = false) {
        auto pkt = proto::encode(msg, proto::Context{proto::Party::android, stage});
        probe::require(pkt.has_value(), "encode client message");
        tx_buffer.append(pkt->bytes);
        if (fin) tx_fin = true;
    }

    void queue_raw(std::string const& bytes) {
        tx_buffer.append(bytes);
    }

    void tick() {
        if (closed) return;
        auto ts = probe::now();
        auto c = conn.get();
        if (ngtcp2_conn_get_expiry2(c) <= ts) ngtcp2_conn_handle_expiry(c, ts);
        uint8_t out[1350];
        ngtcp2_pkt_info info{};
        if (confirmed && !stream_opened && (!tx_buffer.empty())) {
            int64_t sid = -1;
            if (ngtcp2_conn_open_bidi_stream(c, &sid, nullptr) == 0 && sid == 0)
                stream_opened = true;
        }
        for (int i = 0; i < 4; ++i) {
            ngtcp2_ssize n = 0;
            if (confirmed && stream_opened && tx_offset < tx_buffer.size()) {
                ngtcp2_ssize written = -1;
                uint32_t wflags = tx_fin ? NGTCP2_WRITE_STREAM_FLAG_FIN : NGTCP2_WRITE_STREAM_FLAG_NONE;
                n = ngtcp2_conn_write_stream(c, nullptr, &info, out, sizeof(out), &written,
                    wflags, 0, reinterpret_cast<uint8_t const*>(tx_buffer.data() + tx_offset),
                    tx_buffer.size() - tx_offset, ts);
                if (written > 0) tx_offset += static_cast<std::size_t>(written);
            } else {
                n = ngtcp2_conn_write_pkt(c, nullptr, &info, out, sizeof(out), ts);
            }
            if (n <= 0) break;
            send(udp.handle, reinterpret_cast<char*>(out), static_cast<int>(n), 0);
            ngtcp2_conn_update_pkt_tx_time(c, ts);
        }
    }

    void recv_all() {
        if (closed) return;
        char packet[2048];
        for (;;) {
            int size = recv(udp.handle, packet, sizeof(packet), 0);
            if (size == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK) break;
            if (size <= 0) { closed = true; break; }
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
            if (rc != 0) {
                closed = true;
                break;
            }
        }
    }

    std::optional<proto::Message> pop_message(proto::Stage stage) {
        if (rx_buffer.empty()) return std::nullopt;
        std::string_view view(rx_buffer);
        auto ev = reader.consume(view, proto::Context{proto::Party::desktop, stage});
        if (ev.status == proto::Status::incomplete) return std::nullopt;
        probe::require(ev.status == proto::Status::delivered, "expected delivered server message");
        rx_buffer.erase(0, rx_buffer.size() - view.size());
        return ev.message;
    }
};

struct Rig {
    TestIdentity desktop;
    Socket sock;
    pair_ns::Window window;
    std::atomic<unsigned> changes{0};
    Quic service;

    Rig(bool ipv6 = false)
        : sock(loopback(ipv6), 0),
          service(*desktop.profile, window, "Studio-PC", [&] { ++changes; }) {
        probe::require(sock.port() != 0, "bind rig socket");
    }

    void open(pair_ns::Time now = pair_ns::Clock::now()) {
        auto unix_now = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        probe::require(window.open(now, unix_now, "127.0.0.1", sock.port(),
                                   desktop.profile->device_id()), "open window");
        service.set_pairing_open(true);
    }

    void pump_until(std::vector<PairClient*> clients, std::function<bool()> done,
                    std::chrono::milliseconds limit = 3000ms) {
        auto deadline = std::chrono::steady_clock::now() + limit;
        while (!done() && std::chrono::steady_clock::now() < deadline) {
            for (auto* c : clients) c->tick();
            service.pump(sock);
            for (auto* c : clients) c->recv_all();
            std::uint64_t expired = 0;
            if (window.tick(pair_ns::Clock::now(), &expired) && expired) {
                service.close_attempt(expired, pair_ns::close_timeout);
            }
            std::this_thread::sleep_for(1ms);
        }
    }
};

inline void test_window_state_machine() {
    pair_ns::Window w;
    auto t0 = pair_ns::Clock::now();
    proto::DeviceId id{};
    id[0] = 0xAB;
    id[31] = 0xCD;
    probe::require(!w.is_open(t0) && w.view(t0).phase == PairingPhase::closed, "starts closed");

    // Percent-encoding strips %scope and brackets, encodes colons.
    probe::require(pair_ns::percent_encode_host("192.168.1.10") == "192.168.1.10", "IPv4 encode");
    probe::require(pair_ns::percent_encode_host("fe80::1%12") == "fe80%3A%3A1", "IPv6 scope stripped");
    probe::require(pair_ns::percent_encode_host("[2001:db8::1]") == "2001%3Adb8%3A%3A1", "IPv6 brackets stripped");

    // Leading-zero PIN sampling format check.
    for (int i = 0; i < 64; ++i) {
        pair_ns::PinCode pin{};
        probe::require(pair_ns::random_pin(pin), "CSPRNG pin");
        for (char c : pin) probe::require(c >= '0' && c <= '9', "ASCII digit");
    }

    // Open & QR URI format.
    probe::require(w.open(t0, 2000000000, "2001:db8::1%7", 5480, id), "open");
    auto v = w.view(t0);
    probe::require(v.phase == PairingPhase::open && v.remaining_seconds == 300 && v.pin.size() == 6, "open view");
    probe::require(v.qr_uri.find("touchdroid://pair/v1?host=2001%3Adb8%3A%3A1&port=5480&id=") == 0, "QR URI prefix");
    probe::require(v.qr_uri.find("&expires=2000000300") != std::string::npos, "QR expiry");
    probe::require(v.qr.size > 29 && v.qr.dark.size() == static_cast<size_t>(v.qr.size) * v.qr.size, "QR matrix");
    // Quiet zone border must be completely white (0).
    for (int x = 0; x < v.qr.size; ++x) {
        probe::require(v.qr.dark[x] == 0 && v.qr.dark[(v.qr.size - 1) * v.qr.size + x] == 0, "white quiet zone");
    }

    // Rate limiting: 4 accepted, 5th rate-limited in 10s window.
    proto::DeviceId p1{1};
    std::uint64_t aid = 0;
    for (int i = 0; i < 4; ++i) {
        probe::require(w.begin_attempt(t0, "10.0.0.1", p1, aid) == pair_ns::BeginResult::accepted, "within rate");
        w.fail_attempt(t0, aid);
    }
    probe::require(w.view(t0).failures == 4, "four failures");
    probe::require(w.begin_attempt(t0, "10.0.0.1", p1, aid) == pair_ns::BeginResult::rate_limited, "rate limited");

    // 5th failure from another IP triggers 60-second cooldown and wipes credentials.
    probe::require(w.begin_attempt(t0, "10.0.0.2", p1, aid) == pair_ns::BeginResult::accepted, "different IP allowed");
    w.fail_attempt(t0, aid);
    auto cool = w.view(t0);
    probe::require(cool.phase == PairingPhase::cooldown && cool.cooldown_seconds == 60 &&
        cool.pin.empty() && cool.qr_uri.empty() && !w.qr_secret().has_value(), "cooldown wipes secrets");
    probe::require(!w.open(t0 + 30s, 2000000030, "127.0.0.1", 5480, id), "cannot reopen during cooldown");
    probe::require(w.tick(t0 + 60s), "cooldown ends at 60s");
    probe::require(w.open(t0 + 60s, 2000000060, "127.0.0.1", 5480, id), "reopen after cooldown");

    // Proof timeout (30s) counts as failure.
    probe::require(w.begin_attempt(t0 + 61s, "10.0.0.3", p1, aid) == pair_ns::BeginResult::accepted, "proof attempt");
    std::uint64_t expired = 0;
    probe::require(w.tick(t0 + 91s, &expired) && expired == aid && w.view(t0 + 91s).failures == 1, "proof timeout");

    // Approval timeout (60s) closes window.
    probe::require(w.begin_attempt(t0 + 92s, "10.0.0.4", p1, aid) == pair_ns::BeginResult::accepted, "approval attempt");
    probe::require(w.enter_approval(t0 + 93s, aid, "Phone", std::nullopt), "enter approval");
    probe::require(w.view(t0 + 93s).phase == PairingPhase::pending_approval &&
        w.view(t0 + 93s).pin.empty(), "secrets cleared during approval");
    probe::require(w.tick(t0 + 153s, &expired) && expired == aid &&
        w.view(t0 + 153s).phase == PairingPhase::closed, "approval timeout closes window");
}

inline void test_qr_ok(bool ipv6) {
    Rig rig(ipv6);
    rig.open();
    auto secret = *rig.window.qr_secret();
    auto wid = *rig.window.window_id();

    PairClient phone(rig.desktop.profile->device_id(), ipv6);
    phone.connect_to(rig.sock);
    proto::v1::PairStart start;
    start.set_name("Pixel 9 Test");
    start.set_method(1);
    phone.queue(start, proto::Stage::pair_start);

    std::optional<proto::Message> challenge;
    rig.pump_until({&phone}, [&] {
        challenge = phone.pop_message(proto::Stage::challenge);
        return challenge.has_value();
    });
    probe::require(challenge && std::holds_alternative<proto::v1::Challenge>(*challenge), "received Challenge");
    auto const& cw = std::get<proto::v1::Challenge>(*challenge).window();
    probe::require(cw.size() == 16 && std::memcmp(cw.data(), wid.data(), 16) == 0, "matching window");

    proto::v1::QrProof proof;
    proof.set_secret(secret.data(), secret.size());
    phone.queue(proof, proto::Stage::qr_proof);
    rig.pump_until({&phone}, [&] {
        return rig.window.view(pair_ns::Clock::now()).phase == PairingPhase::pending_approval;
    });
    auto pv = rig.window.view(pair_ns::Clock::now());
    probe::require(pv.pending && pv.pending->label == "Pixel 9 Test" &&
        pv.pending->id == phone.identity.pin && !pv.pending->existing_grants.has_value(), "pending peer view");

    // Local approval saves BEFORE sending Paired and consumes the window.
    auto aid = pv.pending->attempt_id;
    probe::require(rig.desktop.profile->save(pv.pending->id, {pv.pending->label, 23}), "save approved peer");
    probe::require(rig.service.send_paired(aid, "Studio-PC"), "send Paired");
    rig.window.consume(aid);
    probe::require(!rig.window.is_open(pair_ns::Clock::now()), "window consumed");

    std::optional<proto::Message> paired;
    rig.pump_until({&phone}, [&] {
        if (!paired) paired = phone.pop_message(proto::Stage::approval);
        return paired.has_value() && phone.closed;
    });
    probe::require(paired && std::holds_alternative<proto::v1::Paired>(*paired) &&
        std::get<proto::v1::Paired>(*paired).name() == "Studio-PC", "Paired received");
    probe::require(phone.closed && phone.app_close_set && phone.app_close_code == 0, "normal close 0");
    auto stored = rig.desktop.profile->find(phone.identity.pin);
    probe::require(stored && stored->grants == 23 && stored->label == "Pixel 9 Test", "peer persisted");

    probe::require(rig.desktop.profile->peers().size() == 1, "one enrolled peer");
}

inline void test_qr_wrong() {
    Rig rig;
    rig.open();
    PairClient phone(rig.desktop.profile->device_id());
    phone.connect_to(rig.sock);
    proto::v1::PairStart start;
    start.set_name("WrongQR");
    start.set_method(1);
    phone.queue(start, proto::Stage::pair_start);
    std::optional<proto::Message> ch;
    rig.pump_until({&phone}, [&] { ch = phone.pop_message(proto::Stage::challenge); return ch.has_value(); });
    probe::require(ch.has_value(), "challenge");
    uint8_t bad_secret[32]{};
    bad_secret[0] = 0x55;
    proto::v1::QrProof proof;
    proof.set_secret(bad_secret, sizeof(bad_secret));
    phone.queue(proof, proto::Stage::qr_proof);
    rig.pump_until({&phone}, [&] { return phone.closed; });
    probe::require(phone.closed && phone.app_close_set && phone.app_close_code == pair_ns::close_auth_failed,
        "wrong QR secret closed with code 2");
    probe::require(rig.window.view(pair_ns::Clock::now()).failures == 1, "failure counted");
    probe::require(rig.desktop.profile->peers().empty(), "not saved");
}

inline void test_qr_mismatch() {
    Rig rig;
    rig.open();
    probe::Pin wrong_desktop{};
    wrong_desktop[0] = 0xFF;
    PairClient phone(wrong_desktop);
    phone.connect_to(rig.sock);
    proto::v1::PairStart start;
    start.set_name("MismatchClient");
    start.set_method(1);
    phone.queue(start, proto::Stage::pair_start);
    rig.pump_until({&phone}, [&] { return phone.closed; });
    probe::require(!phone.confirmed && phone.tx_offset == 0 && rig.desktop.profile->peers().empty(),
        "no secret sent to mismatched desktop");
}

inline void test_qr_deny() {
    Rig rig;
    rig.open();
    auto secret = *rig.window.qr_secret();
    PairClient phone(rig.desktop.profile->device_id());
    phone.connect_to(rig.sock);
    proto::v1::PairStart start;
    start.set_name("DeniedPhone");
    start.set_method(1);
    phone.queue(start, proto::Stage::pair_start);
    std::optional<proto::Message> ch;
    rig.pump_until({&phone}, [&] { ch = phone.pop_message(proto::Stage::challenge); return ch.has_value(); });
    proto::v1::QrProof proof;
    proof.set_secret(secret.data(), secret.size());
    phone.queue(proof, proto::Stage::qr_proof);
    rig.pump_until({&phone}, [&] {
        return rig.window.view(pair_ns::Clock::now()).phase == PairingPhase::pending_approval;
    });
    auto aid = rig.window.view(pair_ns::Clock::now()).pending->attempt_id;
    rig.service.close_attempt(aid, pair_ns::close_auth_failed);
    rig.window.cancel_pending(aid);
    rig.pump_until({&phone}, [&] { return phone.closed; });
    probe::require(phone.closed && phone.app_close_set && phone.app_close_code == pair_ns::close_auth_failed,
        "denied closed with code 2");
    probe::require(!rig.window.is_open(pair_ns::Clock::now()) && rig.desktop.profile->peers().empty(),
        "window closed and peer not saved");
}

inline void test_qr_persist_failure() {
    Rig rig;
    rig.open();
    auto secret = *rig.window.qr_secret();
    PairClient phone(rig.desktop.profile->device_id());
    phone.connect_to(rig.sock);
    proto::v1::PairStart start;
    start.set_name("PersistFail");
    start.set_method(1);
    phone.queue(start, proto::Stage::pair_start);
    std::optional<proto::Message> ch;
    rig.pump_until({&phone}, [&] { ch = phone.pop_message(proto::Stage::challenge); return ch.has_value(); });
    proto::v1::QrProof proof;
    proof.set_secret(secret.data(), secret.size());
    phone.queue(proof, proto::Stage::qr_proof);
    rig.pump_until({&phone}, [&] {
        return rig.window.view(pair_ns::Clock::now()).phase == PairingPhase::pending_approval;
    });
    auto pv = rig.window.view(pair_ns::Clock::now());
    auto aid = pv.pending->attempt_id;

    // Deny file replacement on identity.tdp to force a persistence failure.
    HANDLE blocker = CreateFileW((rig.desktop.path / L"identity.tdp").c_str(), GENERIC_READ,
        FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    probe::require(blocker != INVALID_HANDLE_VALUE, "lock store");
    bool saved = rig.desktop.profile->save(pv.pending->id, {pv.pending->label, 31});
    CloseHandle(blocker);
    probe::require(!saved, "save must fail while locked");
    rig.service.close_attempt(aid, pair_ns::close_failure);
    rig.window.cancel_pending(aid);
    rig.pump_until({&phone}, [&] { return phone.closed; });
    probe::require(phone.closed && phone.app_close_set && phone.app_close_code == pair_ns::close_failure,
        "persistence failure closes with code 9");
    probe::require(phone.rx_buffer.empty() && rig.desktop.profile->peers().empty(), "Paired not sent");
}

inline void test_qr_busy() {
    Rig rig;
    rig.open();
    auto secret = *rig.window.qr_secret();
    PairClient p1(rig.desktop.profile->device_id());
    PairClient p2(rig.desktop.profile->device_id());
    p1.connect_to(rig.sock);
    p2.connect_to(rig.sock);
    proto::v1::PairStart s1, s2;
    s1.set_name("First"); s1.set_method(1);
    s2.set_name("Second"); s2.set_method(1);
    p1.queue(s1, proto::Stage::pair_start);
    std::optional<proto::Message> ch1;
    rig.pump_until({&p1}, [&] { ch1 = p1.pop_message(proto::Stage::challenge); return ch1.has_value(); });
    probe::require(ch1.has_value(), "first got challenge");

    p2.queue(s2, proto::Stage::pair_start);
    rig.pump_until({&p1, &p2}, [&] { return p2.closed; });
    probe::require(p2.closed && p2.app_close_set && p2.app_close_code == pair_ns::close_busy,
        "second gets busy code 3");

    proto::v1::QrProof proof;
    proof.set_secret(secret.data(), secret.size());
    p1.queue(proof, proto::Stage::qr_proof);
    rig.pump_until({&p1}, [&] {
        return rig.window.view(pair_ns::Clock::now()).phase == PairingPhase::pending_approval;
    });
    probe::require(rig.window.view(pair_ns::Clock::now()).pending->label == "First",
        "first attempt undisturbed");
}

inline void test_qr_repair() {
    Rig rig;
    PairClient phone(rig.desktop.profile->device_id());
    probe::require(rig.desktop.profile->save(phone.identity.pin, {"Existing", 3}), "seed limited peer");
    rig.open();
    auto secret = *rig.window.qr_secret();
    phone.connect_to(rig.sock);
    proto::v1::PairStart start;
    start.set_name("Existing Renamed");
    start.set_method(1);
    phone.queue(start, proto::Stage::pair_start);
    std::optional<proto::Message> ch;
    rig.pump_until({&phone}, [&] { ch = phone.pop_message(proto::Stage::challenge); return ch.has_value(); });
    proto::v1::QrProof proof;
    proof.set_secret(secret.data(), secret.size());
    phone.queue(proof, proto::Stage::qr_proof);
    rig.pump_until({&phone}, [&] {
        return rig.window.view(pair_ns::Clock::now()).phase == PairingPhase::pending_approval;
    });
    auto pv = rig.window.view(pair_ns::Clock::now());
    probe::require(pv.pending && pv.pending->existing_grants.has_value() &&
        *pv.pending->existing_grants == 3, "existing grants surfaced to prevent silent expansion");
}

inline void test_qr_cooldown() {
    Rig rig;
    rig.open();
    uint8_t bad_secret[32]{0x77};
    for (int i = 0; i < 4; ++i) {
        PairClient phone(rig.desktop.profile->device_id());
        phone.connect_to(rig.sock);
        proto::v1::PairStart start;
        start.set_name("Retry");
        start.set_method(1);
        phone.queue(start, proto::Stage::pair_start);
        std::optional<proto::Message> ch;
        rig.pump_until({&phone}, [&] { ch = phone.pop_message(proto::Stage::challenge); return ch.has_value(); });
        proto::v1::QrProof proof;
        proof.set_secret(bad_secret, sizeof(bad_secret));
        phone.queue(proof, proto::Stage::qr_proof);
        rig.pump_until({&phone}, [&] { return phone.closed; });
        probe::require(phone.closed && phone.app_close_set && phone.app_close_code == pair_ns::close_auth_failed,
            "first four failures return auth failed (code 2)");
    }
    // 5th rapid attempt from the same IPv4 source is rate-limited (code 3).
    {
        PairClient limited(rig.desktop.profile->device_id());
        limited.connect_to(rig.sock);
        proto::v1::PairStart start;
        start.set_name("RateLimited");
        start.set_method(1);
        limited.queue(start, proto::Stage::pair_start);
        rig.pump_until({&limited}, [&] { return limited.closed; });
        probe::require(limited.closed && limited.app_close_set && limited.app_close_code == pair_ns::close_busy,
            "5th rapid attempt from same source is rate-limited (code 3)");
    }
    // 5th global failure from a different source IP (::1) triggers 60s cooldown (code 10).
    Socket sock6(loopback(true), 0);
    probe::require(sock6.port() != 0, "bind IPv6 socket for distinct source");
    {
        PairClient phone6(rig.desktop.profile->device_id(), true);
        phone6.connect_to(sock6);
        proto::v1::PairStart start;
        start.set_name("FifthFailure");
        start.set_method(1);
        phone6.queue(start, proto::Stage::pair_start);
        auto deadline = std::chrono::steady_clock::now() + 3000ms;
        std::optional<proto::Message> ch;
        while (!ch && std::chrono::steady_clock::now() < deadline) {
            phone6.tick();
            rig.service.pump(sock6);
            phone6.recv_all();
            ch = phone6.pop_message(proto::Stage::challenge);
            std::this_thread::sleep_for(1ms);
        }
        probe::require(ch.has_value(), "distinct source got challenge");
        proto::v1::QrProof proof;
        proof.set_secret(bad_secret, sizeof(bad_secret));
        phone6.queue(proof, proto::Stage::qr_proof);
        deadline = std::chrono::steady_clock::now() + 3000ms;
        while (!phone6.closed && std::chrono::steady_clock::now() < deadline) {
            phone6.tick();
            rig.service.pump(sock6);
            phone6.recv_all();
            std::this_thread::sleep_for(1ms);
        }
        probe::require(phone6.closed && phone6.app_close_set && phone6.app_close_code == pair_ns::close_cooldown,
            "5th global failure triggers cooldown (code 10)");
    }
    probe::require(rig.window.view(pair_ns::Clock::now()).phase == PairingPhase::cooldown, "cooldown active");
    probe::require(rig.desktop.profile->peers().empty(), "no peer saved");
}

inline void test_qr_bad_stream() {
    Rig rig;
    rig.open();
    PairClient phone(rig.desktop.profile->device_id());
    phone.connect_to(rig.sock);
    proto::v1::PairStart start;
    start.set_name("BadMsg");
    start.set_method(1);
    phone.queue(start, proto::Stage::pair_start);
    std::optional<proto::Message> ch;
    rig.pump_until({&phone}, [&] { ch = phone.pop_message(proto::Stage::challenge); return ch.has_value(); });
    // Send a session Stop message on a pairing connection -> must close with code 6.
    proto::v1::Stop stop_msg;
    stop_msg.set_reason(0);
    auto pkt = proto::encode(stop_msg, proto::Context{proto::Party::android, proto::Stage::active});
    probe::require(pkt.has_value(), "encode Stop");
    phone.queue_raw(pkt->bytes);
    rig.pump_until({&phone}, [&] { return phone.closed; });
    probe::require(phone.closed && phone.app_close_set && phone.app_close_code == pair_ns::close_malformed,
        "Stop on pairing closed with code 6");
    probe::require(rig.desktop.profile->peers().empty(), "no peer saved");
}

inline void test_pin_flow(bool wrong_pin) {
    Rig rig;
    rig.open();
    auto wid = *rig.window.window_id();
    auto pin_arr = *rig.window.pin_code();
    if (wrong_pin) pin_arr[5] = (pin_arr[5] == '0') ? '1' : '0';

    PairClient phone(rig.desktop.profile->device_id());
    phone.connect_to(rig.sock);
    proto::v1::PairStart start;
    start.set_name("PIN Phone");
    start.set_method(2);
    phone.queue(start, proto::Stage::pair_start);
    std::optional<proto::Message> ch;
    rig.pump_until({&phone}, [&] { ch = phone.pop_message(proto::Stage::challenge); return ch.has_value(); });
    probe::require(ch && std::holds_alternative<proto::v1::Challenge>(*ch), "Challenge received");

    auto desktop_id = rig.desktop.profile->device_id();
    uint8_t share_a[65]{};
    TdPinPhone* p_handle = nullptr;
    TdPinPhone* p_confirm = nullptr;
    probe::require(td_pin_phone_start(
        reinterpret_cast<uint8_t const*>(pin_arr.data()), wid.data(),
        phone.identity.pin.data(), desktop_id.data(), share_a, &p_handle) == 0, "phone SPAKE2 start");
    proto::v1::PinShareA msg_a;
    msg_a.set_p_a(share_a, sizeof(share_a));
    phone.queue(msg_a, proto::Stage::share_a);

    std::optional<proto::Message> msg_b;
    rig.pump_until({&phone}, [&] { msg_b = phone.pop_message(proto::Stage::share_b); return msg_b.has_value(); });
    probe::require(msg_b && std::holds_alternative<proto::v1::PinShareB>(*msg_b), "PinShareB received");
    auto const& pb = std::get<proto::v1::PinShareB>(*msg_b).p_b();
    probe::require(pb.size() == 65 && static_cast<uint8_t>(pb[0]) == 0x04, "valid uncompressed PinShareB");

    uint8_t confirm_a[32]{};
    probe::require(td_pin_phone_finish(&p_handle,
        reinterpret_cast<uint8_t const*>(pb.data()), confirm_a, &p_confirm) == 0, "phone SPAKE2 finish");
    proto::v1::PinConfirmA msg_ca;
    msg_ca.set_c_a(confirm_a, sizeof(confirm_a));
    phone.queue(msg_ca, proto::Stage::confirm_a);

    if (wrong_pin) {
        rig.pump_until({&phone}, [&] { return phone.closed; });
        td_pin_phone_free(p_confirm);
        probe::require(phone.closed && phone.app_close_set && phone.app_close_code == pair_ns::close_auth_failed,
            "wrong PIN rejected with code 2");
        probe::require(phone.rx_buffer.empty() && rig.desktop.profile->peers().empty(),
            "no PinConfirmB and not saved");
        return;
    }

    std::optional<proto::Message> msg_cb;
    rig.pump_until({&phone}, [&] {
        if (!msg_cb) msg_cb = phone.pop_message(proto::Stage::confirm_b);
        return msg_cb.has_value() &&
            rig.window.view(pair_ns::Clock::now()).phase == PairingPhase::pending_approval;
    });
    probe::require(msg_cb && std::holds_alternative<proto::v1::PinConfirmB>(*msg_cb), "PinConfirmB received");
    auto const& cb = std::get<proto::v1::PinConfirmB>(*msg_cb).c_b();
    probe::require(td_pin_phone_verify(&p_confirm, reinterpret_cast<uint8_t const*>(cb.data())) == 0,
        "phone verified desktop confirmation");

    auto pv = rig.window.view(pair_ns::Clock::now());
    probe::require(pv.pending && pv.pending->label == "PIN Phone", "pending PIN peer");
    auto aid = pv.pending->attempt_id;
    probe::require(rig.desktop.profile->save(pv.pending->id, {pv.pending->label, 31}), "save PIN peer");
    probe::require(rig.service.send_paired(aid, "Studio-PC"), "send Paired");
    rig.window.consume(aid);

    std::optional<proto::Message> paired;
    rig.pump_until({&phone}, [&] {
        if (!paired) paired = phone.pop_message(proto::Stage::approval);
        return paired.has_value() && phone.closed;
    });
    probe::require(paired && std::holds_alternative<proto::v1::Paired>(*paired), "Paired received");
    probe::require(phone.closed && phone.app_close_set && phone.app_close_code == 0, "normal close 0");
    probe::require(rig.desktop.profile->find(phone.identity.pin).has_value(), "PIN peer persisted");
}

} // namespace pairing_test_detail

struct PairingTest {
    static void run(std::string_view test) {
        using namespace pairing_test_detail;
        if (test == "pair-window") test_window_state_machine();
        else if (test == "pair-qr-ok") { test_qr_ok(false); test_qr_ok(true); }
        else if (test == "pair-qr-wrong") test_qr_wrong();
        else if (test == "pair-qr-mismatch") test_qr_mismatch();
        else if (test == "pair-qr-deny") test_qr_deny();
        else if (test == "pair-qr-persist") test_qr_persist_failure();
        else if (test == "pair-qr-busy") test_qr_busy();
        else if (test == "pair-qr-repair") test_qr_repair();
        else if (test == "pair-qr-cooldown") test_qr_cooldown();
        else if (test == "pair-qr-bad-stream") test_qr_bad_stream();
        else if (test == "pair-pin-ok") test_pin_flow(false);
        else if (test == "pair-pin-wrong") test_pin_flow(true);
        else throw std::runtime_error("unknown pairing test");
    }
};
} // namespace touchdroid::windows::network
