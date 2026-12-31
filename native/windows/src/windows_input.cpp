#include <touchdroid/windows_input.hpp>
#include <wtsapi32.h>
#include <algorithm>
#include <array>
#include <limits>
#include <utility>

namespace touchdroid::windows {
namespace {
namespace sess = receiver::session;

constexpr KeyMapping mk_scan(std::uint16_t scan, std::uint16_t vk, bool ext = false,
                             bool rep = true, bool mod = false, std::uint16_t alt_vk = 0) noexcept {
    return {true, scan, vk, alt_vk, ext, false, rep, mod};
}
constexpr KeyMapping mk_vk(std::uint16_t vk, std::uint16_t scan = 0, bool ext = false,
                           bool rep = false) noexcept {
    return {true, scan, vk, 0, ext, true, rep, false};
}
constexpr KeyMapping mk_reject() noexcept {
    return {};
}

// Complete USB HID Keyboard/Keypad (page 0x07) -> Windows Set 1 scan code / VK table.
// Covers 0x04..0x73 (112 entries) explicitly; 0xE0..0xE7 handled separately.
constexpr std::array<KeyMapping, 0x74 - 0x04> kMainHidTable = {
    // 0x04-0x0F: A-L
    mk_scan(0x1E, 'A'), mk_scan(0x30, 'B'), mk_scan(0x2E, 'C'), mk_scan(0x20, 'D'),
    mk_scan(0x12, 'E'), mk_scan(0x21, 'F'), mk_scan(0x22, 'G'), mk_scan(0x23, 'H'),
    mk_scan(0x17, 'I'), mk_scan(0x24, 'J'), mk_scan(0x25, 'K'), mk_scan(0x26, 'L'),
    // 0x10-0x1D: M-Z
    mk_scan(0x32, 'M'), mk_scan(0x31, 'N'), mk_scan(0x18, 'O'), mk_scan(0x19, 'P'),
    mk_scan(0x10, 'Q'), mk_scan(0x13, 'R'), mk_scan(0x1F, 'S'), mk_scan(0x14, 'T'),
    mk_scan(0x16, 'U'), mk_scan(0x2F, 'V'), mk_scan(0x11, 'W'), mk_scan(0x2D, 'X'),
    mk_scan(0x15, 'Y'), mk_scan(0x2C, 'Z'),
    // 0x1E-0x27: 1-9, 0
    mk_scan(0x02, '1'), mk_scan(0x03, '2'), mk_scan(0x04, '3'), mk_scan(0x05, '4'),
    mk_scan(0x06, '5'), mk_scan(0x07, '6'), mk_scan(0x08, '7'), mk_scan(0x09, '8'),
    mk_scan(0x0A, '9'), mk_scan(0x0B, '0'),
    // 0x28-0x38: Return, Escape, Backspace, Tab, Space, punctuation
    mk_scan(0x1C, VK_RETURN),    // 0x28 Enter
    mk_scan(0x01, VK_ESCAPE),    // 0x29 Escape
    mk_scan(0x0E, VK_BACK),      // 0x2A Backspace
    mk_scan(0x0F, VK_TAB),       // 0x2B Tab
    mk_scan(0x39, VK_SPACE),     // 0x2C Space
    mk_scan(0x0C, VK_OEM_MINUS), // 0x2D - _
    mk_scan(0x0D, VK_OEM_PLUS),  // 0x2E = +
    mk_scan(0x1A, VK_OEM_4),     // 0x2F [ {
    mk_scan(0x1B, VK_OEM_6),     // 0x30 ] }
    mk_scan(0x2B, VK_OEM_5),     // 0x31 \ |
    mk_scan(0x2B, VK_OEM_5),     // 0x32 Non-US # ~
    mk_scan(0x27, VK_OEM_1),     // 0x33 ; :
    mk_scan(0x28, VK_OEM_7),     // 0x34 ' "
    mk_scan(0x29, VK_OEM_3),     // 0x35 ` ~
    mk_scan(0x33, VK_OEM_COMMA), // 0x36 , <
    mk_scan(0x34, VK_OEM_PERIOD),// 0x37 . >
    mk_scan(0x35, VK_OEM_2),     // 0x38 / ?
    // 0x39: Caps Lock (non-repeating)
    mk_scan(0x3A, VK_CAPITAL, false, false),
    // 0x3A-0x45: F1-F12
    mk_scan(0x3B, VK_F1),  mk_scan(0x3C, VK_F2),  mk_scan(0x3D, VK_F3),  mk_scan(0x3E, VK_F4),
    mk_scan(0x3F, VK_F5),  mk_scan(0x40, VK_F6),  mk_scan(0x41, VK_F7),  mk_scan(0x42, VK_F8),
    mk_scan(0x43, VK_F9),  mk_scan(0x44, VK_F10), mk_scan(0x57, VK_F11), mk_scan(0x58, VK_F12),
    // 0x46: Print Screen (VK_SNAPSHOT + extended flag, non-repeating)
    mk_vk(VK_SNAPSHOT, 0x37, true, false),
    // 0x47: Scroll Lock (non-repeating)
    mk_scan(0x46, VK_SCROLL, false, false),
    // 0x48: Pause/Break (VK_PAUSE directly — PS/2 Pause has E1 prefix with no scan-code break)
    mk_vk(VK_PAUSE, 0, false, false),
    // 0x49-0x52: Navigation cluster (all extended)
    mk_scan(0x52, VK_INSERT, true),  // 0x49 Insert
    mk_scan(0x47, VK_HOME, true),    // 0x4A Home
    mk_scan(0x49, VK_PRIOR, true),   // 0x4B Page Up
    mk_scan(0x53, VK_DELETE, true),  // 0x4C Delete
    mk_scan(0x4F, VK_END, true),     // 0x4D End
    mk_scan(0x51, VK_NEXT, true),    // 0x4E Page Down
    mk_scan(0x4D, VK_RIGHT, true),   // 0x4F Right Arrow
    mk_scan(0x4B, VK_LEFT, true),    // 0x50 Left Arrow
    mk_scan(0x50, VK_DOWN, true),    // 0x51 Down Arrow
    mk_scan(0x48, VK_UP, true),      // 0x52 Up Arrow
    // 0x53-0x63: Keypad
    mk_scan(0x45, VK_NUMLOCK, true, false),         // 0x53 Num Lock (extended distinguishes from Pause)
    mk_scan(0x35, VK_DIVIDE, true),                 // 0x54 KP /
    mk_scan(0x37, VK_MULTIPLY),                     // 0x55 KP *
    mk_scan(0x4A, VK_SUBTRACT),                     // 0x56 KP -
    mk_scan(0x4E, VK_ADD),                          // 0x57 KP +
    mk_scan(0x1C, VK_RETURN, true),                 // 0x58 KP Enter (extended)
    mk_scan(0x4F, VK_NUMPAD1, false, true, false, VK_END),    // 0x59 KP 1
    mk_scan(0x50, VK_NUMPAD2, false, true, false, VK_DOWN),   // 0x5A KP 2
    mk_scan(0x51, VK_NUMPAD3, false, true, false, VK_NEXT),   // 0x5B KP 3
    mk_scan(0x4B, VK_NUMPAD4, false, true, false, VK_LEFT),   // 0x5C KP 4
    mk_scan(0x4C, VK_NUMPAD5, false, true, false, VK_CLEAR),  // 0x5D KP 5
    mk_scan(0x4D, VK_NUMPAD6, false, true, false, VK_RIGHT),  // 0x5E KP 6
    mk_scan(0x47, VK_NUMPAD7, false, true, false, VK_HOME),   // 0x5F KP 7
    mk_scan(0x48, VK_NUMPAD8, false, true, false, VK_UP),     // 0x60 KP 8
    mk_scan(0x49, VK_NUMPAD9, false, true, false, VK_PRIOR),  // 0x61 KP 9
    mk_scan(0x52, VK_NUMPAD0, false, true, false, VK_INSERT), // 0x62 KP 0
    mk_scan(0x53, VK_DECIMAL, false, true, false, VK_DELETE), // 0x63 KP .
    // 0x64: Non-US \ | (ISO extra key)
    mk_scan(0x56, VK_OEM_102),
    // 0x65: Application / Context Menu
    mk_scan(0x5D, VK_APPS, true, false),
    // 0x66: Keyboard Power — explicitly rejected for safety.
    mk_reject(),
    // 0x67: Keypad Equals — explicitly rejected (no standard PC VK).
    mk_reject(),
    // 0x68-0x73: F13-F24 (Microsoft HID-to-Set1 table; note F24 is 0x76).
    mk_scan(0x64, VK_F13), mk_scan(0x65, VK_F14), mk_scan(0x66, VK_F15), mk_scan(0x67, VK_F16),
    mk_scan(0x68, VK_F17), mk_scan(0x69, VK_F18), mk_scan(0x6A, VK_F19), mk_scan(0x6B, VK_F20),
    mk_scan(0x6C, VK_F21), mk_scan(0x6D, VK_F22), mk_scan(0x6E, VK_F23), mk_scan(0x76, VK_F24),
};

constexpr std::array<KeyMapping, 8> kModifierHidTable = {
    mk_scan(0x1D, VK_LCONTROL, false, false, true), // 0xE0 Left Ctrl
    mk_scan(0x2A, VK_LSHIFT,   false, false, true), // 0xE1 Left Shift
    mk_scan(0x38, VK_LMENU,    false, false, true), // 0xE2 Left Alt
    mk_scan(0x5B, VK_LWIN,     true,  false, true), // 0xE3 Left GUI
    mk_scan(0x1D, VK_RCONTROL, true,  false, true), // 0xE4 Right Ctrl
    mk_scan(0x36, VK_RSHIFT,   false, false, true), // 0xE5 Right Shift
    mk_scan(0x38, VK_RMENU,    true,  false, true), // 0xE6 Right Alt
    mk_scan(0x5C, VK_RWIN,     true,  false, true), // 0xE7 Right GUI
};

static_assert(kMainHidTable.size() == 0x74 - 0x04);
static_assert(kModifierHidTable.size() == 8);

constexpr bool is_ctrl(std::uint8_t u) noexcept { return u == 0xE0u || u == 0xE4u; }
constexpr bool is_shift(std::uint8_t u) noexcept { return u == 0xE1u || u == 0xE5u; }
constexpr bool is_alt(std::uint8_t u) noexcept { return u == 0xE2u || u == 0xE6u; }
constexpr bool is_gui(std::uint8_t u) noexcept { return u == 0xE3u || u == 0xE7u; }
} // namespace

KeyMapping lookup_hid_key(std::uint8_t usage) noexcept {
    if (usage >= 0x04u && usage <= 0x73u) {
        return kMainHidTable[usage - 0x04u];
    }
    if (usage >= 0xE0u && usage <= 0xE7u) {
        return kModifierHidTable[usage - 0xE0u];
    }
    return mk_reject();
}

bool decode_utf8_to_utf16(std::string_view utf8, std::vector<std::uint16_t>& out) noexcept {
    out.clear();
    if (utf8.empty() || utf8.size() > receiver::input::max_text_bytes) return false;
    try {
        out.reserve(utf8.size());
        const auto* data = reinterpret_cast<const unsigned char*>(utf8.data());
        const std::size_t n = utf8.size();
        for (std::size_t i = 0; i < n;) {
            const unsigned char b0 = data[i];
            if (b0 == 0x00u) return false; // NUL forbidden.
            if (b0 <= 0x7Fu) {
                out.push_back(b0);
                ++i;
            } else if ((b0 & 0xE0u) == 0xC0u) {
                if (i + 1 >= n) return false;
                const unsigned char b1 = data[i + 1];
                if ((b1 & 0xC0u) != 0x80u) return false;
                const std::uint32_t cp = ((b0 & 0x1Fu) << 6) | (b1 & 0x3Fu);
                if (cp < 0x80u) return false; // Overlong.
                out.push_back(static_cast<std::uint16_t>(cp));
                i += 2;
            } else if ((b0 & 0xF0u) == 0xE0u) {
                if (i + 2 >= n) return false;
                const unsigned char b1 = data[i + 1];
                const unsigned char b2 = data[i + 2];
                if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) return false;
                const std::uint32_t cp =
                    ((b0 & 0x0Fu) << 12) | ((b1 & 0x3Fu) << 6) | (b2 & 0x3Fu);
                if (cp < 0x800u) return false;                       // Overlong.
                if (cp >= 0xD800u && cp <= 0xDFFFu) return false;    // Surrogate.
                out.push_back(static_cast<std::uint16_t>(cp));
                i += 3;
            } else if ((b0 & 0xF8u) == 0xF0u) {
                if (i + 3 >= n) return false;
                const unsigned char b1 = data[i + 1];
                const unsigned char b2 = data[i + 2];
                const unsigned char b3 = data[i + 3];
                if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u)
                    return false;
                const std::uint32_t cp =
                    ((b0 & 0x07u) << 18) | ((b1 & 0x3Fu) << 12) |
                    ((b2 & 0x3Fu) << 6) | (b3 & 0x3Fu);
                if (cp < 0x10000u || cp > 0x10FFFFu) return false;   // Overlong or out of range.
                const std::uint32_t v = cp - 0x10000u;
                out.push_back(static_cast<std::uint16_t>(0xD800u | (v >> 10)));
                out.push_back(static_cast<std::uint16_t>(0xDC00u | (v & 0x3FFu)));
                i += 4;
            } else {
                return false;
            }
        }
        return !out.empty();
    } catch (...) {
        out.clear();
        return false;
    }
}

