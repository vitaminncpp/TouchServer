#include "listener_internal.hpp"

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
#include <stdexcept>
#include <string_view>

namespace touchdroid::windows::network {
namespace {
using namespace std::chrono;
using namespace std::literals;
using Time = ngtcp2_tstamp;
Time now() { return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count(); }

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

int select_protocol(SSL*, const uint8_t** out, uint8_t* length,
                    const uint8_t* list, unsigned size, void* context) {
    if (size < 2 || list[0] != size - 1) return SSL_TLSEXT_ERR_ALERT_FATAL;
    std::string_view offer(reinterpret_cast<char const*>(list + 1), list[0]);
    if (offer != "tdp/1"sv && !(offer == "tdp-pair/1"sv && *static_cast<bool*>(context)))
        return SSL_TLSEXT_ERR_ALERT_FATAL;
    *out = list + 1;
    *length = list[0];
    return SSL_TLSEXT_ERR_OK;
}

std::string_view selected(SSL* tls) {
    uint8_t const* value{};
    unsigned size{};
    SSL_get0_alpn_selected(tls, &value, &size);
    return size ? std::string_view(reinterpret_cast<char const*>(value), size) : std::string_view{};
}

struct Peer {
    Socket& socket;
    sockaddr_storage address;
    Profile& profile;
    ngtcp2_crypto_conn_ref ref{};
    ngtcp2_path path{};
    bssl::UniquePtr<SSL> tls;
    std::unique_ptr<ngtcp2_conn, decltype(&ngtcp2_conn_del)> conn{nullptr, ngtcp2_conn_del};
    Time created{now()};
    bool finished{};

    static Peer& from(SSL* ssl) {
        auto ref = static_cast<ngtcp2_crypto_conn_ref*>(SSL_get_app_data(ssl));
        return *static_cast<Peer*>(ref->user_data);
    }

    static ssl_private_key_result_t sign(SSL* ssl, uint8_t* out, size_t* length, size_t capacity,
            uint16_t algorithm, uint8_t const* data, size_t size) noexcept {
        try {
            if (algorithm != SSL_SIGN_ECDSA_SECP256R1_SHA256 || selected(ssl).empty())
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
            if (!cert || cursor != der + length || X509_cmp_current_time(X509_get0_notBefore(cert.get())) >= 0 ||
                X509_cmp_current_time(X509_get0_notAfter(cert.get())) <= 0 ||
                X509_get_signature_nid(cert.get()) != NID_ecdsa_with_SHA256 ||
                X509_get_ext_by_NID(cert.get(), NID_key_usage, -1) < 0 ||
                !(X509_get_key_usage(cert.get()) & X509v3_KU_DIGITAL_SIGNATURE)) return ssl_verify_invalid;
            auto key = X509_get0_pubkey(cert.get());
            auto ec = key ? EVP_PKEY_get0_EC_KEY(key) : nullptr;
            if (!ec || EC_GROUP_get_curve_name(EC_KEY_get0_group(ec)) != NID_X9_62_prime256v1 ||
                X509_verify(cert.get(), key) != 1) return ssl_verify_invalid;
            // A provisional pairing leaf cannot reach the pinned control ALPN.
            if (selected(ssl) == "tdp-pair/1"sv) return ssl_verify_ok;
            if (selected(ssl) != "tdp/1"sv) return ssl_verify_invalid;
            uint8_t spki[128];
            auto pos = spki;
            auto info = X509_get_X509_PUBKEY(cert.get());
            int n = i2d_X509_PUBKEY(info, nullptr);
            if (n <= 0 || n > static_cast<int>(sizeof(spki)) || i2d_X509_PUBKEY(info, &pos) != n)
                return ssl_verify_invalid;
            Profile::Id pin{};
            SHA256(spki, n, pin.data());
            return from(ssl).profile.find(pin) ? ssl_verify_ok : ssl_verify_invalid;
        } catch (...) { return ssl_verify_invalid; }
    }

    Peer(Socket& endpoint, sockaddr_storage source, Profile& identity, SSL_CTX* ctx, ngtcp2_pkt_hd const& hd)
        : socket(endpoint), address(source), profile(identity), tls(SSL_new(ctx)) {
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
        // Stream and connection flow control remain zero until enrollment
        // and admission handlers exist. No application callbacks are installed.
        ngtcp2_conn* result{};
        require(ngtcp2_conn_server_new(&result, &hd.scid, &cid, &path, NGTCP2_PROTO_VER_V1,
            &cb, &settings, &params, nullptr, this) == 0);
        conn.reset(result);
        ngtcp2_conn_set_tls_native_handle(result, tls.get());
    }

    bool process(uint8_t const* data = nullptr, size_t length = 0) {
        auto c = conn.get();
        auto time = now();
        if (time - created >= 5 * NGTCP2_SECONDS) return false;
        ngtcp2_pkt_info info{};
        if (data && ngtcp2_conn_read_pkt(c, &path, &info, data, length, time) != 0) return false;
        if (ngtcp2_conn_get_expiry2(c) <= time && ngtcp2_conn_handle_expiry(c, time) != 0) return false;
        uint8_t out[1350];
        if (finished) {
            ngtcp2_ccerr error;
            ngtcp2_ccerr_default(&error);
            ngtcp2_ccerr_set_application_error(&error, 2, nullptr, 0);
            auto n = ngtcp2_conn_write_connection_close(c, nullptr, &info, out, sizeof(out), &error, time);
            if (n > 0) socket.send(address, out, static_cast<int>(n));
            return false;
        }
        for (int i = 0; i < 4; ++i) {
            auto n = ngtcp2_conn_write_pkt(c, nullptr, &info, out, sizeof(out), time);
            if (n < 0) return false;
            if (!n) break;
            socket.send(address, out, static_cast<int>(n));
            ngtcp2_conn_update_pkt_tx_time(c, time);
        }
        finished = ngtcp2_conn_get_handshake_completed2(c) != 0;
        return true;
    }
};
} // namespace

struct Quic::Engine {
    Profile& profile;
    bool pairing;
    bssl::UniquePtr<SSL_CTX> ctx{SSL_CTX_new(TLS_method())};
    std::vector<std::unique_ptr<Peer>> peers;
    Time interval{};
    unsigned attempts{};

    Engine(Profile& identity, bool open) : profile(identity), pairing(open) {
        auto context = ctx.get();
        require(context && ngtcp2_crypto_boringssl_configure_server_context(context) == 0);
        SSL_CTX_set_session_cache_mode(context, SSL_SESS_CACHE_OFF);
        SSL_CTX_set_options(context, SSL_OP_NO_TICKET);
        SSL_CTX_set_early_data_enabled(context, 0);
        require(SSL_CTX_set_num_tickets(context, 0) == 1);
        SSL_CTX_set_alpn_select_cb(context, select_protocol, &pairing);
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

Quic::Quic(Profile& profile, bool open) : engine_(std::make_unique<Engine>(profile, open)) {}
Quic::~Quic() = default;
size_t Quic::active() const { return engine_->peers.size(); }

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
            auto t = now();
            if (t - e.interval >= NGTCP2_SECONDS) { e.interval = t; e.attempts = 0; }
            if (++e.attempts > 16) continue;
            peers.push_back(std::make_unique<Peer>(socket, source, e.profile, e.ctx.get(), header));
            it = std::prev(peers.end());
        }
        if (!(*it)->process(packet, n)) peers.erase(it);
    }
    peers.erase(std::remove_if(peers.begin(), peers.end(), [&](auto& p) {
        return &p->socket == &socket && !p->process();
    }), peers.end());
}
} // namespace touchdroid::windows::network
