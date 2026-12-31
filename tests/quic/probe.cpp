#include "identity.hpp"

#include <openssl/pool.h>
#include <openssl/rand.h>
#include <winsock2.h>
#include <ngtcp2/ngtcp2_crypto.h>
#include <ngtcp2/ngtcp2_crypto_boringssl.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string_view>
#include <thread>

namespace probe {
using namespace std::chrono;
using namespace std::literals;

constexpr auto pairing = "tdp-pair/1"sv;
constexpr auto control = "tdp/1"sv;
constexpr uint64_t minimum_datagram = 260;

// ngtcp2 reserves SSL app data for its connection reference.
struct Authentication {
    ngtcp2_crypto_conn_ref ref{};
    ngtcp2_conn* connection = nullptr;
    const Identity& local;
    Pin expected;
    bool signed_message = false;
    bool verified = false;
    bool mismatch = false;

    static Authentication& from(SSL* ssl) {
        auto ref = static_cast<ngtcp2_crypto_conn_ref*>(SSL_get_app_data(ssl));
        return *static_cast<Authentication*>(ref->user_data);
    }

    static ssl_private_key_result_t sign(SSL* ssl, uint8_t* out, size_t* length,
            size_t capacity, uint16_t algorithm, const uint8_t* data, size_t size) {
        auto& auth = from(ssl);
        if (algorithm != SSL_SIGN_ECDSA_SECP256R1_SHA256 ||
            !auth.local.sign(out, length, capacity, data, size)) return ssl_private_key_failure;
        auth.signed_message = true;
        return ssl_private_key_success;
    }

    static ssl_verify_result_t verify(SSL* ssl, uint8_t* alert) {
        auto& auth = from(ssl);
        *alert = SSL_AD_BAD_CERTIFICATE;
        auto chain = SSL_get0_peer_certificates(ssl);
        if (!chain || !sk_CRYPTO_BUFFER_num(chain)) return ssl_verify_invalid;
        auto cert = sk_CRYPTO_BUFFER_value(chain, 0);
        auto der = CRYPTO_BUFFER_data(cert);
        bssl::UniquePtr<X509> leaf(d2i_X509(nullptr, &der, static_cast<long>(CRYPTO_BUFFER_len(cert))));
        try {
            // Prearranged fixture pins on both ALPNs. No enrollment or trust store.
            auth.mismatch = checked_pin(leaf.get()) != auth.expected;
        } catch (...) {
            return ssl_verify_invalid;
        }
        if (auth.mismatch) return ssl_verify_invalid;
        auth.verified = true;
        return ssl_verify_ok;
    }
};

int select_protocol(SSL*, const uint8_t** out, uint8_t* length,
                    const uint8_t* list, unsigned size, void*) {
    if (size < 2 || list[0] != size - 1) return SSL_TLSEXT_ERR_ALERT_FATAL;
    std::string_view offered(reinterpret_cast<const char*>(list + 1), list[0]);
    if (offered != pairing && offered != control) return SSL_TLSEXT_ERR_ALERT_FATAL;
    *out = list + 1;
    *length = list[0];
    return SSL_TLSEXT_ERR_OK;
}

bssl::UniquePtr<SSL_CTX> context(bool server, const Identity* local) {
    bssl::UniquePtr<SSL_CTX> result(SSL_CTX_new(TLS_method()));
    auto ctx = result.get();
    auto configure = server ? ngtcp2_crypto_boringssl_configure_server_context
                            : ngtcp2_crypto_boringssl_configure_client_context;
    require(ctx && configure(ctx) == 0, "QUIC TLS configuration");
    SSL_CTX_set_session_cache_mode(ctx, SSL_SESS_CACHE_OFF);
    SSL_CTX_set_options(ctx, SSL_OP_NO_TICKET);
    SSL_CTX_set_early_data_enabled(ctx, 0);
    if (server) {
        require(SSL_CTX_set_num_tickets(ctx, 0), "disable tickets");
        SSL_CTX_set_alpn_select_cb(ctx, select_protocol, nullptr);
    }
    SSL_CTX_set_custom_verify(ctx, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT,
                              Authentication::verify);
    if (local) {
        static const SSL_PRIVATE_KEY_METHOD method{Authentication::sign, nullptr, nullptr};
        const uint16_t algorithm = SSL_SIGN_ECDSA_SECP256R1_SHA256;
        require(SSL_CTX_use_certificate(ctx, local->leaf.get()) &&
                SSL_CTX_set_signing_algorithm_prefs(ctx, &algorithm, 1), "install test leaf");
        SSL_CTX_set_private_key_method(ctx, &method);
    }
    return result;
}

ngtcp2_tstamp now() {
    return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}

ngtcp2_cid random_id() {
    ngtcp2_cid id{};
    id.datalen = 12;
    require(RAND_bytes(id.data, id.datalen) == 1, "connection ID");
    return id;
}

struct Socket {
    SOCKET handle = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_storage address{};
    int length = sizeof(sockaddr_in);

