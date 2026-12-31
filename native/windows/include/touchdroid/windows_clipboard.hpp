#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <touchdroid/clipboard_worker.hpp>

namespace touchdroid::windows {
// Tests can supply synthetic handles without opening the system clipboard.
struct WindowsClipboardOs {
    std::function<HWND()> create;
    std::function<void(HWND)> destroy;
    std::function<bool(HWND)> open;
    std::function<void()> close;
    std::function<bool()> empty;
    std::function<bool()> available;
    std::function<HGLOBAL()> get;
    std::function<UINT()> marker;
    std::function<bool(UINT, HGLOBAL)> publish;
    std::function<void()> backoff;
    std::function<bool()> interactive;
};
WindowsClipboardOs real_clipboard_os();

class WindowsClipboardBackend final : public receiver::ClipboardBackend {
public:
    explicit WindowsClipboardBackend(WindowsClipboardOs os);
    ~WindowsClipboardBackend() override;
    receiver::ClipboardResult read(receiver::ClipboardGate const& allowed) override;
    receiver::ClipboardStatus write(std::string_view text, receiver::ClipboardGate const& allowed) override;
private:
    bool open(receiver::ClipboardGate const& allowed);
    WindowsClipboardOs os_;
    HWND owner_{};
};
} // namespace touchdroid::windows
