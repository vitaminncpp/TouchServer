#include <touchdroid/input_worker.hpp>
#include <algorithm>
#include <limits>
#include <utility>

namespace touchdroid::receiver {
namespace {
constexpr std::int64_t max_i32 = (std::numeric_limits<std::int32_t>::max)();
constexpr std::int64_t min_i32 = (std::numeric_limits<std::int32_t>::min)();

std::int64_t smooth_step_delta(std::int64_t rem) noexcept {
    if (rem == 0) return 0;
    if (rem > 0) return (std::min)(max_i32, (rem + 1) / 2);
    return (std::max)(min_i32, (rem - 1) / 2);
}

bool emit_pointer_chunks(InputSink& target, InputDispatcher::Gate const& gate,
                         std::int64_t dx, std::int64_t dy) {
    while (dx != 0 || dy != 0) {
        if (gate) if (auto code = gate()) { (void)code; return false; }
        const auto sx = static_cast<std::int32_t>(std::clamp(dx, min_i32, max_i32));
        const auto sy = static_cast<std::int32_t>(std::clamp(dy, min_i32, max_i32));
        if (!target.move_pointer(sx, sy)) return false;
        dx -= sx;
        dy -= sy;
    }
    return true;
}
} // namespace

// Single-threaded proxy owned by InputWorker's consumer thread.
// Holds at most one bounded (rem_x, rem_y) pair — never a second movement queue.
struct InputWorker::SmoothingProxy final : InputSink {
    InputSink& target;
    InputDispatcher::Gate gate;
    std::uint32_t grants{};
    std::int64_t max_residual{4096};
    bool smoothing_mode{false};
    bool in_motion_flush{false};
    std::int64_t rem_x{};
    std::int64_t rem_y{};
    std::uint64_t last_failure{session::close_failure};

    SmoothingProxy(InputSink& t, InputDispatcher::Gate g, std::uint32_t gr, std::int64_t max_r)
        : target(t), gate(std::move(g)), grants(gr), max_residual(max_r > 0 ? max_r : 4096) {}

    bool has_residual() const noexcept { return rem_x != 0 || rem_y != 0; }
    void discard() noexcept { rem_x = 0; rem_y = 0; }

    bool check_gate() {
        if (!gate) return true;
        if (auto code = gate()) {
            last_failure = *code;
            return false;
        }
        return true;
    }

    bool step_once() {
        if (!has_residual()) return true;
        if ((grants & session::feature_pointer) == 0) {
            discard();
            return true;
        }
        if (!check_gate()) {
            discard();
            return false;
        }
        const auto sx = smooth_step_delta(rem_x);
        const auto sy = smooth_step_delta(rem_y);
        rem_x -= sx;
        rem_y -= sy;
        if (!target.move_pointer(static_cast<std::int32_t>(sx), static_cast<std::int32_t>(sy))) {
            last_failure = target.failure_code();
            discard();
            return false;
        }
        return true;
    }

    bool flush_residual() override {
        if (!has_residual()) return true;
        if ((grants & session::feature_pointer) == 0) {
            discard();
            return true;
        }
        if (!check_gate()) {
            discard();
            return false;
        }
        const auto dx = rem_x;
        const auto dy = rem_y;
        discard();
        if (!emit_pointer_chunks(target, gate, dx, dy)) {
            last_failure = target.failure_code();
            return false;
        }
        return true;
    }

    std::optional<InputError> prepare(OrderedOp const& op,
                                      std::uint32_t held_buttons,
                                      std::set<std::uint8_t> const& held_keys) override {
        return target.prepare(op, held_buttons, held_keys);
    }

    bool move_pointer(std::int32_t dx_px, std::int32_t dy_px) override {
        if (in_motion_flush && smoothing_mode) {
            rem_x += dx_px;
            rem_y += dy_px;
            // Emit any excess beyond the residual bound immediately to preserve exact total.
            const std::int64_t clamped_x = std::clamp(rem_x, -max_residual, max_residual);
            const std::int64_t clamped_y = std::clamp(rem_y, -max_residual, max_residual);
            const std::int64_t excess_x = rem_x - clamped_x;
            const std::int64_t excess_y = rem_y - clamped_y;
            rem_x = clamped_x;
            rem_y = clamped_y;
            if (excess_x != 0 || excess_y != 0) {
                if (!emit_pointer_chunks(target, gate, excess_x, excess_y)) {
                    last_failure = target.failure_code();
                    discard();
                    return false;
                }
            }
            return step_once();
        }
        if (!flush_residual()) return false;
        if (!target.move_pointer(dx_px, dy_px)) {
            last_failure = target.failure_code();
            return false;
        }
        return true;
    }