bool is_interactive_desktop_unlocked() noexcept {
    LPWSTR buffer{};
    DWORD bytes{};
    bool unlocked = false;
    if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE,
            WTS_CURRENT_SESSION, WTSSessionInfoEx, &buffer, &bytes)) {
        auto info = reinterpret_cast<WTSINFOEXW const*>(buffer);
        if (bytes >= sizeof(WTSINFOEXW) && info->Level == 1) {
            auto const& session = info->Data.WTSInfoExLevel1;
            unlocked = session.SessionState == WTSActive &&
                session.SessionFlags == WTS_SESSIONSTATE_UNLOCK;
        }
        WTSFreeMemory(buffer);
    }
    return unlocked;
}

receiver::RepeatSettings query_windows_repeat_settings() noexcept {
    int delay_val = 1;  // Default ~500 ms if query fails.
    DWORD speed_val = 31; // Default ~30 Hz if query fails.
    if (!SystemParametersInfoW(SPI_GETKEYBOARDDELAY, 0, &delay_val, 0)) delay_val = 1;
    if (!SystemParametersInfoW(SPI_GETKEYBOARDSPEED, 0, &speed_val, 0)) speed_val = 31;
    delay_val = std::clamp(delay_val, 0, 3);
    speed_val = std::min<DWORD>(speed_val, 31u);
    const auto delay_ms = (delay_val + 1) * 250;
    // Windows docs: speed 0 ~= 2.5 Hz (400 ms), speed 31 ~= 30 Hz (33 ms).
    const auto interval_ms = 400 - static_cast<int>((speed_val * 367u) / 31u);
    return {std::chrono::milliseconds(delay_ms), std::chrono::milliseconds(interval_ms)};
}

