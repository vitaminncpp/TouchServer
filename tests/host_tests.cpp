#include <touchdroid/desktop_state.hpp>
#include <map>
#include <string>
#include <future>
#include <stdexcept>

using namespace touchdroid::receiver;
using namespace std::chrono_literals;

#define CHECK(condition) do { if (!(condition)) throw std::runtime_error(#condition); } while (false)

void desktop_tests() {
    DesktopState desktop;
    SessionView peer;
    auto status = [&] { return std::wstring(receiver_status(desktop.snapshot(), peer)); };
    CHECK(status() == L"Unavailable");
    desktop.apply(Command::profile_ready);
    CHECK(status() == L"Locked");
    desktop.apply(Command::unlock);
    desktop.apply(Command::bind_error);
    CHECK(status() == L"Error");
    desktop.apply(Command::online);
    CHECK(status() == L"Listening");
    peer.state = SessionState::connected;
    CHECK(status() == L"Connected" && !peer.rtt_ms);
    peer.state = SessionState::unresponsive;
    CHECK(status() == L"Unresponsive");
    desktop.apply(Command::pause);
    CHECK(status() == L"Paused");
    desktop.apply(Command::offline);
    desktop.apply(Command::resume);
    CHECK(status() == L"Unavailable");
    ListenerGeneration listener;
    auto old = listener.advance();
    auto fresh = listener.advance();
    CHECK(!listener.current(old) && listener.current(fresh));
    using Id = touchdroid::protocol::DeviceId;
    Id first{1}, second{2};
    std::map<Id, std::string> records{{second, "Phone"}};
    CHECK(selected_index(records, second) == 1);
    records[first] = "Phone";
    CHECK(selected_index(records, second) == 2);
    records.erase(second);
    CHECK(selected_index(records, second) == 0);
    auto initial = DesktopPreferences::load([](auto, bool fallback) { return fallback; });
    CHECK(initial.tray && !initial.paused && !initial.smoothing);
    auto saved = DesktopPreferences::load([](std::wstring key, bool) {
        CHECK(key == L"Paused" || key == L"CloseToTray" || key == L"CursorSmoothing");
        return key != L"CloseToTray";
    });
    CHECK(!saved.tray && saved.paused && saved.smoothing);
}

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "desktop") {
        desktop_tests();
        return 0;
    }
    Preview model;
    auto now = Preview::Time{};
    auto send = [&](Command command) { model.apply(command, now); };
    auto const& s = model.state();
    CHECK(!s.can_admit() && s.locked && !s.pairing_seconds);
    send(Command::connect_sample);
    CHECK(s.controller == Controller::none);
    send(Command::unlock);
    CHECK(!s.listening() && !s.can_admit());
    send(Command::profile_ready);
    CHECK(s.can_admit() && s.grants == 31);
    send(Command::open_pairing);
    send(Command::connect_sample);
    CHECK(!s.can_admit() && s.pairing_seconds == 300);
    send(Command::stall_sample);
    CHECK(model.tick(now += 4s) && s.controller == Controller::unresponsive);
    CHECK(model.tick(now += 4s) && s.can_admit());
    CHECK(model.tick(now += 292s) && !s.pairing_seconds);
    for (auto barrier : {Command::lock, Command::pause, Command::offline, Command::bind_error, Command::profile_blocked}) {
        send(Command::open_pairing);
        send(Command::connect_sample);
        send(Command::stall_sample);
        send(barrier);
        send(Command::connect_sample);
        send(Command::open_pairing);
        CHECK(!s.listening() && !s.pairing_seconds && s.controller == Controller::none);
        send(Command::unlock);
        send(Command::resume);
        send(Command::online);
        send(Command::profile_ready);
        CHECK(s.can_admit());
    }
    send(Command::pause);
    send(Command::lock);
    send(Command::unlock);
    CHECK(s.paused && !s.listening());
    send(Command::resume);
    send(Command::connect_sample);
    model.grants(63);
    CHECK(s.can_admit() && s.grants == 63);
    send(Command::connect_sample);
    send(Command::disconnect);
    CHECK(s.can_admit() && s.paired);
    send(Command::forget);
    send(Command::connect_sample);
    CHECK(!s.paired && s.controller == Controller::none && !s.grants);
    Preview revoked;
    revoked.apply(Command::profile_ready, now);
    revoked.apply(Command::unlock, now);
    revoked.apply(Command::connect_sample, now);
    auto connected_epoch = revoked.state().epoch;
    revoked.apply(Command::stall_sample, now);
    revoked.apply(Command::forget, now);
    CHECK(!revoked.state().paired && revoked.state().epoch != connected_epoch);
    CHECK(revoked.state().controller == Controller::none && !revoked.tick(now + 8s));

    CHECK(!startup_view(3).editable && !startup_view(3).enabled);
    CHECK(!startup_view(4).editable && startup_view(4).enabled);
    CHECK(!startup_view(1).editable && !startup_view(99).editable);
    CHECK(startup_view(0).editable && !startup_view(0).enabled && startup_view(2).enabled);

    // A delayed clipboard completion must not block serialized input, local
    // commands or the watchdog, or become valid again after reconnect.
    std::promise<void> entered, release, ordered;
    std::promise<bool> accepted;
    auto gate = release.get_future();
    Host host({});
    host.apply(Command::profile_ready);
    host.apply(Command::unlock);
    host.apply(Command::connect_sample);
    auto epoch = host.snapshot().epoch;
    CHECK(host.post(Host::Lane::clipboard, epoch, [&](auto id) {
        entered.set_value();
        gate.wait();
        accepted.set_value(host.current(id));
    }));
    entered.get_future().wait();
    int value = 0;
    CHECK(host.post(Host::Lane::input, epoch, [&](auto) { value = 42; }));
    CHECK(host.post(Host::Lane::input, epoch, [&](auto) { ordered.set_value(); }));
    ordered.get_future().wait();
    CHECK(value == 42);
    host.apply(Command::stall_sample);
    host.apply(Command::pause);
    host.apply(Command::resume);
    host.apply(Command::connect_sample);
    CHECK(!host.post(Host::Lane::input, epoch, [](auto) {}));
    release.set_value();
    CHECK(!accepted.get_future().get());
    host.apply(Command::stall_sample);
    host.stop();
    host.stop();
    host.apply(Command::unlock);
    CHECK(host.snapshot().stopped && !host.snapshot().listening());

    // Timers continue without a UI message pump. A callback queued before
    // shutdown observes the current snapshot, never an old pairing window.
    std::promise<void> timer;
    auto ready = timer.get_future();
    std::once_flag once;
    Host timed([&] { std::call_once(once, [&] { timer.set_value(); }); });
    timed.apply(Command::profile_ready);
    timed.apply(Command::unlock);
    timed.apply(Command::open_pairing);
    CHECK(ready.wait_for(4s) == std::future_status::ready);
    CHECK(timed.snapshot().pairing_seconds < 300);
    timed.stop();
    CHECK(timed.snapshot().stopped && !timed.snapshot().pairing_seconds);
}
