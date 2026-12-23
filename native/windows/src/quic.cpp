#include "listener_internal.hpp"

#include <touchdroid/codec.hpp>
#include <touchdroid/pin.h>

#include <ngtcp2/ngtcp2_crypto.h>
#include <ngtcp2/ngtcp2_crypto_boringssl.h>
#include <openssl/bn.h>
#include <openssl/ecdsa.h>
#include <openssl/evp.h>
#include <openssl/pool.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace touchdroid::windows::network {
namespace {
using namespace std::chrono;
using namespace std::literals;
namespace proto = touchdroid::protocol;
using Time = ngtcp2_tstamp;

Time now_ns() { return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count(); }

void require(bool ok) {
    if (!ok) throw std::runtime_error("QUIC setup failed");
}

bool same_peer(sockaddr_storage const& a, sockaddr_storage const& b) {
    if (a.ss_family != b.ss_family) return false;
    if (a.ss_family == AF_INET) {
        auto& x = reinterpret_cast<sockaddr_in const&>(a);
        auto& y = reinterpret_cast<sockaddr_in const&>(b);
        return x.sin_addr.s_addr == y.sin_addr.s_addr && x.sin_port == y.sin_port;
    }
    auto& x = reinterpret_cast<sockaddr_in6 const&>(a);
    auto& y = reinterpret_cast<sockaddr_in6 const&>(b);
    return x.sin6_port == y.sin6_port && x.sin6_scope_id == y.sin6_scope_id &&
        IN6_ADDR_EQUAL(&x.sin6_addr, &y.sin6_addr);
}

std::string source_key(sockaddr_storage const& addr) {
    char buf[INET6_ADDRSTRLEN]{};
    if (addr.ss_family == AF_INET) {
        auto& x = reinterpret_cast<sockaddr_in const&>(addr);
        if (InetNtopA(AF_INET, &x.sin_addr, buf, sizeof(buf))) return buf;
    } else if (addr.ss_family == AF_INET6) {
        auto& x = reinterpret_cast<sockaddr_in6 const&>(addr);
        if (InetNtopA(AF_INET6, &x.sin6_addr, buf, sizeof(buf))) return buf;
    }
    return "unknown";
}

struct AlpnState {
    bool allow_pairing{};
    pairing::Window* window{};
};

int select_protocol(SSL*, const uint8_t** out, uint8_t* length,
                    const uint8_t* list, unsigned size, void* context) {
    if (size < 2 || list[0] != size - 1) return SSL_TLSEXT_ERR_ALERT_FATAL;
    auto& state = *static_cast<AlpnState*>(context);
    std::string_view offer(reinterpret_cast<char const*>(list + 1), list[0]);
    bool pairing_allowed = state.allow_pairing ||
        (state.window && state.window->is_open(steady_clock::now()));
    if (offer != "tdp/1"sv && !(offer == "tdp-pair/1"sv && pairing_allowed))
        return SSL_TLSEXT_ERR_ALERT_FATAL;
    *out = list + 1;
    *length = list[0];
    return SSL_TLSEXT_ERR_OK;
}

std::string_view selected_alpn(SSL* tls) {
    uint8_t const* value{};
    unsigned size{};
    SSL_get0_alpn_selected(tls, &value, &size);
    return size ? std::string_view(reinterpret_cast<char const*>(value), size) : std::string_view{};
}

struct Peer {
    Socket& socket;
    sockaddr_storage address;
    Profile& profile;
    pairing::Window* window{};
    std::function<void()> pairing_changed;
    ngtcp2_crypto_conn_ref ref{};
    ngtcp2_path path{};
    bssl::UniquePtr<SSL> tls;
    std::unique_ptr<ngtcp2_conn, decltype(&ngtcp2_conn_del)> conn{nullptr, ngtcp2_conn_del};
    Time created{now_ns()};
    bool handshake_done{};
    bool is_pairing{};
    bool peer_verified{};
    Profile::Id peer_id{};

