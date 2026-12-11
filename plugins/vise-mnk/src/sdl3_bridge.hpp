#pragma once

#include "mnk_mapper.hpp"

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <Windows.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <mutex>

namespace vise_mnk {

// SDL3 SDL_GamepadButton indices (matches SDL3/SDL_gamepad.h and larp-hle sdl.rs).
inline constexpr int kSdlBtnSouth         = 0;  // Xbox A
inline constexpr int kSdlBtnEast          = 1;  // Xbox B
inline constexpr int kSdlBtnWest          = 2;  // Xbox X
inline constexpr int kSdlBtnNorth         = 3;  // Xbox Y
inline constexpr int kSdlBtnBack          = 4;  // View / Back
inline constexpr int kSdlBtnGuide         = 5;  // Guide (unused)
inline constexpr int kSdlBtnStart         = 6;  // Menu / Start
inline constexpr int kSdlBtnLeftStick     = 7;  // L3
inline constexpr int kSdlBtnRightStick    = 8;  // R3
inline constexpr int kSdlBtnLeftShoulder  = 9;  // LB
inline constexpr int kSdlBtnRightShoulder = 10; // RB
inline constexpr int kSdlBtnDpadUp        = 11;
inline constexpr int kSdlBtnDpadDown      = 12;
inline constexpr int kSdlBtnDpadLeft      = 13;
inline constexpr int kSdlBtnDpadRight     = 14;
inline constexpr std::size_t kSdlButtonCount = 15u;

// SDL3 SDL_GamepadAxis indices (matches SDL3/SDL_gamepad.h and larp-hle sdl.rs).
inline constexpr int kSdlAxisLeftX        = 0;
inline constexpr int kSdlAxisLeftY        = 1;
inline constexpr int kSdlAxisRightX       = 2;
inline constexpr int kSdlAxisRightY       = 3;
inline constexpr int kSdlAxisLeftTrigger  = 4;
inline constexpr int kSdlAxisRightTrigger = 5;
inline constexpr std::size_t kSdlAxisCount = 6u;

inline constexpr std::uint32_t kSdlInitGamepad = 0x2000u;
inline constexpr std::uint16_t kSdlJoystickTypeGamepad = 1u;

struct SdlGamepadState {
    std::array<bool, kSdlButtonCount> buttons{};
    // SDL_GetGamepadAxis values: sticks [-32767, 32767] (Y positive-down), triggers [0, 32767].
    std::array<std::int16_t, kSdlAxisCount> gamepad_axes{};
    // SDL_SetJoystickVirtualAxis values: sticks [-32767, 32767] (Y positive-down),
    // triggers [-32768, 32767] (SDL3 remaps [-32768, 32767] -> [0, 32767] for gamepad triggers).
    std::array<std::int16_t, kSdlAxisCount> virtual_axes{};

