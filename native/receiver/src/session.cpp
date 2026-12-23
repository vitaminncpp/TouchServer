#include <touchdroid/session.hpp>
#include <algorithm>
#include <utility>

namespace touchdroid::receiver {
using namespace std::chrono;

void SessionController::clear_slot() noexcept {
    reserved_ = false;
    active_ = false;
    state_ = SessionState::none;
    generation_ = 0;
    network_generation_ = 0;
    peer_id_ = {};
    peer_label_.clear();
    peer_address_.clear();
    session_id_ = {};
    features_ = 0;
    grants_ = 0;
    stored_grants_at_reserve_ = 0;
    last_inbound_ = {};
    ping_stage_ = 0;
    outstanding_pings_.clear();
    rtt_ms_.reset();
    malformed_datagrams_ = 0;
}

AdmissionTicket SessionController::try_reserve(Time, AdmissionRequest const& request) {
    AdmissionTicket out{};
    if (!request.eligible) {
        out.reject_code = request.ineligible_code;
        return out;
    }
    if (request.hello_minor != 0) {
        out.reject_code = session::close_incompatible;
        return out;
    }
    // Mandatory pointer and button support is checked independently of grants.
    if ((request.hello_features & session::feature_mandatory) != session::feature_mandatory ||
        (request.implemented_features & session::feature_mandatory) != session::feature_mandatory) {
        out.reject_code = session::close_incompatible;
        return out;
    }
    if (reserved_ || active_) {
        out.reject_code = session::close_busy;
        return out;
    }

    const std::uint32_t effective_features =
        request.hello_features & request.implemented_features & session::feature_all;
    const std::uint32_t effective_grants = effective_features & request.stored_grants;

    generation_ = next_generation_++;
    if (next_generation_ == 0) next_generation_ = 1;
    reserved_ = true;
    active_ = false;
    state_ = SessionState::none; // Published as Connected only after Ready commits.
    network_generation_ = request.network_generation;
    peer_id_ = request.peer_id;
    peer_label_ = request.peer_label;
    peer_address_ = request.peer_address;
    session_id_ = request.session_id;
    features_ = effective_features;
    grants_ = effective_grants;
    stored_grants_at_reserve_ = request.stored_grants;

    out.admitted = true;
    out.generation = generation_;
    out.features = effective_features;
    out.grants = effective_grants;
    out.session_id = request.session_id;
    return out;
}

bool SessionController::commit_ready(Time now, std::uint64_t generation, bool still_eligible,
                                     std::uint32_t current_stored_grants) {
    if (!is_reserved(generation)) return false;
    if (!still_eligible || !reservation_matches(generation, current_stored_grants)) {
        clear_slot();
        return false;
    }
    reserved_ = false;
    active_ = true;
    state_ = SessionState::connected;
    last_inbound_ = now;
    ping_stage_ = 0;
    next_nonce_ = 1;
    outstanding_pings_.clear();
    rtt_ms_.reset();
    malformed_datagrams_ = 0;
    return true;
}

bool SessionController::rollback_reservation(std::uint64_t generation) noexcept {
    if (!is_reserved(generation)) return false;
    clear_slot();
    return true;
}

bool SessionController::authorize(std::uint64_t generation, std::uint32_t required_feature,
                                  std::uint32_t current_stored_grants) const noexcept {
    if (!is_owner(generation) || state_ != SessionState::connected) return false;
    if ((required_feature & grants_) != required_feature) return false;
    if ((required_feature & current_stored_grants) != required_feature) return false;
    return true;
}

bool SessionController::authorize_control(std::uint64_t generation) const noexcept {
    return is_owner(generation);
}

bool SessionController::record_inbound(Time now, std::uint64_t generation) noexcept {
    if (!is_owner(generation) || silence_expired(now, generation)) return false;
    last_inbound_ = now;
    ping_stage_ = 0;
    if (state_ == SessionState::unresponsive) {
        state_ = SessionState::connected;
        return true;
    }
    return false;
}

void SessionController::record_ping_sent(Time now, std::uint64_t generation, std::uint64_t nonce) {
    if (!is_owner(generation)) return;
    while (outstanding_pings_.size() >= session::max_outstanding_pings) {
        outstanding_pings_.pop_front();
    }
    outstanding_pings_.push_back({nonce, now});
}

bool SessionController::record_pong(Time now, std::uint64_t generation, std::uint64_t nonce,
                                    bool& out_recovered) noexcept {
    out_recovered = false;
    if (!is_owner(generation) || silence_expired(now, generation)) return false;
    out_recovered = record_inbound(now, generation);
    auto it = std::find_if(outstanding_pings_.begin(), outstanding_pings_.end(),
                           [&](PendingPing const& p) { return p.nonce == nonce; });
    if (it == outstanding_pings_.end()) return false;
    const auto elapsed = now >= it->sent_at ? duration_cast<milliseconds>(now - it->sent_at).count() : 0;
    const auto clamped = (std::min)(elapsed, static_cast<long long>(UINT32_MAX));
    rtt_ms_ = static_cast<std::uint32_t>(clamped);
    // Consume the matched nonce so duplicate replies cannot refresh RTT.
    outstanding_pings_.erase(it);
    return true;
}

bool SessionController::record_malformed_datagram(std::uint64_t generation) noexcept {
    if (!is_owner(generation)) return false;
    if (malformed_datagrams_ < session::max_malformed_datagrams) {
        ++malformed_datagrams_;
    }
    return malformed_datagrams_ >= session::max_malformed_datagrams;
}

SessionTick SessionController::tick(Time now, std::uint64_t generation) noexcept {
    SessionTick res{};
    if (!is_owner(generation)) return res;
    const auto elapsed = now >= last_inbound_ ? now - last_inbound_ : nanoseconds::zero();
    // Deadline wins over recovery if reached at or after 8 seconds.
    if (silence_expired(now, generation)) {
        res.state_changed = true;
        res.expired = true;
        res.expired_generation = generation;
        res.close_code = session::close_timeout;
        terminate(generation, session::close_timeout);
        return res;
    }
    if (elapsed >= session::unresponsive_after && state_ == SessionState::connected) {
        state_ = SessionState::unresponsive;
        res.state_changed = true;
    }
    unsigned desired_stage = 0;
    if (elapsed >= seconds(6)) desired_stage = 3;
    else if (elapsed >= session::unresponsive_after) desired_stage = 2;
    else if (elapsed >= session::ping_interval) desired_stage = 1;
    if (desired_stage > ping_stage_) {
        ping_stage_ = desired_stage;
        res.send_ping = true;
        res.ping_nonce = next_nonce_++;
        if (next_nonce_ == 0) next_nonce_ = 1;
    }
    return res;
}

bool SessionController::terminate(std::uint64_t generation, std::uint64_t close_code) noexcept {
    if (!(reserved_ || active_) || generation == 0 || generation_ != generation) return false;
    last_close_code_ = close_code;
    has_last_close_ = true;
    clear_slot();
    return true;
}

std::uint64_t SessionController::terminate_current(std::uint64_t close_code) noexcept {
    if (!(reserved_ || active_)) return 0;
    const auto gen = generation_;
    terminate(gen, close_code);
    return gen;
}

std::uint64_t SessionController::terminate_if_peer(protocol::DeviceId const& peer_id,
                                                   std::uint64_t close_code) noexcept {
    if (!(reserved_ || active_) || peer_id_ != peer_id) return 0;
    const auto gen = generation_;
    terminate(gen, close_code);
    return gen;
}

SessionView SessionController::snapshot() const noexcept {
    SessionView v{};
    if (!active_) return v;
    v.state = state_;
    v.generation = generation_;
    v.peer_id = peer_id_;
    v.peer_label = peer_label_;
    v.peer_address = peer_address_;
    v.features = features_;
    v.grants = grants_;
    v.rtt_ms = rtt_ms_;
    return v;
}
} // namespace touchdroid::receiver
