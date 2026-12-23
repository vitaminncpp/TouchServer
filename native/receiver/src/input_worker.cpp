#include <touchdroid/input_worker.hpp>
#include <limits>
#include <utility>

namespace touchdroid::receiver {

InputWorker::InputWorker(InputSink& sink, Policy policy)
    : policy_(std::move(policy)), dispatcher_(sink, [this] { return check(); }),
      worker_([this] { run(); }) {}

InputWorker::~InputWorker() {
    cancel(session::close_normal);
    worker_.join();
}

InputWorker::Time InputWorker::now() const {
    return policy_.now ? policy_.now() : InputDispatcher::Clock::now();
}

void InputWorker::stop_locked(std::uint64_t code) {
    if (stopped_) return;
    stopped_ = code;
    queue_.clear();
    pending_.reset();
    published_ = 0;
    motion_ready_ = false;
    wake_.notify_all();
}

void InputWorker::cancel(std::uint64_t code) {
    std::lock_guard lock(mutex_);
    stop_locked(code);
}

void InputWorker::expire_locked(Time time) {
    if (hold_deadline_ && time >= *hold_deadline_)
        stop_locked(session::close_timeout);
    else if (!queue_.empty() && time - queue_.front().received >= input::max_queue_age)
        stop_locked(session::close_failure);
}

InputWorker::Reason InputWorker::poll(Time time) {
    std::lock_guard lock(mutex_);
    expire_locked(time);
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
        return finished_ || (!stopped_ && !busy_ && !published_ && !motion_ready_);
    });
}

void InputWorker::run() {
    try {
        std::unique_lock lock(mutex_);
        while (!stopped_) {
            if (!published_ && !motion_ready_) {
                // With a real clock, the watchdog also runs when QUIC is idle.
                // Injected clocks advance explicitly via poll() or the next batch.
                if (hold_deadline_ && !policy_.now) {
                    wake_.wait_until(lock, *hold_deadline_);
                    expire_locked(InputDispatcher::Clock::now());
                } else {
                    wake_.wait(lock);
                }
                continue;
            }

            std::optional<Entry> entry;
            std::optional<MotionSample> motion;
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
            if (!reason) {
                if (motion) dispatcher_.submit_motion(*motion, policy_.grants);
                auto result = entry
                    ? dispatcher_.dispatch_ordered(now(), entry->op, policy_.grants)
                    : dispatcher_.flush_pending_motion(policy_.grants);
                if (result.status == DispatchResult::Status::close) reason = result.close_code;
            }

            lock.lock();
            executing_since_.reset();
            hold_deadline_ = dispatcher_.hold_deadline();
            if (reason) stop_locked(*reason);
            if (!stopped_ && policy_.applied) {
                lock.unlock();
                policy_.applied(entry ? entry->feature : session::feature_pointer);
                lock.lock();
            }
            busy_ = false;
            wake_.notify_all();
        }
    } catch (...) {
        cancel(session::close_failure);
    }
    dispatcher_.cleanup();
    std::lock_guard lock(mutex_);
    finished_ = true;
    wake_.notify_all();
}
} // namespace touchdroid::receiver
