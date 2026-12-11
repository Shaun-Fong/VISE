// VISE C++20 Native Mod Template
// Demonstrates ABI 1.1 plugin lifecycle with VISE's header-only high-level
// C++20 modding SDK (<vise_game.hpp>) over verified GTA VI 1.0.2.1 natives.
//
// Hotkeys (live runtime with "natives" capability):
//   F4 : Log live game clock, player position, heading (deg), and camera forward vector
//   F8 : Snap game clock to Golden Hour (18:30) and set Extra Sunny weather
//   F9 : Toggle player godmode and repair/wash the current vehicle (if seated)
//
// Safe on offline hosts (e.g. vise-sdk-host.exe): logs once and stays idle
// when the "natives" capability is not active.

#include <vise.hpp>
#include <vise_game.hpp>

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <string_view>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

constexpr int kVkF4 = 0x73;
constexpr int kVkF8 = 0x77;
constexpr int kVkF9 = 0x78;

struct ModState {
    vise::Host host{nullptr};
    vise_handle_t tick_handle{};
    bool logged_initial_status = false;
    bool godmode_enabled = false;
    bool f4_was_down = false;
    bool f8_was_down = false;
    bool f9_was_down = false;
};

ModState g_state{};

bool is_key_down(int vk) noexcept
{
#ifdef _WIN32
    using GetAsyncKeyStateFn = SHORT(WINAPI*)(int);
    const HMODULE user32 = ::GetModuleHandleW(L"user32.dll");
    if (!user32)
        return false;
    const auto fn =
        reinterpret_cast<GetAsyncKeyStateFn>(::GetProcAddress(user32, "GetAsyncKeyState"));
    return fn != nullptr && (fn(vk) & 0x8000) != 0;
#else
    (void)vk;
    return false;
#endif
}

bool key_just_pressed(int vk, bool& was_down) noexcept
{
    const bool down = is_key_down(vk);
    const bool edge = down && !was_down;
    was_down = down;
    return edge;
}

void log_live_snapshot(const vise::Host& host) noexcept
{
    const vise::game::World world(host);
    const vise::game::Player player = vise::game::Player::local(host);
    const vise::game::Camera camera(host);

    const auto clock = world.clock_time();
    const auto ped = player.ped();
    const auto raw_cam_fwd = camera.cam_forward();
    const vise::Vec3 cam_fwd = vise::game::is_finite(raw_cam_fwd) ? raw_cam_fwd : vise::Vec3{};

    std::array<char, 224> buf{};
    int written = 0;
    if (ped.valid() && ped.exists()) {
        const auto pos = ped.coords();
        const float raw_heading_deg = ped.heading_deg();
        if (vise::game::is_finite(pos)) {
            const float heading_deg = std::isfinite(raw_heading_deg) ? raw_heading_deg : 0.0f;
            written = std::snprintf(
                buf.data(), buf.size(),
                "cpp-native-mod: clock=%02d:%02d | pos=(%.2f, %.2f, %.2f) hdg=%.1f deg | cam_fwd=(%.2f, %.2f, %.2f)",
                clock.hours, clock.minutes,
                static_cast<double>(pos.x), static_cast<double>(pos.y), static_cast<double>(pos.z),
                static_cast<double>(heading_deg),
                static_cast<double>(cam_fwd.x), static_cast<double>(cam_fwd.y),
                static_cast<double>(cam_fwd.z));
        } else {
            written = std::snprintf(
                buf.data(), buf.size(),
                "cpp-native-mod: clock=%02d:%02d | player coordinates non-finite (loading transition)",
                clock.hours, clock.minutes);
        }
    } else {
        written = std::snprintf(buf.data(), buf.size(),
                                "cpp-native-mod: clock=%02d:%02d | player ped not ready",
                                clock.hours, clock.minutes);
    }

    if (written > 0) {
        const auto len = static_cast<std::size_t>(written) < buf.size()
                             ? static_cast<std::size_t>(written)
                             : buf.size() - 1u;
        host.log(VISE_LOG_INFO, std::string_view(buf.data(), len));
    }
}

