#pragma once

#include <touchdroid/input_dispatcher.hpp>
#include <condition_variable>
#include <deque>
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
    // Test barrier. The listener never waits for a batch while pumping packets.
    bool wait_idle(std::chrono::milliseconds limit);

private:
    struct Entry {
        OrderedOp op;
        Time received;
        std::uint32_t feature;
        std::optional<MotionSample> before;
    };
    Time now() const;
    Reason check() noexcept;
    void stop_locked(std::uint64_t code);
    void expire_locked(Time time);
    void run();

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
    Reason stopped_;
    std::optional<Time> hold_deadline_;
    std::optional<Time> executing_since_;
    InputDispatcher dispatcher_;
    std::thread worker_;
};
} // namespace touchdroid::receiver
