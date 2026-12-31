#pragma once
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <thread>

namespace touchdroid::receiver {
constexpr std::size_t max_clipboard_bytes = 1048576;
constexpr auto clipboard_timeout = std::chrono::seconds(10);
enum class ClipboardStatus : std::uint32_t { success, denied, unavailable, too_large, failed };
using ClipboardGate = std::function<bool()>;
using ClipboardClock = std::chrono::steady_clock;
void wipe_clipboard(std::string& text) noexcept;

struct ClipboardResult {
    ClipboardStatus status{ClipboardStatus::failed};
    std::string text;
    ~ClipboardResult() { wipe_clipboard(text); }
};

struct ClipboardBackend {
    virtual ~ClipboardBackend() = default;
    virtual ClipboardResult read(ClipboardGate const& allowed) = 0;
    virtual ClipboardStatus write(std::string_view text, ClipboardGate const& allowed) = 0;
};
using ClipboardFactory = std::function<std::unique_ptr<ClipboardBackend>()>;

struct ClipboardJob {
    std::uint64_t generation{}, request{};
    bool read{};
    std::string text;
    ClipboardClock::time_point deadline;
    std::function<ClipboardClock::time_point()> now;
    ClipboardGate authorized;
    ClipboardFactory factory;
    ~ClipboardJob() { wipe_clipboard(text); }
};

struct CompletedClipboard {
    std::uint64_t generation{}, request{};
    ClipboardResult result;
};

// One host slot. The worker owns its backend and can outlive a cancelled peer.
class ClipboardWorker {
public:
    ClipboardWorker();
    ~ClipboardWorker();
    ClipboardWorker(ClipboardWorker const&) = delete;
    ClipboardWorker& operator=(ClipboardWorker const&) = delete;
    bool submit(std::unique_ptr<ClipboardJob> job);
    std::unique_ptr<CompletedClipboard> take(std::uint64_t generation);
    void cancel(std::uint64_t generation);
    bool wait_idle(std::chrono::milliseconds limit);
private:
    struct State;
    std::shared_ptr<State> state_;
    std::thread worker_;
};

// A frame is a single immutable allocation. Only the last frame can be
// partially submitted. ngtcp2 reports contiguous ACK progress in stream order.
class ClipboardTx {
public:
    static constexpr std::size_t max_frame = 1049604;
    bool empty() const { return frames_.empty(); }
    bool has_capacity() const { return frames_.size() < 2; }
    bool push(std::string&& bytes);
    std::string_view pending() const;
    void submitted(std::size_t count);
    void acknowledge(std::uint64_t offset, std::uint64_t length);
    void discard_unsent();
private:
    struct Frame {
        std::uint64_t offset{};
        std::string data;
        ~Frame() { wipe_clipboard(data); }
    };
    std::deque<Frame> frames_;
    std::uint64_t sent_{}, acked_{};
};
} // namespace touchdroid::receiver