    Socket() = default;
    Socket(const Socket&) = delete;
    ~Socket() { if (handle != INVALID_SOCKET) closesocket(handle); }

    void bind_local(bool ipv6) {
        if (ipv6) {
            closesocket(handle);
            handle = socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
            length = sizeof(sockaddr_in6);
            address.ss_family = AF_INET6;
            reinterpret_cast<sockaddr_in6&>(address).sin6_addr = in6addr_loopback;
        } else {
            address.ss_family = AF_INET;
            reinterpret_cast<sockaddr_in&>(address).sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        }
        int size = length;
        auto addr = reinterpret_cast<sockaddr*>(&address);
        require(handle != INVALID_SOCKET && bind(handle, addr, size) == 0 &&
                getsockname(handle, addr, &size) == 0, "bind loopback");
    }

    ngtcp2_addr endpoint() {
        return {reinterpret_cast<sockaddr*>(&address), static_cast<ngtcp2_socklen>(length)};
    }
};

// Distinct transport markers, plus the independent Motion fixture from input-commands.md.
constexpr uint8_t markers[] = {0x40, 0x42, 0x44};
constexpr uint8_t motion[] = {0x08, 0x14, 0x12, 0x0e, 0x08, 0x01, 0x10, 0x01, 0x18,
                              0x01, 0x20, 0x04, 0x28, 0x00, 0x30, 0x00, 0x38, 0x03};

struct Endpoint {
    Socket udp;
    ngtcp2_path path{};
    Authentication auth;
    bssl::UniquePtr<SSL> tls;
    std::unique_ptr<ngtcp2_conn, decltype(&ngtcp2_conn_del)> conn{nullptr, ngtcp2_conn_del};
    unsigned received = 0;
    bool confirmed = false;

    Endpoint(SSL_CTX* ctx, const Identity& local, Pin expected, bool ipv6 = false)
        : auth{{}, nullptr, local, expected}, tls(SSL_new(ctx)) {
        require(tls != nullptr, "TLS object");
        udp.bind_local(ipv6);
        auth.ref = {[](ngtcp2_crypto_conn_ref* ref) {
            return static_cast<Authentication*>(ref->user_data)->connection;
        }, &auth};
        SSL_set_app_data(tls.get(), &auth.ref);
    }

    static ngtcp2_callbacks callbacks() {
        ngtcp2_callbacks cb{};
        cb.client_initial = ngtcp2_crypto_client_initial_cb;
        cb.recv_client_initial = ngtcp2_crypto_recv_client_initial_cb;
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
            static_cast<Endpoint*>(user)->confirmed = true;
            return 0;
        };
        cb.recv_stream_data = [](ngtcp2_conn*, uint32_t flags, int64_t id, uint64_t offset,
                const uint8_t* data, size_t size, void* user, void*) {
            if (flags || id < 0 || id > 4 || id % 2 || offset || size != 1 ||
                *data != markers[id / 2]) return NGTCP2_ERR_CALLBACK_FAILURE;
            static_cast<Endpoint*>(user)->received |= 1u << (id / 2);
            return 0;
        };
        cb.recv_datagram = [](ngtcp2_conn*, uint32_t flags, const uint8_t* data,
                              size_t size, void* user) {
            if (flags || size != sizeof(motion) || std::memcmp(data, motion, size))
                return NGTCP2_ERR_CALLBACK_FAILURE;
            static_cast<Endpoint*>(user)->received |= 8;
            return 0;
        };
        return cb;
    }

