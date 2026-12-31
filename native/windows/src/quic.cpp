#include "listener_internal.hpp"

#include <touchdroid/codec.hpp>
#include <touchdroid/input_dispatcher.hpp>
#include <touchdroid/input_worker.hpp>
#include <touchdroid/pin.h>
#include <touchdroid/session.hpp>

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
namespace sess = touchdroid::receiver::session;
using Time = ngtcp2_tstamp;

constexpr std::size_t max_control_tx_queue = 32768; // 8 max stream 0 frames
constexpr auto clipboard_features = sess::feature_clip_read | sess::feature_clip_write;
constexpr std::uint64_t clipboard_window = 256 * 1024;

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

std::uint32_t required_feature_for_input(proto::Message const& msg) noexcept {
    if (std::holds_alternative<proto::v1::Motion>(msg) ||
        std::holds_alternative<proto::v1::Checkpoint>(msg)) return sess::feature_pointer;
    if (std::holds_alternative<proto::v1::Button>(msg)) return sess::feature_buttons;
    if (std::holds_alternative<proto::v1::Key>(msg) ||
        std::holds_alternative<proto::v1::Text>(msg)) return sess::feature_keyboard;
    if (std::holds_alternative<proto::v1::Shortcut>(msg)) return sess::feature_shortcuts;
    if (std::holds_alternative<proto::v1::Media>(msg)) return sess::feature_media;
    if (std::holds_alternative<proto::v1::Held>(msg)) return 0; // Checked specially below.
    return 0;
}

receiver::MotionSample to_motion_sample(proto::v1::Motion const& m) noexcept {
    return {m.epoch(), m.seq(), m.x(), m.y(), m.scroll_x(), m.scroll_y(), m.time_us()};
}

std::optional<receiver::OrderedOp> to_ordered_op(proto::Message const& msg) {
    receiver::OrderedOp op{};
    if (auto const* c = std::get_if<proto::v1::Checkpoint>(&msg)) {
        op.kind = receiver::OpKind::checkpoint;
        op.end = to_motion_sample(c->end());
        return op;
    }
    if (auto const* b = std::get_if<proto::v1::Button>(&msg)) {
        op.kind = receiver::OpKind::button;
        op.end = to_motion_sample(b->end());
        op.button = b->button();
        op.state = b->state();
        return op;
    }
    if (auto const* k = std::get_if<proto::v1::Key>(&msg)) {
        op.kind = receiver::OpKind::key;
        op.end = to_motion_sample(k->end());
        op.usage = k->usage();
        op.state = k->state();
        return op;
    }
    if (auto const* t = std::get_if<proto::v1::Text>(&msg)) {
        op.kind = receiver::OpKind::text;
        op.end = to_motion_sample(t->end());
        op.text = t->text();
        return op;
    }
    if (auto const* s = std::get_if<proto::v1::Shortcut>(&msg)) {
        op.kind = receiver::OpKind::shortcut;
        op.end = to_motion_sample(s->end());
        op.action = s->action();
        return op;
    }
    if (auto const* m = std::get_if<proto::v1::Media>(&msg)) {
        op.kind = receiver::OpKind::media;
        op.end = to_motion_sample(m->end());
        op.action = m->action();
        return op;
    }
    if (auto const* h = std::get_if<proto::v1::Held>(&msg)) {
        op.kind = receiver::OpKind::held;
        op.end = to_motion_sample(h->end());
        op.held_buttons = h->buttons();
        auto const& keys = h->keys();
        op.held_keys.reserve(keys.size());
        for (unsigned char ch : keys) op.held_keys.push_back(ch);
        return op;
    }
    return std::nullopt;
}

struct Peer {
    Socket& socket;
    sockaddr_storage address;
    Profile& profile;
    pairing::Window* window{};
    std::string desktop_name;
    std::function<void()> pairing_changed;
    bool control_enabled{};
    receiver::SessionController& sessions;
    Quic::ControlHooks& hooks;

    ngtcp2_crypto_conn_ref ref{};
    ngtcp2_path path{};
    bssl::UniquePtr<SSL> tls;
    // Declared before conn so outstanding stream data outlives ngtcp2_conn_del.
    receiver::ClipboardTx clip_tx;
    std::unique_ptr<ngtcp2_conn, decltype(&ngtcp2_conn_del)> conn{nullptr, ngtcp2_conn_del};
    Time created{now_ns()};
    bool handshake_done{};
    bool is_pairing{};
    bool peer_verified{};
    Profile::Id peer_id{};

    // Stream 0 reader and retained outbound buffer (compacted only after ACK).
    proto::StreamReader reader{0};
    proto::Stage stage{proto::Stage::pair_start};
    std::string tx_buffer;
    std::size_t tx_base{};
    std::size_t tx_offset{};
    std::uint64_t tx_acked{};
    bool tx_fin{};
    std::optional<std::uint64_t> pending_close;
    bool stop_sent{};

    // Enrollment state (used only when window != nullptr && is_pairing).
    std::uint64_t attempt_id{};
    std::string peer_label;
    TdPinDesktop* pin_handle{};
    Time paired_written_at{};
    bool paired_sent{};
    bool attempt_retired{};

    // Control session state (used only when control_enabled && !is_pairing).
    Quic::Time handshake_done_at{};
    Quic::Time received_at{};
    std::uint64_t session_gen{};
    std::uint32_t session_features{};
    std::uint32_t session_grants{};
    bool session_committed{};
    bool stream_credits_granted{};
    bool session_cleaned{};
    std::unique_ptr<proto::StreamReader> input_reader;
    std::unique_ptr<proto::StreamReader> clip_reader;
    std::shared_ptr<receiver::ClipboardWorker> clipboard;
    std::optional<proto::PendingClipboard> clip_pending;
    std::unique_ptr<receiver::ClipboardJob> clip_job;
    std::uint64_t last_clip_id{};
    Quic::Time clip_deadline{};
    std::unique_ptr<receiver::InputSink> input_sink;
    std::unique_ptr<receiver::InputWorker> input_worker;