    // Enrollment state (used only when window != nullptr && is_pairing).
    proto::StreamReader reader{0};
    proto::Stage stage{proto::Stage::pair_start};
    std::uint64_t attempt_id{};
    std::string peer_label;
    TdPinDesktop* pin_handle{};
    std::string tx_buffer;
    std::size_t tx_offset{};
    std::uint64_t tx_acked{};
    bool tx_fin{};
    Time paired_written_at{};
    bool paired_sent{};
    bool attempt_retired{};
    std::optional<std::uint64_t> pending_close;

    static Peer& from(SSL* ssl) {
        auto ref = static_cast<ngtcp2_crypto_conn_ref*>(SSL_get_app_data(ssl));
        return *static_cast<Peer*>(ref->user_data);
    }

    static ssl_private_key_result_t sign(SSL* ssl, uint8_t* out, size_t* length, size_t capacity,
            uint16_t algorithm, uint8_t const* data, size_t size) noexcept {
        try {
            if (algorithm != SSL_SIGN_ECDSA_SECP256R1_SHA256 || selected_alpn(ssl).empty())
                return ssl_private_key_failure;
            Profile::Id digest{};
            SHA256(data, size, digest.data());
            auto raw = from(ssl).profile.sign_digest(digest);
            bssl::UniquePtr<ECDSA_SIG> sig(ECDSA_SIG_new());
            bssl::UniquePtr<BIGNUM> r(BN_bin2bn(raw.data(), 32, nullptr));
            bssl::UniquePtr<BIGNUM> s(BN_bin2bn(raw.data() + 32, 32, nullptr));
            if (!sig || !r || !s || !ECDSA_SIG_set0(sig.get(), r.get(), s.get()))
                return ssl_private_key_failure;
            r.release();
            s.release();
            int n = i2d_ECDSA_SIG(sig.get(), nullptr);
            if (n <= 0 || static_cast<size_t>(n) > capacity || i2d_ECDSA_SIG(sig.get(), &out) != n)
                return ssl_private_key_failure;
            *length = n;
            return ssl_private_key_success;
        } catch (...) { return ssl_private_key_failure; }
    }

    static ssl_verify_result_t verify(SSL* ssl, uint8_t* alert) noexcept {
        *alert = SSL_AD_BAD_CERTIFICATE;
        try {
            auto chain = SSL_get0_peer_certificates(ssl);
            if (!chain || !sk_CRYPTO_BUFFER_num(chain)) return ssl_verify_invalid;
            auto encoded = sk_CRYPTO_BUFFER_value(chain, 0);
            auto der = CRYPTO_BUFFER_data(encoded);
            auto length = CRYPTO_BUFFER_len(encoded);
            if (!length || length > 16384) return ssl_verify_invalid;
            auto cursor = der;
            bssl::UniquePtr<X509> cert(d2i_X509(nullptr, &cursor, static_cast<long>(length)));
            if (!cert || cursor != der + length ||
                X509_cmp_current_time(X509_get0_notBefore(cert.get())) >= 0 ||
                X509_cmp_current_time(X509_get0_notAfter(cert.get())) <= 0 ||
                X509_get_signature_nid(cert.get()) != NID_ecdsa_with_SHA256 ||
                X509_get_ext_by_NID(cert.get(), NID_key_usage, -1) < 0 ||
                !(X509_get_key_usage(cert.get()) & X509v3_KU_DIGITAL_SIGNATURE))
                return ssl_verify_invalid;
            auto key = X509_get0_pubkey(cert.get());
            auto ec = key ? EVP_PKEY_get0_EC_KEY(key) : nullptr;
            if (!ec || EC_GROUP_get_curve_name(EC_KEY_get0_group(ec)) != NID_X9_62_prime256v1 ||
                X509_verify(cert.get(), key) != 1)
                return ssl_verify_invalid;

            uint8_t spki[128];
            auto pos = spki;
            auto info = X509_get_X509_PUBKEY(cert.get());
            int n = i2d_X509_PUBKEY(info, nullptr);
            if (n <= 0 || n > static_cast<int>(sizeof(spki)) || i2d_X509_PUBKEY(info, &pos) != n)
                return ssl_verify_invalid;
            Profile::Id pin{};
            SHA256(spki, n, pin.data());

            auto& peer = from(ssl);
            peer.peer_id = pin;
            peer.peer_verified = true;

            auto alpn = selected_alpn(ssl);
            // A provisional pairing leaf cannot reach the pinned control ALPN.
            if (alpn == "tdp-pair/1"sv) {
                peer.is_pairing = true;
                return ssl_verify_ok;
            }
            if (alpn != "tdp/1"sv) return ssl_verify_invalid;
            peer.is_pairing = false;
            return peer.profile.find(pin) ? ssl_verify_ok : ssl_verify_invalid;
        } catch (...) { return ssl_verify_invalid; }
    }