void VISE_CALL on_tick(void* /*user*/, double dt_seconds)
{
    try {
        if (!g_state.host || !std::isfinite(dt_seconds) || dt_seconds <= 0.0)
            return;

        const vise::game::NativeInvoker inv(g_state.host);
        if (!inv.ready()) {
            if (!g_state.logged_initial_status) {
                g_state.logged_initial_status = true;
                g_state.host.log(VISE_LOG_INFO,
                                 "cpp-native-mod: tick active (offline mode, natives unavailable)");
            }
            return;
        }

        if (!g_state.logged_initial_status) {
            g_state.logged_initial_status = true;
            log_live_snapshot(g_state.host);
        }

        if (key_just_pressed(kVkF4, g_state.f4_was_down))
            log_live_snapshot(g_state.host);

        if (key_just_pressed(kVkF8, g_state.f8_was_down)) {
            const vise::game::World world(inv);
            const bool clock_ok = world.set_clock_time(18, 30);
            const bool weather_ok = world.set_weather("extrasunny");
            if (clock_ok && weather_ok) {
                g_state.host.log(VISE_LOG_INFO,
                                 "cpp-native-mod: Golden Hour (18:30) + Extra Sunny applied");
            } else {
                g_state.host.log(VISE_LOG_WARN,
                                 "cpp-native-mod: failed to apply clock/weather state");
            }
        }

        if (key_just_pressed(kVkF9, g_state.f9_was_down)) {
            const auto player = vise::game::Player::local(inv);
            const bool next_godmode = !g_state.godmode_enabled;
            if (player.set_invincible(next_godmode)) {
                g_state.godmode_enabled = next_godmode;
                g_state.host.log(VISE_LOG_INFO,
                                 g_state.godmode_enabled ? "cpp-native-mod: godmode ON"
                                                         : "cpp-native-mod: godmode OFF");
            } else {
                g_state.host.log(VISE_LOG_WARN,
                                 "cpp-native-mod: failed to toggle player godmode");
            }

            if (const auto veh = player.current_vehicle(); veh.valid() && veh.exists()) {
                (void)veh.repair();
                (void)veh.wash();
            }
        }
    } catch (...) {
        // Never allow C++ exceptions to cross the C11 VISE ABI boundary.
    }
}

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info)
{
    try {
        const vise::Host api(host);
        if (const auto status = api.check(); status != VISE_OK)
            return status;
        if (g_state.host)
            return VISE_ERR_ALREADY_REGISTERED;
        if (!api.has_capability("script_tick"))
            return VISE_ERR_NOT_SUPPORTED;
        if (const auto status = vise::fill_info(info, "cpp-native-mod", "0.3.2", "VISE");
            status != VISE_OK) {
            return status;
        }

        g_state = ModState{};
        g_state.host = api;

        vise_handle_t handle{};
        if (const auto status = api.register_tick(&on_tick, nullptr, &handle); status != VISE_OK) {
            g_state = ModState{};
            return status;
        }
        g_state.tick_handle = handle;

        std::array<char, 160> init_msg{};
        const int written = std::snprintf(
            init_msg.data(), init_msg.size(),
            "cpp-native-mod: initialized (build %s, %zu natives, tempesta hash=0x%016llX)",
            vise::natives::kBuild, vise::natives::kNativeCount,
            static_cast<unsigned long long>(vise::game::model_hash64("tempesta")));
        if (written > 0) {
            const auto len = static_cast<std::size_t>(written) < init_msg.size()
                                 ? static_cast<std::size_t>(written)
                                 : init_msg.size() - 1u;
            api.log(VISE_LOG_INFO, std::string_view(init_msg.data(), len));
        }
        return VISE_OK;
    } catch (...) {
        g_state = ModState{};
        return VISE_ERR_INTERNAL;
    }
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host)
{
    try {
        if (!g_state.host || g_state.host.get() != host)
            return;

        const bool tick_unregistered =
            vise_handle_valid(g_state.tick_handle) &&
            g_state.host.unregister_tick(g_state.tick_handle) == VISE_OK;

        if (g_state.godmode_enabled) {
            const vise::game::NativeInvoker inv(g_state.host);
            if (inv.ready()) {
                const auto player = vise::game::Player::local(inv);
                (void)player.set_invincible(false);
            }
        }

        if (tick_unregistered)
            g_state.host.log(VISE_LOG_INFO, "cpp-native-mod: shutdown complete");

        g_state = ModState{};
    } catch (...) {
        g_state = ModState{};
    }
}
