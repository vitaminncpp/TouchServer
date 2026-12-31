#include <touchdroid/input_dispatcher.hpp>
#include <algorithm>
#include <limits>
#include <utility>

namespace touchdroid::receiver {
namespace {
constexpr bool has_nonzero_motion(MotionSample const& m) noexcept {
    return m.x != 0 || m.y != 0 || m.scroll_x != 0 || m.scroll_y != 0;
}

constexpr bool same_totals(MotionSample const& m,
                           std::int64_t x, std::int64_t y,
                           std::int64_t sx, std::int64_t sy) noexcept {
    return static_cast<std::int64_t>(m.x) == x &&
        static_cast<std::int64_t>(m.y) == y &&
        static_cast<std::int64_t>(m.scroll_x) == sx &&
        static_cast<std::int64_t>(m.scroll_y) == sy;
}
} // namespace

DispatchResult InputDispatcher::fail(std::uint64_t code, const char* reason) noexcept {
    close_code_ = code;
    cleanup();
    return {DispatchResult::Status::close, code, reason};
}

void InputDispatcher::cleanup() noexcept {
    if (cleaned_) return;
    closed_ = true;
    cleaned_ = true;
    pending_motion_.reset();
    hold_deadline_.reset();

    // Release adapter-owned temporary presses (reverse chord order) first so
    // ordinary keys always release before session-owned modifiers.
    sink_.finish_cleanup();

    // Release only session-owned held inputs, ordinary keys before modifiers.
    for (std::uint8_t usage : held_keys_) {
        if (usage < 0xE0u) sink_.release_key(usage);
    }
    for (std::uint32_t btn = 1; btn <= 5; ++btn) {
        const std::uint32_t bit = 1u << (btn - 1);
        if (held_buttons_ & bit) {
            sink_.release_button(btn);
        }
    }
    held_buttons_ = 0;
    for (std::uint8_t usage : held_keys_) {
        if (usage >= 0xE0u) sink_.release_key(usage);
    }
    held_keys_.clear();
}

DispatchResult InputDispatcher::submit_motion(MotionSample const& sample,
                                              std::uint32_t current_grants) noexcept {
    if (closed_) return {DispatchResult::Status::dropped, 0, "closed"};
    if (sample.epoch != epoch_ || sample.seq == 0) {
        ++dropped_motion_;
        return {DispatchResult::Status::dropped, 0, "epoch or zero seq"};
    }
    if ((current_grants & session::feature_pointer) == 0) {
        ++dropped_motion_;
        return {DispatchResult::Status::dropped, 0, "pointer grant absent"};
    }
    const std::uint64_t floor_seq = pending_motion_
        ? (std::max)(last_seq_, pending_motion_->seq)
        : last_seq_;
    if (sample.seq <= floor_seq) {
        ++dropped_motion_;
        return {DispatchResult::Status::dropped, 0, "duplicate or stale seq"};
    }
    if (pending_motion_.has_value()) {
        ++coalesced_motion_;
    }
    pending_motion_ = sample;
    return {DispatchResult::Status::ok, 0, nullptr};
}

DispatchResult InputDispatcher::apply_motion_totals(std::int32_t x, std::int32_t y,
                                                    std::int32_t sx, std::int32_t sy,
                                                    std::uint64_t seq) noexcept {
    const std::int64_t dx = static_cast<std::int64_t>(x) - last_x_;
    const std::int64_t dy = static_cast<std::int64_t>(y) - last_y_;
    const std::int64_t dsx = static_cast<std::int64_t>(sx) - last_sx_;
    const std::int64_t dsy = static_cast<std::int64_t>(sy) - last_sy_;

    rem_x_ += dx;
    rem_y_ += dy;
    rem_sx_ += dsx;
    rem_sy_ += dsy;

    const std::int64_t px = rem_x_ / input::pointer_units_per_pixel;
    const std::int64_t py = rem_y_ / input::pointer_units_per_pixel;
    rem_x_ %= input::pointer_units_per_pixel;
    rem_y_ %= input::pointer_units_per_pixel;

    const std::int64_t det_x = rem_sx_ / input::scroll_units_per_detent;
    const std::int64_t det_y = rem_sy_ / input::scroll_units_per_detent;
    rem_sx_ %= input::scroll_units_per_detent;
    rem_sy_ %= input::scroll_units_per_detent;

    last_x_ = x;
    last_y_ = y;
    last_sx_ = sx;
    last_sy_ = sy;
    last_seq_ = seq;

    if (px != 0 || py != 0) {
        if (gate_) if (auto code = gate_()) return fail(*code, "pointer cancelled");
        if (!sink_.move_pointer(static_cast<std::int32_t>(px),
                                static_cast<std::int32_t>(py))) {
            return fail(sink_.failure_code(), "pointer injection failed");
        }
    }
    if (det_x != 0 || det_y != 0) {
        if (gate_) if (auto code = gate_()) return fail(*code, "scroll cancelled");
        if (!sink_.scroll(static_cast<std::int32_t>(det_x),
                          static_cast<std::int32_t>(det_y))) {
            return fail(sink_.failure_code(), "scroll injection failed");
        }
    }
    return {DispatchResult::Status::ok, 0, nullptr};
}

DispatchResult InputDispatcher::flush_pending_motion(std::uint32_t current_grants) noexcept {
    if (closed_) return {DispatchResult::Status::close, close_code_, "closed"};
    if (!pending_motion_) return {DispatchResult::Status::ok, 0, nullptr};
    if ((current_grants & session::feature_pointer) == 0) {
        pending_motion_.reset();
        return {DispatchResult::Status::dropped, 0, "pointer grant revoked"};
    }
    const auto sample = *pending_motion_;
    pending_motion_.reset();
    return apply_motion_totals(sample.x, sample.y, sample.scroll_x, sample.scroll_y, sample.seq);
}

DispatchResult InputDispatcher::validate_ordered(OrderedOp const& op,
                                                 std::uint32_t current_grants) const noexcept {
    auto const& end = op.end;
    if (end.epoch != epoch_) {
        return {DispatchResult::Status::close, session::close_malformed, "wrong epoch"};
    }
    if (epoch_ == (std::numeric_limits<std::uint64_t>::max)()) {
        return {DispatchResult::Status::close, session::close_malformed, "epoch exhausted"};
    }
    if (end.seq == 0 && has_nonzero_motion(end)) {
        return {DispatchResult::Status::close, session::close_malformed, "nonzero totals at seq 0"};
    }
    if (end.seq < last_seq_) {
        return {DispatchResult::Status::close, session::close_malformed, "final seq behind applied"};
    }
    if (end.seq == last_seq_ && !same_totals(end, last_x_, last_y_, last_sx_, last_sy_)) {
        return {DispatchResult::Status::close, session::close_malformed, "unequal totals at equal seq"};
    }
    if (pending_motion_) {
        if (end.seq < pending_motion_->seq) {
            return {DispatchResult::Status::close, session::close_malformed, "final seq behind pending"};
        }
        if (end.seq == pending_motion_->seq &&
            !same_totals(end, pending_motion_->x, pending_motion_->y,
                         pending_motion_->scroll_x, pending_motion_->scroll_y)) {
            return {DispatchResult::Status::close, session::close_malformed, "unequal totals at pending seq"};
        }
    }
    // If pointer grant is absent, all motion totals must stay zero.
    if ((current_grants & session::feature_pointer) == 0 && has_nonzero_motion(end)) {
        return {DispatchResult::Status::close, session::close_forbidden, "pointer grant denied"};
    }

    switch (op.kind) {
    case OpKind::checkpoint:
        if (!(current_grants & session::feature_pointer))
            return {DispatchResult::Status::close, session::close_forbidden, "checkpoint denied"};
        return {DispatchResult::Status::ok, 0, nullptr};

    case OpKind::button: {
        if ((current_grants & session::feature_buttons) == 0) {
            return {DispatchResult::Status::close, session::close_forbidden, "button grant denied"};
        }
        if (op.button < 1 || op.button > 5 ||
            (op.state != input::state_down && op.state != input::state_up)) {
            return {DispatchResult::Status::close, session::close_malformed, "invalid button op"};
        }
        const std::uint32_t bit = 1u << (op.button - 1);
        if (op.state == input::state_down && (held_buttons_ & bit) != 0) {
            return {DispatchResult::Status::close, session::close_malformed, "duplicate button down"};
        }
        if (op.state == input::state_up && (held_buttons_ & bit) == 0) {
            return {DispatchResult::Status::close, session::close_malformed, "unmatched button up"};
        }
        return {DispatchResult::Status::ok, 0, nullptr};
    }

    case OpKind::key: {
        if ((current_grants & session::feature_keyboard) == 0) {
            return {DispatchResult::Status::close, session::close_forbidden, "keyboard grant denied"};
        }
        if (!input::valid_hid(op.usage) ||
            (op.state != input::state_down && op.state != input::state_up)) {
            return {DispatchResult::Status::close, session::close_malformed, "invalid key op"};
        }
        const bool is_held = held_keys_.count(static_cast<std::uint8_t>(op.usage)) != 0;
        if (op.state == input::state_down && is_held) {
            return {DispatchResult::Status::close, session::close_malformed, "duplicate key down"};
        }
        if (op.state == input::state_up && !is_held) {
            return {DispatchResult::Status::close, session::close_malformed, "unmatched key up"};
        }
        return {DispatchResult::Status::ok, 0, nullptr};
    }

    case OpKind::text:
        if ((current_grants & session::feature_keyboard) == 0) {
            return {DispatchResult::Status::close, session::close_forbidden, "keyboard grant denied"};
        }
        if (op.text.empty() || op.text.size() > input::max_text_bytes ||
            op.text.find('\0') != std::string::npos) {
            return {DispatchResult::Status::close, session::close_malformed, "invalid text op"};
        }
        return {DispatchResult::Status::ok, 0, nullptr};

    case OpKind::shortcut:
        if ((current_grants & session::feature_shortcuts) == 0) {
            return {DispatchResult::Status::close, session::close_forbidden, "shortcut grant denied"};
        }
        if (op.action < 1 || op.action > 6) {
            return {DispatchResult::Status::close, session::close_malformed, "invalid shortcut action"};
        }
        return {DispatchResult::Status::ok, 0, nullptr};

    case OpKind::media:
        if ((current_grants & session::feature_media) == 0) {
            return {DispatchResult::Status::close, session::close_forbidden, "media grant denied"};
        }
        if (op.action < 1 || op.action > 7) {
            return {DispatchResult::Status::close, session::close_malformed, "invalid media action"};
        }
        return {DispatchResult::Status::ok, 0, nullptr};

    case OpKind::held: {
        if (!(current_grants & (session::feature_buttons | session::feature_keyboard)) ||
            (op.held_buttons && !(current_grants & session::feature_buttons)) ||
            (!op.held_keys.empty() && !(current_grants & session::feature_keyboard))) {
            return {DispatchResult::Status::close, session::close_forbidden, "held grant denied"};
        }
        if (op.held_buttons > 31u) {
            return {DispatchResult::Status::close, session::close_malformed, "invalid held buttons"};
        }
        unsigned prev = 0;
        for (std::uint8_t k : op.held_keys) {
            if (!input::valid_hid(k) || k <= prev) {
                return {DispatchResult::Status::close, session::close_malformed, "invalid held keys"};
            }
            prev = k;
        }
        // Snapshot must match currently owned held state exactly; never creates a down event.
        if (op.held_buttons != held_buttons_ || op.held_keys.size() != held_keys_.size()) {
            return {DispatchResult::Status::close, session::close_timeout, "inconsistent held state"};
        }
        std::size_t idx = 0;
        for (std::uint8_t expected : held_keys_) {
            if (op.held_keys[idx++] != expected) {
                return {DispatchResult::Status::close, session::close_timeout, "inconsistent held keys"};
            }
        }
        return {DispatchResult::Status::ok, 0, nullptr};
    }
    }
    return {DispatchResult::Status::close, session::close_malformed, "unknown op"};
}

void InputDispatcher::advance_epoch() noexcept {
    ++epoch_;
    last_seq_ = 0;
    last_x_ = 0;
    last_y_ = 0;
    last_sx_ = 0;
    last_sy_ = 0;
    pending_motion_.reset();
    // Fractional remainders rem_x_, rem_y_, rem_sx_, rem_sy_ are preserved across epochs.
}

void InputDispatcher::update_watchdog(Time now, bool had_held) noexcept {
    const bool now_held = has_held();
    if (!had_held && now_held) {
        hold_deadline_ = now + input::hold_watchdog_timeout;
    } else if (!now_held) {
        hold_deadline_.reset();
    }
}

DispatchResult InputDispatcher::dispatch_ordered(Time now, OrderedOp const& op,
                                                 std::uint32_t current_grants) {
    if (closed_) return {DispatchResult::Status::close, close_code_, "closed"};

    // Validate the entire operation before ANY side effect or motion reconciliation.
    auto expiry = tick(now);
    if (expiry.status == DispatchResult::Status::close) return expiry;
    const auto validation = validate_ordered(op, current_grants);
    if (validation.status != DispatchResult::Status::ok) {
        return fail(validation.close_code, validation.reason);
    }
    if (auto prep = sink_.prepare(op, held_buttons_, held_keys_)) {
        return fail(prep->close_code, prep->reason ? prep->reason : "prepare failed");
    }

    // Flush any authorized residual movement (e.g. smoothing) before this ordered
    // boundary, including Checkpoint and Held, even when final delta is zero.
    if (gate_) if (auto code = gate_()) return fail(*code, "operation cancelled");
    if (!sink_.flush_residual()) {
        return fail(sink_.failure_code(), "residual flush failed");
    }

    // Reconcile any remaining epoch displacement exactly once before the operation.
    pending_motion_.reset();
    const auto motion = apply_motion_totals(op.end.x, op.end.y, op.end.scroll_x, op.end.scroll_y, op.end.seq);
    if (motion.status != DispatchResult::Status::ok) {
        return motion;
    }

    // Movement can itself take time. Recheck before a transition or Held renewal.
    if (gate_) if (auto code = gate_()) return fail(*code, "operation cancelled");
    const bool had_held = has_held();
    switch (op.kind) {
    case OpKind::checkpoint:
        break;

    case OpKind::button: {
        const bool down = (op.state == input::state_down);
        if (!sink_.button(op.button, down)) {
            return fail(sink_.failure_code(), "button injection failed");
        }
        const std::uint32_t bit = 1u << (op.button - 1);
        if (down) held_buttons_ |= bit;
        else held_buttons_ &= ~bit;
        update_watchdog(now, had_held);
        break;
    }

    case OpKind::key: {
        const bool down = (op.state == input::state_down);
        const auto usage = static_cast<std::uint8_t>(op.usage);
        if (!sink_.key(usage, down)) {
            return fail(sink_.failure_code(), "key injection failed");
        }
        if (down) held_keys_.insert(usage);
        else held_keys_.erase(usage);
        update_watchdog(now, had_held);
        break;
    }

    case OpKind::text:
        if (!sink_.text(op.text)) {
            return fail(sink_.failure_code(), "text injection failed");
        }
        break;

    case OpKind::shortcut:
        if (!sink_.shortcut(op.action)) {
            return fail(sink_.failure_code(), "shortcut injection failed");
        }
        break;

    case OpKind::media:
        if (!sink_.media(op.action)) {
            return fail(sink_.failure_code(), "media injection failed");
        }
        break;

    case OpKind::held:
        // Renew watchdog ONLY while something is held.
        if (has_held()) {
            hold_deadline_ = now + input::hold_watchdog_timeout;
        }
        break;
    }

    advance_epoch();
    return {DispatchResult::Status::ok, 0, nullptr};
}

DispatchResult InputDispatcher::tick(Time now) noexcept {
    if (closed_ || !hold_deadline_.has_value()) {
        return {DispatchResult::Status::ok, 0, nullptr};
    }
    if (now >= *hold_deadline_) {
        return fail(session::close_timeout, "hold watchdog expired");
    }
    return {DispatchResult::Status::ok, 0, nullptr};
}
} // namespace touchdroid::receiver
