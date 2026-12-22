#pragma once

// Included only in the opt-in Debug build. Exercise this package's own HWND
// and tray icon. Never lock the workstation or restart Explorer.
namespace winrt::TouchDroid::implementation
{
    struct HostSmoke
    {
        static void run(MainWindow& window)
        {
            using namespace touchdroid::receiver;
            if (Windows::ApplicationModel::Package::Current().Id().Name() != L"TouchDroid.Phase04.Preview228")
                return;
            auto path = Windows::Storage::ApplicationData::Current().LocalFolder().Path() + L"\\host-smoke.txt";
            FILE* log{};
            if (_wfopen_s(&log, path.c_str(), L"wt") || !log) return;
            auto check = [&](bool ok, const char* name) {
                fprintf(log, "%s %s\n", ok ? "PASS" : "FAIL", name);
                fflush(log);
            };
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
            check(window.watching_ && host.snapshot().can_admit(), "WTS registered and initially unlocked");
            check(window.trayInstalled_ && iconPresent(), "Explorer has the tray icon");
            window.Content().as<FrameworkElement>().RequestedTheme(ElementTheme::Light);
            window.navigate(MainWindow::Page::devices);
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
            fclose(log);
        }
    };
}