    [[nodiscard]] bool operator==(const SdlGamepadState&) const noexcept = default;
};

// Negates an XInput Y stick axis (+up) into SDL3 Y axis (+down) without int16 overflow.
[[nodiscard]] inline constexpr std::int16_t negate_stick_axis(std::int16_t v) noexcept {
    if (v == -32768) {
        return 32767;
    }
    return static_cast<std::int16_t>(-v);
}

// Scales XInput trigger byte [0, 255] to SDL_GetGamepadAxis trigger range [0, 32767].
[[nodiscard]] inline constexpr std::int16_t trigger_byte_to_sdl_gamepad_axis(std::uint8_t t) noexcept {
    const int scaled = (static_cast<int>(t) * 32767 + 127) / 255;
    return static_cast<std::int16_t>(std::clamp(scaled, 0, 32767));
}

// Scales XInput trigger byte [0, 255] to SDL_SetJoystickVirtualAxis trigger range [-32768, 32767].
// SDL3's virtual gamepad mapping converts raw [-32768, 32767] -> gamepad trigger [0, 32767].
[[nodiscard]] inline constexpr std::int16_t trigger_byte_to_sdl_virtual_axis(std::uint8_t t) noexcept {
    const int raw = static_cast<int>(t) * 257 - 32768;
    return static_cast<std::int16_t>(std::clamp(raw, -32768, 32767));
}

// Converts our XInput-layout VirtualGamepad into SDL3 gamepad & virtual joystick state.
[[nodiscard]] inline constexpr SdlGamepadState xinput_to_sdl_state(const VirtualGamepad& pad) noexcept {
    SdlGamepadState out{};

    const std::uint16_t b = pad.wButtons;
    out.buttons[kSdlBtnSouth]         = (b & kBtnA) != 0u;
    out.buttons[kSdlBtnEast]          = (b & kBtnB) != 0u;
    out.buttons[kSdlBtnWest]          = (b & kBtnX) != 0u;
    out.buttons[kSdlBtnNorth]         = (b & kBtnY) != 0u;
    out.buttons[kSdlBtnBack]          = (b & kBtnBack) != 0u;
    out.buttons[kSdlBtnGuide]         = false;
    out.buttons[kSdlBtnStart]         = (b & kBtnStart) != 0u;
    out.buttons[kSdlBtnLeftStick]     = (b & kBtnLeftThumb) != 0u;
    out.buttons[kSdlBtnRightStick]    = (b & kBtnRightThumb) != 0u;
    out.buttons[kSdlBtnLeftShoulder]  = (b & kBtnLeftShoulder) != 0u;
    out.buttons[kSdlBtnRightShoulder] = (b & kBtnRightShoulder) != 0u;
    out.buttons[kSdlBtnDpadUp]        = (b & kBtnDpadUp) != 0u;
    out.buttons[kSdlBtnDpadDown]      = (b & kBtnDpadDown) != 0u;
    out.buttons[kSdlBtnDpadLeft]      = (b & kBtnDpadLeft) != 0u;
    out.buttons[kSdlBtnDpadRight]     = (b & kBtnDpadRight) != 0u;

    const std::int16_t lx = pad.sThumbLX;
    const std::int16_t ly = negate_stick_axis(pad.sThumbLY);
    const std::int16_t rx = pad.sThumbRX;
    const std::int16_t ry = negate_stick_axis(pad.sThumbRY);

    out.gamepad_axes[kSdlAxisLeftX]        = lx;
    out.gamepad_axes[kSdlAxisLeftY]        = ly;
    out.gamepad_axes[kSdlAxisRightX]       = rx;
    out.gamepad_axes[kSdlAxisRightY]       = ry;
    out.gamepad_axes[kSdlAxisLeftTrigger]  = trigger_byte_to_sdl_gamepad_axis(pad.bLeftTrigger);
    out.gamepad_axes[kSdlAxisRightTrigger] = trigger_byte_to_sdl_gamepad_axis(pad.bRightTrigger);

    out.virtual_axes[kSdlAxisLeftX]        = lx;
    out.virtual_axes[kSdlAxisLeftY]        = ly;
    out.virtual_axes[kSdlAxisRightX]       = rx;
    out.virtual_axes[kSdlAxisRightY]       = ry;
    out.virtual_axes[kSdlAxisLeftTrigger]  = trigger_byte_to_sdl_virtual_axis(pad.bLeftTrigger);
    out.virtual_axes[kSdlAxisRightTrigger] = trigger_byte_to_sdl_virtual_axis(pad.bRightTrigger);

    return out;
}

inline void format_sdl_version(std::int32_t version, char* buf, std::size_t buf_size) noexcept {
    if (buf == nullptr || buf_size == 0u) {
        return;
    }
    char tmp[32]{};
    int written = 0;
    if (version <= 0) {
        written = std::snprintf(tmp, sizeof(tmp), "0.0.0");
    } else {
        const int major = version / 1000000;
        const int minor = (version / 1000) % 1000;
        const int micro = version % 1000;
        written = std::snprintf(tmp, sizeof(tmp), "%d.%d.%d", major, minor, micro);
    }
    const std::size_t avail = (written > 0)
        ? std::min<std::size_t>(static_cast<std::size_t>(written), sizeof(tmp) - 1u)
        : 0u;
    const std::size_t to_copy = std::min<std::size_t>(avail, buf_size - 1u);
    for (std::size_t i = 0u; i < to_copy; ++i) {
        buf[i] = tmp[i];
    }
    buf[to_copy] = '\0';
}

#ifdef _WIN32

// Matches SDL3's SDL_VirtualJoystickDesc ABI (versioned via version = sizeof(SdlVirtualJoystickDesc)).
struct SdlVirtualJoystickDesc {
    std::uint32_t version = 0u;
    std::uint16_t type = kSdlJoystickTypeGamepad;
    std::uint16_t padding = 0u;
    std::uint16_t vendor_id = 0x045Eu;
    std::uint16_t product_id = 0x028Eu;
    std::uint16_t naxes = static_cast<std::uint16_t>(kSdlAxisCount);
    std::uint16_t nbuttons = static_cast<std::uint16_t>(kSdlButtonCount);
    std::uint16_t nballs = 0u;
    std::uint16_t nhats = 0u;
    std::uint16_t ntouchpads = 0u;
    std::uint16_t nsensors = 0u;
    std::uint16_t padding2[2] = {0u, 0u};
    std::uint32_t button_mask = 0u;
    std::uint32_t axis_mask = 0u;
    const char* name = nullptr;
    const void* touchpads = nullptr;
    const void* sensors = nullptr;
    void* userdata = nullptr;
    void(__cdecl* update)(void* userdata) = nullptr;
    void(__cdecl* set_player_index)(void* userdata, int player_index) = nullptr;
    bool(__cdecl* rumble)(void* userdata, std::uint16_t low_freq, std::uint16_t high_freq) = nullptr;
    bool(__cdecl* rumble_triggers)(void* userdata, std::uint16_t left_rumble, std::uint16_t right_rumble) = nullptr;
    bool(__cdecl* set_led)(void* userdata, std::uint8_t red, std::uint8_t green, std::uint8_t blue) = nullptr;
    bool(__cdecl* send_effect)(void* userdata, const void* data, int size) = nullptr;
    bool(__cdecl* set_sensors_enabled)(void* userdata, bool enabled) = nullptr;
    void(__cdecl* cleanup)(void* userdata) = nullptr;
};

#if defined(_M_X64) || defined(__x86_64__)
static_assert(sizeof(SdlVirtualJoystickDesc) == 136u, "SdlVirtualJoystickDesc must match SDL3 x64 ABI");
#endif

// Dynamic bridge to an already-loaded SDL3.dll using SDL3's native Virtual Joystick API.
// Never loads SDL3.dll itself and requires zero code hooks.
class Sdl3VirtualBridge {
public:
    using GetVersionFn              = int(__cdecl*)(void);
    using WasInitFn                 = std::uint32_t(__cdecl*)(std::uint32_t flags);
    using GetGamepadsFn             = std::uint32_t*(__cdecl*)(int* count);
    using FreeFn                    = void(__cdecl*)(void* mem);
    using AttachVirtualJoystickFn   = std::uint32_t(__cdecl*)(const SdlVirtualJoystickDesc* desc);
    using DetachVirtualJoystickFn   = bool(__cdecl*)(std::uint32_t instance_id);
    using OpenJoystickFn            = void*(__cdecl*)(std::uint32_t instance_id);
    using CloseJoystickFn           = void(__cdecl*)(void* joystick);
    using SetJoystickVirtualAxisFn  = bool(__cdecl*)(void* joystick, int axis, std::int16_t value);
    using SetJoystickVirtualBtnFn   = bool(__cdecl*)(void* joystick, int button, bool down);

