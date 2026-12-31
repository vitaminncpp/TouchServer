#pragma once

#include <touchdroid/protocol.hpp>
#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>

namespace touchdroid::receiver {
namespace session {
constexpr std::uint32_t feature_pointer    = 1u << 0; // 1
constexpr std::uint32_t feature_buttons    = 1u << 1; // 2
constexpr std::uint32_t feature_keyboard   = 1u << 2; // 4
constexpr std::uint32_t feature_shortcuts  = 1u << 3; // 8
constexpr std::uint32_t feature_media      = 1u << 4; // 16
constexpr std::uint32_t feature_clip_read  = 1u << 5; // 32
constexpr std::uint32_t feature_clip_write = 1u << 6; // 64
constexpr std::uint32_t feature_input      = feature_pointer | feature_buttons | feature_keyboard |
                                             feature_shortcuts | feature_media; // 31
constexpr std::uint32_t feature_all        = 127u;
constexpr std::uint32_t feature_mandatory  = feature_pointer | feature_buttons; // 3

// Wire application close codes (session-management.md).
constexpr std::uint64_t close_normal       = 0;
constexpr std::uint64_t close_incompatible = 1;
constexpr std::uint64_t close_auth_failed  = 2;
constexpr std::uint64_t close_busy         = 3;
constexpr std::uint64_t close_paused       = 4;
constexpr std::uint64_t close_forbidden    = 5;
constexpr std::uint64_t close_malformed    = 6;
constexpr std::uint64_t close_timeout      = 7;
constexpr std::uint64_t close_revoked      = 8;
constexpr std::uint64_t close_failure      = 9;
// Code 10 is exclusive to pairing cooldown.

constexpr auto admission_timeout  = std::chrono::seconds(5);
constexpr auto ping_interval      = std::chrono::seconds(2);
constexpr auto unresponsive_after = std::chrono::seconds(4);
constexpr auto silence_timeout    = std::chrono::seconds(8);

// Bounded per-session ping sample window and malformed datagram abuse threshold.
constexpr std::size_t max_outstanding_pings   = 8;
constexpr std::size_t max_malformed_datagrams = 64;

constexpr std::uint64_t min_datagram_limit = 260;
} // namespace session

enum class SessionState { none, connected, unresponsive };

// Immutable snapshot exposed alongside Listener status.
struct SessionView {
    SessionState state{SessionState::none};
    std::uint64_t generation{}; // Local reservation generation (distinct from network gen and wire session ID).
    protocol::DeviceId peer_id{};
    std::string peer_label;
    std::string peer_address;
    std::uint32_t features{};
    std::uint32_t grants{};
    std::optional<std::uint32_t> rtt_ms; // Unavailable until a matching Pong is received.

    bool occupied() const noexcept { return state != SessionState::none; }
    bool input_suspended() const noexcept { return state == SessionState::unresponsive; }
};

struct AdmissionRequest {
    std::uint64_t network_generation{};
    protocol::DeviceId peer_id{};
    std::string peer_label;
    std::string peer_address;
    std::uint32_t hello_minor{};
    std::uint32_t hello_features{};
    std::uint32_t implemented_features{};
    std::uint32_t stored_grants{};
    bool eligible{};
    std::uint64_t ineligible_code{session::close_auth_failed};
    std::array<std::uint8_t, 16> session_id{};
};

struct AdmissionTicket {
    bool admitted{};
    std::uint64_t generation{};
    std::uint64_t reject_code{};
    std::uint32_t features{};
    std::uint32_t grants{};
    std::array<std::uint8_t, 16> session_id{};
};

struct SessionTick {
    bool state_changed{};
    bool send_ping{};
    std::uint64_t ping_nonce{};
    bool expired{};
    std::uint64_t expired_generation{};
    std::uint64_t close_code{};
};

// Single-owner, clock-driven session controller for the desktop listener.
// All methods must be called on the owning listener worker thread.
class SessionController final {
public:
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;

    SessionController() = default;
    SessionController(SessionController const&) = delete;
    SessionController& operator=(SessionController const&) = delete;

    // Phase 1 of admission: validate Hello and reserve the single slot without
    // publishing Connected yet. Zero effective grants are admitted if mandatory
    // pointer and button features are supported by both endpoints.
    AdmissionTicket try_reserve(Time now, AdmissionRequest const& request);

    // Phase 2 of admission: recheck eligibility and stored grants right before
    // committing Ready. Transitions to Connected only when this returns true.
    // Rolls back the reservation automatically on failure.
    bool commit_ready(Time now, std::uint64_t generation, bool still_eligible,
                      std::uint32_t current_stored_grants);

