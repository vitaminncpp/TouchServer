#include <touchdroid/pairing.hpp>
#include "qrcodegen.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <stdexcept>

namespace touchdroid::windows::pairing {
namespace {
using namespace std::chrono;

int ceil_seconds(Time now, Time deadline) noexcept {
    if (now >= deadline) return 0;
    return static_cast<int>(ceil<seconds>(deadline - now).count());
}
} // namespace

std::string base64url_encode(std::uint8_t const* data, std::size_t size) {
    static constexpr char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    out.reserve(((size + 2) / 3) * 4);
    for (std::size_t i = 0; i < size; i += 3) {
        std::uint32_t v = static_cast<std::uint32_t>(data[i]) << 16;
        if (i + 1 < size) v |= static_cast<std::uint32_t>(data[i + 1]) << 8;
        if (i + 2 < size) v |= static_cast<std::uint32_t>(data[i + 2]);
        out.push_back(alphabet[(v >> 18) & 63]);
        out.push_back(alphabet[(v >> 12) & 63]);
        if (i + 1 < size) out.push_back(alphabet[(v >> 6) & 63]);
        if (i + 2 < size) out.push_back(alphabet[v & 63]);
    }
    return out;
}

std::string percent_encode_host(std::string_view host) {
    // Strip any Windows interface scope (e.g., %12 on link-local IPv6).
    if (auto pct = host.find('%'); pct != std::string_view::npos) {
        host = host.substr(0, pct);
    }
    // Strip surrounding brackets if a caller accidentally supplied them.
    if (host.size() >= 2 && host.front() == '[' && host.back() == ']') {
        host = host.substr(1, host.size() - 2);
    }
    static constexpr char hex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(host.size() + 16);
    for (unsigned char ch : host) {
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
            (ch >= '0' && ch <= '9') || ch == '-' || ch == '.' || ch == '_' || ch == '~') {
            out.push_back(static_cast<char>(ch));
        } else {
            out.push_back('%');
            out.push_back(hex[ch >> 4]);
            out.push_back(hex[ch & 15]);
        }
    }
    return out;
}

std::string format_qr_uri(std::string_view host, unsigned port,
                          protocol::DeviceId const& desktop_id,
                          WindowId const& window_id,
                          QrSecret const& secret,
                          std::int64_t unix_expires) {
    std::string uri = "touchdroid://pair/v1?host=";
    uri += percent_encode_host(host);
    uri += "&port=";
    uri += std::to_string(port);
    uri += "&id=";
    uri += base64url_encode(desktop_id.data(), desktop_id.size());
    uri += "&window=";
    uri += base64url_encode(window_id.data(), window_id.size());
    uri += "&secret=";
    uri += base64url_encode(secret.data(), secret.size());
    uri += "&expires=";
    uri += std::to_string(unix_expires);
    return uri;
}

QrMatrix render_qr(std::string_view uri) {
    if (uri.empty()) return {};
    std::string copy(uri);
    const auto code = qrcodegen::QrCode::encodeText(copy.c_str(), qrcodegen::QrCode::Ecc::MEDIUM);
    constexpr int quiet = 4;
    const int modules = code.getSize();
    const int total = modules + 2 * quiet;
    QrMatrix result;
    result.size = total;
    result.dark.assign(static_cast<std::size_t>(total) * total, 0);
    for (int y = 0; y < modules; ++y) {
        for (int x = 0; x < modules; ++x) {
            if (code.getModule(x, y)) {
                result.dark[static_cast<std::size_t>(y + quiet) * total + (x + quiet)] = 1;
            }
        }
    }
    secure_clear(copy.data(), copy.size());
    return result;
}

bool constant_time_equal(std::uint8_t const* a, std::uint8_t const* b, std::size_t size) noexcept {
    volatile std::uint8_t diff = 0;
    for (std::size_t i = 0; i < size; ++i) {
        diff = static_cast<std::uint8_t>(diff | (a[i] ^ b[i]));
    }
    return diff == 0;
}