    ~Sdl3VirtualBridge() noexcept {
        detach();
    }

    // Attempts to bind to an already-loaded and gamepad-initialized SDL3.dll.
    // Returns true once attached and SDL_INIT_GAMEPAD is active.
    bool try_attach() noexcept {
        std::lock_guard lock(mutex_);
        if (attached_.load(std::memory_order_acquire)) {
            if (is_sdl_ready_locked()) {
                return true;
            }
            handle_sdl_unavailable_locked();
            if (sdl_module_ != nullptr) {
                return false;
            }
        } else if (sdl_module_ != nullptr) {
            if (GetModuleHandleW(L"SDL3.dll") == sdl_module_ && was_init_ != nullptr) {
                if ((was_init_(kSdlInitGamepad) & kSdlInitGamepad) != 0u) {
                    attached_.store(true, std::memory_order_release);
                    return true;
                }
                return false;
            }
            clear_exports_locked();
        }

        // Only bind to an already-loaded SDL3.dll so we never trigger unexpected DLL loads.
        HMODULE mod = GetModuleHandleW(L"SDL3.dll");
        if (mod == nullptr) {
            return false;
        }

        const auto get_version = resolve_proc<GetVersionFn>(mod, "SDL_GetVersion");
        const auto was_init = resolve_proc<WasInitFn>(mod, "SDL_WasInit");
        const auto get_gamepads = resolve_proc<GetGamepadsFn>(mod, "SDL_GetGamepads");
        const auto sdl_free = resolve_proc<FreeFn>(mod, "SDL_free");
        const auto attach_virt = resolve_proc<AttachVirtualJoystickFn>(mod, "SDL_AttachVirtualJoystick");
        const auto detach_virt = resolve_proc<DetachVirtualJoystickFn>(mod, "SDL_DetachVirtualJoystick");
        const auto open_joy = resolve_proc<OpenJoystickFn>(mod, "SDL_OpenJoystick");
        const auto close_joy = resolve_proc<CloseJoystickFn>(mod, "SDL_CloseJoystick");
        const auto set_axis = resolve_proc<SetJoystickVirtualAxisFn>(mod, "SDL_SetJoystickVirtualAxis");
        const auto set_btn = resolve_proc<SetJoystickVirtualBtnFn>(mod, "SDL_SetJoystickVirtualButton");

        if (get_version == nullptr || was_init == nullptr || get_gamepads == nullptr ||
            sdl_free == nullptr || attach_virt == nullptr || detach_virt == nullptr ||
            open_joy == nullptr || close_joy == nullptr || set_axis == nullptr || set_btn == nullptr) {
            return false;
        }

        // Wait until the host runner has actually initialized SDL's gamepad subsystem.
        if ((was_init(kSdlInitGamepad) & kSdlInitGamepad) == 0u) {
            return false;
        }

        sdl_module_ = mod;
        get_version_ = get_version;
        was_init_ = was_init;
        get_gamepads_ = get_gamepads;
        free_ = sdl_free;
        attach_virtual_joystick_ = attach_virt;
        detach_virtual_joystick_ = detach_virt;
        open_joystick_ = open_joy;
        close_joystick_ = close_joy;
        set_virtual_axis_ = set_axis;
        set_virtual_button_ = set_btn;
        sdl_version_.store(static_cast<std::int32_t>(get_version()), std::memory_order_release);
        attached_.store(true, std::memory_order_release);
        return true;
    }

