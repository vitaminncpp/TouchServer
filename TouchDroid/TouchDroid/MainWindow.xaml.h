#pragma once

#include "MainWindow.g.h"
#include <touchdroid/host.hpp>
#include <touchdroid/profile.hpp>
#include <touchdroid/network.hpp>
#include <winrt/Windows.ApplicationModel.h>
#include <array>
#include <memory>

namespace winrt::TouchDroid::implementation
{
    struct MainWindow : MainWindowT<MainWindow>
    {
        void start();
        void restore();

    private:
        enum class Page { home, devices, input, settings };
        using Command = touchdroid::receiver::Command;
        void navigate(Page page);
        void render();
        void apply(Command command);
        void togglePause();
        void toggleTray();
        void toggleSmooth(bool enabled);
        void bindActions();
        using Profile = touchdroid::windows::Profile;
        enum class Change { open, renew, edit, forget };
        winrt::fire_and_forget updateProfile(Change change, unsigned grants = 0);
        void profileLoaded();
        void refreshPeers(int selected);
        void renderProfile(touchdroid::receiver::Snapshot const& state);
        void changeGrants(unsigned bit);
        void rememberSample();
        void saveSetting(wchar_t const* key, bool value);
        void checkIdentity();
        void bindNetwork();
        void refreshNetwork();
        void syncNetwork();
        void rememberInputHealth(touchdroid::windows::InputHealth const& health);
        void retireListener(bool paused);
        void renderNetwork();
        void renderPairing();
        void toggleLivePairing();
        void decidePairing(bool approve);
        hstring networkReason() const;
        hstring displayedAddress() const;
        void stopNetwork();
        std::shared_ptr<touchdroid::receiver::ClipboardWorker> clipboardWorker_;
        std::unique_ptr<touchdroid::windows::Listener> listener_;
        touchdroid::windows::Link link_;
        touchdroid::windows::PairingView pairing_;
        touchdroid::receiver::SessionView session_;
        touchdroid::windows::InputHealth inputHealth_{};
        std::array<Microsoft::UI::Xaml::Controls::CheckBox, 7> approvalGrants_;
        std::uint64_t lastApprovalAttempt_{};
        std::string lastQrUri_;
        winrt::event_token networkChanged_{};
        bool suspended_{};
        bool simulation_{};
        bool prefer6_{};
        bool peerStorageError_{};
        void observeSession();
        void installTray();
        friend struct HostSmoke;
        void trayMenu();
        void trayAction(UINT action);
        void shutdown();
        void quit();
        void copyAddress();
        winrt::fire_and_forget refreshStartup(bool change = false);
        static LRESULT CALLBACK subclass(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);

        std::unique_ptr<touchdroid::receiver::Host> host_;
        std::array<Microsoft::UI::Xaml::Controls::CheckBox, 7> grants_;
        std::shared_ptr<Profile> profile_;
        Profile::Records peers_;
        std::wstring keyName_;
        bool profileBusy_{true};
        bool profileFailed_{};
        bool preferenceFailed_{};
        Microsoft::UI::Dispatching::DispatcherQueueTimer validityTimer_{nullptr};
        Page page_{Page::home};
        HWND hwnd_{};
        UINT taskbarCreated_{};
        HICON icon_{};
        bool trayInstalled_{};
        bool watching_{};
        bool toTray_{true};
        bool smoothing_{};
        bool rendering_{};
        bool exiting_{};
        bool startupBusy_{};
        int startupState_{-1};
    };
}

namespace winrt::TouchDroid::factory_implementation
{
    struct MainWindow : MainWindowT<MainWindow, implementation::MainWindow> {};
}