    void request_close(std::uint64_t code) {
        if (!pending_close) pending_close = code;
    }

    void fail_and_close(std::uint64_t default_code) {
        auto code = default_code;
        if (window && attempt_id != 0 && !attempt_retired && !paired_sent) {
            attempt_retired = true;
            auto t = steady_clock::now();
            window->fail_attempt(t, attempt_id);
            if (window->view(t).phase == PairingPhase::cooldown) {
                code = pairing::close_cooldown;
            }
            if (pairing_changed) pairing_changed();
        }
        td_pin_desktop_free(pin_handle);
        pin_handle = nullptr;
        request_close(code);
    }

    bool queue_message(proto::Message const& msg, proto::Stage encode_stage, bool fin = false) {
        proto::Context ctx{proto::Party::desktop, encode_stage};
        auto packet = proto::encode(msg, ctx);
        if (!packet || packet->channel != proto::Channel::control) return false;
        tx_buffer.append(packet->bytes);
        if (fin) tx_fin = true;
        return true;
    }

    void handle_pairing_message(proto::Message const& msg) {
        auto t = steady_clock::now();
        if (!window) { request_close(pairing::close_auth_failed); return; }
        if (window->tick(t)) {
            if (pairing_changed) pairing_changed();
        }

        if (auto const* start = std::get_if<proto::v1::PairStart>(&msg)) {
            if (stage != proto::Stage::pair_start) {
                fail_and_close(pairing::close_malformed);
                return;
            }
            if (start->method() != 1u && start->method() != 2u) {
                fail_and_close(pairing::close_malformed);
                return;
            }
            std::uint64_t id = 0;
            auto res = window->begin_attempt(t, source_key(address), peer_id, id);
            if (res == pairing::BeginResult::cooldown) {
                request_close(pairing::close_cooldown);
                return;
            }
            if (res == pairing::BeginResult::closed) {
                request_close(pairing::close_auth_failed);
                return;
            }
            if (res == pairing::BeginResult::busy || res == pairing::BeginResult::rate_limited) {
                request_close(pairing::close_busy);
                return;
            }
            attempt_id = id;
            peer_label = start->name();
            auto wid = window->window_id();
            if (!wid) { fail_and_close(pairing::close_auth_failed); return; }
            proto::v1::Challenge challenge;
            challenge.set_window(wid->data(), wid->size());
            if (!queue_message(challenge, proto::Stage::challenge)) {
                fail_and_close(pairing::close_failure);
                return;
            }
            stage = (start->method() == 1u) ? proto::Stage::qr_proof : proto::Stage::share_a;
            if (pairing_changed) pairing_changed();
            return;
        }

        if (auto const* qr = std::get_if<proto::v1::QrProof>(&msg)) {
            if (stage != proto::Stage::qr_proof || attempt_id == 0) {
                fail_and_close(pairing::close_malformed);
                return;
            }
            auto secret = window->qr_secret();
            if (!secret || qr->secret().size() != secret->size() ||
                !pairing::constant_time_equal(
                    reinterpret_cast<uint8_t const*>(qr->secret().data()),
                    secret->data(), secret->size())) {
                fail_and_close(pairing::close_auth_failed);
                return;
            }
            auto existing = profile.find(peer_id);
            std::optional<unsigned> existing_grants = existing ? std::optional<unsigned>(existing->grants) : std::nullopt;
            if (!window->enter_approval(t, attempt_id, peer_label, existing_grants)) {
                fail_and_close(pairing::close_auth_failed);
                return;
            }
            stage = proto::Stage::approval;
            if (pairing_changed) pairing_changed();
            return;
        }

        if (auto const* share_a = std::get_if<proto::v1::PinShareA>(&msg)) {
            if (stage != proto::Stage::share_a || attempt_id == 0) {
                fail_and_close(pairing::close_malformed);
                return;
            }
            auto const& pa = share_a->p_a();
            if (pa.size() != 65 || static_cast<uint8_t>(pa[0]) != 0x04) {
                fail_and_close(pairing::close_auth_failed);
                return;
            }
            auto pin = window->pin_code();
            auto wid = window->window_id();
            if (!pin || !wid) {
                fail_and_close(pairing::close_auth_failed);
                return;
            }
            auto desktop_id = profile.device_id();
            uint8_t share_b[65]{};
            auto rc = td_pin_desktop_exchange(
                reinterpret_cast<uint8_t const*>(pin->data()),
                wid->data(),
                peer_id.data(),
                desktop_id.data(),
                reinterpret_cast<uint8_t const*>(pa.data()),
                share_b,
                &pin_handle);
            if (rc != 0) {
                fail_and_close(pairing::close_auth_failed);
                return;
            }
            proto::v1::PinShareB reply;
            reply.set_p_b(share_b, sizeof(share_b));
            if (!queue_message(reply, proto::Stage::share_b)) {
                fail_and_close(pairing::close_failure);
                return;
            }
            stage = proto::Stage::confirm_a;
            return;
        }

        if (auto const* confirm_a = std::get_if<proto::v1::PinConfirmA>(&msg)) {
            if (stage != proto::Stage::confirm_a || attempt_id == 0 || !pin_handle) {
                fail_and_close(pairing::close_malformed);
                return;
            }
            auto const& ca = confirm_a->c_a();
            if (ca.size() != 32) {
                fail_and_close(pairing::close_auth_failed);
                return;
            }
            uint8_t confirm_b[32]{};
            auto rc = td_pin_desktop_verify(
                &pin_handle,
                reinterpret_cast<uint8_t const*>(ca.data()),
                confirm_b);
            if (rc != 0) {
                fail_and_close(pairing::close_auth_failed);
                return;
            }
            proto::v1::PinConfirmB reply;
            reply.set_c_b(confirm_b, sizeof(confirm_b));
            if (!queue_message(reply, proto::Stage::confirm_b)) {
                fail_and_close(pairing::close_failure);
                return;
            }
            auto existing = profile.find(peer_id);
            std::optional<unsigned> existing_grants = existing ? std::optional<unsigned>(existing->grants) : std::nullopt;
            if (!window->enter_approval(t, attempt_id, peer_label, existing_grants)) {
                fail_and_close(pairing::close_auth_failed);
                return;
            }
            stage = proto::Stage::approval;
            if (pairing_changed) pairing_changed();
            return;
        }

        // Any other message kind is invalid on pairing connections.
        fail_and_close(pairing::close_malformed);
    }