    bool scroll(std::int32_t dx, std::int32_t dy) override {
        if (!target.scroll(dx, dy)) { last_failure = target.failure_code(); return false; }
        return true;
    }
    bool button(std::uint32_t btn, bool down) override {
        if (!target.button(btn, down)) { last_failure = target.failure_code(); return false; }
        return true;
    }
    bool key(std::uint8_t usage, bool down) override {
        if (!target.key(usage, down)) { last_failure = target.failure_code(); return false; }
        return true;
    }
    bool text(std::string_view utf8) override {
        if (!target.text(utf8)) { last_failure = target.failure_code(); return false; }
        return true;
    }
    bool shortcut(std::uint32_t action) override {
        if (!target.shortcut(action)) { last_failure = target.failure_code(); return false; }
        return true;
    }
    bool media(std::uint32_t action) override {
        if (!target.media(action)) { last_failure = target.failure_code(); return false; }
        return true;
    }
    void release_button(std::uint32_t btn) noexcept override { target.release_button(btn); }
    void release_key(std::uint8_t usage) noexcept override { target.release_key(usage); }
    void finish_cleanup() noexcept override {
        discard();
        target.finish_cleanup();
    }
    bool has_unresolved_releases() const noexcept override { return target.has_unresolved_releases(); }
    std::uint64_t failure_code() const noexcept override { return last_failure; }
    bool can_repeat_key(std::uint8_t usage) const noexcept override { return target.can_repeat_key(usage); }
    RepeatSettings repeat_settings() const noexcept override { return target.repeat_settings(); }
    bool repeat_key(std::uint8_t usage) override {
        if (!target.repeat_key(usage)) { last_failure = target.failure_code(); return false; }
        return true;
    }
};

InputWorker::InputWorker(InputSink& sink, Policy policy)
    : sink_(sink),
      policy_(std::move(policy)),
      smoothing_enabled_(policy_.initial_smoothing),
      proxy_(std::make_unique<SmoothingProxy>(
          sink_,
          [this] { return check(); },
          policy_.grants,
          policy_.max_smooth_residual)),
      dispatcher_(*proxy_, [this] { return check(); }) {
    sink_.set_submit_gate([this] { return check(); });
    worker_ = std::thread([this] { run(); });
}

InputWorker::~InputWorker() {
    cancel(session::close_normal);
    worker_.join();
    sink_.set_submit_gate({});
}

InputWorker::Time InputWorker::now() const {
    return policy_.now ? policy_.now() : InputDispatcher::Clock::now();
}

void InputWorker::discard_smoothing() noexcept {
    if (proxy_) proxy_->discard();
    next_smooth_at_.reset();
    flush_smoothing_ = false;
    ++smooth_epoch_;
}

void InputWorker::stop_locked(std::uint64_t code) {
    if (stopped_) return;
    stopped_ = code;
    queue_.clear();
    pending_.reset();
    published_ = 0;
    motion_ready_ = false;
    next_smooth_at_.reset();
    next_repeat_at_.reset();
    repeat_usage_.reset();
    flush_smoothing_ = false;
    ++smooth_epoch_;
    wake_.notify_all();
}

void InputWorker::cancel(std::uint64_t code) {
    std::lock_guard lock(mutex_);
    stop_locked(code);
}

void InputWorker::set_smoothing(bool enabled) {
    std::lock_guard lock(mutex_);
    if (stopped_) return;
    const bool was_enabled = smoothing_enabled_;
    smoothing_enabled_ = enabled;
    if (was_enabled && !enabled) {
        flush_smoothing_ = true;
        next_smooth_at_.reset();
        wake_.notify_all();
    }
}

void InputWorker::expire_locked(Time time) {
    if (hold_deadline_ && time >= *hold_deadline_)
        stop_locked(session::close_timeout);
    else if (!queue_.empty() && time - queue_.front().received >= input::max_queue_age)
        stop_locked(session::close_failure);
}

bool InputWorker::has_due_timer_locked(Time time) const noexcept {
    if (next_smooth_at_ && time >= *next_smooth_at_) return true;
    if (next_repeat_at_ && repeat_usage_ && time >= *next_repeat_at_) return true;
    return false;
}

std::optional<InputWorker::Time> InputWorker::earliest_deadline_locked() const noexcept {
    std::optional<Time> d = hold_deadline_;
    if (next_smooth_at_ && (!d || *next_smooth_at_ < *d)) d = next_smooth_at_;
    if (next_repeat_at_ && repeat_usage_ && (!d || *next_repeat_at_ < *d)) d = next_repeat_at_;
    return d;
}

InputWorker::Reason InputWorker::poll(Time time) {
    std::lock_guard lock(mutex_);
    expire_locked(time);
    if (!stopped_ && has_due_timer_locked(time)) wake_.notify_all();
    return stopped_;
}

// Check policy outside the queue lock. No profile, listener or sink callback
// runs with the queue locked. Cancellation is checked again at the effect boundary.
InputWorker::Reason InputWorker::check() noexcept {
    try {
        auto reason = policy_.cancelled ? policy_.cancelled() : Reason{};
        const auto time = now();
        std::lock_guard lock(mutex_);
        if (reason) stop_locked(*reason);
        expire_locked(time);
        if (executing_since_ && time - *executing_since_ >= input::max_queue_age)
            stop_locked(session::close_failure);
        return stopped_;
    } catch (...) {
        return session::close_failure;
    }
}

InputWorker::Reason InputWorker::enqueue(OrderedOp op, Time received, std::uint32_t feature) {
    std::lock_guard lock(mutex_);
    expire_locked(received);
    if (stopped_) return stopped_;
    if (queue_.size() >= input::max_reliable_queue) {
        stop_locked(session::close_failure);
    } else if (op.end.epoch != incoming_epoch_ ||
               incoming_epoch_ == (std::numeric_limits<std::uint64_t>::max)()) {
        stop_locked(session::close_malformed);
    } else {
        // Freeze the latest sample with its boundary. The consumer validates
        // the final totals against it before applying either displacement or action.
        queue_.push_back({std::move(op), received, feature, pending_});
        pending_.reset();
        motion_ready_ = false;
        ++incoming_epoch_;
        latest_seq_ = 0;
    }
    return stopped_;
}

void InputWorker::motion(MotionSample const& sample) {
    std::lock_guard lock(mutex_);
    if (stopped_ || !(policy_.grants & session::feature_pointer) ||
        sample.epoch != incoming_epoch_ || sample.seq <= latest_seq_) return;
    latest_seq_ = sample.seq;
    pending_ = sample;
    motion_ready_ = false;
}

void InputWorker::publish() {
    std::lock_guard lock(mutex_);
    published_ = queue_.size();
    motion_ready_ = pending_.has_value();
    if (published_ || motion_ready_) wake_.notify_all();
}

bool InputWorker::wait_idle(std::chrono::milliseconds limit) {
    std::unique_lock lock(mutex_);
    return wake_.wait_for(lock, limit, [&] {
        if (finished_) return true;
        if (stopped_ || busy_ || published_ || motion_ready_ || flush_smoothing_) return false;
        if (policy_.now && has_due_timer_locked(policy_.now())) return false;
        return true;
    });
}

void InputWorker::update_repeat_after_op(Time time, OrderedOp const& op) noexcept {
    if (op.kind != OpKind::key) return;
    const auto usage = static_cast<std::uint8_t>(op.usage);
    if (op.state == input::state_down) {
        const auto settings = sink_.repeat_settings();
        if (sink_.can_repeat_key(usage) && settings.enabled()) {
            std::lock_guard lock(mutex_);
            if (!stopped_) {
                repeat_usage_ = usage;
                next_repeat_at_ = time + settings.delay;
            }
        }
    } else if (op.state == input::state_up) {
        std::lock_guard lock(mutex_);
        if (repeat_usage_ && *repeat_usage_ == usage) {
            repeat_usage_.reset();
            next_repeat_at_.reset();
        }
    }
}

void InputWorker::run() {
    try {
        std::unique_lock lock(mutex_);
        while (!stopped_) {
            const auto current_time = now();
            const bool smooth_due = next_smooth_at_ && current_time >= *next_smooth_at_;
            const bool repeat_due = next_repeat_at_ && repeat_usage_ && current_time >= *next_repeat_at_;

            if (!published_ && !motion_ready_ && !flush_smoothing_ && !smooth_due && !repeat_due) {
                auto deadline = earliest_deadline_locked();
                // With a real clock, wake directly for watchdog, smoothing and repeat.
                // Injected clocks advance explicitly via poll() or the next batch.
                if (deadline && !policy_.now) {
                    wake_.wait_until(lock, *deadline);
                    expire_locked(InputDispatcher::Clock::now());
                } else {
                    wake_.wait(lock);
                }
                continue;
            }

            if (published_ || motion_ready_) {
                std::optional<Entry> entry;
                std::optional<MotionSample> motion;
                const bool smoothing = smoothing_enabled_;
                const bool do_flush = std::exchange(flush_smoothing_, false);
                const std::uint64_t my_smooth_epoch = smooth_epoch_;
                if (published_) {
                    entry.emplace(std::move(queue_.front()));
                    queue_.pop_front();
                    --published_;
                    executing_since_ = entry->received;
                    motion = entry->before;
                } else {
                    motion = std::exchange(pending_, std::nullopt);
                    motion_ready_ = false;
                }
                busy_ = true;
                lock.unlock();

                auto reason = check();
                if (!reason && !entry && do_flush) {
                    if (!proxy_->flush_residual()) reason = proxy_->failure_code();
                }
                Time op_time{};
                if (!reason) {
                    proxy_->smoothing_mode = smoothing;
                    proxy_->in_motion_flush = !entry.has_value();
                    if (motion) dispatcher_.submit_motion(*motion, policy_.grants);
                    op_time = now();
                    auto result = entry
                        ? dispatcher_.dispatch_ordered(op_time, entry->op, policy_.grants)
                        : dispatcher_.flush_pending_motion(policy_.grants);
                    proxy_->in_motion_flush = false;
                    if (result.status == DispatchResult::Status::close) reason = result.close_code;
                }
                if (!reason && entry) {
                    update_repeat_after_op(op_time, entry->op);
                }
                if (reason) proxy_->discard();

                lock.lock();
                executing_since_.reset();
                hold_deadline_ = dispatcher_.hold_deadline();
                if (reason) {
                    stop_locked(*reason);
                } else if (my_smooth_epoch == smooth_epoch_) {
                    if (proxy_->has_residual() && smoothing_enabled_) {
                        if (!next_smooth_at_)
                            next_smooth_at_ = now() + policy_.smooth_interval;
                    } else {
                        next_smooth_at_.reset();
                    }
                }
                if (!stopped_ && policy_.applied) {
                    lock.unlock();
                    policy_.applied(entry ? entry->feature : session::feature_pointer);
                    lock.lock();
                }
                busy_ = false;
                wake_.notify_all();
                continue;
            }

            if (flush_smoothing_) {
                flush_smoothing_ = false;
                busy_ = true;
                lock.unlock();
                auto reason = check();
                if (!reason && !proxy_->flush_residual()) reason = proxy_->failure_code();
                if (reason) proxy_->discard();
                lock.lock();
                next_smooth_at_.reset();
                if (reason) stop_locked(*reason);
                busy_ = false;
                wake_.notify_all();
                continue;
            }

            if (smooth_due) {
                const std::uint64_t my_smooth_epoch = smooth_epoch_;
                next_smooth_at_.reset();
                busy_ = true;
                lock.unlock();
                auto reason = check();
                if (!reason && !proxy_->step_once()) reason = proxy_->failure_code();
                if (reason) proxy_->discard();
                lock.lock();
                if (reason) {
                    stop_locked(*reason);
                } else if (my_smooth_epoch == smooth_epoch_ && smoothing_enabled_ && proxy_->has_residual()) {
                    next_smooth_at_ = now() + policy_.smooth_interval;
                }
                busy_ = false;
                wake_.notify_all();
                continue;
            }

            if (repeat_due && repeat_usage_) {
                const std::uint8_t usage = *repeat_usage_;
                next_repeat_at_.reset();
                busy_ = true;
                lock.unlock();
                auto reason = check();
                if (!reason && !(policy_.grants & session::feature_keyboard))
                    reason = session::close_forbidden;
                if (!reason && !dispatcher_.held_keys().count(usage)) {
                    // Key already released; do not repeat.
                } else if (!reason && !sink_.repeat_key(usage)) {
                    reason = sink_.failure_code();
                }
                lock.lock();
                if (reason) {
                    stop_locked(*reason);
                } else if (repeat_usage_ && *repeat_usage_ == usage && dispatcher_.held_keys().count(usage)) {
                    const auto settings = sink_.repeat_settings();
                    if (settings.enabled())
                        next_repeat_at_ = now() + settings.interval;
                }
                busy_ = false;
                wake_.notify_all();
                continue;
            }
        }
    } catch (...) {
        cancel(session::close_failure);
    }

    if (proxy_) proxy_->discard();
    dispatcher_.cleanup();
    const bool unresolved = sink_.has_unresolved_releases();
    unresolved_release_.store(unresolved);

    std::uint64_t fail_code{};
    bool report_failure = false;
    {
        std::lock_guard lock(mutex_);
        finished_ = true;
        if (unresolved || (stopped_ && *stopped_ == session::close_failure)) {
            report_failure = true;
            fail_code = stopped_.value_or(session::close_failure);
        }
        wake_.notify_all();
    }
    if (report_failure && policy_.on_failure) {
        try { policy_.on_failure(unresolved, fail_code); } catch (...) {}
    }
}
} // namespace touchdroid::receiver