    void start(Socket& remote, const ngtcp2_cid& destination, const ngtcp2_cid& source,
               const ngtcp2_cid& original, std::string_view offer, uint64_t limit) {
        path = {udp.endpoint(), remote.endpoint(), nullptr};
        require(connect(udp.handle, path.remote.addr, path.remote.addrlen) == 0, "connect UDP");
        u_long nonblocking = 1;
        require(ioctlsocket(udp.handle, FIONBIO, &nonblocking) == 0, "nonblocking UDP");

        const bool server = offer.empty();
        ngtcp2_settings settings;
        ngtcp2_settings_default(&settings);
        settings.initial_ts = now();
        ngtcp2_transport_params params;
        ngtcp2_transport_params_default(&params);
        params.initial_max_data = 65536;
        params.initial_max_stream_data_bidi_local = 4096;
        params.initial_max_stream_data_bidi_remote = 4096;
        params.initial_max_stream_data_uni = 4096;
        params.initial_max_streams_bidi = 2;
        params.initial_max_streams_uni = 1;
        params.max_datagram_frame_size = limit;
        if (server) {
            params.original_dcid = original;
            params.original_dcid_present = 1;
            SSL_set_accept_state(tls.get());
        } else {
            SSL_set_connect_state(tls.get());
            uint8_t wire[32];
            require(offer.size() < sizeof(wire), "ALPN size");
            wire[0] = static_cast<uint8_t>(offer.size());
            std::memcpy(wire + 1, offer.data(), offer.size());
            require(SSL_set_alpn_protos(tls.get(), wire, wire[0] + 1) == 0, "ALPN offer");
        }
        auto cb = callbacks();
        auto rc = server
            ? ngtcp2_conn_server_new(&auth.connection, &destination, &source, &path,
                 NGTCP2_PROTO_VER_V1, &cb, &settings, &params, nullptr, this)
            : ngtcp2_conn_client_new(&auth.connection, &destination, &source, &path,
                 NGTCP2_PROTO_VER_V1, &cb, &settings, &params, nullptr, this);
        require(rc == 0, "QUIC initialization");
        conn.reset(auth.connection);
        ngtcp2_conn_set_tls_native_handle(conn.get(), tls.get());
    }

    void check_handshake(std::string_view protocol) const {
        const uint8_t* selected = nullptr;
        unsigned size = 0;
        SSL_get0_alpn_selected(tls.get(), &selected, &size);
        require(selected && protocol.size() == size &&
                std::memcmp(selected, protocol.data(), size) == 0, "negotiated ALPN");
        require(auth.signed_message && auth.verified && SSL_version(tls.get()) == TLS1_3_VERSION &&
                !SSL_session_reused(tls.get()) && !SSL_early_data_accepted(tls.get()),
                "fresh authenticated handshake");
    }

    struct Rejection { Endpoint* endpoint; uint8_t alert; };

    void receive() {
        char packet[2048];
        for (;;) {
            const int size = recv(udp.handle, packet, sizeof(packet), 0);
            if (size == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK) break;
            require(size > 0, "receive UDP");
            ngtcp2_pkt_info info{};
            auto rc = ngtcp2_conn_read_pkt(conn.get(), &path, &info,
                reinterpret_cast<const uint8_t*>(packet), size, now());
            if (rc == NGTCP2_ERR_CRYPTO)
                throw Rejection{this, ngtcp2_conn_get_tls_alert2(conn.get())};
            require(rc == 0, ngtcp2_strerror(rc));
        }
    }

    // Retain static stream buffers through teardown. Retry if pacing or ACKs
    // consume a write opportunity without accepting application bytes.
    void send_packet(int stream = -1, bool* accepted = nullptr) {
        const auto timestamp = now();
        auto c = conn.get();
        if (ngtcp2_conn_get_expiry2(c) <= timestamp)
            require(ngtcp2_conn_handle_expiry(c, timestamp) == 0, "QUIC timer");
        uint8_t packet[1350];
        ngtcp2_ssize n;
        ngtcp2_pkt_info info{};
        if (!accepted || *accepted) {
            n = ngtcp2_conn_write_pkt(c, nullptr, &info, packet, sizeof(packet), timestamp);
        } else if (stream < 0) {
            int sent = 0;
            n = ngtcp2_conn_write_datagram(c, nullptr, &info, packet, sizeof(packet), &sent,
                                           0, 1, motion, sizeof(motion), timestamp);
            *accepted = sent != 0;
        } else {
            ngtcp2_ssize written = -1;
            n = ngtcp2_conn_write_stream(c, nullptr, &info, packet, sizeof(packet), &written,
                                         0, stream, &markers[stream / 2], 1, timestamp);
            *accepted = written == 1;
        }
        if (n < 0) throw std::runtime_error(ngtcp2_strerror(static_cast<int>(n)));
        if (n == 0) return;
        require(send(udp.handle, reinterpret_cast<char*>(packet), static_cast<int>(n), 0) == n,
                "send UDP");
        ngtcp2_conn_update_pkt_tx_time(c, timestamp);
    }
};