WindowsInputBackend real_windows_backend() {
    WindowsInputBackend b;
    b.send_input = [](unsigned count, INPUT* inputs, int cb_size) -> unsigned {
        return SendInput(count, inputs, cb_size);
    };
    b.is_vk_down = [](int vk) -> bool {
        return (GetAsyncKeyState(vk) & 0x8000) != 0;
    };
    b.layout_vk = [](KeyMapping const& m) -> unsigned {
        const auto window = GetForegroundWindow();
        const auto thread = window ? GetWindowThreadProcessId(window, nullptr) : 0;
        if (!thread) return 0;
        const auto layout = GetKeyboardLayout(thread);
        if (!layout) return 0;
        return MapVirtualKeyExW(m.scan | (m.extended ? 0xE000u : 0u), MAPVK_VSC_TO_VK_EX, layout);
    };
    b.repeat_settings = [] { return query_windows_repeat_settings(); };
    b.is_interactive = [] { return is_interactive_desktop_unlocked(); };
    return b;
}

WindowsInputSink::WindowsInputSink(WindowsInputBackend backend)
    : backend_(std::move(backend)) {
    // Cleanup of a short insertion must not allocate to remember its downs.
    temp_keys_.reserve(2);
    owned_unicode_.reserve(2);
}

WindowsInputSink::~WindowsInputSink() noexcept {
    release_all_owned();
}

