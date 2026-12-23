#pragma once

// Included only in the opt-in Debug build. Exercise this package's own HWND
// and tray icon. Never lock the workstation or restart Explorer.
namespace winrt::TouchDroid::implementation
{
    struct HostSmoke
    {
        static fire_and_forget run(MainWindow& window)
        {
            auto lifetime = window.get_strong();
            apartment_context ui;
            using namespace touchdroid::receiver;
            if (Windows::ApplicationModel::Package::Current().Id().Name() != L"TouchDroid.Phase04.Preview228")
                co_return;
            auto path = Windows::Storage::ApplicationData::Current().LocalFolder().Path() + L"\\host-smoke.txt";
            auto values = Windows::Storage::ApplicationData::Current().LocalSettings().Values();
            bool restart = values.HasKey(L"SmokeRestart");
            if (!restart) path = Windows::Storage::ApplicationData::Current().LocalFolder().Path() + L"\\first-run.txt";
            FILE* log{};
            if (_wfopen_s(&log, path.c_str(), L"wt") || !log) co_return;
            auto check = [&](bool ok, const char* name) {
                fprintf(log, "%s %s\n", ok ? "PASS" : "FAIL", name);
                fflush(log);
            };
            for (int i = 0; i < 200 && window.startupBusy_; ++i) {
                co_await std::chrono::milliseconds(25);
                co_await ui;
            }
            if (window.exiting_) { fclose(log); co_return; }
            check(!window.startupBusy_ && window.startupState_ >= 0 &&
                !startup_view(window.startupState_).enabled && !window.Startup().IsOn(),
                "Windows startup state read as disabled");
            auto handle = window.hwnd_;
            auto iconPresent = [handle] {
                NOTIFYICONIDENTIFIER id{};
                id.cbSize = sizeof(id);
                id.hWnd = handle;
                id.uID = 1;
                RECT rect{};
                return SUCCEEDED(Shell_NotifyIconGetRect(&id, &rect));
            };
            auto& host = *window.host_;
            MainWindow::Profile::Id phone{42};
            if (!restart) {
                check(window.profile_ && window.profile_->ready() && window.profile_->peers().empty(),
                    "new desktop identity has no trusted phones");
                check(window.toTray_ && !window.smoothing_ && !host.snapshot().paused &&
                    !host.snapshot().pairing_seconds, "new profile preferences");
                check(window.profile_ && window.profile_->save(phone, {"Synthetic tablet", 17}),
                    "save a synthetic offline record");
                auto preview = addressData(window.displayedAddress());
                auto copied = co_await preview.GetView().GetTextAsync();
                check(copied == L"192.0.2.24" && std::wstring_view(window.Subtitle().Text()).find(std::wstring_view(copied)) != std::wstring_view::npos,
                    "Copy IP data matches the displayed preview without writing the clipboard");
                window.NetworkChoice().SelectedIndex(0);
                for (int i = 0; i < 240 && window.link_.state == touchdroid::windows::LinkState::searching; ++i) {
                    co_await std::chrono::milliseconds(25);
                    co_await ui;
                }
                if (window.exiting_) { fclose(log); co_return; }
                using namespace touchdroid::windows;
                bool unavailable = window.link_.state == LinkState::no_private_network;
                check(!window.simulation_ && window.listener_ && (unavailable ?
                    (!window.CopyIP().IsEnabled() && window.displayedAddress().empty() &&
                     !window.link_.port && window.link_.discovery == Publication::off) :
                    (window.link_.state == LinkState::listening && window.CopyIP().IsEnabled() &&
                     window.link_.port == 5480 && !window.displayedAddress().empty())),
                    unavailable ? "public-only host stays offline without discovery or Copy IP" :
                    "private listener uses bound address and UDP 5480");
                SendMessageW(handle, WM_POWERBROADCAST, PBT_APMSUSPEND, 0);
                check(window.suspended_ && !window.listener_ && !host.snapshot().listening(),
                    "suspend releases the live network worker");
                SendMessageW(handle, WM_POWERBROADCAST, PBT_APMRESUMEAUTOMATIC, 0);
                check(!window.suspended_ && window.listener_ && host.snapshot().controller == Controller::none,
                    "resume rechecks eligibility without a controller");
                window.NetworkChoice().SelectedIndex(1);
                check(window.simulation_ && !window.listener_ && host.snapshot().can_admit(),
                    "simulation tears down live listener");
                window.changeGrants(0);
                window.togglePause();
                window.toggleSmooth(true);
                window.Tray().IsOn(false);
                values.Insert(L"SmokeRestart", box_value(true));
                fclose(log);
                window.quit();
                co_return;
            }
            check(window.profile_ && window.profile_->ready() && window.peers_.count(phone) &&
                window.peers_.at(phone).grants == 17 && window.PeerChoice().Items().Size() == 2,
                "restart loads protected records separately from preview");
            check(!window.toTray_ && window.smoothing_ && host.snapshot().paused &&
                host.snapshot().grants == 30, "restart restores pause tray smoothing and sample edits");
            window.togglePause();
            check(window.watching_ && host.snapshot().can_admit(), "WTS registered and initially unlocked");
            check(window.trayInstalled_ && iconPresent(), "Explorer has the tray icon");
            window.Content().as<FrameworkElement>().RequestedTheme(ElementTheme::Light);
            window.navigate(MainWindow::Page::devices);
            window.PeerChoice().SelectedIndex(1);
            window.changeGrants(6);
            for (int i = 0; i < 200 && window.profileBusy_; ++i) {
                co_await std::chrono::milliseconds(25);
                co_await ui;
            }
            if (window.exiting_) { fclose(log); co_return; }
            check(!window.profileBusy_ && window.peers_.count(phone) &&
                window.peers_.at(phone).grants == 81 && host.snapshot().grants == 30,
                "offline grant edit targets selected saved pin");
            window.updateProfile(MainWindow::Change::forget);
            for (int i = 0; i < 200 && window.profileBusy_; ++i) {
                co_await std::chrono::milliseconds(25);
                co_await ui;
            }
            if (window.exiting_) { fclose(log); co_return; }
            check(!window.profileBusy_ && !window.profileFailed_ && window.peers_.empty() &&
                window.PeerChoice().Items().Size() == 1 && host.snapshot().paired,
                "offline forget preserves separate simulation");
            window.navigate(MainWindow::Page::input);
            window.navigate(MainWindow::Page::settings);
            window.navigate(MainWindow::Page::home);
            window.toTray_ = true;
            window.apply(Command::connect_sample);
            window.apply(Command::open_pairing);
            window.apply(Command::stall_sample);
            check(host.snapshot().controller == Controller::connected && host.snapshot().pairing_seconds,
                "connected with pairing open");
            if (window.trayInstalled_) {
                SendMessageW(handle, WM_CLOSE, 0, 0);
                check(!IsWindowVisible(handle) && host.snapshot().controller == Controller::connected,
                    "close retains control while hidden");
                SendMessageW(handle, WM_WTSSESSION_CHANGE, WTS_SESSION_LOCK, 0);
                window.apply(Command::connect_sample);
                window.apply(Command::open_pairing);
                auto locked = host.snapshot();
                check(locked.locked && !locked.listening() && !locked.pairing_seconds &&
                    locked.controller == Controller::none, "hidden lock cancels and blocks admission");
                SendMessageW(handle, WM_WTSSESSION_CHANGE, WTS_SESSION_UNLOCK, 0);
                check(host.snapshot().can_admit(), "unlock rechecks Windows without reconnecting");
                auto data = trayData(handle);
                Shell_NotifyIconW(NIM_DELETE, &data);
                check(!iconPresent(), "icon absent before recreation");
                SendMessageW(handle, window.taskbarCreated_, 0, 0);
                check(window.trayInstalled_ && iconPresent(), "TaskbarCreated registers icon again");
                SendMessageW(handle, trayMessage, 0, MAKELPARAM(NIN_SELECT, 1));
                check(IsWindowVisible(handle) != FALSE, "tray activation restores window");
                window.trayAction(2);
                check(host.snapshot().paused, "tray pause");
                window.trayAction(2);
                check(host.snapshot().can_admit(), "tray resume");
            }
            window.apply(Command::connect_sample);
            window.apply(Command::stall_sample);
            auto start = GetTickCount64();
            window.trayAction(3);
            check(host.snapshot().stopped && GetTickCount64() - start < 2000, "stalled exit under two seconds");
            check(!iconPresent(), "tray icon removed at exit");
            window.profile_.reset();
            NCRYPT_PROV_HANDLE provider{};
            NCRYPT_KEY_HANDLE key{};
            bool removed = window.keyName_.find(L"TouchDroid.Smoke.") == 0 &&
                NCryptOpenStorageProvider(&provider, MS_KEY_STORAGE_PROVIDER, 0) == 0 &&
                NCryptOpenKey(provider, &key, window.keyName_.c_str(), 0, NCRYPT_SILENT_FLAG) == 0 &&
                NCryptDeleteKey(key, NCRYPT_SILENT_FLAG) == 0;
            if (!removed && key) NCryptFreeObject(key);
            if (provider) NCryptFreeObject(provider);
            check(removed, "disposable identity removed");
            fclose(log);
        }
    };
}