void pump(Endpoint& sender, Endpoint& receiver, unsigned expected = 0, int stream = -1) {
    bool accepted = false;
    const auto deadline = steady_clock::now() + seconds(5);
    do {
        sender.send_packet(stream, expected ? &accepted : nullptr);
        receiver.receive();
        receiver.send_packet();
        sender.receive();
        if (expected) {
            if (accepted && (receiver.received & expected)) return;
        } else if (sender.confirmed && ngtcp2_conn_get_handshake_completed2(receiver.conn.get())) {
            return;
        }
        std::this_thread::sleep_for(milliseconds(1));
    } while (steady_clock::now() < deadline);
    throw std::runtime_error("loopback timeout");
}

void exchange(Endpoint& client, Endpoint& server, bool pair) {
    for (int id : {0, 2, 4}) {
        int64_t actual = -1;
        auto open = id == 2 ? ngtcp2_conn_open_uni_stream : ngtcp2_conn_open_bidi_stream;
        require(open(client.conn.get(), &actual, nullptr) == 0 && actual == id, "stream ID");
        pump(client, server, 1u << (id / 2), id);
        if (id != 2) pump(server, client, 1u << (id / 2), id);
        if (pair) return;
    }
    pump(client, server, 8);
}

void scenario(std::string_view test) {
    const bool pair = test == "pair";
    const auto protocol = pair ? pairing : test == "version" ? "tdp/2"sv : control;
    Identity desktop, peer;
    require(desktop.pin != peer.pin, "distinct identities");
    auto server_ctx = context(true, &desktop);
    auto client_ctx = context(false, test == "missing-cert" ? nullptr : &peer);
    for (int attempt = 0; attempt < 2; ++attempt) {
        Endpoint server(server_ctx.get(), desktop, test == "peer-pin" ? desktop.pin : peer.pin);
        Endpoint client(client_ctx.get(), peer, test == "desktop-pin" ? peer.pin : desktop.pin);
        const auto original = random_id(), client_id = random_id();
        uint64_t limit = minimum_datagram;
        if (test == "no-datagram" || pair) limit = 0;
        if (test == "small-datagram") limit = minimum_datagram - 1;
        client.start(server.udp, original, client_id, original, protocol, 0);
        server.start(client.udp, client_id, random_id(), original, {}, limit);
        try {
            pump(client, server);
        } catch (const Endpoint::Rejection& error) {
            const bool at_server = error.endpoint == &server;
            if (test == "missing-cert" && at_server && error.alert == SSL_AD_CERTIFICATE_REQUIRED) return;
            if (test == "version" && at_server && error.alert == SSL_AD_NO_APPLICATION_PROTOCOL) return;
            if (error.alert == SSL_AD_BAD_CERTIFICATE && error.endpoint->auth.mismatch &&
                ((test == "peer-pin" && at_server) || (test == "desktop-pin" && !at_server))) return;
            std::fprintf(stderr, "Unexpected TLS alert %u at %s\n", static_cast<unsigned>(error.alert),
                         at_server ? "server" : "client");
            throw std::runtime_error("unexpected handshake rejection");
        }
        client.check_handshake(protocol);
        server.check_handshake(protocol);
        auto params = ngtcp2_conn_get_remote_transport_params2(client.conn.get());
        require(params && params->max_datagram_frame_size == limit, "desktop receive limit");
        if (!pair && params->max_datagram_frame_size < minimum_datagram) {
            require(test == "no-datagram" || test == "small-datagram", "DATAGRAM required");
            return;
        }
        require(pair || test == "control", "unexpected admission");
        exchange(client, server, pair);
    }
}
} // namespace probe

#ifdef TD_NETWORK_TESTS
#include "listener_tests.hpp"
#include "pairing_tests.hpp"
#include "session_tests.hpp"
#include "input_tests.hpp"
#include "clipboard_tests.hpp"
#endif

int main(int argc, char** argv) {
    WSADATA data{};
    if (argc != 2 || WSAStartup(MAKEWORD(2, 2), &data) != 0) return 2;
    int result = 0;
    try {
#ifdef TD_NETWORK_TESTS
        std::string_view arg(argv[1]);
        if (arg.substr(0, 4) == "net-") network_test(arg);
        else if (arg.substr(0, 5) == "pair-") touchdroid::windows::network::PairingTest::run(arg);
        else if (arg.substr(0, 8) == "session-") touchdroid::windows::network::SessionTest::run(arg);
        else if (arg.substr(0, 6) == "input-") touchdroid::windows::network::InputTest::run(arg);
        else if (arg.substr(0, 5) == "clip-") touchdroid::windows::network::clip_test::run(arg);
        else
#endif
        probe::scenario(argv[1]);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "Probe failed: %s\n", error.what());
        result = 1;
    }
    WSACleanup();
    return result;
}