WindowsInputSink::KeyRecord WindowsInputSink::make_record(KeyMapping const& m) noexcept {
    KeyRecord r{};
    if (m.use_vk) {
        r.vk = m.vk;
        r.scan = m.scan;
        r.base_flags = m.extended ? KEYEVENTF_EXTENDEDKEY : 0;
    } else {
        r.vk = 0;
        r.scan = m.scan;
        r.base_flags = KEYEVENTF_SCANCODE | (m.extended ? KEYEVENTF_EXTENDEDKEY : 0);
    }
    return r;
}

INPUT WindowsInputSink::make_key_input(KeyRecord const& rec, bool up) noexcept {
    INPUT ev{};
    ev.type = INPUT_KEYBOARD;
    ev.ki.wVk = rec.vk;
    ev.ki.wScan = rec.scan;
    ev.ki.dwFlags = rec.base_flags | (up ? KEYEVENTF_KEYUP : 0);
    return ev;
}

INPUT WindowsInputSink::make_unicode_input(std::uint16_t unit, bool up) noexcept {
    INPUT ev{};
    ev.type = INPUT_KEYBOARD;
    ev.ki.wVk = 0;
    ev.ki.wScan = unit;
    ev.ki.dwFlags = KEYEVENTF_UNICODE | (up ? KEYEVENTF_KEYUP : 0);
    return ev;
}

INPUT WindowsInputSink::make_button_input(std::uint32_t btn, bool down) noexcept {
    INPUT ev{};
    ev.type = INPUT_MOUSE;
    switch (btn) {
    case 1: ev.mi.dwFlags = down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP; break;
    case 2: ev.mi.dwFlags = down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP; break;
    case 3: ev.mi.dwFlags = down ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP; break;
    case 4:
        ev.mi.dwFlags = down ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP;
        ev.mi.mouseData = XBUTTON1;
        break;
    case 5:
        ev.mi.dwFlags = down ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP;
        ev.mi.mouseData = XBUTTON2;
        break;
    default: break;
    }
    return ev;
}

int WindowsInputSink::button_vk(std::uint32_t btn) noexcept {
    switch (btn) {
    case 1: return VK_LBUTTON;
    case 2: return VK_RBUTTON;
    case 3: return VK_MBUTTON;
    case 4: return VK_XBUTTON1;
    case 5: return VK_XBUTTON2;
    default: return 0;
    }
}