void secure_clear(void* data, std::size_t size) noexcept {
    if (data && size) {
        SecureZeroMemory(data, size);
    }
}

bool random_bytes(std::uint8_t* out, std::size_t size) noexcept {
    if (!out || !size) return false;
    return BCRYPT_SUCCESS(BCryptGenRandom(nullptr, out, static_cast<ULONG>(size),
                                          BCRYPT_USE_SYSTEM_PREFERRED_RNG));
}

bool random_pin(PinCode& out) noexcept {
    // Unbiased uniform sampling over [0, 999999] using rejection sampling.
    constexpr std::uint32_t limit = 4294000000u; // Largest multiple of 1,000,000 <= 2^32.
    std::uint32_t sample = 0;
    for (int attempt = 0; attempt < 32; ++attempt) {
        if (!random_bytes(reinterpret_cast<std::uint8_t*>(&sample), sizeof(sample))) return false;
        if (sample < limit) {
            std::uint32_t value = sample % 1000000u;
            for (int i = 5; i >= 0; --i) {
                out[static_cast<std::size_t>(i)] = static_cast<char>('0' + (value % 10u));
                value /= 10u;
            }
            return true;
        }
    }
    return false;
}

Window::~Window() {
    wipe_credentials();
}

void Window::wipe_credentials() noexcept {
    secure_clear(window_.data(), window_.size());
    secure_clear(secret_.data(), secret_.size());
    secure_clear(pin_.data(), pin_.size());
    if (!qr_uri_.empty()) secure_clear(qr_uri_.data(), qr_uri_.size());
    qr_uri_.clear();
    if (!qr_.dark.empty()) secure_clear(qr_.dark.data(), qr_.dark.size());
    qr_.dark.clear();
    qr_.size = 0;
    has_credentials_ = false;
    attempt_id_ = 0;
    attempt_deadline_ = {};
    peer_id_ = {};
    peer_label_.clear();
    peer_existing_grants_.reset();
}

void Window::enter_cooldown(Time now) {
    wipe_credentials();
    phase_ = PairingPhase::cooldown;
    cooldown_end_ = now + cooldown_duration;
    window_end_ = {};
    unix_expires_ = 0;
}

bool Window::rate_limited(Time now, std::string_view source_key) {
    // Prune stale buckets to bound memory.
    for (auto it = rates_.begin(); it != rates_.end(); ) {
        auto& ts = it->second.timestamps;
        ts.erase(std::remove_if(ts.begin(), ts.end(), [&](Time t) {
            return now - t >= rate_window;
        }), ts.end());
        if (ts.empty()) it = rates_.erase(it);
        else ++it;
    }
    if (rates_.size() >= 256 && rates_.find(std::string(source_key)) == rates_.end()) {
        return true;
    }
    auto& bucket = rates_[std::string(source_key)];
    if (bucket.timestamps.size() >= max_attempts_per_source) {
        return true;
    }
    bucket.timestamps.push_back(now);
    return false;
}

bool Window::open(Time now, std::int64_t unix_now, std::string_view host, unsigned port,
                  protocol::DeviceId const& desktop_id) {
    tick(now);
    if (phase_ == PairingPhase::cooldown) return false;
    if (phase_ == PairingPhase::open || phase_ == PairingPhase::pending_approval) {
        return false;
    }
    WindowId new_window{};
    QrSecret new_secret{};
    PinCode new_pin{};
    if (!random_bytes(new_window.data(), new_window.size()) ||
        !random_bytes(new_secret.data(), new_secret.size()) ||
        !random_pin(new_pin)) {
        secure_clear(new_window.data(), new_window.size());
        secure_clear(new_secret.data(), new_secret.size());
        secure_clear(new_pin.data(), new_pin.size());
        return false;
    }
    window_ = new_window;
    secret_ = new_secret;
    pin_ = new_pin;
    secure_clear(new_window.data(), new_window.size());
    secure_clear(new_secret.data(), new_secret.size());
    secure_clear(new_pin.data(), new_pin.size());

    window_end_ = now + window_duration;
    unix_expires_ = unix_now + duration_cast<seconds>(window_duration).count();
    failures_ = 0;
    has_credentials_ = true;
    phase_ = PairingPhase::open;
    if (!host.empty() && port > 0 && port <= 65535) {
        qr_uri_ = format_qr_uri(host, port, desktop_id, window_, secret_, unix_expires_);
        qr_ = render_qr(qr_uri_);
    }
    return true;
}

