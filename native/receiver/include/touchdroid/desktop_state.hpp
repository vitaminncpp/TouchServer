#pragma once
#include <touchdroid/host.hpp>
#include <touchdroid/session.hpp>
#include <iterator>
#include <optional>

namespace touchdroid::receiver {
// The dispatcher owns this model. Timers, input and clipboard work belong to
// the listener. No extra threads or joins are needed for rendering.
class DesktopState {
    Preview model_;
public:
    Snapshot snapshot() const { return model_.state(); }
    void apply(Command command) { model_.apply(command, std::chrono::steady_clock::now()); }
    void stop() { model_.stop(); }
};

struct DesktopPreferences {
    bool tray{true}, smoothing{}, paused{};
    template<class Read>
    static DesktopPreferences load(Read read) {
        return {read(L"CloseToTray", true), read(L"CursorSmoothing", false), read(L"Paused", false)};
    }
};

inline const wchar_t* receiver_status(Snapshot const& s, SessionView const& session) {
    if (!s.profile_ready) return L"Unavailable";
    if (s.locked) return L"Locked";
    if (s.paused) return L"Paused";
    if (s.network == Network::failed) return L"Error";
    if (!s.listening()) return L"Unavailable";
    if (session.state == SessionState::unresponsive) return L"Unresponsive";
    return session.occupied() ? L"Connected" : L"Listening";
}

// The combo box reserves entry zero for the empty selection.
template<class Records>
int selected_index(Records const& records, std::optional<protocol::DeviceId> const& pin) {
    if (!pin) return records.empty() ? 0 : 1;
    auto item = records.find(*pin);
    return item == records.end() ? 0 : static_cast<int>(std::distance(records.begin(), item)) + 1;
}

struct ListenerGeneration {
    std::uint64_t value{};
    std::uint64_t advance() { return ++value; }
    bool current(std::uint64_t token) const { return value == token; }
};
} // namespace touchdroid::receiver