std::uint16_t WindowsInputSink::shortcut_vk(std::uint32_t action) noexcept {
    // A named command targets a letter, independent of its physical position.
    constexpr std::uint16_t letters[] = {0, 'C', 'V', 'X', 'Z', 'Y', 'A'};
    return action < std::size(letters) ? letters[action] : 0;
}

std::uint16_t WindowsInputSink::media_vk(std::uint32_t action) noexcept {
    switch (action) {
    case 1: return VK_MEDIA_PLAY_PAUSE;
    case 2: return VK_MEDIA_NEXT_TRACK;
    case 3: return VK_MEDIA_PREV_TRACK;
    case 4: return VK_MEDIA_STOP;
    case 5: return VK_VOLUME_UP;
    case 6: return VK_VOLUME_DOWN;
    case 7: return VK_VOLUME_MUTE;
    default: return 0;
    }
}

void WindowsInputSink::set_submit_gate(SubmitGate gate) {
    submit_gate_ = std::move(gate);
}

bool WindowsInputSink::is_vk_down_safe(int vk) const noexcept {
    if (!vk || !backend_.is_vk_down) return false;
    try { return backend_.is_vk_down(vk); }
    catch (...) { return true; } // Unknown -> refuse conservatively.
}

bool WindowsInputSink::has_local_non_ctrl_modifier() const noexcept {
    return is_vk_down_safe(VK_LSHIFT) || is_vk_down_safe(VK_RSHIFT) ||
           is_vk_down_safe(VK_LMENU)  || is_vk_down_safe(VK_RMENU)  ||
           is_vk_down_safe(VK_LWIN)   || is_vk_down_safe(VK_RWIN);
}

bool WindowsInputSink::has_local_command_modifier() const noexcept {
    return is_vk_down_safe(VK_LCONTROL) || is_vk_down_safe(VK_RCONTROL) ||
           is_vk_down_safe(VK_LMENU)    || is_vk_down_safe(VK_RMENU)    ||
           is_vk_down_safe(VK_LWIN)     || is_vk_down_safe(VK_RWIN);
}

bool WindowsInputSink::has_session_non_ctrl_modifier(
        std::set<std::uint8_t> const& held_keys) const noexcept {
    for (std::uint8_t u : held_keys) {
        if (is_shift(u) || is_alt(u) || is_gui(u)) return true;
    }
    return false;
}

bool WindowsInputSink::has_session_command_modifier(
        std::set<std::uint8_t> const& held_keys) const noexcept {
    for (std::uint8_t u : held_keys) {
        if (is_ctrl(u) || is_alt(u) || is_gui(u)) return true;
    }
    return false;
}

bool WindowsInputSink::is_interactive() const noexcept {
    try { return backend_.is_interactive && backend_.is_interactive(); }
    catch (...) { return false; }
}

unsigned WindowsInputSink::layout_vk(KeyMapping const& m) const noexcept {
    if (m.use_vk || !backend_.layout_vk) return m.vk;
    try { return backend_.layout_vk(m); }
    catch (...) { return 0; }
}

bool WindowsInputSink::physical_conflict(KeyMapping const& m) const {
    // Logical HID usages can share a native position (0x31 and 0x32).
    // Windows' asynchronous state may not yet reflect our own earlier down.
    const auto rec = make_record(m);
    for (auto const& item : owned_keys_) {
        auto const& held = item.second;
        if (held.scan == rec.scan && held.vk == rec.vk && held.base_flags == rec.base_flags)
            return true;
    }
    const auto vk = layout_vk(m);
    return !vk || is_vk_down_safe(vk) || (m.alt_vk &&
        (is_vk_down_safe(m.alt_vk) || is_vk_down_safe(m.vk)));
}

bool WindowsInputSink::shortcut_conflict(unsigned vk, bool temporary_ctrl) const {
    if (is_vk_down_safe(vk) || has_local_non_ctrl_modifier()) return true;
    for (auto const& item : owned_keys_) {
        if (is_ctrl(item.first)) continue;
        const auto m = lookup_hid_key(item.first);
        const auto held_vk = layout_vk(m);
        if (m.is_modifier || !held_vk || held_vk == vk) return true;
    }
    // A temporary left Ctrl or a session-owned Ctrl may already be visible
    // in Windows' asynchronous state. The other side can still be local.
    return (!temporary_ctrl && !owned_keys_.count(0xE0) && is_vk_down_safe(VK_LCONTROL)) ||
           (!owned_keys_.count(0xE4) && is_vk_down_safe(VK_RCONTROL));
}

