#pragma once

#include <touchdroid/protocol.hpp>
#include <array>
#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace touchdroid::windows {
enum class PairingPhase { closed, open, pending_approval, cooldown };

struct QrMatrix {
    int size{};                // Total width/height in modules, including quiet zone.
    std::vector<uint8_t> dark; // Row-major 0 = white, 1 = black.
};

struct PendingPeer {
    std::uint64_t attempt_id{};
    protocol::DeviceId id{};
    std::string label;
    std::optional<unsigned> existing_grants; // Present when re-pairing an already trusted device.
    int remaining_seconds{};
};

// Read-only view for the UI. Secrets exist ONLY while phase == open and are
// zeroed immediately on expiry, dismissal, cooldown, approval or denial.
struct PairingView {
    PairingPhase phase{PairingPhase::closed};
    int remaining_seconds{};
    int cooldown_seconds{};
    unsigned failures{};
    std::string pin;    // Six ASCII digits with leading zeros when phase == open.
    std::string qr_uri; // touchdroid://pair/v1?... when phase == open.
    QrMatrix qr;        // Quiet zone included (white background).
    std::optional<PendingPeer> pending;
};

namespace pairing {
using Clock = std::chrono::steady_clock;
using Time = Clock::time_point;
using WindowId = std::array<std::uint8_t, 16>;
using QrSecret = std::array<std::uint8_t, 32>;
using PinCode = std::array<char, 6>;

constexpr std::uint64_t close_normal = 0;
constexpr std::uint64_t close_auth_failed = 2;
constexpr std::uint64_t close_busy = 3;
constexpr std::uint64_t close_paused = 4;
constexpr std::uint64_t close_malformed = 6;
constexpr std::uint64_t close_timeout = 7;
constexpr std::uint64_t close_failure = 9;
constexpr std::uint64_t close_cooldown = 10;

constexpr auto window_duration = std::chrono::minutes(5);
constexpr auto proof_timeout = std::chrono::seconds(30);
constexpr auto approval_timeout = std::chrono::seconds(60);
constexpr auto cooldown_duration = std::chrono::seconds(60);
constexpr unsigned max_failures = 5;

constexpr auto rate_window = std::chrono::seconds(10);
constexpr unsigned max_attempts_per_source = 4;

// RFC 4648 section 5 unpadded base64url.
std::string base64url_encode(std::uint8_t const* data, std::size_t size);
// Percent-encodes an IP literal without brackets. Strips any Windows %scope suffix.
std::string percent_encode_host(std::string_view host);
// Formats touchdroid://pair/v1?host=H&port=P&id=D&window=W&secret=S&expires=T.
std::string format_qr_uri(std::string_view host, unsigned port,
                          protocol::DeviceId const& desktop_id,
                          WindowId const& window_id,
                          QrSecret const& secret,
                          std::int64_t unix_expires);
// Renders an ASCII QR payload with medium ECC and a 4-module white quiet zone.
QrMatrix render_qr(std::string_view uri);
bool constant_time_equal(std::uint8_t const* a, std::uint8_t const* b, std::size_t size) noexcept;
void secure_clear(void* data, std::size_t size) noexcept;
bool random_bytes(std::uint8_t* out, std::size_t size) noexcept;
bool random_pin(PinCode& out) noexcept;

enum class BeginResult { accepted, closed, cooldown, busy, rate_limited };
enum class AttemptStep { proof, approval };

// Single-threaded state machine owned by the listener worker. All timers use
// the injected monotonic Time so unit tests remain deterministic.
class Window {
public:
    Window() = default;
    ~Window();
    Window(Window const&) = delete;
    Window& operator=(Window const&) = delete;

    // Opens a fresh 5-minute window using the OS CSPRNG. Fails if in cooldown.
    bool open(Time now, std::int64_t unix_now, std::string_view host, unsigned port,
              protocol::DeviceId const& desktop_id);
    // Closes immediately, wiping all credentials and cancelling any pending attempt.
    void close();
    // Advances timers; returns true if phase, countdown or active attempt changed.
    // Sets expired_attempt_out to the attempt ID that timed out, if any.
    bool tick(Time now, std::uint64_t* expired_attempt_out = nullptr);

    // Checks whether a new tdp-pair/1 handshake may proceed.
    std::uint64_t handshake_rejection(Time now, std::string_view source_key);

    // Reserves the single attempt slot after handshake completion.
    BeginResult begin_attempt(Time now, std::string_view source_key,
                              protocol::DeviceId const& peer_id,
                              std::uint64_t& out_attempt_id);
    // Records a failed, abandoned or timed-out attempt. Returns close code to apply.
    // Triggers 60-second cooldown and wipes credentials on the 5th failure.
    void fail_attempt(Time now, std::uint64_t attempt_id);

    // Marks the active attempt as having completed proof and awaiting local approval.
    bool enter_approval(Time now, std::uint64_t attempt_id, std::string label,
                        std::optional<unsigned> existing_grants);
    // Validates the local approval decision. Does NOT consume the window yet so
    // the caller can save to the trust store first, then call consume() or fail_approval().
    bool can_approve(Time now, std::uint64_t attempt_id, protocol::DeviceId& out_peer_id,
                     std::string& out_label) const;
    // Consumes the window after a successful trust store save.
    void consume(std::uint64_t attempt_id);
    // Cancels a pending approval (deny or persistence failure) and closes the window.
    void cancel_pending(std::uint64_t attempt_id);

    bool is_open(Time now) const noexcept;
    bool has_attempt(std::uint64_t attempt_id) const noexcept;
    std::optional<WindowId> window_id() const noexcept;
    std::optional<QrSecret> qr_secret() const noexcept;
    std::optional<PinCode> pin_code() const noexcept;
    std::uint64_t active_attempt() const noexcept { return attempt_id_; }
    PairingView view(Time now) const;
    void update_endpoint(std::string_view host, unsigned port, protocol::DeviceId const& desktop_id);

private:
    struct RateBucket {
        std::vector<Time> timestamps;
    };
    void wipe_credentials() noexcept;
    void enter_cooldown(Time now);
    bool rate_limited(Time now, std::string_view source_key);

    PairingPhase phase_{PairingPhase::closed};
    Time window_end_{};
    std::int64_t unix_expires_{};
    Time cooldown_end_{};
    unsigned failures_{};

    WindowId window_{};
    QrSecret secret_{};
    PinCode pin_{};
    std::string qr_uri_;
    QrMatrix qr_;
    bool has_credentials_{};

    std::uint64_t next_attempt_id_{1};
    std::uint64_t attempt_id_{};
    AttemptStep step_{AttemptStep::proof};
    Time attempt_deadline_{};
    protocol::DeviceId peer_id_{};
    std::string peer_label_;
    std::optional<unsigned> peer_existing_grants_;

    std::map<std::string, RateBucket> rates_;
};
} // namespace pairing
} // namespace touchdroid::windows