    static int on_recv_stream_data(ngtcp2_conn*, uint32_t flags, int64_t stream_id,
                                   uint64_t, uint8_t const* data, size_t size,
                                   void* user_data, void*) {
        auto& peer = *static_cast<Peer*>(user_data);
        if (peer.pending_close) return 0;
        if (!peer.window || !peer.is_pairing || stream_id != 0) {
            peer.fail_and_close(pairing::close_malformed);
            return 0;
        }
        if (peer.stage == proto::Stage::closed) {
            // No further traffic is permitted after Paired.
            if (size > 0) peer.request_close(pairing::close_malformed);
            return 0;
        }
        std::string_view input(reinterpret_cast<char const*>(data), size);
        while (!input.empty() && !peer.pending_close && peer.stage != proto::Stage::closed) {
            proto::Context ctx{proto::Party::android, peer.stage};
            auto event = peer.reader.consume(input, ctx);
            if (event.status == proto::Status::incomplete) break;
            if (event.status == proto::Status::close) {
                peer.fail_and_close(pairing::close_malformed);
                return 0;
            }
            if (event.status == proto::Status::delivered) {
                peer.handle_pairing_message(event.message);
            }
        }
        if (!peer.pending_close && (flags & NGTCP2_STREAM_DATA_FLAG_FIN)) {
            if (!peer.paired_sent) {
                auto event = peer.reader.unexpected_end();
                if (event.status == proto::Status::close) {
                    peer.fail_and_close(pairing::close_malformed);
                }
            }
        }
        return 0;
    }

