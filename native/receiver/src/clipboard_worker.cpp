#include <touchdroid/clipboard_worker.hpp>
#include <condition_variable>
#include <mutex>

namespace touchdroid::receiver {
void wipe_clipboard(std::string& text) noexcept {
    volatile char* p = text.data();
    for (std::size_t i = 0; i < text.size(); ++i) p[i] = 0;
    text.clear();
}

namespace {
bool valid_text(std::string_view text) {
    while (!text.empty()) {
        auto b = static_cast<unsigned char>(text.front());
        text.remove_prefix(1);
        if (!b) return false;
        if (b < 0x80) continue;
        if (b < 0xc2 || b > 0xf4) return false;
        unsigned count = b < 0xe0 ? 1 : b < 0xf0 ? 2 : 3;
        if (text.size() < count) return false;
        auto first = static_cast<unsigned char>(text.front());
        if ((b == 0xe0 && first < 0xa0) || (b == 0xed && first >= 0xa0) ||
            (b == 0xf0 && first < 0x90) || (b == 0xf4 && first >= 0x90)) return false;
        for (unsigned i = 0; i < count; ++i)
            if ((text[i] & 0xc0) != 0x80) return false;
        text.remove_prefix(count);
    }
    return true;
}
}

struct ClipboardWorker::State {
    std::mutex mutex;
    std::condition_variable wake;
    bool stop{}, busy{}, cancelled{};
    std::uint64_t generation{};
    std::unique_ptr<ClipboardJob> queued;
    std::unique_ptr<CompletedClipboard> reserved;
    std::unique_ptr<CompletedClipboard> completed;

    // Only short policy queries run under this lock. cancel() fences borrowed
    // callbacks before the listener can disappear. No Win32 work holds it.
    bool allowed(ClipboardJob const& job) const {
        return !stop && !cancelled && generation == job.generation &&
            (job.now ? job.now() : ClipboardClock::now()) < job.deadline &&
            job.authorized && job.authorized();
    }

    void run() {
        std::unique_lock lock(mutex);
        for (;;) {
            wake.wait(lock, [&] { return stop || queued; });
            if (stop) return;
            auto job = std::move(queued);
            auto output = std::move(reserved);
            busy = true;
            lock.unlock();
            output->generation = job->generation;
            output->request = job->request;
            auto& result = output->result;
            try {
                ClipboardGate gate = [&] {
                    std::lock_guard guard(mutex);
                    return allowed(*job);
                };
                auto backend = gate() ? job->factory() : nullptr;
                if (backend && gate()) {
                    if (job->read) {
                        auto read = backend->read(gate);
                        result.status = read.status;
                        if (read.status == ClipboardStatus::success) {
                            if (read.text.size() > max_clipboard_bytes)
                                result.status = ClipboardStatus::too_large;
                            else if (!valid_text(read.text)) result.status = ClipboardStatus::failed;
                            else result.text.swap(read.text);
                        }
                    } else if (job->text.size() <= max_clipboard_bytes && valid_text(job->text) && gate()) {
                        result.status = backend->write(job->text, gate);
                    }
                }
            } catch (...) {
                result.status = ClipboardStatus::failed;
                wipe_clipboard(result.text);
            }
            wipe_clipboard(job->text);
            lock.lock();
            try {
                if (allowed(*job)) completed = std::move(output);
            } catch (...) {
                // A failed authorization check must never publish a result.
            }
            busy = false;
            wake.notify_all();
        }
    }
};

ClipboardWorker::ClipboardWorker() : state_(std::make_shared<State>()) {}

ClipboardWorker::~ClipboardWorker() {
    if (!worker_.joinable()) return;
    {
        std::lock_guard lock(state_->mutex);
        state_->stop = true;
        state_->queued.reset();
        state_->completed.reset();
    }
    state_->wake.notify_all();
    // A delayed-rendering owner can block GetClipboardData past shutdown.
    // Only the independent State and the in-flight backend survive here.
    try {
        auto joiner = std::make_shared<std::thread>();
        worker_.swap(*joiner);
        try {
            std::thread([joiner] { joiner->join(); }).detach();
        } catch (...) { joiner->detach(); }
    } catch (...) { worker_.detach(); }
}

bool ClipboardWorker::submit(std::unique_ptr<ClipboardJob> job) {
    std::lock_guard lock(state_->mutex);
    if (!job || !job->factory || state_->busy || state_->queued || state_->completed) return false;
    auto output = std::make_unique<CompletedClipboard>();
    if (!worker_.joinable()) worker_ = std::thread([s = state_] { s->run(); });
    state_->reserved = std::move(output);
    state_->generation = job->generation;
    state_->cancelled = false;
    state_->queued = std::move(job);
    state_->wake.notify_all();
    return true;
}

std::unique_ptr<CompletedClipboard> ClipboardWorker::take(std::uint64_t generation) {
    std::lock_guard lock(state_->mutex);
    if (generation != state_->generation) return {};
    return std::move(state_->completed);
}

void ClipboardWorker::cancel(std::uint64_t generation) {
    std::lock_guard lock(state_->mutex);
    if (generation != state_->generation) return;
    state_->cancelled = true;
    state_->queued.reset();
    state_->reserved.reset();
    state_->completed.reset();
    state_->wake.notify_all();
}

bool ClipboardWorker::wait_idle(std::chrono::milliseconds limit) {
    std::unique_lock lock(state_->mutex);
    return state_->wake.wait_for(lock, limit, [&] { return !state_->busy && !state_->queued; });
}

bool ClipboardTx::push(std::string&& bytes) {
    if (bytes.empty() || bytes.size() > max_frame || !has_capacity() || !pending().empty()) return false;
    auto& frame = frames_.emplace_back();
    frame.offset = sent_;
    frame.data.swap(bytes);
    return true;
}

std::string_view ClipboardTx::pending() const {
    if (frames_.empty()) return {};
    auto const& frame = frames_.back();
    return std::string_view(frame.data).substr(static_cast<std::size_t>(sent_ - frame.offset));
}

void ClipboardTx::submitted(std::size_t count) {
    if (count <= pending().size()) sent_ += count;
}

void ClipboardTx::acknowledge(std::uint64_t offset, std::uint64_t length) {
    if (offset != acked_ || length > sent_ - acked_) return;
    acked_ += length;
    while (!frames_.empty() && frames_.front().offset + frames_.front().data.size() <= acked_)
        frames_.pop_front();
}

void ClipboardTx::discard_unsent() {
    auto tail = pending();
    if (tail.empty()) return;
    auto& data = frames_.back().data;
    volatile char* p = data.data() + (data.size() - tail.size());
    for (std::size_t i = 0; i < tail.size(); ++i) p[i] = 0;
}
} // namespace touchdroid::receiver
