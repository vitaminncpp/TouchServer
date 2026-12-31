#include "pch.h"
#include "MainWindow.xaml.h"
#if __has_include("MainWindow.g.cpp")
#include "MainWindow.g.cpp"
#endif

#include <commctrl.h>
#include <shellapi.h>
#include <wtsapi32.h>
#include <microsoft.ui.xaml.window.h>
#include <winrt/Microsoft.UI.Windowing.h>
#include <winrt/Windows.ApplicationModel.DataTransfer.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.Graphics.h>
#include <string>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "wtsapi32.lib")
#pragma comment(lib, "gdi32.lib")

using namespace winrt;
using namespace Microsoft::UI::Xaml;
using namespace touchdroid::receiver;

namespace {
    constexpr UINT trayMessage = WM_APP + 48;

    NOTIFYICONDATAW trayData(HWND window)
    {
        NOTIFYICONDATAW data{};
        data.cbSize = sizeof(data);
        data.hWnd = window;
        data.uID = 1;
        return data;
    }

    HICON pointerIcon()
    {
        // Premultiplied BGRA cursor on a rounded green tile.
        constexpr int size = 32;
        DWORD pixels[size * size]{};
        for (int y = 0; y < size; ++y) {
            for (int x = 0; x < size; ++x) {
                int dx = (std::max)(0, abs(2 * x - 31) - 16);
                int dy = (std::max)(0, abs(2 * y - 31) - 16);
                if (dx * dx + dy * dy > 256) continue;
                bool arrow = x >= 9 && y >= 5 + (x - 9) * 2 / 3 && y <= 23 - (x - 9) && x <= 24;
                arrow |= x >= 10 + y / 3 && x <= 13 + y / 3 && y >= 14 && y <= 25;
                pixels[y * size + x] = arrow ? 0xffffffff : 0xff006b52;
            }
        }
        BYTE mask[size * size / 8]{};
        ICONINFO info{};
        info.fIcon = TRUE;
        info.hbmColor = CreateBitmap(size, size, 1, 32, pixels);
        info.hbmMask = CreateBitmap(size, size, 1, 1, mask);
        auto result = CreateIconIndirect(&info);
        DeleteObject(info.hbmMask);
        DeleteObject(info.hbmColor);
        return result;
    }

    Windows::ApplicationModel::DataTransfer::DataPackage addressData(hstring const& address)
    {
        Windows::ApplicationModel::DataTransfer::DataPackage package;
        package.SetText(address);
        return package;
    }

    Visibility visible(bool value) { return value ? Visibility::Visible : Visibility::Collapsed; }
}

#ifdef TD_HOST_SMOKE
#include <ncrypt.h>
#include "../../tests/host_smoke.hpp"
#endif

namespace winrt::TouchDroid::implementation
{
    void MainWindow::start()
    {
        check_hresult(get_strong().as<::IWindowNative>()->get_WindowHandle(&hwnd_));
        auto queue = DispatcherQueue();
        host_ = std::make_unique<Host>([weak = get_weak(), queue] {
            queue.TryEnqueue([weak] {
                if (auto self = weak.get(); self && !self->exiting_) self->render();
            });
        });
        try {
            auto values = Windows::Storage::ApplicationData::Current().LocalSettings().Values();
            auto read = [&](wchar_t const* key, bool fallback) {
                return values.HasKey(key) ? unbox_value<bool>(values.Lookup(key)) : fallback;
            };
            toTray_ = read(L"CloseToTray", true);
            smoothing_ = read(L"CursorSmoothing", false);
            if (read(L"Paused", false)) host_->apply(Command::pause);
            if (values.HasKey(L"PreviewMask")) {
                auto mask = unbox_value<int>(values.Lookup(L"PreviewMask"));
                if (mask < 0 || mask > 127) host_->apply(Command::forget);
                else host_->grants(static_cast<unsigned>(mask));
            }
            auto family = Windows::ApplicationModel::Package::Current().Id().FamilyName();
            keyName_ = L"TouchDroid.v1." + std::wstring(family.c_str());
#ifdef TD_HOST_SMOKE
            if (Windows::ApplicationModel::Package::Current().Id().Name() == L"TouchDroid.Phase04.Preview228") {
                simulation_ = true;
                if (!values.HasKey(L"TestAlias")) {
                    guid unique{};
                    check_hresult(CoCreateGuid(reinterpret_cast<GUID*>(&unique)));
                    values.Insert(L"TestAlias", box_value(L"TouchDroid.Smoke." + to_hstring(unique)));
                }
                keyName_ = unbox_value<hstring>(values.Lookup(L"TestAlias")).c_str();
            }
#endif
        } catch (hresult_error const&) {
            preferenceFailed_ = true;
        }
        wchar_t name[MAX_COMPUTERNAME_LENGTH + 1]{};
        DWORD length = ARRAYSIZE(name);
        MachineName().Text(GetComputerNameW(name, &length) ? name : L"This PC");

        taskbarCreated_ = RegisterWindowMessageW(L"TaskbarCreated");
        check_bool(SetWindowSubclass(hwnd_, subclass, 1, reinterpret_cast<DWORD_PTR>(this)));
        watching_ = WTSRegisterSessionNotification(hwnd_, NOTIFY_FOR_THIS_SESSION) != FALSE;
        observeSession();
        icon_ = pointerIcon();
        if (icon_) SendMessageW(hwnd_, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon_));
        installTray();
        bindActions();
        navigate(Page::home);