    static int on_acked_stream_data(ngtcp2_conn*, int64_t stream_id, uint64_t offset,
                                    uint64_t datalen, void* user_data, void*) {
        auto& peer = *static_cast<Peer*>(user_data);
        if (stream_id == 0) {
            peer.tx_acked = (std::max)(peer.tx_acked, offset + datalen);
        }
        return 0;
    }

    static int on_stream_close(ngtcp2_conn*, uint32_t, int64_t stream_id,
                               uint64_t, void* user_data, void*) {
        auto& peer = *static_cast<Peer*>(user_data);
        if (!peer.pending_close && stream_id == 0 && peer.is_pairing && !peer.paired_sent) {
            peer.fail_and_close(pairing::close_auth_failed);
        }
        return 0;
    }

    static int on_recv_datagram(ngtcp2_conn*, uint32_t, uint8_t const*, size_t,
                                void* user_data) {
        auto& peer = *static_cast<Peer*>(user_data);
        if (peer.is_pairing) {
            peer.fail_and_close(pairing::close_malformed);
        }
        return 0;
    }

    Peer(Socket& endpoint, sockaddr_storage source, Profile& identity,
         pairing::Window* pairing_window, std::function<void()> on_pairing_changed,
         SSL_CTX* ctx, ngtcp2_pkt_hd const& hd)
        : socket(endpoint), address(source), profile(identity), window(pairing_window),
          pairing_changed(std::move(on_pairing_changed)), tls(SSL_new(ctx)) {
        require(tls != nullptr);
        ref = {[](ngtcp2_crypto_conn_ref* r) {
            return static_cast<Peer*>(r->user_data)->conn.get();
        }, this};
        SSL_set_app_data(tls.get(), &ref);
        SSL_set_accept_state(tls.get());
        path = { {socket.local.ptr(), static_cast<ngtcp2_socklen>(socket.local.length())},
                 {reinterpret_cast<sockaddr*>(&address), static_cast<ngtcp2_socklen>(socket.local.length())}, nullptr };
        ngtcp2_callbacks cb{};
        cb.recv_client_initial = ngtcp2_crypto_recv_client_initial_cb;
        cb.recv_crypto_data = ngtcp2_crypto_recv_crypto_data_cb;
        cb.encrypt = ngtcp2_crypto_encrypt_cb;
        cb.decrypt = ngtcp2_crypto_decrypt_cb;
        cb.hp_mask = ngtcp2_crypto_hp_mask_cb;
        cb.update_key = ngtcp2_crypto_update_key_cb;
        cb.delete_crypto_aead_ctx = ngtcp2_crypto_delete_crypto_aead_ctx_cb;
        cb.delete_crypto_cipher_ctx = ngtcp2_crypto_delete_crypto_cipher_ctx_cb;
        cb.version_negotiation = ngtcp2_crypto_version_negotiation_cb;
        cb.get_path_challenge_data2 = ngtcp2_crypto_get_path_challenge_data2_cb;
        cb.rand = [](uint8_t* p, size_t n, ngtcp2_rand_ctx const*) { RAND_bytes(p, n); };
        cb.get_new_connection_id2 = [](ngtcp2_conn*, ngtcp2_cid* id,
                ngtcp2_stateless_reset_token* token, size_t n, void*) {
            id->datalen = n;
            return RAND_bytes(id->data, n) && RAND_bytes(token->data, sizeof(token->data))
                ? 0 : NGTCP2_ERR_CALLBACK_FAILURE;
        };
        if (window) {
            cb.recv_stream_data = on_recv_stream_data;
            cb.acked_stream_data_offset = on_acked_stream_data;
            cb.stream_close = on_stream_close;
            cb.recv_datagram = on_recv_datagram;
        }
        ngtcp2_cid cid{};
        cid.datalen = 12;
        require(RAND_bytes(cid.data, cid.datalen) == 1);
        ngtcp2_settings settings;
        ngtcp2_settings_default(&settings);
        settings.initial_ts = created;
        settings.handshake_timeout = 5 * NGTCP2_SECONDS;
        ngtcp2_transport_params params;
        ngtcp2_transport_params_default(&params);
        params.original_dcid = hd.dcid;
        params.original_dcid_present = 1;
        params.disable_active_migration = 1;
        params.max_datagram_frame_size = 260;
        params.max_idle_timeout = 12 * NGTCP2_SECONDS;
        if (window) {
            // Only bidirectional stream 0 is permitted during pairing.
            // Unidirectional stream 2 and stream 4 remain disabled until Phase 08.
            params.initial_max_data = 8192;
            params.initial_max_stream_data_bidi_local = 4096;
            params.initial_max_stream_data_bidi_remote = 4096;
            params.initial_max_streams_bidi = 1;
            params.initial_max_streams_uni = 0;
            params.initial_max_stream_data_uni = 0;
        }
        ngtcp2_conn* result{};
        require(ngtcp2_conn_server_new(&result, &hd.scid, &cid, &path, NGTCP2_PROTO_VER_V1,
            &cb, &settings, &params, nullptr, this) == 0);
        conn.reset(result);
        ngtcp2_conn_set_tls_native_handle(result, tls.get());
    }

