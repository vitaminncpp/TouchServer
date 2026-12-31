#include <touchdroid/windows_clipboard.hpp>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <future>
#include <stdexcept>
#include <vector>

using namespace touchdroid::receiver;
using namespace touchdroid::windows;
using namespace std::chrono_literals;
namespace {
using S = ClipboardStatus;
#define CHECK(x) do { if (!(x)) throw std::runtime_error(#x); } while (false)
const ClipboardGate yes = [] { return true; };

struct Fake {
    HGLOBAL text{}, marker{}, rejected{};
    unsigned opens{}, waits{}, clears{}, closes{}, published{}, contention{};
    bool fail_registration{}, fail_marker{}, fail_text{}, interactive{true};
    WindowsClipboardOs os() {
        return {
            [] { return HWND_MESSAGE; }, [](HWND) {},
            [&](HWND w) { CHECK(w == HWND_MESSAGE); return ++opens > contention; },
            [&] { ++closes; }, [&] { ++clears; clear(); return true; },
            [&] { return text != nullptr; }, [&] { return text; },
            [&] { return fail_registration ? 0u : 0xc000u; },
            [&](UINT f, HGLOBAL h) {
                ++published;
                if (f == CF_UNICODETEXT) {
                    CHECK(marker && !text);
                    if (!fail_text) { text = h; return true; }
                } else {
                    CHECK(f == 0xc000 && !marker && !text);
                    if (!fail_marker) { marker = h; return true; }
                }
                rejected = h;
                return false;
            },
            [&] { ++waits; }, [&] { return interactive; }
        };
    }
    void clear() {
        if (text) GlobalFree(text);
        if (marker) GlobalFree(marker);
        text = marker = nullptr;
    }
    void seed(std::wstring const& value) {
        clear();
        auto bytes = value.size() * sizeof(wchar_t);
        text = GlobalAlloc(GMEM_MOVEABLE, bytes);
        CHECK(text);
        auto data = GlobalLock(text);
        CHECK(data);
        std::memset(data, 1, GlobalSize(text));
        std::memcpy(data, value.data(), bytes);
        GlobalUnlock(text);
    }
    ~Fake() { clear(); }
};

void utf8() {
    Fake fake;
    WindowsClipboardBackend backend(fake.os());
    std::string emoji = "\xf0\x9f\x98\x80";
    std::string full(max_clipboard_bytes - emoji.size(), 'a');
    full += emoji;
    CHECK(backend.write(full, yes) == S::success);
    auto result = backend.read(yes);
    CHECK(result.status == S::success && result.text == full);
    auto opens = fake.opens;
    for (auto const& bad : {full + "a", std::string("a\0b", 3), std::string("\xc0\x80"),
                            std::string("\xed\xa0\x80"), std::string("\xf4\x90\x80\x80"),
                            std::string("\xe2\x82")}) CHECK(backend.write(bad, yes) == S::failed);
    CHECK(fake.opens == opens && fake.clears == 1);
    fake.seed({wchar_t(0xd800), 0});
    CHECK(backend.read(yes).status == S::failed);
    fake.seed(std::wstring(max_clipboard_bytes + 1, L'a'));
    CHECK(backend.read(yes).status == S::too_large);
    std::wstring multibyte(max_clipboard_bytes - 1, L'x');
    multibyte += wchar_t(0x00e9);
    multibyte.push_back(0);
    fake.seed(multibyte);
    CHECK(backend.read(yes).status == S::too_large);
    fake.seed(L"missing terminator");
    CHECK(backend.read(yes).status == S::failed);
}

void ops() {
    Fake fake;
    WindowsClipboardBackend backend(fake.os());
    CHECK(backend.read(yes).status == S::unavailable);
    fake.contention = 3;
    CHECK(backend.write("abc", yes) == S::success && fake.waits == 2);
    CHECK(fake.published == 2 && fake.marker && fake.text);
    fake.fail_registration = true;
    CHECK(backend.write("def", yes) == S::failed && fake.clears == 1);
    CHECK(backend.read(yes).text == "abc");
    fake.fail_registration = false;
    fake.fail_marker = true;
    CHECK(backend.write("def", yes) == S::failed && fake.published == 3 && !fake.text);
    CHECK(GlobalFlags(fake.rejected) == GMEM_INVALID_HANDLE);
    fake.fail_marker = false;
    fake.fail_text = true;
    CHECK(backend.write("def", yes) == S::failed && fake.marker && !fake.text);
    CHECK(GlobalFlags(fake.rejected) == GMEM_INVALID_HANDLE);
    CHECK(backend.write("", yes) == S::success && !fake.text && !fake.marker);
    CHECK(backend.read(yes).status == S::unavailable);
    fake.interactive = false;
    unsigned clears = fake.clears;
    CHECK(backend.write("", yes) == S::failed && fake.clears == clears);
    fake.interactive = true;
    fake.contention = 1000;
    auto waits = fake.waits;
    CHECK(backend.read(yes).status == S::unavailable && fake.waits == waits + 25);
    waits = fake.waits;
    CHECK(backend.write("x", [&] { return fake.waits == waits; }) == S::unavailable);
    CHECK(fake.waits == waits + 1 && fake.clears == clears);
    CHECK(fake.opens == fake.waits + fake.closes);
}

struct Backend : ClipboardBackend {
    std::function<ClipboardResult()> action;
    ClipboardResult read(ClipboardGate const&) override { return action(); }
    S write(std::string_view, ClipboardGate const&) override { return S::failed; }
};

void worker() {
    ClipboardWorker w;
    std::atomic<int> ticks{9999};
    std::atomic<bool> allowed{true};
    std::atomic<int> calls{};
    auto job = [&](std::function<ClipboardResult()> action) {
        auto j = std::make_unique<ClipboardJob>();
        j->read = true;
        j->generation = 9;
        j->request = 1;
        j->authorized = [&] { return allowed.load(); };
        j->now = [&] { return ClipboardClock::time_point{} + std::chrono::milliseconds(ticks.load()); };
        j->deadline = ClipboardClock::time_point{} + clipboard_timeout;
        j->factory = [&, action] {
            ++calls;
            auto b = std::make_unique<Backend>();
            b->action = action;
            return b;
        };
        return j;
    };
    auto read = [] { return ClipboardResult{S::success, "value"}; };
    auto run = [&](auto action) {
        CHECK(w.submit(job(action)) && w.wait_idle(2s));
        CHECK(!w.take(8));
        return w.take(9);
    };
    CHECK(run(read)->result.text == "value");
    ticks = 10000;
    CHECK(!run(read) && calls == 1);
    ticks = 0;
    CHECK(!run([&] { ticks = 10000; return read(); }));
    ticks = 0;
    CHECK(!run([&] { allowed = false; return read(); }));
    CHECK(!run(read) && calls == 3);
    allowed = true;
    CHECK(run([] { return ClipboardResult{S::success, std::string("a\0", 2)}; })->result.status == S::failed);
    CHECK(run([] { return ClipboardResult{S::success, "\xff"}; })->result.status == S::failed);
    CHECK(run([] { return ClipboardResult{S::success, std::string(max_clipboard_bytes+1, 'a')}; })
        ->result.status == S::too_large);
    std::promise<void> started, release;
    auto ready = release.get_future().share();
    CHECK(w.submit(job([&] { started.set_value(); ready.wait_for(3s); return read(); })));
    CHECK(started.get_future().wait_for(1s) == std::future_status::ready);
    w.cancel(9);
    w.cancel(9);
    CHECK(!w.submit(job(read)) && !w.wait_idle(1ms));
    release.set_value();
    CHECK(w.wait_idle(2s) && !w.take(9));
    CHECK(run(read)->result.text == "value");
}

// Explicit opt-in only. Fail before any clipboard API unless this process
// created a new, noninteractive station and attached to its private desktop.
void isolated_windows() {
    auto original = GetProcessWindowStation();
    CHECK(original);
    auto name = L"TouchDroidClipTest-" + std::to_wstring(GetCurrentProcessId());
    constexpr DWORD access = WINSTA_ACCESSCLIPBOARD | WINSTA_CREATEDESKTOP |
        WINSTA_READATTRIBUTES | WINSTA_ACCESSGLOBALATOMS | WINSTA_ENUMDESKTOPS;
    // Ask for a new station with a system-assigned name first. Never open
    // an existing station, including a pre-existing service station.
    auto station = CreateWindowStationW(nullptr, CWF_CREATE_ONLY, access, nullptr);
    if (!station && GetLastError() == ERROR_ALREADY_EXISTS)
        station = CreateWindowStationW(name.c_str(), CWF_CREATE_ONLY, access, nullptr);
    if (!station || !SetProcessWindowStation(station)) {
        std::fprintf(stderr, "Private station unavailable (Win32 %lu)\n", GetLastError());
        throw std::runtime_error("clipboard test requires an isolated station");
    }
    USEROBJECTFLAGS flags{};
    DWORD used{};
    CHECK(GetUserObjectInformationW(GetProcessWindowStation(), UOI_FLAGS, &flags, sizeof(flags), &used));
    CHECK(!(flags.dwFlags & WSF_VISIBLE));
    wchar_t expected[256]{}, active[256]{}, prior[256]{};
    CHECK(GetUserObjectInformationW(station, UOI_NAME, expected, sizeof(expected), &used));
    CHECK(GetUserObjectInformationW(GetProcessWindowStation(), UOI_NAME, active, sizeof(active), &used));
    CHECK(GetUserObjectInformationW(original, UOI_NAME, prior, sizeof(prior), &used));
    CHECK(*active && !wcscmp(active, expected) && _wcsicmp(active, prior));
    auto desktop = CreateDesktopW(L"TouchDroidTest", nullptr, nullptr, 0,
                                  DESKTOP_CREATEWINDOW | DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS, nullptr);
    CHECK(desktop);
    auto run = std::async(std::launch::async, [desktop] {
        CHECK(SetThreadDesktop(desktop));
        auto os = real_clipboard_os();
        WindowsClipboardBackend backend(os);
        std::string full(max_clipboard_bytes - 4, 'w');
        full += "\xf0\x9f\x98\x80";
        CHECK(backend.write(full, yes) == S::success);
        CHECK(IsClipboardFormatAvailable(os.marker()));
        CHECK(backend.read(yes).text == full);
        CHECK(backend.write("", yes) == S::success);
        CHECK(backend.read(yes).status == S::unavailable);
        CHECK(!IsClipboardFormatAvailable(os.marker()));

        auto owner = os.create();
        CHECK(owner && os.open(owner));
        auto locked = std::async(std::launch::async, [desktop] {
            CHECK(SetThreadDesktop(desktop));
            WindowsClipboardBackend contender(real_clipboard_os());
            return contender.read(yes).status;
        });
        CHECK(locked.get() == S::unavailable);
        CHECK(os.empty());
        auto other = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DWORD));
        CHECK(other && os.publish(os.marker(), other));
        os.close();
        CHECK(backend.read(yes).status == S::unavailable);

        auto big = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, (max_clipboard_bytes + 2) * sizeof(wchar_t));
        CHECK(big);
        auto p = static_cast<wchar_t*>(GlobalLock(big));
        CHECK(p);
        std::wmemset(p, L'X', max_clipboard_bytes + 1);
        GlobalUnlock(big);
        CHECK(os.open(owner) && os.empty() && os.publish(CF_UNICODETEXT, big));
        os.close();
        CHECK(backend.read(yes).status == S::too_large);
        CHECK(backend.write("", yes) == S::success);
        os.destroy(owner);
    });
    run.get();
    CHECK(CloseDesktop(desktop));
    CHECK(SetProcessWindowStation(original));
    CHECK(CloseWindowStation(station));
}

void tx() {
    ClipboardTx q;
    CHECK(!q.push(std::string(ClipboardTx::max_frame + 1, 'x')));
    CHECK(q.push(std::string(ClipboardTx::max_frame, 'a')));
    auto first = q.pending();
    q.submitted(800);
    q.acknowledge(0, 400);
    CHECK(q.pending().data() == first.data() + 800 && !q.push("next"));
    q.submitted(q.pending().size());
    CHECK(q.push("next") && !q.has_capacity());
    CHECK(first.front() == 'a' && first.back() == 'a');
    q.submitted(4);
    CHECK(!q.push("third"));
    q.acknowledge(400, first.size() - 400);
    CHECK(q.has_capacity() && q.push("third"));
    auto third = q.pending();
    q.submitted(1);
    q.discard_unsent();
    CHECK(third[0] == 't' && third[1] == 0 && third[4] == 0);
}
}

int main(int argc, char** argv) {
    try {
        CHECK(argc == 2);
        std::string test = argv[1];
        if (test == "utf8") utf8();
        else if (test == "ops") ops();
        else if (test == "worker") worker();
        else if (test == "tx") tx();
        else if (test == "isolated-windows") isolated_windows();
        else return 2;
    } catch (std::exception const& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
