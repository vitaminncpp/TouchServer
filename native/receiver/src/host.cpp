#include <touchdroid/host.hpp>
#include <utility>

namespace touchdroid::receiver {
using namespace std::chrono;
using Clock = steady_clock;

void Preview::disconnect() {
    ++state_.epoch;
    state_.controller = Controller::none;
    stalled_ = false;
}

void Preview::apply(Command command, Time now) {
    if (state_.stopped) return;
    tick(now);
    switch (command) {
    case Command::lock: state_.locked = true; break;
    case Command::unlock: state_.locked = false; break;
    case Command::profile_ready: state_.profile_ready = true; break;
    case Command::profile_blocked: state_.profile_ready = false; break;
    case Command::restore_sample:
        if (!state_.paired) {
            state_.paired = true;
            state_.grants = 31;
        }
        return;
    case Command::pause: state_.paused = true; break;
    case Command::resume: state_.paused = false; break;
    case Command::offline: state_.network = Network::unavailable; break;
    case Command::bind_error: state_.network = Network::failed; break;
    case Command::online: state_.network = Network::available; break;
    case Command::disconnect: disconnect(); return;
    case Command::forget:
        disconnect();
        state_.paired = false;
        state_.grants = 0;
        return;
    case Command::open_pairing:
        if (state_.listening() && !state_.pairing_seconds) {
            pairing_end_ = now + 5min;
            state_.pairing_seconds = 300;
        }
        return;
    case Command::close_pairing: state_.pairing_seconds = 0; return;
    case Command::connect_sample:
        if (state_.can_admit()) {
            ++state_.epoch;
            state_.controller = Controller::connected;
        }
        return;
    case Command::stall_sample:
        if (!stalled_ && state_.controller == Controller::connected) {
            stalled_ = true;
            stall_start_ = now;
        }
        return;
    }
    if (!state_.listening()) {
        state_.pairing_seconds = 0;
        disconnect();
    }
}

bool Preview::tick(Time now) {
    bool changed = false;
    if (state_.pairing_seconds) {
        int left = now >= pairing_end_ ? 0 : static_cast<int>(ceil<seconds>(pairing_end_ - now).count());
        changed = left != state_.pairing_seconds;
        state_.pairing_seconds = left;
    }
    if (stalled_ && now - stall_start_ >= 8s) {
        disconnect();
        return true;
    }
    if (stalled_ && now - stall_start_ >= 4s && state_.controller == Controller::connected) {
        state_.controller = Controller::unresponsive;
        ++state_.epoch;
        return true;
    }
    return changed;
}

void Preview::grants(unsigned mask) {
    if (state_.stopped || !state_.paired || mask > 127 || mask == state_.grants) return;
    disconnect();
    state_.grants = mask;
}

void Preview::stop() {
    if (state_.stopped) return;
    state_.stopped = true;
    state_.pairing_seconds = 0;
    disconnect();
}

Host::Host(Notify notify) : notify_(std::move(notify)) {
    try {
        timer_thread_ = std::thread([this] { timers(); });
        input_thread_ = std::thread([this] { run(input_); });
        clipboard_thread_ = std::thread([this] { run(clipboard_); });
    } catch (...) {
        stop();
        throw;
    }
}

Host::~Host() { stop(); }

Snapshot Host::snapshot() {
    std::lock_guard lock(mutex_);
    return preview_.state();
}

void Host::invalidate() {
    input_.clear();
    clipboard_.clear();
}

void Host::apply(Command command) {
    std::lock_guard lock(mutex_);
    const auto before = preview_.state().epoch;
    preview_.apply(command, Clock::now());
    if (before != preview_.state().epoch) invalidate();
    wake_.notify_all();
}

void Host::grants(unsigned mask) {
    std::lock_guard lock(mutex_);
    const auto before = preview_.state().epoch;
    preview_.grants(mask);
    if (before != preview_.state().epoch) invalidate();
}

bool Host::current(std::uint64_t epoch) {
    const auto s = snapshot();
    return s.epoch == epoch && s.controller == Controller::connected && s.listening();
}

bool Host::post(Lane lane, std::uint64_t epoch, Job job) {
    std::lock_guard lock(mutex_);
    const auto& s = preview_.state();
    auto& queue = lane == Lane::input ? input_ : clipboard_;
    if (!job || s.epoch != epoch || s.controller != Controller::connected || queue.size() >= 64)
        return false;
    queue.push_back(std::move(job));
    wake_.notify_all();
    return true;
}

void Host::run(Queue& queue) {
    std::unique_lock lock(mutex_);
    for (;;) {
        wake_.wait(lock, [&] { return preview_.state().stopped || !queue.empty(); });
        if (preview_.state().stopped) return;
        auto job = std::move(queue.front());
        queue.pop_front();
        auto epoch = preview_.state().epoch;
        lock.unlock();
        if (current(epoch)) job(epoch);
        lock.lock();
    }
}

void Host::timers() {
    std::unique_lock lock(mutex_);
    while (!preview_.state().stopped) {
        if (!preview_.state().pairing_seconds && preview_.state().controller == Controller::none) {
            wake_.wait(lock);
            continue;
        }
        wake_.wait_for(lock, 250ms);
        const auto before = preview_.state().epoch;
        if (!preview_.tick(Clock::now())) continue;
        if (before != preview_.state().epoch) invalidate();
        lock.unlock();
        if (notify_) notify_();
        lock.lock();
    }
}

void Host::stop() {
    {
        std::lock_guard lock(mutex_);
        preview_.stop();
        invalidate();
    }
    wake_.notify_all();
    if (timer_thread_.joinable()) timer_thread_.join();
    if (clipboard_thread_.joinable()) clipboard_thread_.join();
    if (input_thread_.joinable()) input_thread_.join();
}
} // namespace touchdroid::receiver