std::optional<receiver::InputError> WindowsInputSink::prepare(
        receiver::OrderedOp const& op,
        std::uint32_t held_buttons,
        std::set<std::uint8_t> const& held_keys) {
    using receiver::OpKind;
    using receiver::input::state_down;

    if (!is_interactive())
        return receiver::InputError{sess::close_paused, "desktop locked or unavailable"};

    switch (op.kind) {
    case OpKind::checkpoint:
    case OpKind::held:
        return std::nullopt;

    case OpKind::button: {
        if (op.button < 1 || op.button > 5) {
            return receiver::InputError{sess::close_malformed, "invalid button"};
        }
        const std::uint32_t bit = 1u << (op.button - 1);
        if (op.state == state_down && !(held_buttons & bit) &&
            is_vk_down_safe(button_vk(op.button))) {
            return receiver::InputError{sess::close_failure, "button held locally"};
        }
        return std::nullopt;
    }

    case OpKind::key: {
        const auto m = lookup_hid_key(static_cast<std::uint8_t>(op.usage));
        if (!m.supported) {
            return receiver::InputError{sess::close_malformed, "unsupported hid key"};
        }
        const auto usage = static_cast<std::uint8_t>(op.usage);
        if (op.state == state_down && !held_keys.count(usage)) {
            if (physical_conflict(m)) {
                return receiver::InputError{sess::close_failure, "physical key already down or unavailable"};
            }
        }
        return std::nullopt;
    }

    case OpKind::text: {
        std::vector<std::uint16_t> scratch;
        if (!decode_utf8_to_utf16(op.text, scratch)) {
            return receiver::InputError{sess::close_malformed, "invalid utf8 text"};
        }
        if (has_session_command_modifier(held_keys) || has_local_command_modifier()) {
            return receiver::InputError{sess::close_failure, "modifier conflict during text"};
        }
        return std::nullopt;
    }

    case OpKind::shortcut: {
        const auto vk = shortcut_vk(op.action);
        if (!vk) return receiver::InputError{sess::close_malformed, "invalid shortcut action"};
        if (has_session_non_ctrl_modifier(held_keys) || shortcut_conflict(vk, false))
            return receiver::InputError{sess::close_failure, "shortcut conflict"};
        return std::nullopt;
    }

    case OpKind::media: {
        const std::uint16_t vk = media_vk(op.action);
        if (!vk) {
            return receiver::InputError{sess::close_malformed, "invalid media action"};
        }
        if (is_vk_down_safe(vk)) {
            return receiver::InputError{sess::close_failure, "media key held locally"};
        }
        return std::nullopt;
    }
    }
    return receiver::InputError{sess::close_malformed, "unknown op"};
}

bool WindowsInputSink::authorize_submission(Conflict const& conflict) noexcept {
    last_failure_code_ = sess::close_failure;
    if (!backend_.send_input) return false;
    if (!is_interactive()) {
        last_failure_code_ = sess::close_paused;
        return false;
    }
    try {
        if (conflict && conflict()) return false;
        // WTS and physical-state queries can block. The worker serializes this
        // final decision with cancellation; do no more queries before sending.
        if (submit_gate_) {
            if (auto code = submit_gate_()) {
                last_failure_code_ = *code;
                return false;
            }
        }
        return true;
    } catch (...) { return false; }
}

bool WindowsInputSink::submit_one(INPUT& ev, bool cleanup, Conflict const& conflict) noexcept {
    if (!cleanup && !authorize_submission(conflict)) return false;
    try {
        return backend_.send_input && backend_.send_input(1, &ev, sizeof(INPUT)) == 1;
    } catch (...) { return false; }
}

bool WindowsInputSink::submit_unicode_batch(INPUT* events, unsigned count) noexcept {
    if (!authorize_submission([this] { return has_local_command_modifier(); })) return false;
    unsigned inserted{};
    try { inserted = backend_.send_input(count, events, sizeof(INPUT)); }
    catch (...) { return false; }
    if (inserted == count) return true;
    if (inserted > count) {
        mark_unresolved();
        return false;
    }

    // Every scalar is balanced within this batch. A short prefix can leave
    // only the last scalar's one or two UTF-16 units down. Never replay it.
    for (unsigned i = 0; i < inserted; ++i) {
        const auto& key = events[i].ki;
        if (key.dwFlags & KEYEVENTF_KEYUP)
            owned_unicode_.erase(owned_unicode_.begin());
        else
            owned_unicode_.push_back(key.wScan);
    }
    return false;
}

bool WindowsInputSink::move_pointer(std::int32_t dx_px, std::int32_t dy_px) {
    if (dx_px == 0 && dy_px == 0) return true;
    INPUT ev{};
    ev.type = INPUT_MOUSE;
    ev.mi.dx = dx_px;
    ev.mi.dy = dy_px;
    ev.mi.dwFlags = MOUSEEVENTF_MOVE;
    return submit_one(ev, false);
}