void Window::update_endpoint(std::string_view host, unsigned port,
                             protocol::DeviceId const& desktop_id) {
    if (!has_credentials_ || phase_ == PairingPhase::closed || phase_ == PairingPhase::cooldown) return;
    if (!qr_uri_.empty()) secure_clear(qr_uri_.data(), qr_uri_.size());
    qr_uri_.clear();
    if (!qr_.dark.empty()) secure_clear(qr_.dark.data(), qr_.dark.size());
    qr_.dark.clear();
    qr_.size = 0;
    if (!host.empty() && port > 0 && port <= 65535) {
        qr_uri_ = format_qr_uri(host, port, desktop_id, window_, secret_, unix_expires_);
        qr_ = render_qr(qr_uri_);
    }
}

void Window::close() {
    wipe_credentials();
    if (phase_ != PairingPhase::cooldown) {
        phase_ = PairingPhase::closed;
        window_end_ = {};
        unix_expires_ = 0;
        failures_ = 0;
    }
}

bool Window::tick(Time now, std::uint64_t* expired_attempt_out) {
    if (expired_attempt_out) *expired_attempt_out = 0;
    if (phase_ == PairingPhase::cooldown) {
        if (now >= cooldown_end_) {
            phase_ = PairingPhase::closed;
            cooldown_end_ = {};
            failures_ = 0;
            return true;
        }
        return false;
    }
    if (phase_ == PairingPhase::closed) return false;
    if (now >= window_end_) {
        if (expired_attempt_out) *expired_attempt_out = attempt_id_;
        wipe_credentials();
        phase_ = PairingPhase::closed;
        window_end_ = {};
        unix_expires_ = 0;
        failures_ = 0;
        return true;
    }
    if (attempt_id_ != 0 && now >= attempt_deadline_) {
        auto timed_out = attempt_id_;
        if (expired_attempt_out) *expired_attempt_out = timed_out;
        if (step_ == AttemptStep::approval) {
            // Approval timeout ends the window.
            wipe_credentials();
            phase_ = PairingPhase::closed;
            window_end_ = {};
            unix_expires_ = 0;
            failures_ = 0;
            return true;
        }
        // Proof timeout counts toward the five-attempt limit.
        fail_attempt(now, timed_out);
        return true;
    }
    return false;
}

std::uint64_t Window::handshake_rejection(Time now, std::string_view source_key) {
    tick(now);
    if (phase_ == PairingPhase::cooldown) return close_cooldown;
    if (phase_ == PairingPhase::closed) return close_auth_failed;
    if (attempt_id_ != 0 || phase_ == PairingPhase::pending_approval) return close_busy;
    if (rate_limited(now, source_key)) return close_busy;
    return close_normal;
}

BeginResult Window::begin_attempt(Time now, std::string_view source_key,
                                  protocol::DeviceId const& peer_id,
                                  std::uint64_t& out_attempt_id) {
    out_attempt_id = 0;
    tick(now);
    if (phase_ == PairingPhase::cooldown) return BeginResult::cooldown;
    if (phase_ == PairingPhase::closed) return BeginResult::closed;
    if (attempt_id_ != 0 || phase_ == PairingPhase::pending_approval) return BeginResult::busy;
    if (rate_limited(now, source_key)) return BeginResult::rate_limited;
    attempt_id_ = next_attempt_id_++;
    step_ = AttemptStep::proof;
    attempt_deadline_ = (std::min)(now + proof_timeout, window_end_);
    peer_id_ = peer_id;
    peer_label_.clear();
    peer_existing_grants_.reset();
    out_attempt_id = attempt_id_;
    return BeginResult::accepted;
}

