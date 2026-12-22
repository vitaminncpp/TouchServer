#pragma once

#include "MainWindow.g.h"
#include <touchdroid/host.hpp>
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
