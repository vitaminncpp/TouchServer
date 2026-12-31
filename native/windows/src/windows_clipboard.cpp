#include <touchdroid/windows_clipboard.hpp>
#include <touchdroid/windows_input.hpp>
#include <algorithm>
#include <cwchar>
#include <utility>

namespace touchdroid::windows {
using namespace receiver;
using namespace std::chrono_literals;
namespace {
using Status = ClipboardStatus;
struct Close {
    WindowsClipboardOs& os;
    ~Close() { os.close(); }
};
struct Locked {
    HGLOBAL handle;
    void* data{GlobalLock(handle)};
    ~Locked() { if (data) GlobalUnlock(handle); }
};
struct Owned {
    HGLOBAL handle;
    explicit Owned(SIZE_T bytes) : handle(GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes)) {}
    ~Owned() {
        if (!handle) return;
        {
            Locked lock{handle};
            if (lock.data) SecureZeroMemory(lock.data, GlobalSize(handle));
        }
        GlobalFree(handle);
    }
    bool publish(WindowsClipboardOs& os, UINT format) {
        if (!os.publish(format, handle)) return false;
        handle = nullptr; // Windows now owns this allocation.
        return true;
    }
};
}

WindowsClipboardOs real_clipboard_os() {
    return {
        [] { return CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE,
                                    nullptr, GetModuleHandleW(nullptr), nullptr); },
        [](HWND hwnd) { DestroyWindow(hwnd); },
        [](HWND hwnd) { return OpenClipboard(hwnd) != FALSE; },
        [] { CloseClipboard(); },
        [] { return EmptyClipboard() != FALSE; },
        [] { return IsClipboardFormatAvailable(CF_UNICODETEXT) != FALSE; },
        [] { return static_cast<HGLOBAL>(GetClipboardData(CF_UNICODETEXT)); },
        [] { return RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing"); },
        [](UINT format, HGLOBAL memory) { return SetClipboardData(format, memory) != nullptr; },
        [] { std::this_thread::sleep_for(10ms); },
        is_interactive_desktop_unlocked
    };
}

WindowsClipboardBackend::WindowsClipboardBackend(WindowsClipboardOs os)
    : os_(std::move(os)), owner_(os_.create()) {}

WindowsClipboardBackend::~WindowsClipboardBackend() {
    if (owner_) os_.destroy(owner_);
}

bool WindowsClipboardBackend::open(ClipboardGate const& allowed) {
    auto until = ClipboardClock::now() + 250ms;
    for (int i = 0; i < 25 && ClipboardClock::now() < until; ++i) {
        if (!allowed()) break;
        if (os_.open(owner_)) return true;
        os_.backoff();
    }
    return false;
}

ClipboardResult WindowsClipboardBackend::read(ClipboardGate const& allowed) {
    if (!owner_) return {};
    if (!open(allowed)) return {Status::unavailable, {}};
    Close close{os_};
    if (!os_.interactive() || !allowed()) return {};
    if (!os_.available()) return {Status::unavailable, {}};
    if (!allowed()) return {};
    auto handle = os_.get();
    if (!handle || !allowed()) return {};
    auto bytes = GlobalSize(handle);
    if (bytes < sizeof(wchar_t) || bytes % sizeof(wchar_t)) return {};
    Locked lock{handle};
    if (!lock.data) return {};
    auto src = static_cast<wchar_t const*>(lock.data);
    auto limit = (std::min)(bytes / sizeof(wchar_t), max_clipboard_bytes + 1);
    auto end = std::wmemchr(src, L'\0', limit);
    if (!end) return {limit > max_clipboard_bytes ? Status::too_large : Status::failed, {}};
    if (end == src) return {Status::success, {}};
    auto length = static_cast<int>(end - src);
    int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, src, length, nullptr, 0, nullptr, nullptr);
    if (size <= 0) return {};
    if (static_cast<std::size_t>(size) > max_clipboard_bytes) return {Status::too_large, {}};
    ClipboardResult result{Status::success, std::string(size, '\0')};
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, src, length, result.text.data(),
                            size, nullptr, nullptr) != size || !allowed()) return {};
    return result;
}

ClipboardStatus WindowsClipboardBackend::write(std::string_view text, ClipboardGate const& allowed) {
    if (!owner_ || text.size() > max_clipboard_bytes || text.find('\0') != text.npos)
        return Status::failed;
    if (text.empty()) {
        if (!open(allowed)) return Status::unavailable;
        Close close{os_};
        return os_.interactive() && allowed() && os_.empty() ? Status::success : Status::failed;
    }
    int length = static_cast<int>(text.size());
    int units = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), length, nullptr, 0);
    if (!units) return Status::failed;
    auto format = os_.marker();
    if (!format) return Status::failed;
    Owned marker(sizeof(DWORD)), data((units + 1) * sizeof(wchar_t));
    if (!marker.handle || !data.handle) return Status::failed;
    {
        Locked lock{data.handle};
        if (!lock.data || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                length, static_cast<wchar_t*>(lock.data), units) != units) return Status::failed;
    }
    if (!open(allowed)) return Status::unavailable;
    Close close{os_};
    if (!os_.interactive() || !allowed() || !os_.empty()) return Status::failed;
    if (!allowed() || !marker.publish(os_, format)) return Status::failed;
    if (!allowed() || !data.publish(os_, CF_UNICODETEXT)) return Status::failed;
    return Status::success;
}
} // namespace touchdroid::windows