    // Releases a reserved (not yet committed) slot owned by generation.
    bool rollback_reservation(std::uint64_t generation) noexcept;

    bool slot_occupied() const noexcept { return reserved_ || active_; }
    bool is_reserved(std::uint64_t generation) const noexcept {
        return reserved_ && !active_ && generation != 0 && generation_ == generation;
    }
    bool reservation_matches(std::uint64_t generation, std::uint32_t grants) const noexcept {
        return is_reserved(generation) && grants == stored_grants_at_reserve_;
    }
    bool is_owner(std::uint64_t generation) const noexcept {
        return active_ && generation != 0 && generation_ == generation;
    }
    std::uint64_t current_generation() const noexcept { return generation_; }
    std::uint64_t current_network_generation() const noexcept { return network_generation_; }
    protocol::DeviceId current_peer() const noexcept { return peer_id_; }
    std::uint32_t current_grants() const noexcept { return grants_; }
    std::uint32_t current_features() const noexcept { return features_; }

    // Final dispatch authorization boundary for non-control operations.
    // Rejects stale generations, suspended sessions and revoked grants.
    bool authorize(std::uint64_t generation, std::uint32_t required_feature,
                   std::uint32_t current_stored_grants) const noexcept;

    // Control traffic (Ping, Pong, Stop) remains authorized while active,
    // including while Unresponsive or with zero effective grants.
    bool authorize_control(std::uint64_t generation) const noexcept;

    bool silence_expired(Time now, std::uint64_t generation) const noexcept {
        return is_owner(generation) && now - last_inbound_ >= session::silence_timeout;
    }

    // Records a valid inbound application message on this active generation.
    // Returns true if the session recovered from Unresponsive to Connected.
    bool record_inbound(Time now, std::uint64_t generation) noexcept;

    // Records an outbound Ping nonce for bounded RTT measurement.
    void record_ping_sent(Time now, std::uint64_t generation, std::uint64_t nonce);

    // Processes a well-formed inbound Pong. Refreshes silence and updates RTT
    // only when nonce matches an outstanding Ping in this generation.
    // Returns true if RTT was updated from a matched nonce.
    bool record_pong(Time now, std::uint64_t generation, std::uint64_t nonce,
                     bool& out_recovered) noexcept;

    // Records a dropped malformed datagram without refreshing silence.
    // Returns true when the bounded abuse threshold is reached.
    bool record_malformed_datagram(std::uint64_t generation) noexcept;
    std::size_t malformed_datagrams() const noexcept { return malformed_datagrams_; }

    // Advances liveness timers for the active generation. At the 8s deadline,
    // terminates synchronously and sets expired=true (recovery cannot beat deadline).
    SessionTick tick(Time now, std::uint64_t generation) noexcept;

    // Authoritative termination. Returns true only on the first call for the
    // owning generation (reserved or active); stale callbacks return false.
    bool terminate(std::uint64_t generation, std::uint64_t close_code) noexcept;

    // Terminates whoever currently holds the slot, returning their generation (or 0).
    std::uint64_t terminate_current(std::uint64_t close_code) noexcept;

    // Terminates only if the current owner matches peer_id. Returns generation (or 0).
    std::uint64_t terminate_if_peer(protocol::DeviceId const& peer_id,
                                    std::uint64_t close_code) noexcept;

    SessionView snapshot() const noexcept;
    std::uint64_t last_close_code() const noexcept { return last_close_code_; }
    bool has_last_close() const noexcept { return has_last_close_; }

private:
    struct PendingPing {
        std::uint64_t nonce{};
        Time sent_at{};
    };

    void clear_slot() noexcept;

    bool reserved_{};
    bool active_{};
    SessionState state_{SessionState::none};
    std::uint64_t next_generation_{1};
    std::uint64_t generation_{};
    std::uint64_t network_generation_{};
    protocol::DeviceId peer_id_{};
    std::string peer_label_;
    std::string peer_address_;
    std::array<std::uint8_t, 16> session_id_{};
    std::uint32_t features_{};
    std::uint32_t grants_{};
    std::uint32_t stored_grants_at_reserve_{};

    Time last_inbound_{};
    unsigned ping_stage_{};
    std::uint64_t next_nonce_{1};
    std::deque<PendingPing> outstanding_pings_;
    std::optional<std::uint32_t> rtt_ms_;
    std::size_t malformed_datagrams_{};

    std::uint64_t last_close_code_{};
    bool has_last_close_{};
};
} // namespace touchdroid::receiver
