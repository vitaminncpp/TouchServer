#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <touchdroid/input_dispatcher.hpp>
#include <cstdint>
#include <functional>
#include <map>
#include <string_view>
#include <vector>

namespace touchdroid::windows {

struct KeyMapping {
    bool supported{};
    std::uint16_t scan{};
    std::uint16_t vk{};
    std::uint16_t alt_vk{}; // Alternate VK for dual-mode keypad keys (e.g. VK_END / VK_NUMPAD1).
    bool extended{};
    bool use_vk{};          // Pause & PrintScreen emit wVk directly rather than pure scan code.
    bool repeatable{};
    bool is_modifier{};
};

// Complete table for HID Keyboard/Keypad page 0x07 usages 0x04-0x73 and 0xE0-0xE7.
// Unsupported or unsafe usages (e.g. 0x66 Power, 0x67 Keypad =) return supported=false.
KeyMapping lookup_hid_key(std::uint8_t usage) noexcept;

// Strict RFC 3629 UTF-8 validator and UTF-16 converter (1-4096 bytes, no NUL).
// Rejects overlong sequences, surrogates, >U+10FFFF, truncated or stray bytes.
bool decode_utf8_to_utf16(std::string_view utf8, std::vector<std::uint16_t>& out) noexcept;

// Queries the signed-in session lock state via WTSQuerySessionInformationW.
// Returns false if locked, disconnected, logoff, or unknown.
bool is_interactive_desktop_unlocked() noexcept;

// Reads Windows SPI_GETKEYBOARDDELAY / SPI_GETKEYBOARDSPEED settings.
receiver::RepeatSettings query_windows_repeat_settings() noexcept;

// Safe per-event wheel delta bound (273 * 120 = 32760) to avoid signed 16-bit
// truncation in legacy GET_WHEEL_DELTA_WPARAM consumers.
constexpr std::int64_t max_wheel_delta_chunk = 32760;

// Replaceable OS boundary for zero-effect unit testing.
struct WindowsInputBackend {
    std::function<unsigned(unsigned count, INPUT* inputs, int cb_size)> send_input;
    std::function<bool(int vk)> is_vk_down;
    // Translate physical key positions for conflict checks on the target layout.
    std::function<unsigned(KeyMapping const&)> layout_vk;
    std::function<receiver::RepeatSettings()> repeat_settings;
    std::function<bool()> is_interactive;
    std::function<void(bool unresolved_release, std::uint64_t close_code)> on_local_failure;
};

WindowsInputBackend real_windows_backend();

// Windows SendInput implementation of receiver::InputSink.
// Owned by a single session's InputWorker thread; never shares state across sessions.
class WindowsInputSink final : public receiver::InputSink {
public:
    explicit WindowsInputSink(WindowsInputBackend backend = real_windows_backend());
    ~WindowsInputSink() noexcept override;
    WindowsInputSink(WindowsInputSink const&) = delete;
    WindowsInputSink& operator=(WindowsInputSink const&) = delete;
    bool is_interactive() const noexcept override;

    std::optional<receiver::InputError> prepare(receiver::OrderedOp const& op,
                                                std::uint32_t held_buttons,
                                                std::set<std::uint8_t> const& held_keys) override;
    void set_submit_gate(SubmitGate gate) override;
    bool move_pointer(std::int32_t dx_px, std::int32_t dy_px) override;
    bool scroll(std::int32_t dx_detent, std::int32_t dy_detent) override;
    bool button(std::uint32_t button, bool down) override;
    bool key(std::uint8_t usage, bool down) override;
    bool text(std::string_view utf8) override;
    bool shortcut(std::uint32_t action) override;
    bool media(std::uint32_t action) override;
    void release_button(std::uint32_t button) noexcept override;
    void release_key(std::uint8_t usage) noexcept override;
    void finish_cleanup() noexcept override;
    bool has_unresolved_releases() const noexcept override { return unresolved_release_; }
    std::uint64_t failure_code() const noexcept override { return last_failure_code_; }
    bool can_repeat_key(std::uint8_t usage) const noexcept override;
    receiver::RepeatSettings repeat_settings() const noexcept override;
    bool repeat_key(std::uint8_t usage) override;

    // Inspection helpers for tests.
    std::uint32_t owned_buttons() const noexcept { return owned_buttons_; }
    std::size_t owned_key_count() const noexcept { return owned_keys_.size(); }
    std::size_t temp_key_count() const noexcept { return temp_keys_.size(); }
    std::size_t owned_unicode_count() const noexcept { return owned_unicode_.size(); }

private:
    struct KeyRecord {
        std::uint16_t vk{};
        std::uint16_t scan{};
        DWORD base_flags{};
        bool release_failed{};
    };

    static KeyRecord make_record(KeyMapping const& m) noexcept;
    static INPUT make_key_input(KeyRecord const& rec, bool up) noexcept;
    static INPUT make_unicode_input(std::uint16_t unit, bool up) noexcept;
    static INPUT make_button_input(std::uint32_t button, bool down) noexcept;
    static int button_vk(std::uint32_t button) noexcept;
    static std::uint16_t shortcut_vk(std::uint32_t action) noexcept;
    static std::uint16_t media_vk(std::uint32_t action) noexcept;

    using Conflict = std::function<bool()>;
    bool authorize_submission(Conflict const& conflict) noexcept;
    bool submit_one(INPUT& ev, bool cleanup, Conflict const& conflict = {}) noexcept;
    bool submit_unicode_batch(INPUT* events, unsigned count) noexcept;
    bool physical_conflict(KeyMapping const& mapping) const;
    bool shortcut_conflict(unsigned vk, bool temporary_ctrl) const;
    unsigned layout_vk(KeyMapping const& mapping) const noexcept;
    bool is_vk_down_safe(int vk) const noexcept;
    bool has_local_non_ctrl_modifier() const noexcept;
    bool has_local_command_modifier() const noexcept;
    bool has_session_non_ctrl_modifier(std::set<std::uint8_t> const& held_keys) const noexcept;
    bool has_session_command_modifier(std::set<std::uint8_t> const& held_keys) const noexcept;
    void release_temp_and_unicode() noexcept;
    void mark_unresolved() noexcept;
    void release_all_owned() noexcept;

    WindowsInputBackend backend_;
    SubmitGate submit_gate_;
    std::uint32_t owned_buttons_{};
    std::map<std::uint8_t, KeyRecord> owned_keys_;
    std::vector<KeyRecord> temp_keys_;
    std::vector<std::uint16_t> owned_unicode_;
    bool unresolved_release_{};
    bool failure_reported_{};
    std::uint64_t last_failure_code_{receiver::session::close_failure};
};

} // namespace touchdroid::windows
