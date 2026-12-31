#pragma once

#include <touchdroid/input_dispatcher.hpp>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>

namespace touchdroid::receiver {

// One queue and one consumer per committed session. The transport publishes
// a batch after receiving packets. Only the consumer ever calls the sink.
class InputWorker final {
public:
    using Time = InputDispatcher::Time;
    using Reason = std::optional<std::uint64_t>;
    struct Policy {
        std::uint32_t grants{}; // Immutable Ready mask. Changes invalidate this worker.
        std::function<Time()> now;
        InputDispatcher::Gate cancelled;
        std::function<void(std::uint32_t)> applied;
        bool initial_smoothing{false};
        std::chrono::milliseconds smooth_interval{8};
        std::int64_t max_smooth_residual{4096};
        // Redacted local failure hook (never carries typed text or key sequences).
        std::function<void(bool unresolved_release, std::uint64_t close_code)> on_failure;
    };

    InputWorker(InputSink& sink, Policy policy);
    ~InputWorker();
    InputWorker(InputWorker const&) = delete;
    InputWorker& operator=(InputWorker const&) = delete;

    Reason enqueue(OrderedOp op, Time received, std::uint32_t feature);
    void motion(MotionSample const& sample);
    void publish();
    Reason poll(Time now);
    void cancel(std::uint64_t code);
    void set_smoothing(bool enabled);
    bool unresolved_release() const noexcept { return unresolved_release_.load(); }
    // Test barrier. The listener never waits for a batch while pumping packets.
    bool wait_idle(std::chrono::milliseconds limit);

private:
    struct Entry {
        OrderedOp op;
        Time received;
        std::uint32_t feature;
        std::optional<MotionSample> before;
    };
    struct SmoothingProxy;

    Time now() const;
    Reason check() noexcept;
    void stop_locked(std::uint64_t code);
    void expire_locked(Time time);
    bool has_due_timer_locked(Time time) const noexcept;
    std::optional<Time> earliest_deadline_locked() const noexcept;
    void discard_smoothing() noexcept;
    void update_repeat_after_op(Time time, OrderedOp const& op) noexcept;
    void run();

    InputSink& sink_;
    Policy policy_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Entry> queue_;
    std::optional<MotionSample> pending_;
    std::uint64_t incoming_epoch_{1};
    std::uint64_t latest_seq_{};
    std::size_t published_{};
    bool motion_ready_{};
    bool busy_{};
    bool finished_{};
    bool smoothing_enabled_{};
    bool flush_smoothing_{};
    std::atomic<bool> unresolved_release_{};
    Reason stopped_;
    std::optional<Time> hold_deadline_;
    std::optional<Time> executing_since_;
    std::optional<Time> next_smooth_at_;
    std::optional<Time> next_repeat_at_;
    std::optional<std::uint8_t> repeat_usage_;
    std::uint64_t smooth_epoch_{1};
    std::unique_ptr<SmoothingProxy> proxy_;
    InputDispatcher dispatcher_;
    std::thread worker_;
};
} // namespace touchdroid::receiver
