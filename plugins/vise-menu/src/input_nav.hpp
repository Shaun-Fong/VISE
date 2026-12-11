#pragma once

#include <cstdint>
#include <limits>

namespace vise_menu {

// Clean-room XInput gamepad button bitmasks (documented Windows XInput ABI).
inline constexpr std::uint16_t kXInputDpadUp        = 0x0001u;
inline constexpr std::uint16_t kXInputDpadDown      = 0x0002u;
inline constexpr std::uint16_t kXInputDpadLeft      = 0x0004u;
inline constexpr std::uint16_t kXInputDpadRight     = 0x0008u;
inline constexpr std::uint16_t kXInputStart         = 0x0010u;
inline constexpr std::uint16_t kXInputBack          = 0x0020u;
inline constexpr std::uint16_t kXInputLeftShoulder  = 0x0100u;
inline constexpr std::uint16_t kXInputRightShoulder = 0x0200u;
inline constexpr std::uint16_t kXInputA             = 0x1000u;
inline constexpr std::uint16_t kXInputB             = 0x2000u;
inline constexpr std::uint16_t kXInputX             = 0x4000u;
inline constexpr std::uint16_t kXInputY             = 0x8000u;

enum class GamepadCombo : int {
    RbDpadLeft = 0, // RB + D-Pad Left (default)
    RbA        = 1, // RB + A
    LbDpadLeft = 2, // LB + D-Pad Left
    Count      = 3,
};

[[nodiscard]] inline const char* gamepad_combo_label(int combo) noexcept {
    switch (static_cast<GamepadCombo>(combo)) {
        case GamepadCombo::RbA:        return "RB + A";
        case GamepadCombo::LbDpadLeft: return "LB + D-Pad Left";
        case GamepadCombo::RbDpadLeft:
        default:                       return "RB + D-Pad Left";
    }
}

[[nodiscard]] inline const char* gamepad_combo_short_hint(int combo) noexcept {
    switch (static_cast<GamepadCombo>(combo)) {
        case GamepadCombo::RbA:        return "RB+A";
        case GamepadCombo::LbDpadLeft: return "LB+Left";
        case GamepadCombo::RbDpadLeft:
        default:                       return "RB+Left";
    }
}

struct RepeatButtonState {
    static constexpr std::int64_t kInitialDelayMs  = 350;
    static constexpr std::int64_t kRepeatIntervalMs = 75;

    bool was_down = false;
    std::int64_t next_repeat_ms = 0;

    void reset() noexcept {
        was_down = false;
        next_repeat_ms = 0;
    }

    [[nodiscard]] bool poll(bool is_down, std::int64_t now_ms, bool allow_repeat) noexcept {
        if (!is_down) {
            was_down = false;
            return false;
        }
        auto sat_add = [](std::int64_t base, std::int64_t delta) noexcept -> std::int64_t {
            constexpr std::int64_t kMax = std::numeric_limits<std::int64_t>::max();
            if (delta > 0 && base > kMax - delta) {
                return kMax;
            }
            return base + delta;
        };
        if (!was_down) {
            was_down = true;
            next_repeat_ms = sat_add(now_ms, kInitialDelayMs);
            return true;
        }
        if (allow_repeat && now_ms >= next_repeat_ms) {
            next_repeat_ms = sat_add(now_ms, kRepeatIntervalMs);
            return true;
        }
        return false;
    }
};

struct GamepadNavActions {
    bool toggle    = false;
    bool up        = false;
    bool down      = false;
    bool left      = false;
    bool right     = false;
    bool select    = false;
    bool back      = false;
    bool secondary = false;

    [[nodiscard]] bool any() const noexcept {
        return toggle || up || down || left || right || select || back || secondary;
    }
};

// Pure state machine translating XInput button bitmasks into debounced / repeatable
// menu navigation actions with clean chord suppression.
class GamepadNavPoller {
public:
    void reset_all() noexcept {
        toggle_.reset();
        reset_nav();
        suppress_until_release_ = false;
    }

    void reset_nav() noexcept {
        up_.reset();
        down_.reset();
        left_.reset();
        right_.reset();
        select_.reset();
        back_.reset();
        secondary_.reset();
    }

