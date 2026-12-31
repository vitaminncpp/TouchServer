#pragma once

#include <touchdroid/session.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace touchdroid::receiver {
namespace input {
constexpr std::int64_t pointer_units_per_pixel = 256;
constexpr std::int64_t scroll_units_per_detent = 120;
constexpr auto hold_watchdog_timeout = std::chrono::seconds(1);
constexpr auto hold_renew_interval = std::chrono::milliseconds(250);
constexpr std::size_t max_reliable_queue = 64;
constexpr auto max_queue_age = std::chrono::milliseconds(100);
constexpr std::size_t max_text_bytes = 4096;

constexpr std::uint32_t state_down = 1;
constexpr std::uint32_t state_up = 2;

constexpr bool valid_hid(std::uint32_t usage) noexcept {
    return (usage >= 0x04u && usage <= 0x73u) || (usage >= 0xE0u && usage <= 0xE7u);
}
} // namespace input

struct MotionSample {
    std::uint64_t epoch{};
    std::uint64_t seq{};
    std::int32_t x{};
    std::int32_t y{};
    std::int32_t scroll_x{};
    std::int32_t scroll_y{};
    std::uint64_t time_us{};
};

enum class OpKind { checkpoint, button, key, text, shortcut, media, held };

struct OrderedOp {
    OpKind kind{OpKind::checkpoint};
    MotionSample end{};
    std::uint32_t button{};
    std::uint32_t usage{};
    std::uint32_t state{};
    std::string text;
    std::uint32_t action{};
    std::uint32_t held_buttons{};
    std::vector<std::uint8_t> held_keys;
};

struct DispatchResult {
    enum class Status { ok, dropped, close };
    Status status{Status::ok};
    std::uint64_t close_code{};
    const char* reason{};
};

struct InputError {
    std::uint64_t close_code{session::close_failure};
    const char* reason{};
};

struct RepeatSettings {
    std::chrono::milliseconds delay{};
    std::chrono::milliseconds interval{};
    bool enabled() const noexcept {
        return delay.count() > 0 && interval.count() > 0;
    }
};

// Replaceable output sink. Phase 09 uses a recording sink only; Phase 10 adds
// the native Windows SendInput adapter. Returning false signals injection failure
// and causes immediate cleanup and session closure.
struct InputSink {
    using SubmitGate = std::function<std::optional<std::uint64_t>()>;
    virtual ~InputSink() = default;
    // Read-only desktop eligibility. The listener also checks this before Ready.
    virtual bool is_interactive() const noexcept { return true; }
    // Optional pre-flight validation invoked before flushing residual motion or
    // applying any effect. Rejects unmapped keys, malformed text, and conflicts
    // with held or local state atomically.
    virtual std::optional<InputError> prepare(OrderedOp const& op,
                                              std::uint32_t held_buttons,
                                              std::set<std::uint8_t> const& held_keys) {
        (void)op; (void)held_buttons; (void)held_keys;
        return std::nullopt;
    }
    // Optional cancellation/eligibility gate checked immediately before each
    // individual OS submission (never blocks cleanup releases).
    virtual void set_submit_gate(SubmitGate gate) { (void)gate; }
    // Optional hook to flush authorized residual movement (e.g. smoothing)
    // before every ordered boundary, including Checkpoint and Held.
    virtual bool flush_residual() { return true; }
    virtual bool move_pointer(std::int32_t dx_px, std::int32_t dy_px) = 0;
    virtual bool scroll(std::int32_t dx_detent, std::int32_t dy_detent) = 0;
    virtual bool button(std::uint32_t button, bool down) = 0;
    virtual bool key(std::uint8_t usage, bool down) = 0;
    virtual bool text(std::string_view utf8) = 0;
    virtual bool shortcut(std::uint32_t action) = 0;
    virtual bool media(std::uint32_t action) = 0;
    // Cleanup releases only session-owned inputs; never touch local inputs.
    virtual void release_button(std::uint32_t button) noexcept = 0;
    virtual void release_key(std::uint8_t usage) noexcept = 0;
    // Releases any adapter-owned temporary chord, media, or partial-text downs.
    virtual void finish_cleanup() noexcept {}
    virtual bool has_unresolved_releases() const noexcept { return false; }
    virtual std::uint64_t failure_code() const noexcept { return session::close_failure; }
    virtual bool can_repeat_key(std::uint8_t usage) const noexcept { (void)usage; return false; }
    virtual RepeatSettings repeat_settings() const noexcept { return {}; }
    virtual bool repeat_key(std::uint8_t usage) { (void)usage; return true; }
};