        MONITORINFO info{ sizeof(MONITORINFO) };
        if (GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &info)) {
            auto const& area = info.rcWork;
            auto dpi = static_cast<int>(GetDpiForWindow(hwnd_));
            int width = (std::min)(MulDiv(1220, dpi, 96), static_cast<int>(area.right - area.left));
            int height = (std::min)(MulDiv(820, dpi, 96), static_cast<int>(area.bottom - area.top));
            AppWindow().MoveAndResize({ (area.left + area.right - width) / 2,
                (area.top + area.bottom - height) / 2, width, height });
        }
        Activate();
        refreshStartup();
        validityTimer_ = queue.CreateTimer();
        validityTimer_.Interval(std::chrono::minutes(1));
        validityTimer_.Tick([weak = get_weak()](auto&&, auto&&) {
            if (auto self = weak.get()) self->checkIdentity();
        });
        validityTimer_.Start();
        if (preferenceFailed_) {
            profileBusy_ = false;
            render();
        } else {
            updateProfile(Change::open);
        }
    }

    void MainWindow::profileLoaded()
    {
#ifdef TD_HOST_SMOKE
        DispatcherQueue().TryEnqueue([self = get_strong()] { HostSmoke::run(*self); });
#endif
    }

    void MainWindow::restore()
    {
        if (exiting_) return;
        AppWindow().Show();
        if (IsIconic(hwnd_)) ShowWindow(hwnd_, SW_RESTORE);
        Activate();
        SetForegroundWindow(hwnd_);
        refreshStartup();
    }

    void MainWindow::observeSession()
    {
        LPWSTR buffer{};
        DWORD bytes{};
        bool unlocked = false;
        if (watching_ && WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE,
                WTS_CURRENT_SESSION, WTSSessionInfoEx, &buffer, &bytes)) {
            auto info = reinterpret_cast<WTSINFOEXW const*>(buffer);
            if (bytes >= sizeof(WTSINFOEXW) && info->Level == 1) {
                auto const& session = info->Data.WTSInfoExLevel1;
                unlocked = session.SessionState == WTSActive &&
                    session.SessionFlags == WTS_SESSIONSTATE_UNLOCK;
            }
            WTSFreeMemory(buffer);
        }
        host_->apply(unlocked ? Command::unlock : Command::lock);
    }

    void MainWindow::installTray()
    {
        auto data = trayData(hwnd_);
        data.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP;
        data.hIcon = icon_ ? icon_ : LoadIconW(nullptr, IDI_APPLICATION);
        data.uCallbackMessage = trayMessage;
        wcscpy_s(data.szTip, L"TouchDroid | Simulation");
        trayInstalled_ = Shell_NotifyIconW(NIM_ADD, &data) || Shell_NotifyIconW(NIM_MODIFY, &data);
        if (trayInstalled_) {
            data.uVersion = NOTIFYICON_VERSION_4;
            Shell_NotifyIconW(NIM_SETVERSION, &data);
        }
    }

    void MainWindow::trayMenu()
    {
        auto menu = CreatePopupMenu();
        if (!menu) return;
        AppendMenuW(menu, MF_STRING, 1, L"Open TouchDroid");
        AppendMenuW(menu, MF_STRING, 2, host_->snapshot().paused ? L"Resume server" : L"Pause server");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, 3, L"Exit TouchDroid");
        POINT point{};
        GetCursorPos(&point);
        SetForegroundWindow(hwnd_);
        auto action = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
            point.x, point.y, 0, hwnd_, nullptr);
        DestroyMenu(menu);
        PostMessageW(hwnd_, WM_NULL, 0, 0);
        trayAction(action);
    }

    void MainWindow::trayAction(UINT action)
    {
        if (exiting_) return;
        if (action == 1) restore();
        if (action == 2) togglePause();
        if (action == 3) quit();
    }

    LRESULT CALLBACK MainWindow::subclass(HWND window, UINT message, WPARAM w, LPARAM l,
                                         UINT_PTR id, DWORD_PTR ref)
    {
        auto& self = *reinterpret_cast<MainWindow*>(ref);
        if (message == WM_NCDESTROY) {
            RemoveWindowSubclass(window, subclass, id);
        } else if (!self.exiting_) {
            if (message == WM_GETMINMAXINFO) {
                auto result = DefSubclassProc(window, message, w, l);
                auto limits = reinterpret_cast<MINMAXINFO*>(l);
                auto dpi = static_cast<int>(GetDpiForWindow(window));
                limits->ptMinTrackSize = { MulDiv(560, dpi, 96), MulDiv(460, dpi, 96) };
                return result;
            }
            if (message == WM_CLOSE && self.toTray_ && self.trayInstalled_) {
                self.AppWindow().Hide();
                return 0;
            }
            if (message == WM_POWERBROADCAST) {
                if (w == PBT_APMSUSPEND) {
                    self.suspended_ = true;
                    self.refreshNetwork();
                } else if (w == PBT_APMRESUMEAUTOMATIC || w == PBT_APMRESUMESUSPEND) {
                    self.suspended_ = false;
                    self.observeSession();
                    self.refreshNetwork();
                }
            }
            if (message == WM_WTSSESSION_CHANGE) {
                switch (w) {
                case WTS_SESSION_LOCK:
                case WTS_SESSION_LOGOFF:
                case WTS_CONSOLE_DISCONNECT:
                case WTS_REMOTE_DISCONNECT:
                    self.apply(Command::lock);
                    break;
                case WTS_SESSION_UNLOCK:
                case WTS_CONSOLE_CONNECT:
                case WTS_REMOTE_CONNECT:
                case WTS_SESSION_LOGON:
                    self.observeSession();
                    self.render();
                    break;
                }
            }
            if (message == self.taskbarCreated_ && message != 0) {
                self.installTray();
                if (!self.trayInstalled_ && !IsWindowVisible(window)) self.restore();
                self.render();
            }
            if (message == trayMessage) {
                switch (LOWORD(l)) {
                case NIN_SELECT: case NIN_KEYSELECT: case WM_LBUTTONUP: self.restore(); break;
                case WM_CONTEXTMENU: case WM_RBUTTONUP: self.trayMenu(); break;
                }
                return 0;
            }
        }
        return DefSubclassProc(window, message, w, l);
    }

    void MainWindow::shutdown()
    {
        if (exiting_) return;
        exiting_ = true;
        if (validityTimer_) validityTimer_.Stop();
        host_->stop();
        stopNetwork();
        if (watching_) WTSUnRegisterSessionNotification(hwnd_);
        if (trayInstalled_) {
            auto data = trayData(hwnd_);
            Shell_NotifyIconW(NIM_DELETE, &data);
            trayInstalled_ = false;
        }
        RemoveWindowSubclass(hwnd_, subclass, 1);
        if (icon_) {
            SendMessageW(hwnd_, WM_SETICON, ICON_SMALL, 0);
            DestroyIcon(icon_);
        }
    }

    void MainWindow::quit()
    {
        shutdown();
        Close();
    }

    void MainWindow::bindActions()
    {
        auto weak = get_weak();
        Closed([weak](auto&&, auto&&) {
            if (auto self = weak.get()) self->shutdown();
        });
        Activated([weak](auto&&, WindowActivatedEventArgs const& args) {
            if (auto self = weak.get(); self && args.WindowActivationState() != WindowActivationState::Deactivated)
                self->refreshStartup();
        });

        auto click = [weak](Controls::Button button, auto handler) {
            button.Click([weak, handler](auto&&, auto&&) {
                if (auto self = weak.get(); self && !self->exiting_) handler(*self);
            });
        };
        click(HomeNav(), [](auto& w) { w.navigate(Page::home); });
        click(DevicesNav(), [](auto& w) { w.navigate(Page::devices); });
        click(Manage(), [](auto& w) { w.navigate(Page::devices); });
        click(Permissions(), [](auto& w) { w.navigate(Page::devices); });
        click(InputNav(), [](auto& w) { w.navigate(Page::input); });
        click(SettingsNav(), [](auto& w) { w.navigate(Page::settings); });
        click(CopyIP(), [](auto& w) { w.copyAddress(); });
        click(Pause(), [](auto& w) { w.togglePause(); });
        click(SessionAction(), [](auto& w) {
            if (!w.simulation_ && w.session_.occupied()) {
                if (w.listener_) w.listener_->disconnect_session(session::close_normal);
                w.render();
                return;
            }
            auto s = w.host_->snapshot();
            if (s.controller != Controller::none) w.apply(Command::disconnect);
            else if (w.simulation_ && s.can_admit()) w.apply(Command::connect_sample);
            else w.navigate(Page::settings);
        });
        click(Pair(), [](auto& w) {
            if (!w.simulation_) w.toggleLivePairing();
            else w.apply(w.host_->snapshot().pairing_seconds ? Command::close_pairing : Command::open_pairing);
        });
        click(Forget(), [](auto& w) {
            if (w.PeerChoice().SelectedIndex() > 0) w.updateProfile(Change::forget);
            else if (w.simulation_) w.apply(Command::forget);
        });
        click(RestoreSample(), [](auto& w) { w.apply(Command::restore_sample); });
        click(Renew(), [](auto& w) { w.updateProfile(Change::renew); });
        PeerChoice().SelectionChanged([weak](auto&&, auto&&) {
            if (auto self = weak.get(); self && !self->rendering_) self->render();
        });
        click(Stall(), [](auto& w) {
            w.apply(Command::stall_sample);
            w.navigate(Page::home);
        });
        click(Quit(), [](auto& w) { w.quit(); });

        auto toggle = [weak](Controls::ToggleSwitch control, auto handler) {
            control.Toggled([weak, handler](IInspectable const& sender, auto&&) {
                if (auto self = weak.get(); self && !self->rendering_ && !self->exiting_)
                    handler(*self, sender.as<Controls::ToggleSwitch>().IsOn());
            });
        };
        toggle(Startup(), [](auto& w, bool) { w.refreshStartup(true); });
        toggle(Tray(), [](auto& w, bool) { w.toggleTray(); });
        auto smooth = [](auto& w, bool enabled) { w.toggleSmooth(enabled); };
        toggle(Smooth(), smooth);
        toggle(InputSmooth(), smooth);
        bindNetwork();
        constexpr wchar_t const* labels[] = { L"Pointer and scrolling", L"Mouse buttons",
            L"Keyboard and text", L"Named shortcuts", L"Media", L"Read desktop clipboard",
            L"Write desktop clipboard" };
        for (unsigned i = 0; i < grants_.size(); ++i) {
            auto& box = grants_[i];
            box.Content(box_value(labels[i]));
            box.Click([weak, i](auto&&, auto&&) {
                if (auto self = weak.get(); self && !self->exiting_) {
                    self->changeGrants(i);
                }
            });
            Grants().Children().Append(box);
        }
    }

    void MainWindow::apply(Command command)
    {
        checkIdentity();
        host_->apply(command);
        if (command == Command::pause || command == Command::resume)
            saveSetting(L"Paused", command == Command::pause);
        if (command == Command::forget || command == Command::restore_sample)
            rememberSample();
        render();
    }

    void MainWindow::togglePause()
    {
        apply(host_->snapshot().paused ? Command::resume : Command::pause);
    }

    void MainWindow::toggleTray()
    {
        toTray_ = Tray().IsOn();
        saveSetting(L"CloseToTray", toTray_);
        render();
    }

    void MainWindow::toggleSmooth(bool enabled)
    {
        smoothing_ = enabled;
        if (listener_) listener_->set_smoothing(enabled);
        saveSetting(L"CursorSmoothing", enabled);
        render();
    }

    fire_and_forget MainWindow::refreshStartup(bool change)
    {
        if (startupBusy_ || exiting_) co_return;
        auto lifetime = get_strong();
        using namespace Windows::ApplicationModel;
        startupBusy_ = true;
        const bool enable = Startup().IsOn();
        Startup().IsEnabled(false);
        try {
            auto task = co_await StartupTask::GetAsync(L"TouchDroidStartup");
            if (exiting_) co_return;
            if (change) {
                if (enable && task.State() == StartupTaskState::Disabled)
                    co_await task.RequestEnableAsync();
                else if (!enable && task.State() == StartupTaskState::Enabled)
                    task.Disable();
            }
            startupState_ = static_cast<int>(task.State());
        } catch (hresult_error const&) {
            startupState_ = -1;
        }
        startupBusy_ = false;
        if (!exiting_) render();
    }

    void MainWindow::copyAddress()
    {
        auto address = displayedAddress();
        if (address.empty()) return;
        using namespace Windows::ApplicationModel::DataTransfer;
        try {
            Clipboard::SetContent(addressData(address));
            CopyText().Text(L"Copied");
        } catch (hresult_error const&) {
            CopyText().Text(L"Retry copy");
        }
    }

    void MainWindow::navigate(Page page)
    {
        page_ = page;
        bool home = page == Page::home;
        bool settings = page == Page::settings;
        HomeHighlight().Visibility(visible(home));
        DevicesHighlight().Visibility(visible(page == Page::devices));
        InputHighlight().Visibility(visible(page == Page::input));
        SettingsHighlight().Visibility(visible(settings));
        Actions().Visibility(visible(home));
        Hero().Visibility(visible(home));
        Columns().Visibility(visible(home || settings));
        LeftCol().Width(settings ? GridLength{ 0 } : GridLength{ 1, GridUnitType::Star });
        Columns().ColumnSpacing(settings ? 0 : 22);
        Columns().RowSpacing(settings ? 0 : 12);
        Quick().Visibility(visible(home));
        DevicesPage().Visibility(visible(page == Page::devices));
        InputPage().Visibility(visible(page == Page::input));
        Config().Visibility(visible(settings));
        Scroll().ScrollToVerticalOffset(0);
        render();
    }

    void MainWindow::render()
    {
        if (exiting_ || rendering_) return;
        rendering_ = true;
        syncNetwork();
        const auto s = host_->snapshot();
        bool liveActive = !simulation_ && session_.occupied();
        bool liveStalled = !simulation_ && session_.state == SessionState::unresponsive;
        bool active = simulation_ ? (s.controller != Controller::none) : liveActive;
        bool stalled = simulation_ ? (s.controller == Controller::unresponsive) : liveStalled;
        auto state = !s.profile_ready ? L"Unavailable" : s.locked ? L"Locked" : s.paused ? L"Paused" :
            s.network == Network::unavailable ? L"Unavailable" :
            s.network == Network::failed ? L"Error" :
            stalled ? L"Unresponsive" : active ? L"Connected" : L"Listening";
        auto reason = networkReason();
        MachineStatus().Text(s.listening() ? hstring(state) + L"  \u00b7  " + displayedAddress() : hstring(state));
        switch (page_) {
        case Page::home:
            PageName().Text(L"Overview");
            Subtitle().Text(reason);
            break;
        case Page::devices:
            PageName().Text(L"Paired devices");
            Subtitle().Text(peers_.empty() ? L"No trusted devices. The sample is separate." : L"Select a device to edit its permissions.");
            break;
        case Page::input:
            PageName().Text(L"Input & gestures");
            Subtitle().Text(L"Preview how your phone controls this PC.");
            break;
        case Page::settings:
            PageName().Text(L"Settings");
            Subtitle().Text(reason);
            break;
        }
        CopyIP().IsEnabled(!displayedAddress().empty());
        CopyText().Text(L"Copy IP");
        PauseText().Text(s.paused ? L"Resume server" : L"Pause server");
        PauseIcon().Glyph(s.paused ? L"\uE768" : L"\uE769");
        StateLabel().Text(active && !stalled ? L"Connected client" : state);
        if (liveActive) {
            HeroTitle().Text(to_hstring(session_.peer_label));
            hstring latency = session_.rtt_ms.has_value()
                ? to_hstring(*session_.rtt_ms) + L" ms"
                : hstring(L"Latency unavailable");
            hstring detail = to_hstring(session_.peer_address) + L"  \u00b7  " + latency;
            if (liveStalled) detail = L"No replies. Input suspended.  \u00b7  " + detail;
            HeroDetail().Text(detail);
        } else {
            HeroTitle().Text(active ? L"Pixel 9 Pro" : s.listening() ? (simulation_ ? L"Ready to connect" : L"Listening for devices") :
                !s.profile_ready ? L"Desktop identity" : s.locked ? L"Session unavailable" : s.paused ? L"Server paused" : L"Server offline");
            HeroDetail().Text(stalled ? L"No replies. Input suspended." :
                active ? L"192.0.2.42  \u00b7  Latency unavailable" :
                !simulation_ && s.listening() ? L"Ready for a paired phone on this network." :
                s.can_admit() ? L"Try the sample phone without sending input." :
                s.listening() ? L"Sample forgotten. Restore it in Settings." : reason);
        }
        SessionAction().Content(box_value(active ? L"Disconnect" :
            simulation_ && s.can_admit() ? L"Connect sample" : L"Settings"));
        Pair().IsEnabled(s.listening());
        Pair().Content(box_value(s.pairing_seconds ? L"Close" : L"Open"));
        if (s.pairing_seconds) {
            wchar_t countdown[40]{};
            swprintf_s(countdown, L"Preview only  \u00b7  %d:%02d left", s.pairing_seconds / 60, s.pairing_seconds % 60);
            PairDetail().Text(countdown);
        } else {
            PairDetail().Text(s.listening() ? L"Closed" : L"Unavailable");
        }

        unsigned count = 0;
        for (unsigned i = 0; i < grants_.size(); ++i) {
            bool allowed = (s.grants & (1u << i)) != 0;
            if (allowed) ++count;
        }
        GrantSummary().Text(s.paired ? L"Pixel 9 Pro  \u00b7  " + to_hstring(count) + L" of 7 allowed" :
            hstring(L"No paired phones"));
        ClipboardSummary().Text(!s.paired ? L"Restore the sample in Settings." :
            (s.grants & 96) == 96 ? L"Clipboard read and write allowed" :
            (s.grants & 32) ? L"Clipboard read only" : (s.grants & 64) ? L"Clipboard write only" :
            L"Direct clipboard access is off");
        if (!simulation_) {
            if (liveActive) {
                unsigned eff = 0;
                for (unsigned i = 0; i < 7; ++i) if (session_.grants & (1u << i)) ++eff;
                GrantSummary().Text(eff == 0
                    ? to_hstring(session_.peer_label) + L"  \u00b7  No permissions"
                    : to_hstring(session_.peer_label) + L"  \u00b7  " + to_hstring(eff) + L" of 7 allowed");
                ClipboardSummary().Text((session_.grants & 96) == 96 ? L"Clipboard read and write allowed" :
                    (session_.grants & 32) ? L"Clipboard read only" :
                    (session_.grants & 64) ? L"Clipboard write only" :
                    L"Direct clipboard access is off");
            } else {
                GrantSummary().Text(peers_.empty() ? hstring(L"No trusted devices") :
                    to_hstring(peers_.size()) + L" trusted device(s)");
                ClipboardSummary().Text(L"Review permissions for each saved phone.");
            }
        }
        Manage().IsEnabled((simulation_ && s.paired) || !peers_.empty());
        renderProfile(s);
        renderNetwork();
        Stall().IsEnabled(simulation_ && active && !stalled);
        auto startup = startup_view(startupState_);
        Startup().IsEnabled(!startupBusy_ && startup.editable);
        Startup().IsOn(startup.enabled);
        StartupDetail().Text(startupBusy_ ? L"Checking Windows settings" : startup.detail);
        Tray().IsEnabled(trayInstalled_);
        Tray().IsOn(toTray_ && trayInstalled_);
        TrayDetail().Text(!trayInstalled_ ? L"Tray unavailable. Closing exits." :
            toTray_ ? L"Keep running when the window closes" : L"Closing the window exits TouchDroid");
        Smooth().IsOn(smoothing_);
        InputSmooth().IsOn(smoothing_);
        rendering_ = false;
    }
}
