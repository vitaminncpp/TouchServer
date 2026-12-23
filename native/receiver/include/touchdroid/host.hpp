#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

namespace touchdroid::receiver {
enum class Network { available, unavailable, failed };
enum class Controller { none, connected, unresponsive };
enum class Command { pause, resume, disconnect, forget, open_pairing, close_pairing,
                     lock, unlock, profile_ready, profile_blocked, restore_sample,
                     online, offline, bind_error, connect_sample, stall_sample };

struct Snapshot {
    Network network{Network::available};
    Controller controller{Controller::none};
    bool locked{true};
    bool profile_ready{};
    bool paused{};
    bool stopped{};
    bool paired{true};
    unsigned grants{31};
    int pairing_seconds{};
    std::uint64_t epoch{};

    bool listening() const noexcept {
        return profile_ready && !locked && !paused && !stopped && network == Network::available;
    }
    bool can_admit() const noexcept {
        return listening() && paired && controller == Controller::none;
    }
};

struct StartupView {
    bool enabled;
    bool editable;
    const wchar_t* detail;
};

// Values from Windows.ApplicationModel.StartupTaskState. Unknown is read-only.
constexpr StartupView startup_view(int state) noexcept {
    switch (state) {
    case 0: return {false, true, L"Start TouchDroid when you sign in"};
    case 1: return {false, false, L"Disabled in Windows Startup Apps"};
    case 2: return {true, true, L"Starts when you sign in"};
    case 3: return {false, false, L"Disabled by your organization"};
    case 4: return {true, false, L"Enabled by your organization"};
    default: return {false, false, L"Windows startup setting unavailable"};
    }
}

// Pure preview state. All times come from the transport clock.
class Preview {
public:
    using Time = std::chrono::steady_clock::time_point;
    Snapshot const& state() const noexcept { return state_; }
    bool tick(Time now);
    void apply(Command command, Time now);
    void grants(unsigned mask);
    void stop();

private:
    void disconnect();
    Snapshot state_;
    Time pairing_end_{};
    Time stall_start_{};
    bool stalled_{};
};

class Host final {
public:
    using Notify = std::function<void()>;
    explicit Host(Notify notify);
    ~Host();
    Host(Host const&) = delete;
    Host& operator=(Host const&) = delete;
    Snapshot snapshot();
    void apply(Command command);
    void grants(unsigned mask);
    void stop();

    // Jobs must be bounded, local and nonblocking. Check the epoch again
    // when consuming an asynchronous result, including on the UI thread.
    using Job = std::function<void(std::uint64_t)>;
    enum class Lane { input, clipboard };
    bool post(Lane lane, std::uint64_t epoch, Job job);
    bool current(std::uint64_t epoch);

private:
    using Queue = std::deque<Job>;
    void run(Queue& queue);
    void timers();
    void invalidate();
    std::mutex mutex_;
    std::condition_variable wake_;
    Preview preview_;
    Notify notify_;
    Queue input_, clipboard_;
    std::thread timer_thread_, input_thread_, clipboard_thread_;
};
} // namespace touchdroid::receiver