    Quic::Time clock_now() const {
        return hooks.now ? hooks.now() : steady_clock::now();
    }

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
                peer.stage = proto::Stage::pair_start;
                return ssl_verify_ok;
            }
            if (alpn != "tdp/1"sv) return ssl_verify_invalid;
            peer.is_pairing = false;
            peer.stage = proto::Stage::hello;
            return peer.profile.find(pin) ? ssl_verify_ok : ssl_verify_invalid;
        } catch (...) { return ssl_verify_invalid; }
    }

    void request_close(std::uint64_t code) {
        if (!pending_close) pending_close = code;
    }

    // Pairing-only failure path (never sends Stop).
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

    // Control-session authoritative termination. Runs cleanup strictly once.
    void terminate_session(std::uint64_t code, std::uint64_t expired_generation = 0) {
        if (session_cleaned) {
            request_close(code);
            return;
        }
        const auto gen = session_gen;
        const bool was_committed = session_committed;
        session_cleaned = true;
        session_committed = false;
        stage = proto::Stage::closed;
        session_gen = 0;

        if (gen != 0) {
            if (clipboard) clipboard->cancel(gen);
            clip_job.reset();
            clip_pending.reset();
            clip_tx.discard_unsent();
            if (input_worker) input_worker->cancel(code);
            // tick() has already invalidated an expired owner. Consume its generation
            // once, just like the synchronous invalidation on every other close path.
            const bool owned = gen == expired_generation || sessions.terminate(gen, code);
            if (owned && was_committed) {
                if (hooks.on_cancel_clipboard) hooks.on_cancel_clipboard(gen);
                if (hooks.on_release_owned) hooks.on_release_owned(gen);
            }
            if (owned && hooks.session_changed) hooks.session_changed();
        }
        request_close(code);
    }

    bool queue_message(proto::Message const& msg, proto::Stage encode_stage, bool fin = false) {
        proto::Context ctx{proto::Party::desktop, encode_stage};
        auto packet = proto::encode(msg, ctx);
        if (!packet || packet->channel != proto::Channel::control) return false;
        if (control_enabled && !is_pairing &&
            tx_buffer.size() + packet->bytes.size() > max_control_tx_queue) {
            return false;
        }
        tx_buffer.append(packet->bytes);
        if (fin) tx_fin = true;
        return true;
    }

    void compact_tx() {
        if (tx_acked <= tx_base) return;
        const std::size_t acked_len = static_cast<std::size_t>(tx_acked - tx_base);
        const std::size_t written_len = tx_offset - tx_base;
        const std::size_t drop = (std::min)(acked_len, written_len);
        if (drop > 0) {
            tx_buffer.erase(0, drop);
            tx_base += drop;
        }
    }

    void grant_channel_credits() {
        if (stream_credits_granted || !conn) return;
        stream_credits_granted = true;
        constexpr std::uint32_t input_mask =
            sess::feature_pointer | sess::feature_buttons |
            sess::feature_keyboard | sess::feature_shortcuts | sess::feature_media;
        constexpr std::uint32_t clip_mask =
            sess::feature_clip_read | sess::feature_clip_write;
        if (session_features & input_mask) {
            ngtcp2_conn_extend_max_streams_uni(conn.get(), 1);
        }
        if (session_features & clip_mask) {
            ngtcp2_conn_extend_max_streams_bidi(conn.get(), 1);
            ngtcp2_conn_extend_max_offset(conn.get(), clipboard_window);
        }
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
            std::optional<unsigned> existing_grants =
                existing ? std::optional<unsigned>(existing->grants) : std::nullopt;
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
            std::optional<unsigned> existing_grants =
                existing ? std::optional<unsigned>(existing->grants) : std::nullopt;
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

    void handle_control_message(proto::Message const& msg) {
        auto now = received_at;

        if (auto const* stop = std::get_if<proto::v1::Stop>(&msg)) {
            std::uint64_t reason = stop->reason() <= 9 ? stop->reason() : sess::close_malformed;
            terminate_session(reason);
            return;
        }

        if (auto const* hello = std::get_if<proto::v1::Hello>(&msg)) {
            if (stage != proto::Stage::hello || session_gen != 0) {
                terminate_session(sess::close_malformed);
                return;
            }
            if (now - handshake_done_at >= sess::admission_timeout) {
                terminate_session(sess::close_timeout);
                return;
            }
            auto record = profile.find(peer_id);
            bool host_ok = !hooks.can_admit || hooks.can_admit();
            bool eligible = profile.ready() && record.has_value() && host_ok;
            std::uint64_t deny_code = !profile.ready() ? sess::close_auth_failed :
                !record.has_value() ? sess::close_revoked :
                hooks.ineligible_code ? hooks.ineligible_code() : sess::close_paused;

            std::array<std::uint8_t, 16> sid{};
            if (RAND_bytes(sid.data(), sid.size()) != 1) {
                terminate_session(sess::close_failure);
                return;
            }

            receiver::AdmissionRequest req{};
            req.network_generation = hooks.network_generation;
            req.peer_id = peer_id;
            req.peer_label = hello->name();
            req.peer_address = source_key(address);
            req.hello_minor = hello->minor();
            req.hello_features = hello->features();
            req.implemented_features = hooks.implemented_features;
            req.stored_grants = record ? record->grants : 0;
            req.eligible = eligible;
            req.ineligible_code = deny_code;
            req.session_id = sid;

            auto ticket = sessions.try_reserve(now, req);
            if (!ticket.admitted) {
                request_close(ticket.reject_code);
                stage = proto::Stage::closed;
                return;
            }
            session_gen = ticket.generation;
            session_features = ticket.features;
            session_grants = ticket.grants;

            // Probe the actual configured desktop while the slot is reserved.
            // Do not send even a prefix of Ready to a locked desktop.
            if (hooks.input_sink_factory) {
                try {
                    input_sink = hooks.input_sink_factory(session_gen);
                } catch (...) {
                    terminate_session(sess::close_failure);
                    return;
                }
                if (!input_sink || !input_sink->is_interactive()) {
                    terminate_session(input_sink ? sess::close_paused : sess::close_failure);
                    return;
                }
            }

            // Encode Ready BEFORE committing Connected.
            proto::v1::Ready ready;
            ready.set_minor(0);
            ready.set_name(desktop_name.empty() ? "TouchDroid Desktop" : desktop_name);
            ready.set_session(ticket.session_id.data(), ticket.session_id.size());
            ready.set_features(ticket.features);
            ready.set_grants(ticket.grants);
            if (!queue_message(ready, proto::Stage::ready)) {
                sessions.rollback_reservation(session_gen);
                session_gen = 0;
                stage = proto::Stage::closed;
                request_close(sess::close_failure);
                return;
            }

            // Only the transport write loop may promote this reservation to active.
            stage = proto::Stage::ready;
            return;
        }

        if (stage != proto::Stage::active || !session_committed ||
            !sessions.authorize_control(session_gen)) {
            terminate_session(sess::close_malformed);
            return;
        }

        if (auto const* ping = std::get_if<proto::v1::Ping>(&msg)) {
            bool recovered = sessions.record_inbound(now, session_gen);
            proto::v1::Pong pong;
            pong.set_nonce(ping->nonce());
            if (!queue_message(pong, proto::Stage::active)) {
                terminate_session(sess::close_failure);
                return;
            }
            if (recovered && hooks.session_changed) hooks.session_changed();
            return;
        }

        if (auto const* pong = std::get_if<proto::v1::Pong>(&msg)) {
            bool recovered = false;
            bool rtt_updated = sessions.record_pong(now, session_gen, pong->nonce(), recovered);
            if ((recovered || rtt_updated) && hooks.session_changed) hooks.session_changed();
            return;
        }

        // Anything else on stream 0 is invalid state / wrong stream.
        terminate_session(sess::close_malformed);
    }

    void handle_input_message(proto::Message const& msg) {
        if (stage != proto::Stage::active || !session_committed) {
            terminate_session(sess::close_malformed);
            return;
        }
        bool recovered = sessions.record_inbound(received_at, session_gen);
        auto record = profile.find(peer_id);
        if (!record) {
            terminate_session(sess::close_revoked);
            return;
        }
        if (input_worker) {
            if (!sessions.authorize_control(session_gen)) {
                terminate_session(sess::close_forbidden);
                return;
            }
            auto op = to_ordered_op(msg);
            if (!op) {
                terminate_session(sess::close_malformed);
                return;
            }
            if (auto reason = input_worker->enqueue(std::move(*op), received_at, required_feature_for_input(msg))) {
                terminate_session(*reason);
                return;
            }
            if (recovered && hooks.session_changed) hooks.session_changed();
            return;
        }
        std::uint32_t required = required_feature_for_input(msg);
        if (std::holds_alternative<proto::v1::Held>(msg)) {
            // Held snapshots require at least buttons or keyboard grant.
            constexpr std::uint32_t held_mask = sess::feature_buttons | sess::feature_keyboard;
            if (!sessions.is_owner(session_gen) ||
                ((session_grants & held_mask) == 0) ||
                ((record->grants & held_mask) == 0)) {
                terminate_session(sess::close_forbidden);
                return;
            }
        } else if (required == 0 || !sessions.authorize(session_gen, required, record->grants)) {
            terminate_session(sess::close_forbidden);
            return;
        }
        if (hooks.on_simulated_input) hooks.on_simulated_input(session_gen, peer_id, required);
        if (recovered && hooks.session_changed) hooks.session_changed();
    }

    void handle_clipboard_message(proto::Message& msg) {
        auto read = std::get_if<proto::v1::Read>(&msg);
        auto write = std::get_if<proto::v1::Write>(&msg);
        auto id = read ? read->request() : write ? write->request() : 0;
        if (clip_pending || !id || id != last_clip_id + 1) {
            terminate_session(sess::close_malformed);
            return;
        }
        last_clip_id = id;
        if (sessions.record_inbound(received_at, session_gen) && hooks.session_changed)
            hooks.session_changed();
        auto required = read ? sess::feature_clip_read : sess::feature_clip_write;
        if (!hooks.clipboard_backend_factory) {
            auto record = profile.find(peer_id);
            if (!record) terminate_session(sess::close_revoked);
            else if (!sessions.authorize(session_gen, required, record->grants))
                terminate_session(sess::close_forbidden);
            else if (hooks.on_simulated_input) hooks.on_simulated_input(session_gen, peer_id, required);
            return;
        }
        clip_pending = proto::PendingClipboard{id, read != nullptr};
        clip_deadline = received_at + receiver::clipboard_timeout;
        clip_job = std::make_unique<receiver::ClipboardJob>();
        clip_job->generation = session_gen;
        clip_job->request = id;
        clip_job->read = read != nullptr;
        clip_job->deadline = clip_deadline;
        clip_job->now = hooks.now;
        clip_job->factory = hooks.clipboard_backend_factory;
        if (write) clip_job->text.swap(*write->mutable_text());
        // cancel() fences these short policy queries. Never capture a Peer.
        clip_job->authorized = [store = &profile, pin = peer_id, features = session_features,
                grants = session_grants, required, local = hooks.input_cancelled,
                eligible = hooks.can_admit] {
            if ((local && local(pin)) || (eligible && !eligible()) || !(grants & required))
                return false;
            auto record = store->find(pin);
            return store->ready() && record && (record->grants & features) == grants;
        };
    }

    void queue_clip_result(receiver::ClipboardStatus status, std::string* text = nullptr) {
        proto::Message message{proto::v1::Result{}};
        auto& reply = std::get<proto::v1::Result>(message);
        reply.set_request(clip_pending->request);
        reply.set_status(static_cast<std::uint32_t>(status));
        reply.set_text("");
        if (text && clip_pending->read && status == receiver::ClipboardStatus::success)
            reply.mutable_text()->swap(*text);
        auto packet = proto::encode(message, {proto::Party::desktop, proto::Stage::active, clip_pending});
        receiver::wipe_clipboard(*reply.mutable_text());
        if (!packet || !clip_tx.push(std::move(packet->bytes)))
            terminate_session(sess::close_failure);
    }

    bool check_clipboard() {
        if (clip_pending && clock_now() >= clip_deadline) terminate_session(sess::close_timeout);
        if (!pending_close && hooks.input_cancelled) {
            if (auto code = hooks.input_cancelled(peer_id)) terminate_session(*code);
        }
        // A reply may span many packets, including retransmissions after the
        // request has completed. Recheck the live policy before each send.
        if (!pending_close && !clip_tx.empty()) {
            auto record = profile.find(peer_id);
            if (!record) terminate_session(sess::close_revoked);
            else if (!sessions.authorize_control(session_gen) ||
                     (record->grants & session_features) != session_grants)
                terminate_session(sess::close_forbidden);
            else if (hooks.can_admit && !hooks.can_admit())
                terminate_session(hooks.ineligible_code ? hooks.ineligible_code() : sess::close_paused);
        }
        return !pending_close;
    }

    void pump_clipboard() {
        using Status = receiver::ClipboardStatus;
        if (!check_clipboard() || !clip_tx.pending().empty() || !clip_tx.has_capacity()) return;
        auto required = clip_pending->read ? sess::feature_clip_read : sess::feature_clip_write;
        if (!(session_grants & required)) {
            clip_job.reset();
            queue_clip_result(Status::denied);
            return;
        }
        if (!clipboard) {
            terminate_session(sess::close_failure);
            return;
        }
        if (clip_job) {
            if (!clipboard->submit(std::move(clip_job))) queue_clip_result(Status::unavailable);
        } else if (auto done = clipboard->take(session_gen)) {
            if (done->request == clip_pending->request && check_clipboard())
                queue_clip_result(done->result.status, &done->result.text);
        }
    }

    static int on_stream_open(ngtcp2_conn* c, int64_t id, void* user_data) {
        auto& peer = *static_cast<Peer*>(user_data);
        if (id == 4 && peer.session_committed && (peer.session_features & clipboard_features)) {
            if (ngtcp2_conn_extend_max_stream_offset(c, id, clipboard_window - 4100) != 0)
                return NGTCP2_ERR_CALLBACK_FAILURE;
        }
        return 0;
    }

    static int on_recv_stream_data(ngtcp2_conn* c, uint32_t flags, int64_t stream_id,
                                   uint64_t, uint8_t const* data, size_t size,
                                   void* user_data, void*) {
        auto& peer = *static_cast<Peer*>(user_data);
        if (peer.pending_close) return 0;

        // Pairing path (strictly stream 0 only).
        if (peer.is_pairing) {
            if (!peer.window || stream_id != 0) {
                peer.fail_and_close(pairing::close_malformed);
                return 0;
            }
            if (peer.stage == proto::Stage::closed) {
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
            if (!peer.pending_close && (flags & NGTCP2_STREAM_DATA_FLAG_FIN) && !peer.paired_sent) {
                auto event = peer.reader.unexpected_end();
                if (event.status == proto::Status::close) {
                    peer.fail_and_close(pairing::close_malformed);
                }
            }
            return 0;
        }

        // Control session path (tdp/1).
        if (!peer.control_enabled) {
            peer.request_close(sess::close_auth_failed);
            return 0;
        }

        if (stream_id == 0) {
            std::string_view input(reinterpret_cast<char const*>(data), size);
            while (!input.empty() && !peer.pending_close && peer.stage != proto::Stage::closed) {
                proto::Context ctx{proto::Party::android, peer.stage};
                if (peer.session_committed) ctx.negotiated_features = peer.session_features;
                auto event = peer.reader.consume(input, ctx);
                if (event.status == proto::Status::incomplete) break;
                if (event.status == proto::Status::close) {
                    auto code = event.reason == proto::CloseCode::incompatible
                        ? sess::close_incompatible : sess::close_malformed;
                    peer.terminate_session(code);
                    return 0;
                }
                if (event.status == proto::Status::delivered) {
                    peer.handle_control_message(event.message);
                }
            }
            if (size > 0 && !peer.pending_close) {
                // Replenish receive credit as data is consumed so stream 0 stays open.
                ngtcp2_conn_extend_max_stream_offset(c, stream_id, size);
                ngtcp2_conn_extend_max_offset(c, size);
            }
            if (!peer.pending_close && (flags & NGTCP2_STREAM_DATA_FLAG_FIN)) {
                peer.terminate_session(sess::close_malformed);
            }
            return 0;
        }

        if (stream_id == 2) {
            if (peer.stage != proto::Stage::active || !peer.session_committed) {
                peer.terminate_session(sess::close_malformed);
                return 0;
            }
            if (!peer.input_reader) peer.input_reader = std::make_unique<proto::StreamReader>(2);
            std::string_view input(reinterpret_cast<char const*>(data), size);
            while (!input.empty() && !peer.pending_close && peer.stage != proto::Stage::closed) {
                proto::Context ctx{proto::Party::android, proto::Stage::active};
                ctx.negotiated_features = peer.session_features;
                auto event = peer.input_reader->consume(input, ctx);
                if (event.status == proto::Status::incomplete) break;
                if (event.status == proto::Status::close) {
                    peer.terminate_session(sess::close_malformed);
                    return 0;
                }
                if (event.status == proto::Status::delivered) {
                    peer.handle_input_message(event.message);
                }
            }
            if (size > 0 && !peer.pending_close) {
                ngtcp2_conn_extend_max_stream_offset(c, stream_id, size);
                ngtcp2_conn_extend_max_offset(c, size);
            }
            if (!peer.pending_close && (flags & NGTCP2_STREAM_DATA_FLAG_FIN)) {
                peer.terminate_session(sess::close_malformed);
            }
            return 0;
        }

        if (stream_id == 4) {
            if (!accepts_clipboard_stream(peer.stage == proto::Stage::active && peer.session_committed,
                    peer.session_features, (flags & NGTCP2_STREAM_DATA_FLAG_FIN) != 0)) {
                peer.terminate_session(sess::close_malformed);
                return 0;
            }
            if (!peer.clip_reader) peer.clip_reader = std::make_unique<proto::StreamReader>(4);
            std::string_view input(reinterpret_cast<char const*>(data), size);
            while (!input.empty() && !peer.pending_close && peer.stage != proto::Stage::closed) {
                proto::Context ctx{proto::Party::android, proto::Stage::active};
                ctx.negotiated_features = peer.session_features;
                ctx.pending = peer.clip_pending;
                auto event = peer.clip_reader->consume(input, ctx);
                if (event.status == proto::Status::incomplete) break;
                if (event.status == proto::Status::close) {
                    peer.terminate_session(sess::close_malformed);
                    return 0;
                }
                if (event.status == proto::Status::delivered) {
                    try {
                        peer.handle_clipboard_message(event.message);
                    } catch (...) { peer.terminate_session(sess::close_failure); }
                    if (auto write = std::get_if<proto::v1::Write>(&event.message))
                        receiver::wipe_clipboard(*write->mutable_text());
                }
            }
            if (size > 0 && !peer.pending_close) {
                ngtcp2_conn_extend_max_stream_offset(c, stream_id, size);
                ngtcp2_conn_extend_max_offset(c, size);
            }
            return 0;
        }

        // Unexpected stream ID.
        peer.terminate_session(sess::close_malformed);
        return 0;
    }

    static int on_acked_stream_data(ngtcp2_conn*, int64_t stream_id, uint64_t offset,
                                    uint64_t datalen, void* user_data, void*) {
        auto& peer = *static_cast<Peer*>(user_data);
        if (stream_id == 0) {
            peer.tx_acked = (std::max)(peer.tx_acked, offset + datalen);
            if (!peer.is_pairing) peer.compact_tx();
        } else if (stream_id == 4) {
            peer.clip_tx.acknowledge(offset, datalen);
        }
        return 0;
    }

    static int on_stream_close(ngtcp2_conn*, uint32_t, int64_t stream_id,
                               uint64_t, void* user_data, void*) {
        auto& peer = *static_cast<Peer*>(user_data);
        if (peer.pending_close) return 0;
        if (peer.is_pairing) {
            if (stream_id == 0 && !peer.paired_sent) {
                peer.fail_and_close(pairing::close_auth_failed);
            }
        } else if (peer.control_enabled && (stream_id == 0 || stream_id == 2 || stream_id == 4)) {
            peer.terminate_session(sess::close_malformed);
        }
        return 0;
    }

    static int on_stream_reset(ngtcp2_conn*, int64_t stream_id, uint64_t, uint64_t,
                               void* user_data, void*) {
        auto& peer = *static_cast<Peer*>(user_data);
        if (peer.pending_close) return 0;
        if (peer.is_pairing) {
            if (stream_id == 0 && !peer.paired_sent) {
                peer.fail_and_close(pairing::close_auth_failed);
            }
        } else if (peer.control_enabled && (stream_id == 0 || stream_id == 2 || stream_id == 4)) {
            peer.terminate_session(sess::close_malformed);
        }
        return 0;
    }

    static int on_recv_datagram(ngtcp2_conn*, uint32_t, uint8_t const* data, size_t size,
                                void* user_data) {
        auto& peer = *static_cast<Peer*>(user_data);
        if (peer.pending_close) return 0;
        if (peer.is_pairing) {
            peer.fail_and_close(pairing::close_malformed);
            return 0;
        }
        if (!peer.control_enabled || peer.stage != proto::Stage::active || !peer.session_committed) {
            peer.terminate_session(sess::close_malformed);
            return 0;
        }
        std::string_view view(reinterpret_cast<char const*>(data), size);
        proto::Context ctx{proto::Party::android, proto::Stage::active};
        ctx.negotiated_features = peer.session_features;
        auto event = proto::datagram(view, ctx);
        if (event.status != proto::Status::delivered) {
            // Malformed datagrams are dropped without effects or timer refresh.
            if (peer.sessions.record_malformed_datagram(peer.session_gen)) {
                peer.terminate_session(sess::close_malformed);
            }
            return 0;
        }
        bool recovered = peer.sessions.record_inbound(peer.received_at, peer.session_gen);
        auto record = peer.profile.find(peer.peer_id);
        if (record && peer.sessions.authorize(peer.session_gen, sess::feature_pointer, record->grants)) {
            if (peer.input_worker) {
                peer.input_worker->motion(to_motion_sample(std::get<proto::v1::Motion>(event.message)));
            } else if (peer.hooks.on_simulated_input) {
                peer.hooks.on_simulated_input(peer.session_gen, peer.peer_id, sess::feature_pointer);
            }
        }
        if (recovered && peer.hooks.session_changed) peer.hooks.session_changed();
        return 0;
    }

    Peer(Socket& endpoint, sockaddr_storage source, Profile& identity,
         pairing::Window* pairing_window, std::string name,
         std::function<void()> on_pairing_changed, bool enable_control,
         receiver::SessionController& controller, Quic::ControlHooks& control_hooks,
         SSL_CTX* ctx, ngtcp2_pkt_hd const& hd)
        : socket(endpoint), address(source), profile(identity), window(pairing_window),
          desktop_name(std::move(name)), pairing_changed(std::move(on_pairing_changed)),
          control_enabled(enable_control), sessions(controller), hooks(control_hooks),
          tls(SSL_new(ctx)) {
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
        if (window || control_enabled) {
            cb.recv_stream_data = on_recv_stream_data;
            cb.stream_open = on_stream_open;
            cb.acked_stream_data_offset = on_acked_stream_data;
            cb.stream_close = on_stream_close;
            cb.stream_reset = on_stream_reset;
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
        params.max_datagram_frame_size = sess::min_datagram_limit;
        params.max_idle_timeout = 12 * NGTCP2_SECONDS;
        if (window || control_enabled) {
            // Account for the 4-byte length prefix alongside the 4,096-byte envelope.
            // Only stream 0 is open before Ready; stream 2/4 credit is extended after Ready.
            params.initial_max_data = 8192;
            params.initial_max_stream_data_bidi_local = 4100;
            params.initial_max_stream_data_bidi_remote = 4100;
            params.initial_max_streams_bidi = 1;
            params.initial_max_streams_uni = 0;
            params.initial_max_stream_data_uni = 8196;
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
        if (is_pairing && window && attempt_id != 0 && !attempt_retired && !paired_sent) {
            window->fail_attempt(steady_clock::now(), attempt_id);
        }
        if (!is_pairing && control_enabled && !session_cleaned && session_gen != 0) {
            terminate_session(sess::close_normal);
        }
    }

    void send_close(ngtcp2_conn* c, ngtcp2_pkt_info& info, Time time, std::uint64_t code) {
        uint8_t out[1350];
        // Best-effort Stop on session stream 0 before QUIC application close.
        // Never splice Stop into a partially transmitted Ready frame.
        // A best-effort Stop may otherwise retransmit revoked stream 4 data.
        if (last_clip_id) ngtcp2_conn_shutdown_stream_write(c, 0, 4, code);
        if (!is_pairing && control_enabled && handshake_done && !stop_sent && code <= 9 &&
            tx_offset - tx_base == tx_buffer.size()) {
            stop_sent = true;
            proto::v1::Stop stop_msg;
            stop_msg.set_reason(static_cast<std::uint32_t>(code));
            auto pkt = proto::encode(stop_msg, proto::Context{proto::Party::desktop, proto::Stage::active});
            if (pkt && pkt->channel == proto::Channel::control) {
                ngtcp2_ssize written = -1;
                auto n = ngtcp2_conn_write_stream(
                    c, nullptr, &info, out, sizeof(out), &written,
                    NGTCP2_WRITE_STREAM_FLAG_NONE, 0,
                    reinterpret_cast<uint8_t const*>(pkt->bytes.data()),
                    pkt->bytes.size(), time);
                if (n > 0) socket.send(address, out, static_cast<int>(n));
            }
        }
        ngtcp2_ccerr error;
        ngtcp2_ccerr_default(&error);
        ngtcp2_ccerr_set_application_error(&error, code, nullptr, 0);
        auto n = ngtcp2_conn_write_connection_close(c, nullptr, &info, out, sizeof(out), &error, time);
        if (n > 0) socket.send(address, out, static_cast<int>(n));
    }

    void start_input_worker() {
        // Each worker has one immutable owner. It never reads the listener's
        // mutable SessionController or retains a pointer to this Peer.
        receiver::InputWorker::Policy policy;
        policy.grants = session_grants;
        policy.now = hooks.now;
        policy.initial_smoothing = hooks.initial_smoothing;
        policy.on_failure = hooks.on_input_failure;
        policy.cancelled = [store = &profile, pin = peer_id, features = session_features,
                            grants = session_grants, can_admit = hooks.can_admit,
                            denied = hooks.ineligible_code, local = hooks.input_cancelled]()
                            -> std::optional<std::uint64_t> {
            if (local) if (auto code = local(pin)) return code;
            if (can_admit && !can_admit()) return denied ? denied() : sess::close_paused;
            auto record = store->find(pin);
            if (!record) return sess::close_revoked;
            if ((record->grants & features) != grants) return sess::close_forbidden;
            return std::nullopt;
        };
        if (hooks.on_simulated_input) {
            policy.applied = [notify = hooks.on_simulated_input, gen = session_gen, pin = peer_id]
                             (std::uint32_t feature) { notify(gen, pin, feature); };
        }
        input_worker = std::make_unique<receiver::InputWorker>(*input_sink, std::move(policy));
    }

    // Flow control can postpone Ready across many worker iterations. Revalidate
    // before sending each fragment and again before publishing the session.
    bool check_ready(bool commit) {
        auto record = profile.find(peer_id);
        auto now = clock_now();
        if (now - handshake_done_at >= sess::admission_timeout) {
            terminate_session(sess::close_timeout);
        } else if (!profile.ready() || !record) {
            terminate_session(record ? sess::close_auth_failed : sess::close_revoked);
        } else if (input_sink && !input_sink->is_interactive()) {
            terminate_session(sess::close_paused);
        } else if (hooks.can_admit && !hooks.can_admit()) {
            terminate_session(hooks.ineligible_code ? hooks.ineligible_code() : sess::close_paused);
        } else if (hooks.network_generation != sessions.current_network_generation() ||
                   !sessions.reservation_matches(session_gen, record->grants)) {
            terminate_session(sess::close_forbidden);
        } else if (!commit) {
            return true;
        } else if (sessions.commit_ready(now, session_gen, true, record->grants)) {
            session_committed = true;
            stage = proto::Stage::active;
            if (input_sink) start_input_worker();
            if (hooks.clipboard_backend_factory && (session_grants & clipboard_features)) {
                if (!hooks.clipboard_worker)
                    hooks.clipboard_worker = std::make_shared<receiver::ClipboardWorker>();
                clipboard = hooks.clipboard_worker;
            }
            grant_channel_credits();
            if (hooks.session_changed) hooks.session_changed();
            return true;
        } else {
            terminate_session(sess::close_failure);
        }
        return false;
    }

    bool process(uint8_t const* data = nullptr, size_t length = 0) {
        auto c = conn.get();
        auto time = now_ns();
        if (!handshake_done && time - created >= 5 * NGTCP2_SECONDS) return false;
        ngtcp2_pkt_info info{};
        // All callbacks for a packet share the time at which it entered the worker.
        // A late packet must not refresh the clock or dispatch work before tick().
        if (data && !is_pairing && control_enabled) {
            received_at = clock_now();
            if (clip_pending && received_at >= clip_deadline) terminate_session(sess::close_timeout);
            if (session_committed && input_worker) {
                if (auto code = input_worker->poll(received_at)) terminate_session(*code);
            }
            if (!pending_close && session_committed && sessions.silence_expired(received_at, session_gen)) {
                terminate_session(sess::close_timeout);
            }
        }
        if (pending_close) {
            send_close(c, info, time, *pending_close);
            return false;
        }
        if (data && ngtcp2_conn_read_pkt(c, &path, &info, data, length, time) != 0) return false;
        if (ngtcp2_conn_get_expiry2(c) <= time && ngtcp2_conn_handle_expiry(c, time) != 0) return false;

        // Detect newly completed handshake.
        bool now_done = ngtcp2_conn_get_handshake_completed2(c) != 0;
        if (now_done && !handshake_done && (window || control_enabled)) {
            handshake_done = true;
            if (!is_pairing && control_enabled) {
                auto local_params = ngtcp2_conn_get_local_transport_params2(c);
                bool fresh_ok = SSL_version(tls.get()) == TLS1_3_VERSION &&
                    !SSL_session_reused(tls.get()) &&
                    !SSL_early_data_accepted(tls.get()) &&
                    selected_alpn(tls.get()) == "tdp/1"sv &&
                    local_params && local_params->max_datagram_frame_size >= sess::min_datagram_limit;
                if (!fresh_ok) {
                    request_close(sess::close_incompatible);
                } else {
                    handshake_done_at = clock_now();
                    stage = proto::Stage::hello;
                }
            }
        }

        // Advance control-session admission deadline and liveness timers.
        if (!pending_close && handshake_done && !is_pairing && control_enabled) {
            auto now = clock_now();
            if (!session_committed) {
                if (now - handshake_done_at >= sess::admission_timeout) {
                    terminate_session(sess::close_timeout);
                }
            } else {
                // Re-verify trust, grants and host availability every tick.
                auto record = profile.find(peer_id);
                if (!profile.ready()) {
                    terminate_session(sess::close_auth_failed);
                } else if (!record.has_value()) {
                    terminate_session(sess::close_revoked);
                } else if (!data && input_sink && !input_sink->is_interactive()) {
                    terminate_session(sess::close_paused);
                } else if (hooks.can_admit && !hooks.can_admit()) {
                    terminate_session(hooks.ineligible_code ? hooks.ineligible_code() : sess::close_paused);
                } else if ((record->grants & session_features) != session_grants) {
                    terminate_session(sess::close_forbidden);
                } else {
                    if (input_worker) {
                        if (auto code = input_worker->poll(now)) {
                            terminate_session(*code);
                            send_close(c, info, time, *pending_close);
                            return false;
                        }
                    }
                    auto t = sessions.tick(now, session_gen);
                    if (t.expired) {
                        terminate_session(t.close_code, t.expired_generation);
                    } else {
                        if (t.send_ping) {
                            proto::v1::Ping ping;
                            ping.set_nonce(t.ping_nonce);
                            if (queue_message(ping, proto::Stage::active)) {
                                sessions.record_ping_sent(now, session_gen, t.ping_nonce);
                            } else {
                                terminate_session(sess::close_failure);
                            }
                        }
                        if (t.state_changed && hooks.session_changed) hooks.session_changed();
                    }
                }
            }
        }

        if (!pending_close && clip_pending) {
            try { pump_clipboard(); }
            catch (...) { terminate_session(sess::close_failure); }
        }
        if (pending_close) {
            send_close(c, info, time, *pending_close);
            return false;
        }

        if (handshake_done && ((!window && !control_enabled) || (!is_pairing && !control_enabled))) {
            // Legacy preview constructor closes before admission.
            send_close(c, info, time, pairing::close_auth_failed);
            return false;
        }

        // Stream 0 first. Share the six-packet budget with clipboard and QUIC.
        uint8_t out[1350];
        for (int i = 0; i < 6; ++i) {
            if ((clip_pending || !clip_tx.empty()) && !check_clipboard()) {
                send_close(c, info, time, *pending_close);
                return false;
            }
            ngtcp2_ssize n = 0;
            const std::size_t pending_index = tx_offset - tx_base;
            if (handshake_done && pending_index < tx_buffer.size()) {
                if (stage == proto::Stage::ready && !check_ready(false)) {
                    send_close(c, info, time, *pending_close);
                    return false;
                }
                ngtcp2_ssize written = -1;
                uint32_t wflags = tx_fin ? NGTCP2_WRITE_STREAM_FLAG_FIN : NGTCP2_WRITE_STREAM_FLAG_NONE;
                n = ngtcp2_conn_write_stream(
                    c, nullptr, &info, out, sizeof(out), &written, wflags, 0,
                    reinterpret_cast<uint8_t const*>(tx_buffer.data() + pending_index),
                    tx_buffer.size() - pending_index, time);
                if (n == NGTCP2_ERR_STREAM_DATA_BLOCKED) {
                    // Keep servicing QUIC until the peer grants credit or the deadline wins.
                    n = ngtcp2_conn_write_pkt(c, nullptr, &info, out, sizeof(out), time);
                }
                if (n < 0) {
                    if (!is_pairing && control_enabled) terminate_session(sess::close_failure);
                    return false;
                }
                if (written > 0) {
                    tx_offset += static_cast<std::size_t>(written);
                    if (paired_sent && (tx_offset - tx_base) == tx_buffer.size() && paired_written_at == 0) {
                        paired_written_at = time;
                    }
                }
            } else if (auto bytes = clip_tx.pending(); !bytes.empty()) {
                ngtcp2_ssize written = -1;
                n = ngtcp2_conn_write_stream(c, nullptr, &info, out, sizeof(out), &written,
                    NGTCP2_WRITE_STREAM_FLAG_NONE, 4,
                    reinterpret_cast<uint8_t const*>(bytes.data()), bytes.size(), time);
                if (n == NGTCP2_ERR_STREAM_DATA_BLOCKED)
                    n = ngtcp2_conn_write_pkt(c, nullptr, &info, out, sizeof(out), time);
                if (n < 0) {
                    terminate_session(sess::close_failure);
                    return false;
                }
                if (written > 0) {
                    clip_tx.submitted(static_cast<std::size_t>(written));
                    if (clip_tx.pending().empty()) clip_pending.reset();
                }
            } else {
                n = ngtcp2_conn_write_pkt(c, nullptr, &info, out, sizeof(out), time);
                if (n < 0) return false;
            }
            if (!n) break;
            if (!socket.send(address, out, static_cast<int>(n)) && stage == proto::Stage::ready) {
                terminate_session(sess::close_failure);
                return false;
            }
            if (stage == proto::Stage::ready && tx_offset - tx_base == tx_buffer.size() &&
                !check_ready(true)) {
                send_close(c, info, time, *pending_close);
                return false;
            }
        }

        // Pace the bounded batch as a unit. Updating after each packet can
        // restrict bulk replies to one datagram per listener wakeup.
        ngtcp2_conn_update_pkt_tx_time(c, time);

        // Legacy constructor updates handshake_done after flushing HANDSHAKE_DONE,
        // closing on the subsequent pump so isolated transport probes see confirmed.
        if (!window && !control_enabled) {
            handshake_done = ngtcp2_conn_get_handshake_completed2(c) != 0;
        }

        // Close gracefully with code 0 once Paired has been ACKed (or after 300ms grace).
        if (paired_sent && (tx_offset - tx_base) == tx_buffer.size()) {
            if (tx_acked >= tx_offset ||
                (paired_written_at != 0 && time - paired_written_at >= 300 * NGTCP2_MILLISECONDS)) {
                send_close(c, info, time, pairing::close_normal);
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
    bool control_enabled{};
    Quic::ControlHooks hooks{};
    receiver::SessionController sessions;
    bssl::UniquePtr<SSL_CTX> ctx{SSL_CTX_new(TLS_method())};
    std::vector<std::unique_ptr<Peer>> peers;
    ngtcp2_tstamp interval{};
    unsigned attempts{};

    Engine(Profile& identity, bool open, pairing::Window* window,
           std::string name, std::function<void()> on_change,
           bool enable_control, Quic::ControlHooks control_hooks)
        : profile(identity), alpn{open, window}, desktop_name(std::move(name)),
          pairing_changed(std::move(on_change)),
          control_enabled(enable_control), hooks(std::move(control_hooks)) {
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
    : engine_(std::make_unique<Engine>(profile, open, nullptr, std::string{}, nullptr,
                                       false, ControlHooks{})) {}

Quic::Quic(Profile& profile, pairing::Window& window, std::string desktop_name,
           std::function<void()> pairing_changed, ControlHooks hooks)
    : engine_(std::make_unique<Engine>(profile, false, &window,
                                       std::move(desktop_name), std::move(pairing_changed),
                                       true, std::move(hooks))) {}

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

void Quic::set_network_generation(std::uint64_t generation) {
    if (generation != engine_->hooks.network_generation) close_all_sessions(sess::close_paused);
    engine_->hooks.network_generation = generation;
}

bool Quic::session_occupied() const {
    return engine_->sessions.slot_occupied();
}

receiver::SessionView Quic::session_snapshot() const {
    return engine_->sessions.snapshot();
}

void Quic::close_session(std::uint64_t code) {
    for (auto& p : engine_->peers) {
        if (!p->is_pairing && p->session_gen != 0) {
            p->terminate_session(code);
        }
    }
    engine_->sessions.terminate_current(code);
}

void Quic::close_session_if_peer(Profile::Id const& pin, std::uint64_t code) {
    for (auto& p : engine_->peers) {
        if (!p->is_pairing && p->peer_verified && p->peer_id == pin) {
            p->terminate_session(code);
        }
    }
}

void Quic::close_session_if_grants_changed(Profile::Id const& pin, unsigned new_grants) {
    for (auto& p : engine_->peers) {
        if (!p->is_pairing && p->session_committed && p->peer_id == pin) {
            std::uint32_t expected = p->session_features & new_grants;
            if (expected != p->session_grants) {
                p->terminate_session(sess::close_forbidden);
            }
        }
    }
}

void Quic::close_all_sessions(std::uint64_t code) {
    for (auto& p : engine_->peers) {
        if (!p->is_pairing && !p->pending_close) {
            p->terminate_session(code);
        }
    }
    engine_->sessions.terminate_current(code);
}

std::uint64_t Quic::last_session_close_code() const {
    return engine_->sessions.last_close_code();
}

bool Quic::has_last_session_close() const {
    return engine_->sessions.has_last_close();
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
                                                   e.desktop_name, e.pairing_changed,
                                                   e.control_enabled, e.sessions, e.hooks,
                                                   e.ctx.get(), header));
            it = std::prev(peers.end());
        }
        if (!(*it)->process(packet, n)) peers.erase(it);
    }
    peers.erase(std::remove_if(peers.begin(), peers.end(), [&](auto& p) {
        if (&p->socket != &socket) return false;
        if (!p->process()) return true;
        if (p->input_worker) p->input_worker->publish();
        return false;
    }), peers.end());
}

void Quic::set_smoothing(bool enabled) {
    engine_->hooks.initial_smoothing = enabled;
    for (auto& peer : engine_->peers) {
        if (peer->input_worker) peer->input_worker->set_smoothing(enabled);
    }
}

bool Quic::wait_input_idle(std::chrono::milliseconds limit) {
    for (auto& peer : engine_->peers)
        if (peer->input_worker && !peer->input_worker->wait_idle(limit)) return false;
    return true;
}
} // namespace touchdroid::windows::network