bool WindowsInputSink::scroll(std::int32_t dx_detent, std::int32_t dy_detent) {
    // Widen before multiplying by 120; split into chunks safe for 16-bit wheel deltas.
    auto send_axis = [&](std::int64_t detents, DWORD flag) -> bool {
        std::int64_t total = detents * receiver::input::scroll_units_per_detent;
        while (total != 0) {
            const std::int64_t chunk = std::clamp(total, -max_wheel_delta_chunk, max_wheel_delta_chunk);
            INPUT ev{};
            ev.type = INPUT_MOUSE;
            ev.mi.dwFlags = flag;
            ev.mi.mouseData = static_cast<DWORD>(static_cast<std::int32_t>(chunk));
            if (!submit_one(ev, false)) return false;
            total -= chunk;
        }
        return true;
    };
    if (!send_axis(dx_detent, MOUSEEVENTF_HWHEEL)) return false;
    if (!send_axis(dy_detent, MOUSEEVENTF_WHEEL)) return false;
    return true;
}

bool WindowsInputSink::button(std::uint32_t btn, bool down) {
    if (btn < 1 || btn > 5) {
        last_failure_code_ = sess::close_malformed;
        return false;
    }
    INPUT ev = make_button_input(btn, down);
    if (!submit_one(ev, false, [&] { return down && is_vk_down_safe(button_vk(btn)); }))
        return false;
    const std::uint32_t bit = 1u << (btn - 1);
    if (down) owned_buttons_ |= bit;
    else owned_buttons_ &= ~bit;
    return true;
}

bool WindowsInputSink::key(std::uint8_t usage, bool down) {
    const auto m = lookup_hid_key(usage);
    if (!m.supported) {
        last_failure_code_ = sess::close_malformed;
        return false;
    }
    const auto rec = make_record(m);
    INPUT ev = make_key_input(rec, !down);
    if (!submit_one(ev, false, [&] { return down && physical_conflict(m); })) return false;
    if (down) owned_keys_[usage] = rec;
    else owned_keys_.erase(usage);
    return true;
}

bool WindowsInputSink::text(std::string_view utf8) {
    std::vector<std::uint16_t> units;
    if (!decode_utf8_to_utf16(utf8, units)) {
        last_failure_code_ = sess::close_malformed;
        return false;
    }
    // Amortize eligibility checks and Windows calls while retaining a bounded
    // cancellation interval. Never split a surrogate pair across submissions.
    std::array<INPUT, 256> events{};
    unsigned count = 0;
    for (std::size_t i = 0; i < units.size();) {
        const unsigned width = units[i] >= 0xD800 && units[i] <= 0xDBFF ? 2u : 1u;
        if (count + 2 * width > events.size()) {
            if (!submit_unicode_batch(events.data(), count)) return false;
            count = 0;
        }
        for (unsigned j = 0; j < width; ++j)
            events[count++] = make_unicode_input(units[i + j], false);
        for (unsigned j = 0; j < width; ++j)
            events[count++] = make_unicode_input(units[i + j], true);
        i += width;
    }
    return submit_unicode_batch(events.data(), count);
}

bool WindowsInputSink::shortcut(std::uint32_t action) {
    const auto target = shortcut_vk(action);
    if (!target) {
        last_failure_code_ = sess::close_malformed;
        return false;
    }
    const bool reuse_ctrl = owned_keys_.count(0xE0u) != 0 || owned_keys_.count(0xE4u) != 0;
    const auto ctrl_rec = make_record(lookup_hid_key(0xE0u));
    const KeyRecord target_rec{target, 0, 0};

    if (!reuse_ctrl) {
        INPUT ev = make_key_input(ctrl_rec, false);
        if (!submit_one(ev, false, [&] { return shortcut_conflict(target, false); })) return false;
        temp_keys_.push_back(ctrl_rec);
    }

    {
        INPUT ev = make_key_input(target_rec, false);
        if (!submit_one(ev, false, [&] { return shortcut_conflict(target, !reuse_ctrl); }))
            return false;
        temp_keys_.push_back(target_rec);
    }

    // Release temporary presses in reverse order (ordinary key before Ctrl).
    {
        INPUT ev = make_key_input(target_rec, true);
        if (!submit_one(ev, true)) {
            last_failure_code_ = sess::close_failure;
            temp_keys_.back().release_failed = true;
            mark_unresolved();
            return false;
        }
        temp_keys_.pop_back();
    }

    if (!reuse_ctrl) {
        INPUT ev = make_key_input(ctrl_rec, true);
        if (!submit_one(ev, true)) {
            last_failure_code_ = sess::close_failure;
            temp_keys_.back().release_failed = true;
            mark_unresolved();
            return false;
        }
        temp_keys_.pop_back();
    }
    return true;
}