    [[nodiscard]] bool available() const noexcept {
        return attached_.load(std::memory_order_acquire);
    }

    [[nodiscard]] std::int32_t sdl_version() const noexcept {
        return sdl_version_.load(std::memory_order_acquire);
    }

    // Returns true if SDL3 currently sees any gamepad other than our own virtual controller.
    [[nodiscard]] bool has_physical_pad() noexcept {
        std::lock_guard lock(mutex_);
        if (!is_sdl_ready_locked()) {
            handle_sdl_unavailable_locked();
            return false;
        }
        int count = 0;
        std::uint32_t* ids = get_gamepads_(&count);
        if (ids == nullptr) {
            return false;
        }
        bool found_other = false;
        for (int i = 0; i < count; ++i) {
            if (ids[i] != 0u && ids[i] != virtual_id_) {
                found_other = true;
                break;
            }
        }
        free_(ids);
        return found_other;
    }

    // Attaches/updates or detaches our virtual SDL3 gamepad.
    void set_virtual_pad(const VirtualGamepad* pad, bool enabled) noexcept {
        std::lock_guard lock(mutex_);
        if (!is_sdl_ready_locked()) {
            handle_sdl_unavailable_locked();
            return;
        }

        if (!enabled || pad == nullptr) {
            detach_virtual_pad_locked();
            return;
        }

        if (virtual_id_ == 0u || virtual_joy_ == nullptr) {
            if (!attach_virtual_pad_locked()) {
                return;
            }
        }

        const SdlGamepadState next = xinput_to_sdl_state(*pad);
        if (!has_pushed_) {
            for (std::size_t i = 0u; i < kSdlButtonCount; ++i) {
                (void)set_virtual_button_(virtual_joy_, static_cast<int>(i), next.buttons[i]);
            }
            for (std::size_t i = 0u; i < kSdlAxisCount; ++i) {
                (void)set_virtual_axis_(virtual_joy_, static_cast<int>(i), next.virtual_axes[i]);
            }
            last_state_ = next;
            has_pushed_ = true;
            return;
        }

        for (std::size_t i = 0u; i < kSdlButtonCount; ++i) {
            if (next.buttons[i] != last_state_.buttons[i]) {
                (void)set_virtual_button_(virtual_joy_, static_cast<int>(i), next.buttons[i]);
            }
        }
        for (std::size_t i = 0u; i < kSdlAxisCount; ++i) {
            if (next.virtual_axes[i] != last_state_.virtual_axes[i]) {
                (void)set_virtual_axis_(virtual_joy_, static_cast<int>(i), next.virtual_axes[i]);
            }
        }
        last_state_ = next;
    }