    ~Peer() {
        td_pin_desktop_free(pin_handle);
        pin_handle = nullptr;
        if (window && attempt_id != 0 && !attempt_retired && !paired_sent) {
            window->fail_attempt(steady_clock::now(), attempt_id);
        }
    }

    bool process(uint8_t const* data = nullptr, size_t length = 0) {
        auto c = conn.get();
        auto time = now_ns();
        if (!handshake_done && time - created >= 5 * NGTCP2_SECONDS) return false;
        ngtcp2_pkt_info info{};
        if (data && ngtcp2_conn_read_pkt(c, &path, &info, data, length, time) != 0) return false;
        if (ngtcp2_conn_get_expiry2(c) <= time && ngtcp2_conn_handle_expiry(c, time) != 0) return false;

        uint8_t out[1350];
        if (pending_close) {
            ngtcp2_ccerr error;
            ngtcp2_ccerr_default(&error);
            ngtcp2_ccerr_set_application_error(&error, *pending_close, nullptr, 0);
            auto n = ngtcp2_conn_write_connection_close(c, nullptr, &info, out, sizeof(out), &error, time);
            if (n > 0) socket.send(address, out, static_cast<int>(n));
            return false;
        }

        if (handshake_done && (!window || !is_pairing)) {
            // Legacy preview or tdp/1 control connection before Phase 08 admission.
            ngtcp2_ccerr error;
            ngtcp2_ccerr_default(&error);
            ngtcp2_ccerr_set_application_error(&error, pairing::close_auth_failed, nullptr, 0);
            auto n = ngtcp2_conn_write_connection_close(c, nullptr, &info, out, sizeof(out), &error, time);
            if (n > 0) socket.send(address, out, static_cast<int>(n));
            return false;
        }

        // Write pending stream 0 frames and control packets.
        for (int i = 0; i < 6; ++i) {
            ngtcp2_ssize n = 0;
            if (handshake_done && tx_offset < tx_buffer.size()) {
                ngtcp2_ssize written = -1;
                uint32_t wflags = tx_fin ? NGTCP2_WRITE_STREAM_FLAG_FIN : NGTCP2_WRITE_STREAM_FLAG_NONE;
                n = ngtcp2_conn_write_stream(
                    c, nullptr, &info, out, sizeof(out), &written, wflags, 0,
                    reinterpret_cast<uint8_t const*>(tx_buffer.data() + tx_offset),
                    tx_buffer.size() - tx_offset, time);
                if (n < 0) return false;
                if (written > 0) {
                    tx_offset += static_cast<std::size_t>(written);
                    if (paired_sent && tx_offset == tx_buffer.size() && paired_written_at == 0) {
                        paired_written_at = time;
                    }
                }
            } else {
                n = ngtcp2_conn_write_pkt(c, nullptr, &info, out, sizeof(out), time);
                if (n < 0) return false;
            }
            if (!n) break;
            socket.send(address, out, static_cast<int>(n));
            ngtcp2_conn_update_pkt_tx_time(c, time);
        }

        handshake_done = ngtcp2_conn_get_handshake_completed2(c) != 0;

        // Close gracefully with code 0 once Paired has been ACKed (or after 300ms grace).
        if (paired_sent && tx_offset == tx_buffer.size()) {
            if (tx_acked >= tx_buffer.size() ||
                (paired_written_at != 0 && time - paired_written_at >= 300 * NGTCP2_MILLISECONDS)) {
                ngtcp2_ccerr error;
                ngtcp2_ccerr_default(&error);
                ngtcp2_ccerr_set_application_error(&error, pairing::close_normal, nullptr, 0);
                auto n = ngtcp2_conn_write_connection_close(c, nullptr, &info, out, sizeof(out), &error, time);
                if (n > 0) socket.send(address, out, static_cast<int>(n));
                return false;
            }
        }
        return true;
    }
};
} // namespace