void Window::fail_attempt(Time now, std::uint64_t attempt_id) {
    if (attempt_id == 0 || attempt_id != attempt_id_) return;
    attempt_id_ = 0;
    attempt_deadline_ = {};
    peer_id_ = {};
    peer_label_.clear();
    peer_existing_grants_.reset();
    if (phase_ == PairingPhase::closed || phase_ == PairingPhase::cooldown) return;
    phase_ = PairingPhase::open;
    ++failures_;
    if (failures_ >= max_failures) {
        enter_cooldown(now);
    }
}

bool Window::enter_approval(Time now, std::uint64_t attempt_id, std::string label,
                            std::optional<unsigned> existing_grants) {
    tick(now);
    if (phase_ != PairingPhase::open || attempt_id == 0 || attempt_id != attempt_id_) return false;
    phase_ = PairingPhase::pending_approval;
    step_ = AttemptStep::approval;
    attempt_deadline_ = (std::min)(now + approval_timeout, window_end_);
    peer_label_ = std::move(label);
    peer_existing_grants_ = existing_grants;
    return true;
}

bool Window::can_approve(Time now, std::uint64_t attempt_id, protocol::DeviceId& out_peer_id,
                         std::string& out_label) const {
    if (phase_ != PairingPhase::pending_approval || attempt_id == 0 || attempt_id != attempt_id_)
        return false;
    if (now >= window_end_ || now >= attempt_deadline_) return false;
    out_peer_id = peer_id_;
    out_label = peer_label_;
    return true;
}

void Window::consume(std::uint64_t attempt_id) {
    if (attempt_id == 0 || attempt_id != attempt_id_) return;
    wipe_credentials();
    phase_ = PairingPhase::closed;
    window_end_ = {};
    unix_expires_ = 0;
    failures_ = 0;
}

void Window::cancel_pending(std::uint64_t attempt_id) {
    if (attempt_id == 0 || attempt_id != attempt_id_) return;
    wipe_credentials();
    phase_ = PairingPhase::closed;
    window_end_ = {};
    unix_expires_ = 0;
    failures_ = 0;
}

bool Window::is_open(Time now) const noexcept {
    return (phase_ == PairingPhase::open || phase_ == PairingPhase::pending_approval) &&
           now < window_end_;
}

bool Window::has_attempt(std::uint64_t attempt_id) const noexcept {
    return attempt_id != 0 && attempt_id == attempt_id_;
}

std::optional<WindowId> Window::window_id() const noexcept {
    if (!has_credentials_ || phase_ == PairingPhase::closed || phase_ == PairingPhase::cooldown)
        return std::nullopt;
    return window_;
}

std::optional<QrSecret> Window::qr_secret() const noexcept {
    if (!has_credentials_ || phase_ != PairingPhase::open) return std::nullopt;
    return secret_;
}

std::optional<PinCode> Window::pin_code() const noexcept {
    if (!has_credentials_ || phase_ != PairingPhase::open) return std::nullopt;
    return pin_;
}

PairingView Window::view(Time now) const {
    PairingView v;
    v.phase = phase_;
    v.failures = failures_;
    if (phase_ == PairingPhase::cooldown) {
        v.cooldown_seconds = ceil_seconds(now, cooldown_end_);
        return v;
    }
    if (phase_ == PairingPhase::closed) {
        return v;
    }
    v.remaining_seconds = ceil_seconds(now, window_end_);
    if (phase_ == PairingPhase::open && has_credentials_) {
        v.pin.assign(pin_.data(), pin_.size());
        v.qr_uri = qr_uri_;
        v.qr = qr_;
    } else if (phase_ == PairingPhase::pending_approval && attempt_id_ != 0) {
        PendingPeer pending;
        pending.attempt_id = attempt_id_;
        pending.id = peer_id_;
        pending.label = peer_label_;
        pending.existing_grants = peer_existing_grants_;
        pending.remaining_seconds = ceil_seconds(now, attempt_deadline_);
        v.pending = std::move(pending);
    }
    return v;
}
} // namespace touchdroid::windows::pairing