    void detach() noexcept {
        std::lock_guard lock(mutex_);
        if (is_sdl_ready_locked()) {
            detach_virtual_pad_locked();
        } else {
            reset_virtual_pad_handles_locked();
        }
        clear_exports_locked();
    }

private:
    template <typename Fn>
    static Fn resolve_proc(HMODULE mod, const char* name) noexcept {
        return reinterpret_cast<Fn>(GetProcAddress(mod, name));
    }

    static bool __cdecl noop_rumble(void* /*userdata*/, std::uint16_t /*low*/, std::uint16_t /*high*/) noexcept {
        return true;
    }

    [[nodiscard]] bool is_sdl_ready_locked() const noexcept {
        if (!attached_.load(std::memory_order_acquire) || sdl_module_ == nullptr || was_init_ == nullptr) {
            return false;
        }
        if (GetModuleHandleW(L"SDL3.dll") != sdl_module_) {
            return false;
        }
        return (was_init_(kSdlInitGamepad) & kSdlInitGamepad) != 0u;
    }

    void handle_sdl_unavailable_locked() noexcept {
        reset_virtual_pad_handles_locked();
        attached_.store(false, std::memory_order_release);
        if (GetModuleHandleW(L"SDL3.dll") != sdl_module_) {
            clear_exports_locked();
        }
    }

    void reset_virtual_pad_handles_locked() noexcept {
        virtual_joy_ = nullptr;
        virtual_id_ = 0u;
        has_pushed_ = false;
        last_state_ = SdlGamepadState{};
    }