    [[nodiscard]] GamepadNavActions poll(std::uint16_t buttons,
                                         bool menu_open,
                                         bool gamepad_enabled,
                                         int gamepad_combo,
                                         std::int64_t now_ms) noexcept {
        GamepadNavActions out{};
        if (!gamepad_enabled) {
            reset_all();
            return out;
        }

        const std::uint16_t mod_mask = combo_modifier_mask(gamepad_combo);
        const std::uint16_t key_mask = combo_secondary_mask(gamepad_combo);
        const bool mod_held = (buttons & mod_mask) != 0u;
        const bool combo_held = mod_held && ((buttons & key_mask) != 0u);

        if (toggle_.poll(combo_held, now_ms, false)) {
            out.toggle = true;
            suppress_until_release_ = true;
            reset_nav();
            return out;
        }

        if (suppress_until_release_) {
            if (!combo_held && (buttons & key_mask) == 0u) {
                suppress_until_release_ = false;
            } else {
                reset_nav();
                return out;
            }
        }

        if (!menu_open) {
            reset_nav();
            return out;
        }

        // Suppress the combo's secondary button while its modifier shoulder is held
        // so opening/closing the menu never accidentally triggers nav_left or nav_select.
        const bool up_down     = (buttons & kXInputDpadUp) != 0u;
        const bool down_down   = (buttons & kXInputDpadDown) != 0u;
        const bool left_down   = ((buttons & kXInputDpadLeft) != 0u) &&
                                 !(mod_held && key_mask == kXInputDpadLeft);
        const bool right_down  = (buttons & kXInputDpadRight) != 0u;
        const bool select_down = ((buttons & kXInputA) != 0u) &&
                                 !(mod_held && key_mask == kXInputA);
        const bool back_down   = (buttons & kXInputB) != 0u;
        const bool sec_down    = (buttons & kXInputX) != 0u;

        out.up        = up_.poll(up_down, now_ms, true);
        out.down      = down_.poll(down_down, now_ms, true);
        out.left      = left_.poll(left_down, now_ms, true);
        out.right     = right_.poll(right_down, now_ms, true);
        out.select    = select_.poll(select_down, now_ms, false);
        out.back      = back_.poll(back_down, now_ms, false);
        out.secondary = secondary_.poll(sec_down, now_ms, false);
        return out;
    }

private:
    [[nodiscard]] static std::uint16_t combo_modifier_mask(int combo) noexcept {
        switch (static_cast<GamepadCombo>(combo)) {
            case GamepadCombo::LbDpadLeft: return kXInputLeftShoulder;
            case GamepadCombo::RbA:
            case GamepadCombo::RbDpadLeft:
            default:                       return kXInputRightShoulder;
        }
    }

    [[nodiscard]] static std::uint16_t combo_secondary_mask(int combo) noexcept {
        switch (static_cast<GamepadCombo>(combo)) {
            case GamepadCombo::RbA:        return kXInputA;
            case GamepadCombo::LbDpadLeft:
            case GamepadCombo::RbDpadLeft:
            default:                       return kXInputDpadLeft;
        }
    }

    RepeatButtonState toggle_{};
    RepeatButtonState up_{};
    RepeatButtonState down_{};
    RepeatButtonState left_{};
    RepeatButtonState right_{};
    RepeatButtonState select_{};
    RepeatButtonState back_{};
    RepeatButtonState secondary_{};
    bool suppress_until_release_ = false;
};

// XInput buttons consumed by vise-menu while open (masked out from game XInputGetState).
inline constexpr std::uint16_t kXInputMenuSuppressMask =
    kXInputDpadUp | kXInputDpadDown | kXInputDpadLeft | kXInputDpadRight |
    kXInputA | kXInputB | kXInputX;

// Pure predicate deciding whether a Win32 virtual-key code should be swallowed
// from the game's WndProc / Raw Input while vise-menu is open (Issue #10).
[[nodiscard]] inline bool should_suppress_game_vk(std::uint32_t vk,
                                                  bool menu_open,
                                                  bool filter_active) noexcept {
    if (!menu_open) {
        return false;
    }

    switch (vk) {
        case 0x26u: // VK_UP
        case 0x28u: // VK_DOWN
        case 0x25u: // VK_LEFT
        case 0x27u: // VK_RIGHT
        case 0x0Du: // VK_RETURN
        case 0x08u: // VK_BACK
        case 0x21u: // VK_PRIOR (PageUp)
        case 0x22u: // VK_NEXT (PageDown)
        case 0x23u: // VK_END
        case 0x24u: // VK_HOME
        case 0x60u: // VK_NUMPAD0
        case 0x62u: // VK_NUMPAD2
        case 0x64u: // VK_NUMPAD4
        case 0x65u: // VK_NUMPAD5
        case 0x66u: // VK_NUMPAD6
        case 0x68u: // VK_NUMPAD8
        case 0xBFu: // VK_OEM_2 ('/')
            return true;
        default:
            break;
    }

    if (filter_active) {
        if ((vk >= 0x30u && vk <= 0x39u) || // '0'-'9'
            (vk >= 0x41u && vk <= 0x5Au) || // 'A'-'Z'
            (vk >= 0x6Au && vk <= 0x6Fu) || // Numpad ops
            (vk >= 0xBAu && vk <= 0xDFu) || // OEM punctuation
            vk == 0x20u ||                  // VK_SPACE
            vk == 0x1Bu ||                  // VK_ESCAPE
            vk == 0x2Eu) {                  // VK_DELETE
            return true;
        }
    }

    return false;
}

} // namespace vise_menu
