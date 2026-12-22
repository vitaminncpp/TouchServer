#include "pch.h"
#include "App.xaml.h"
#include "MainWindow.xaml.h"
#include <winrt/Microsoft.Windows.AppLifecycle.h>

using namespace winrt;
using namespace Microsoft::UI::Xaml;
using Microsoft::Windows::AppLifecycle::AppInstance;

namespace {
    fire_and_forget redirect(AppInstance owner, Microsoft::Windows::AppLifecycle::AppActivationArguments args)
    {
        // Keep the STA pumping during activation. Never start a second receiver
        // if the owner is in the middle of shutting down.
        try {
            AllowSetForegroundWindow(owner.ProcessId());
            co_await owner.RedirectActivationToAsync(args);
        } catch (hresult_error const&) {
            OutputDebugStringW(L"TouchDroid: activation redirection failed.\n");
        }
        Application::Current().Exit();
    }
}

namespace winrt::TouchDroid::implementation
{
    App::App() = default;

    void App::OnLaunched(LaunchActivatedEventArgs const&)
    {
        auto current = AppInstance::GetCurrent();
        auto queue = Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        current.Activated([weak = get_weak(), queue](auto&&, auto&&) {
            queue.TryEnqueue([weak] {
                if (auto app = weak.get(); app && app->window)
                    get_self<MainWindow>(app->window.as<TouchDroid::MainWindow>())->restore();
            });
        });

        auto owner = AppInstance::FindOrRegisterForKey(L"TouchDroid.Receiver");
        if (!owner.IsCurrent()) {
            redirect(owner, current.GetActivatedEventArgs());
            return;
        }

        auto main = make_self<MainWindow>();
        window = main.as<Microsoft::UI::Xaml::Window>();
        main->start();
    }
}