    bool attach_virtual_pad_locked() noexcept {
        detach_virtual_pad_locked();

        SdlVirtualJoystickDesc desc{};
        desc.version = static_cast<std::uint32_t>(sizeof(desc));
        desc.type = kSdlJoystickTypeGamepad;
        desc.vendor_id = 0x045Eu;
        desc.product_id = 0x028Eu;
        desc.naxes = static_cast<std::uint16_t>(kSdlAxisCount);
        desc.nbuttons = static_cast<std::uint16_t>(kSdlButtonCount);
        desc.name = "VISE Virtual Controller";
        desc.rumble = &noop_rumble;

        const std::uint32_t id = attach_virtual_joystick_(&desc);
        if (id == 0u) {
            return false;
        }
        void* joy = open_joystick_(id);
        if (joy == nullptr) {
            (void)detach_virtual_joystick_(id);
            return false;
        }
        virtual_id_ = id;
        virtual_joy_ = joy;
        has_pushed_ = false;
        last_state_ = SdlGamepadState{};
        return true;
    }

    void clear_exports_locked() noexcept {
        sdl_module_ = nullptr;
        get_version_ = nullptr;
        was_init_ = nullptr;
        get_gamepads_ = nullptr;
        free_ = nullptr;
        attach_virtual_joystick_ = nullptr;
        detach_virtual_joystick_ = nullptr;
        open_joystick_ = nullptr;
        close_joystick_ = nullptr;
        set_virtual_axis_ = nullptr;
        set_virtual_button_ = nullptr;
        sdl_version_.store(0, std::memory_order_release);
        attached_.store(false, std::memory_order_release);
    }

    void detach_virtual_pad_locked() noexcept {
        if (virtual_joy_ != nullptr && has_pushed_ &&
            set_virtual_button_ != nullptr && set_virtual_axis_ != nullptr &&
            is_sdl_ready_locked()) {
            const SdlGamepadState neutral = xinput_to_sdl_state(VirtualGamepad{});
            for (std::size_t i = 0u; i < kSdlButtonCount; ++i) {
                if (last_state_.buttons[i] != neutral.buttons[i]) {
                    (void)set_virtual_button_(virtual_joy_, static_cast<int>(i), neutral.buttons[i]);
                }
            }
            for (std::size_t i = 0u; i < kSdlAxisCount; ++i) {
                if (last_state_.virtual_axes[i] != neutral.virtual_axes[i]) {
                    (void)set_virtual_axis_(virtual_joy_, static_cast<int>(i), neutral.virtual_axes[i]);
                }
            }
        }
        if (virtual_joy_ != nullptr && close_joystick_ != nullptr) {
            close_joystick_(virtual_joy_);
        }
        if (virtual_id_ != 0u && detach_virtual_joystick_ != nullptr) {
            (void)detach_virtual_joystick_(virtual_id_);
        }
        reset_virtual_pad_handles_locked();
    }

    mutable std::mutex mutex_{};
    std::atomic<bool> attached_{false};
    std::atomic<std::int32_t> sdl_version_{0};

    HMODULE sdl_module_ = nullptr;
    GetVersionFn get_version_ = nullptr;
    WasInitFn was_init_ = nullptr;
    GetGamepadsFn get_gamepads_ = nullptr;
    FreeFn free_ = nullptr;
    AttachVirtualJoystickFn attach_virtual_joystick_ = nullptr;
    DetachVirtualJoystickFn detach_virtual_joystick_ = nullptr;
    OpenJoystickFn open_joystick_ = nullptr;
    CloseJoystickFn close_joystick_ = nullptr;
    SetJoystickVirtualAxisFn set_virtual_axis_ = nullptr;
    SetJoystickVirtualBtnFn set_virtual_button_ = nullptr;

    std::uint32_t virtual_id_ = 0u;
    void* virtual_joy_ = nullptr;
    bool has_pushed_ = false;
    SdlGamepadState last_state_{};
};

#else

class Sdl3VirtualBridge {
public:
    bool try_attach() noexcept { return false; }
    [[nodiscard]] bool available() const noexcept { return false; }
    [[nodiscard]] std::int32_t sdl_version() const noexcept { return 0; }
    [[nodiscard]] bool has_physical_pad() noexcept { return false; }
    void set_virtual_pad(const VirtualGamepad*, bool) noexcept {}
    void detach() noexcept {}
};

#endif

} // namespace vise_mnk