// Single-session, serialized input ordering and held-input safety engine.
// All calls must execute on the owning session worker thread.
class InputDispatcher final {
public:
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;

    using Gate = std::function<std::optional<std::uint64_t>()>;
    explicit InputDispatcher(InputSink& sink, Gate gate = {}) : sink_(sink), gate_(std::move(gate)) {}
    ~InputDispatcher() noexcept { cleanup(); }
    InputDispatcher(InputDispatcher const&) = delete;
    InputDispatcher& operator=(InputDispatcher const&) = delete;

    // Coalesces strictly newer motion datagrams within the active epoch.
    // Old, duplicate, future-epoch and unauthorized samples are dropped.
    DispatchResult submit_motion(MotionSample const& sample, std::uint32_t current_grants) noexcept;

    // Applies the latest coalesced motion datagram (if any).
    DispatchResult flush_pending_motion(std::uint32_t current_grants) noexcept;

    // Validates and executes a single reliable operation immediately.
    DispatchResult dispatch_ordered(Time now, OrderedOp const& op, std::uint32_t current_grants);

    // Checks the independent 1-second held-input watchdog.
    // Motion, Ping and UI activity never renew this deadline.
    DispatchResult tick(Time now) noexcept;

    // Idempotent cleanup: clears pending motion and releases every
    // session-owned held button and key exactly once.
    void cleanup() noexcept;

    bool closed() const noexcept { return closed_; }
    std::uint64_t epoch() const noexcept { return epoch_; }
    std::uint64_t last_seq() const noexcept { return last_seq_; }
    std::int64_t last_x() const noexcept { return last_x_; }
    std::int64_t last_y() const noexcept { return last_y_; }
    std::int64_t last_scroll_x() const noexcept { return last_sx_; }
    std::int64_t last_scroll_y() const noexcept { return last_sy_; }
    std::int64_t rem_x() const noexcept { return rem_x_; }
    std::int64_t rem_y() const noexcept { return rem_y_; }
    std::int64_t rem_scroll_x() const noexcept { return rem_sx_; }
    std::int64_t rem_scroll_y() const noexcept { return rem_sy_; }
    std::uint32_t held_buttons() const noexcept { return held_buttons_; }
    std::set<std::uint8_t> const& held_keys() const noexcept { return held_keys_; }
    bool has_held() const noexcept { return held_buttons_ != 0 || !held_keys_.empty(); }
    bool watchdog_active() const noexcept { return hold_deadline_.has_value(); }
    std::optional<Time> hold_deadline() const noexcept { return hold_deadline_; }
    bool has_pending_motion() const noexcept { return pending_motion_.has_value(); }
    bool has_unresolved_releases() const noexcept { return sink_.has_unresolved_releases(); }
    std::uint64_t dropped_motion() const noexcept { return dropped_motion_; }
    std::uint64_t coalesced_motion() const noexcept { return coalesced_motion_; }
    std::uint64_t close_code() const noexcept { return close_code_; }

private:
    DispatchResult fail(std::uint64_t code, const char* reason) noexcept;
    DispatchResult validate_ordered(OrderedOp const& op, std::uint32_t current_grants) const noexcept;
    DispatchResult apply_motion_totals(std::int32_t x, std::int32_t y,
                                       std::int32_t sx, std::int32_t sy,
                                       std::uint64_t seq) noexcept;
    void advance_epoch() noexcept;
    void update_watchdog(Time now, bool had_held) noexcept;

    InputSink& sink_;
    Gate gate_;
    bool closed_{};
    bool cleaned_{};
    std::uint64_t close_code_{};

    std::uint64_t epoch_{1};
    std::uint64_t last_seq_{};
    std::int64_t last_x_{};
    std::int64_t last_y_{};
    std::int64_t last_sx_{};
    std::int64_t last_sy_{};

    // Signed sub-pixel (1/256) and sub-detent (1/120) remainders preserved across epochs.
    std::int64_t rem_x_{};
    std::int64_t rem_y_{};
    std::int64_t rem_sx_{};
    std::int64_t rem_sy_{};

    std::optional<MotionSample> pending_motion_;

    std::uint32_t held_buttons_{};
    std::set<std::uint8_t> held_keys_;
    std::optional<Time> hold_deadline_;

    std::uint64_t dropped_motion_{};
    std::uint64_t coalesced_motion_{};
};
} // namespace touchdroid::receiver
