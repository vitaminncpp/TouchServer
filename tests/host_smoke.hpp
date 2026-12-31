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
            MainWindow::Profile::Id phone{42}, other{43};
            if (!restart) {
                check(window.profile_ && window.profile_->ready() && window.profile_->peers().empty(),
                    "new desktop identity has no trusted phones");
                check(window.toTray_ && !window.smoothing_ && !host.snapshot().paused &&
                    !host.snapshot().pairing_seconds, "new profile preferences");
                check(window.profile_ && window.profile_->save(phone, {"Synthetic tablet", 17}) &&
                    window.profile_->save(other, {"Synthetic tablet", 3}),
                    "save two offline records with identical labels");
                auto preview = addressData(window.displayedAddress());
                auto copied = co_await preview.GetView().GetTextAsync();
                check(copied == L"192.0.2.24" && std::wstring_view(window.Subtitle().Text()).find(std::wstring_view(copied)) != std::wstring_view::npos,
                    "Copy IP data matches the displayed preview without writing the clipboard");
                window.prefer6_ = true;
                window.render();
                auto ipv6 = addressData(window.displayedAddress());
                check((co_await ipv6.GetView().GetTextAsync()) == L"2001:db8::24" &&
                    std::wstring_view(window.Subtitle().Text()).find(L"2001:db8::24") != std::wstring_view::npos,
                    "Copy IP follows IPv6 selection without touching the system clipboard");
                SendMessageW(handle, WM_POWERBROADCAST, PBT_APMSUSPEND, 0);
                check(window.suspended_ && !window.CopyIP().IsEnabled() && !host.snapshot().listening(),
                    "suspend clears the endpoint");
                SendMessageW(handle, WM_POWERBROADCAST, PBT_APMRESUMEAUTOMATIC, 0);
                check(!window.suspended_ && host.snapshot().can_admit(), "resume without a controller");
                check(window.smoke_ && !window.listener_ && !window.clipboardWorker_, "isolated host fixture");
                auto& session = window.session_;
                session.state = SessionState::connected;
                session.peer_label = "Synthetic tablet";
                session.peer_address = "2001:db8::25";
                constexpr wchar_t const* summaries[] = { L"Direct clipboard access is off",
                    L"Direct clipboard read only", L"Direct clipboard write only",
                    L"Direct clipboard read and write allowed" };
                bool matrix = true;
                for (unsigned i = 0; i < 4; ++i) {
                    session.grants = 31u | (i << 5);
                    window.render();
                    matrix &= window.ClipboardSummary().Text() == summaries[i];
                }
                check(matrix && std::wstring_view(window.HeroDetail().Text()).find(L"Latency unavailable") !=
                    std::wstring_view::npos, "effective clipboard grants and unmeasured latency");
                session.state = SessionState::unresponsive;
                window.render();
                check(window.StateLabel().Text() == L"Unresponsive" && window.HeroTitle().Text() == L"Synthetic tablet",
                    "stalled session retains identity");
                session = {};
                window.render();
                check(window.HeroTitle().Text() == L"Listening for devices", "session details cleared");
                using namespace touchdroid::windows;
                window.pairing_.phase = PairingPhase::open;
                window.pairing_.pin = "001234";
                window.render();
                check(window.PinCode().Text() == L"001 234", "pairing preserves leading zeros");
                window.pairing_ = {};
                window.pairing_.phase = PairingPhase::pending_approval;
                window.pairing_.pending = PendingPeer{1, phone, "Synthetic tablet", {}, 45};
                window.navigate(MainWindow::Page::settings);
                check(window.ReviewRequest().Visibility() == Visibility::Visible && window.PinCode().Text().empty()
                    && !window.QrImage().Source() && !window.approvalGrants_[5].IsChecked().Value()
                    && !window.approvalGrants_[6].IsChecked().Value(), "request is discoverable and clipboard defaults off");
                window.navigate(MainWindow::Page::home);
                window.pairing_.pending = PendingPeer{2, other, "Synthetic tablet", 64u, 30};
                window.render();
                check(window.lastApprovalAttempt_ == 2 && window.approvalGrants_[6].IsChecked().Value() &&
                    !window.approvalGrants_[0].IsChecked().Value(), "new attempt resets grant choices");
                window.pairing_ = {};
                window.render();
                check(window.ApprovalPanel().Visibility() == Visibility::Collapsed &&
                    window.ApprovalFingerprint().Text().empty(), "dismissal clears approval details");
                values.Insert(L"PreviewMask", box_value(-1));
                window.togglePause();
                window.toggleSmooth(true);
                window.Tray().IsOn(false);
                values.Insert(L"SmokeRestart", box_value(true));
                fclose(log);
                window.quit();
                co_return;
            }
            check(window.profile_ && window.profile_->ready() && window.peers_.count(phone) &&
                window.peers_.at(phone).grants == 17 && window.PeerChoice().Items().Size() == 3,
                "restart loads protected records separately from preview");
            check(!window.toTray_ && window.smoothing_ && host.snapshot().paused &&
                host.snapshot().grants == 31 && window.InputSmooth().IsOn() && window.Smooth().IsOn(),
                "restart restores pause tray and smoothing and ignores legacy preview settings");
            window.togglePause();
            check(window.watching_ && host.snapshot().can_admit(), "WTS registered and initially unlocked");
            check(window.trayInstalled_ && iconPresent(), "Explorer has the tray icon");
            window.Content().as<FrameworkElement>().RequestedTheme(ElementTheme::Light);
            window.navigate(MainWindow::Page::devices);
            window.PeerChoice().SelectedIndex(2);
            window.refreshPeers(window.selectedPeer());
            check(window.selectedPeer() == other, "duplicate label selection follows fingerprint");
            window.PeerChoice().SelectedIndex(1);
            window.editGate_.attach(CreateEventW(nullptr, TRUE, FALSE, nullptr));
            window.changeGrants(6);
            window.changeGrants(5);
            window.DispatcherQueue().TryEnqueue([self = window.get_strong()] {
                if (self->profileBusy_ && !self->Forget().IsEnabled()) SetEvent(self->editGate_.get());
            });
            for (int i = 0; i < 200 && window.profileBusy_; ++i) {
                co_await std::chrono::milliseconds(25);
                co_await ui;
            }
            if (window.exiting_) { fclose(log); co_return; }
            check(WaitForSingleObject(window.editGate_.get(), 0) == WAIT_OBJECT_0,
                "dispatcher runs while an edit is pending and duplicate submissions are disabled");
            check(!window.profileBusy_ && window.peers_.count(phone) &&
                window.peers_.at(phone).grants == 81 && window.peers_.at(other).grants == 3,
                "offline grant edit targets selected saved pin");
            window.updateProfile(MainWindow::Change::forget);
            for (int i = 0; i < 200 && window.profileBusy_; ++i) {
                co_await std::chrono::milliseconds(25);
                co_await ui;
            }
            if (window.exiting_) { fclose(log); co_return; }
            check(!window.profileBusy_ && !window.profileFailed_ && window.peers_.size() == 1 &&
                window.PeerChoice().Items().Size() == 2 && window.peers_.count(other) && !window.selectedPeer(),
                "offline forget preserves the other record");
            window.navigate(MainWindow::Page::input);
            check(window.InputSmooth().Focus(FocusState::Programmatic), "input page accepts keyboard focus");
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