struct Quic::Engine {
    Profile& profile;
    AlpnState alpn{};
    std::string desktop_name;
    std::function<void()> pairing_changed;
    bssl::UniquePtr<SSL_CTX> ctx{SSL_CTX_new(TLS_method())};
    std::vector<std::unique_ptr<Peer>> peers;
    Time interval{};
    unsigned attempts{};

    Engine(Profile& identity, bool open, pairing::Window* window,
           std::string name, std::function<void()> on_change)
        : profile(identity), alpn{open, window}, desktop_name(std::move(name)),
          pairing_changed(std::move(on_change)) {
        auto context = ctx.get();
        require(context && ngtcp2_crypto_boringssl_configure_server_context(context) == 0);
        SSL_CTX_set_session_cache_mode(context, SSL_SESS_CACHE_OFF);
        SSL_CTX_set_options(context, SSL_OP_NO_TICKET);
        SSL_CTX_set_early_data_enabled(context, 0);
        require(SSL_CTX_set_num_tickets(context, 0) == 1);
        SSL_CTX_set_alpn_select_cb(context, select_protocol, &alpn);
        SSL_CTX_set_custom_verify(context, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, Peer::verify);
        static SSL_PRIVATE_KEY_METHOD const signer{Peer::sign, nullptr, nullptr};
        auto& der = identity.certificate();
        auto cursor = der.data();
        bssl::UniquePtr<X509> leaf(d2i_X509(nullptr, &cursor, static_cast<long>(der.size())));
        uint16_t algorithm = SSL_SIGN_ECDSA_SECP256R1_SHA256;
        require(leaf && SSL_CTX_use_certificate(context, leaf.get()) &&
                SSL_CTX_set_signing_algorithm_prefs(context, &algorithm, 1));
        SSL_CTX_set_private_key_method(context, &signer);
    }
};