bool WindowsInputSink::media(std::uint32_t action) {
    const std::uint16_t vk = media_vk(action);
    if (!vk) {
        last_failure_code_ = sess::close_malformed;
        return false;
    }
    const KeyRecord rec{vk, 0, KEYEVENTF_EXTENDEDKEY};
    INPUT down_ev = make_key_input(rec, false);
    if (!submit_one(down_ev, false, [&] { return is_vk_down_safe(vk); })) return false;
    temp_keys_.push_back(rec);

    INPUT up_ev = make_key_input(rec, true);
    if (!submit_one(up_ev, true)) {
        last_failure_code_ = sess::close_failure;
        temp_keys_.back().release_failed = true;
        mark_unresolved();
        return false;
    }
    temp_keys_.pop_back();
    return true;
}

bool WindowsInputSink::can_repeat_key(std::uint8_t usage) const noexcept {
    const auto m = lookup_hid_key(usage);
    return m.supported && m.repeatable;
}

receiver::RepeatSettings WindowsInputSink::repeat_settings() const noexcept {
    if (!backend_.repeat_settings) return {};
    try { return backend_.repeat_settings(); }
    catch (...) { return {}; }
}

bool WindowsInputSink::repeat_key(std::uint8_t usage) {
    auto it = owned_keys_.find(usage);
    if (it == owned_keys_.end()) return true; // Key not owned; nothing to repeat.
    const auto m = lookup_hid_key(usage);
    if (!m.supported || !m.repeatable) return true;
    INPUT ev = make_key_input(it->second, false);
    return submit_one(ev, false);
}

void WindowsInputSink::release_button(std::uint32_t btn) noexcept {
    if (btn < 1 || btn > 5) return;
    const std::uint32_t bit = 1u << (btn - 1);
    if (!(owned_buttons_ & bit)) return;
    INPUT ev = make_button_input(btn, false);
    if (submit_one(ev, true)) {
        owned_buttons_ &= ~bit;
    } else {
        mark_unresolved();
    }
}

void WindowsInputSink::release_key(std::uint8_t usage) noexcept {
    auto it = owned_keys_.find(usage);
    if (it == owned_keys_.end()) return;
    INPUT ev = make_key_input(it->second, true);
    if (submit_one(ev, true)) {
        owned_keys_.erase(it);
    } else {
        mark_unresolved();
    }
}

void WindowsInputSink::release_temp_and_unicode() noexcept {
    // Release temporary presses in reverse order (ordinary keys before modifiers).
    // Never blindly retry an entry whose release already failed.
    bool any_failed = false;
    std::vector<KeyRecord> failed_temp;
    for (auto it = temp_keys_.rbegin(); it != temp_keys_.rend(); ++it) {
        if (it->release_failed) {
            failed_temp.push_back(*it);
            any_failed = true;
            continue;
        }
        INPUT ev = make_key_input(*it, true);
        if (!submit_one(ev, true)) {
            KeyRecord rec = *it;
            rec.release_failed = true;
            failed_temp.push_back(rec);
            any_failed = true;
        }
    }
    std::reverse(failed_temp.begin(), failed_temp.end());
    temp_keys_.swap(failed_temp);

    std::vector<std::uint16_t> failed_uni;
    for (auto it = owned_unicode_.rbegin(); it != owned_unicode_.rend(); ++it) {
        INPUT ev = make_unicode_input(*it, true);
        if (!submit_one(ev, true)) {
            failed_uni.push_back(*it);
            any_failed = true;
        }
    }
    std::reverse(failed_uni.begin(), failed_uni.end());
    owned_unicode_.swap(failed_uni);

    if (any_failed) mark_unresolved();
}

void WindowsInputSink::mark_unresolved() noexcept {
    unresolved_release_ = true;
    if (!failure_reported_ && backend_.on_local_failure) {
        failure_reported_ = true;
        try { backend_.on_local_failure(true, last_failure_code_); } catch (...) {}
    }
}

void WindowsInputSink::finish_cleanup() noexcept {
    release_temp_and_unicode();
}

void WindowsInputSink::release_all_owned() noexcept {
    if (unresolved_release_) return;
    release_temp_and_unicode();

    // Release ordinary keys before modifiers.
    std::vector<std::uint8_t> ordinary;
    std::vector<std::uint8_t> modifiers;
    for (auto const& [u, rec] : owned_keys_) {
        (void)rec;
        if (u < 0xE0u) ordinary.push_back(u);
        else modifiers.push_back(u);
    }
    for (std::uint8_t u : ordinary) release_key(u);
    for (std::uint32_t btn = 1; btn <= 5; ++btn) release_button(btn);
    for (std::uint8_t u : modifiers) release_key(u);
}

} // namespace touchdroid::windows