Quic::Quic(Profile& profile, bool open)
    : engine_(std::make_unique<Engine>(profile, open, nullptr, std::string{}, nullptr)) {}

Quic::Quic(Profile& profile, pairing::Window& window, std::string desktop_name,
           std::function<void()> pairing_changed)
    : engine_(std::make_unique<Engine>(profile, false, &window,
                                       std::move(desktop_name), std::move(pairing_changed))) {}

Quic::~Quic() = default;
size_t Quic::active() const { return engine_->peers.size(); }

void Quic::set_pairing_open(bool open) {
    engine_->alpn.allow_pairing = open;
}

void Quic::close_attempt(std::uint64_t attempt_id, std::uint64_t code) {
    for (auto& p : engine_->peers) {
        if (p->attempt_id == attempt_id && !p->paired_sent) {
            p->attempt_retired = true;
            td_pin_desktop_free(p->pin_handle);
            p->pin_handle = nullptr;
            p->request_close(code);
        }
    }
}

void Quic::close_all_pairing(std::uint64_t code) {
    for (auto& p : engine_->peers) {
        if (p->is_pairing && !p->paired_sent) {
            p->attempt_retired = true;
            td_pin_desktop_free(p->pin_handle);
            p->pin_handle = nullptr;
            p->request_close(code);
        }
    }
}

bool Quic::send_paired(std::uint64_t attempt_id, std::string const& desktop_name) {
    for (auto& p : engine_->peers) {
        if (p->attempt_id == attempt_id && p->stage == proto::Stage::approval && !p->pending_close) {
            proto::v1::Paired paired;
            paired.set_name(desktop_name.empty() ? "TouchDroid Desktop" : desktop_name);
            if (!p->queue_message(paired, proto::Stage::approval, true)) {
                p->request_close(pairing::close_failure);
                return false;
            }
            p->paired_sent = true;
            p->attempt_retired = true;
            p->stage = proto::Stage::closed;
            return true;
        }
    }
    return false;
}

void Quic::pump(Socket& socket) {
    auto& e = *engine_;
    auto& peers = e.peers;
    for (int count = 0; count < 16; ++count) {
        uint8_t packet[2048];
        sockaddr_storage source{};
        auto n = socket.read(source, packet, sizeof(packet));
        if (n < 0) break;
        if (!n) continue;
        auto it = std::find_if(peers.begin(), peers.end(), [&](auto& p) {
            return &p->socket == &socket && same_peer(p->address, source);
        });
        if (it == peers.end()) {
            ngtcp2_pkt_hd header{};
            if (peers.size() >= 16 || n < 1200 || ngtcp2_accept(&header, packet, n) != 0 ||
                header.version != NGTCP2_PROTO_VER_V1 || header.type != NGTCP2_PKT_INITIAL) continue;
            auto t = now_ns();
            if (t - e.interval >= NGTCP2_SECONDS) { e.interval = t; e.attempts = 0; }
            if (++e.attempts > 16) continue;
            peers.push_back(std::make_unique<Peer>(socket, source, e.profile, e.alpn.window,
                                                   e.pairing_changed, e.ctx.get(), header));
            it = std::prev(peers.end());
        }
        if (!(*it)->process(packet, n)) peers.erase(it);
    }
    peers.erase(std::remove_if(peers.begin(), peers.end(), [&](auto& p) {
        return &p->socket == &socket && !p->process();
    }), peers.end());
}
} // namespace touchdroid::windows::network
