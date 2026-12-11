// VISE v0.3.2 Flagship Reference Mod Showcase (v032_reference_showcase.asi / .so)
//
// Demonstrates modern GTA VI 1.0.2.1 C++20 SDK patterns (<vise.hpp> + <vise_game.hpp>):
//   - ABI 1.1 handshake, capability gating ("script_tick", "natives", "overlay")
//   - Safe 16-byte handle validation (valid() && exists()) and finite-float guards
//   - High-level wrappers: Player, Ped, Vehicle, World, Protagonist, Camera
//   - 16-byte aligned ground probe (World::get_ground_z_and_normal / AlignedVec3)
//   - Normalized [0.0f..1.0f] 1.0.2.1 vehicle dirt scale & radian heading math
//   - Deterministic shutdown restoration of every toggled world/player state
//   - Zero warnings under GCC, Clang (-Wall -Wextra -Wpedantic -Werror), and MSVC (/W4 /WX)
//
// Hotkeys (live runtime with "natives" capability):
//   F5 : Log full player + ground-probe + protagonist snapshot
//   F6 : Cycle environment preset (Golden Hour / Neon Midnight / Tropical Storm)
//   F7 : Toggle slow-motion (0.35x) + police-ignore stealth mode
//   F8 : Toggle godmode & repair/wash current vehicle (if seated)
//   F9 : Deterministic restore-all (godmode off, 1.0x time scale, police ignore off)

#include "showcase_state.hpp"

#include <vise.hpp>
#include <vise_game.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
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

constexpr int kVkF5 = 0x74;
constexpr int kVkF6 = 0x75;
constexpr int kVkF7 = 0x76;
constexpr int kVkF8 = 0x77;
constexpr int kVkF9 = 0x78;

struct ShowcasePluginState {
    vise::Host host{nullptr};
    vise_handle_t tick_handle{};
    vise_handle_t ui_handle{};

    bool logged_initial_status = false;
    std::size_t preset_index = 0u;
    vise::showcase::RestoreFlags restore_flags{};

    bool f5_down = false;
    bool f6_down = false;
    bool f7_down = false;
    bool f8_down = false;
    bool f9_down = false;

    std::mutex ui_mutex{};
    std::string cached_status_line{};
};

ShowcasePluginState g_state{};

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

vise::showcase::ShowcaseSnapshot capture_snapshot(const vise::game::NativeInvoker& inv) noexcept
{
    vise::showcase::ShowcaseSnapshot snap{};

    const auto player = vise::game::Player::local(inv);
    const auto ped = player.ped();
    if (!ped.valid() || !ped.exists())
        return snap;

    const vise::Vec3 pos = ped.coords(true);
    if (!vise::game::is_finite(pos))
        return snap;

    const auto veh = player.current_vehicle(false);
    const bool in_vehicle = veh.valid() && veh.exists();
    const vise::game::Entity active =
        in_vehicle ? static_cast<vise::game::Entity>(veh) : static_cast<vise::game::Entity>(ped);

    const vise::game::World world(inv);
    const auto clock = world.clock_time();
    const vise::game::Protagonist protagonist(inv);

    // Demonstrates 16-byte aligned SIMD-safe ground probe (AlignedVec3 under the hood).
    const vise::Vec3 probe{pos.x, pos.y, pos.z + 2.0f};
    const auto ground = world.get_ground_z_and_normal(probe);

    snap.protagonist_hash = protagonist.get_character_hash(0u);
    snap.position = {pos.x, pos.y, pos.z};
    snap.heading_rad = vise::showcase::sanitize_finite(active.heading_rad());
    if (ground.has_value() && std::isfinite(ground->z)) {
        snap.ground_z = ground->z;
        snap.ground_valid = true;
    }
    snap.in_vehicle = in_vehicle;
    snap.speed_mps = vise::showcase::sanitize_finite(in_vehicle ? veh.speed() : ped.speed());
    snap.clock_hours = clock.hours;
    snap.clock_minutes = clock.minutes;
    snap.valid = true;
    return snap;
}

void restore_all_mod_state(const vise::game::NativeInvoker& inv) noexcept
{
    if (!inv.ready() || !g_state.restore_flags.any_dirty())
        return;

    const auto player = vise::game::Player::local(inv);
    const vise::game::World world(inv);

    if (g_state.restore_flags.godmode_active)
        (void)player.set_invincible(false);

    if (g_state.restore_flags.slow_motion_active) {
        (void)world.reset_time_scale();
        (void)world.reset_time_scale_effects();
    }

    if (g_state.restore_flags.police_ignore_active)
        (void)player.set_police_ignore(false);

    if (g_state.restore_flags.clock_paused_by_mod)
        (void)world.pause_clock(false);

    g_state.restore_flags.clear();
}

void log_and_cache_snapshot(const vise::game::NativeInvoker& inv)
{
    const auto snap = capture_snapshot(inv);
    if (!snap.valid) {
        g_state.host.log(VISE_LOG_INFO, "v032-showcase: player ped not ready yet");
        return;
    }

    const std::string line = vise::showcase::format_snapshot(snap, g_state.restore_flags);
    if (!line.empty()) {
        g_state.host.log(VISE_LOG_INFO, line);
        std::lock_guard<std::mutex> lock(g_state.ui_mutex);
        g_state.cached_status_line = line;
    }
}

void VISE_CALL on_tick(void* /*user*/, double dt_seconds)
{
    try {
        if (!g_state.host || !vise::showcase::is_valid_dt(dt_seconds))
            return;

        const vise::game::NativeInvoker inv(g_state.host);
        if (!inv.ready()) {
            if (!g_state.logged_initial_status) {
                g_state.logged_initial_status = true;
                g_state.host.log(VISE_LOG_INFO,
                                 "v032-showcase: tick active (offline mode, natives unavailable)");
            }
            return;
        }

        if (!g_state.logged_initial_status) {
            g_state.logged_initial_status = true;
            log_and_cache_snapshot(inv);
        }

        if (key_just_pressed(kVkF5, g_state.f5_down))
            log_and_cache_snapshot(inv);

        if (key_just_pressed(kVkF6, g_state.f6_down)) {
            const auto& preset = vise::showcase::kPresets[g_state.preset_index];
            g_state.preset_index = vise::showcase::next_preset_index(g_state.preset_index);

            const vise::game::World world(inv);
            const bool clock_ok = world.set_clock_time(preset.hours, preset.minutes, 0, false);
            const bool weather_ok = world.set_weather(preset.weather_name);

            std::array<char, 160> msg{};
            const int written = std::snprintf(
                msg.data(), msg.size(),
                "v032-showcase: preset '%.*s' (%02d:%02d, %.*s) -> %s",
                static_cast<int>(preset.label.size()), preset.label.data(),
                preset.hours, preset.minutes,
                static_cast<int>(preset.weather_name.size()), preset.weather_name.data(),
                (clock_ok && weather_ok) ? "applied" : "partial/failed");
            if (written > 0) {
                const auto len = static_cast<std::size_t>(written) < msg.size()
                                     ? static_cast<std::size_t>(written)
                                     : msg.size() - 1u;
                g_state.host.log((clock_ok && weather_ok) ? VISE_LOG_INFO : VISE_LOG_WARN,
                                 std::string_view(msg.data(), len));
            }
        }

        if (key_just_pressed(kVkF7, g_state.f7_down)) {
            const vise::game::World world(inv);
            const auto player = vise::game::Player::local(inv);
            const bool any_active = g_state.restore_flags.slow_motion_active ||
                                    g_state.restore_flags.police_ignore_active;
            const bool enable = !any_active;

            bool time_ok = true;
            if (enable) {
                time_ok = world.set_slow_motion(vise::showcase::kDefaultSlowMoScale);
            } else if (g_state.restore_flags.slow_motion_active) {
                time_ok = world.reset_time_scale();
                (void)world.reset_time_scale_effects();
            }
            if (time_ok)
                g_state.restore_flags.slow_motion_active = enable;

            bool police_ok = true;
            if (enable || g_state.restore_flags.police_ignore_active)
                police_ok = player.set_police_ignore(enable);
            if (police_ok)
                g_state.restore_flags.police_ignore_active = enable;

            if (time_ok && police_ok) {
                g_state.host.log(VISE_LOG_INFO,
                                 enable ? "v032-showcase: slow-motion (0.35x) + stealth ON"
                                        : "v032-showcase: slow-motion + stealth OFF");
            } else {
                g_state.host.log(VISE_LOG_WARN,
                                 "v032-showcase: slow-motion/stealth toggle partially failed");
            }
        }

        if (key_just_pressed(kVkF8, g_state.f8_down)) {
            const auto player = vise::game::Player::local(inv);
            const bool next_god = !g_state.restore_flags.godmode_active;
            if (player.set_invincible(next_god)) {
                g_state.restore_flags.godmode_active = next_god;
                g_state.host.log(VISE_LOG_INFO,
                                 next_god ? "v032-showcase: godmode ON"
                                          : "v032-showcase: godmode OFF");
            } else {
                g_state.host.log(VISE_LOG_WARN, "v032-showcase: failed to toggle godmode");
            }

            if (const auto veh = player.current_vehicle(false); veh.valid() && veh.exists()) {
                (void)veh.repair();
                // GTA VI 1.0.2.1 dirt level is normalized [0.0f..1.0f].
                (void)veh.set_dirt_level(vise::showcase::sanitize_unit_scale(0.0f));
            }
        }

        if (key_just_pressed(kVkF9, g_state.f9_down)) {
            restore_all_mod_state(inv);
            g_state.host.log(VISE_LOG_INFO, "v032-showcase: all toggled states restored");
        }
    } catch (...) {
        // Never allow C++ exceptions to cross the C11 VISE ABI boundary.
    }
}

// Overlay callback runs on the render thread: never invoke natives here.
void VISE_CALL on_ui(void* /*user*/)
{
    try {
        std::lock_guard<std::mutex> lock(g_state.ui_mutex);
        if (g_state.cached_status_line.empty())
            g_state.cached_status_line = "v032-showcase: awaiting live script tick";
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
        if (const auto status = vise::fill_info(info, "v032-reference-showcase", "0.3.2", "VISE");
            status != VISE_OK) {
            return status;
        }

        g_state.host = api;
        g_state.tick_handle = {};
        g_state.ui_handle = {};
        g_state.logged_initial_status = false;
        g_state.preset_index = 0u;
        g_state.restore_flags.clear();
        g_state.f5_down = false;
        g_state.f6_down = false;
        g_state.f7_down = false;
        g_state.f8_down = false;
        g_state.f9_down = false;
        {
            std::lock_guard<std::mutex> lock(g_state.ui_mutex);
            g_state.cached_status_line.clear();
        }

        vise_handle_t tick_handle{};
        if (const auto status = api.register_tick(&on_tick, nullptr, &tick_handle);
            status != VISE_OK) {
            g_state.host = vise::Host{nullptr};
            return status;
        }
        g_state.tick_handle = tick_handle;

        bool ui_registered = false;
        if (api.has_capability("overlay")) {
            vise_handle_t ui_handle{};
            if (api.register_ui("v0.3.2 Reference Showcase", &on_ui, nullptr, &ui_handle) ==
                VISE_OK) {
                g_state.ui_handle = ui_handle;
                ui_registered = true;
            }
        }

        std::array<char, 208> init_msg{};
        const int written = std::snprintf(
            init_msg.data(), init_msg.size(),
            "v032-showcase: initialized (build %s, natives=%s, overlay=%s, banshee=0x%016llX, sun=0x%08X)",
            vise::natives::kBuild,
            api.has_natives() ? "live" : "offline",
            ui_registered ? "registered" : "headless",
            static_cast<unsigned long long>(vise::game::model_hash64("banshee")),
            vise::game::joaat32("SUN"));
        if (written > 0) {
            const auto len = static_cast<std::size_t>(written) < init_msg.size()
                                 ? static_cast<std::size_t>(written)
                                 : init_msg.size() - 1u;
            api.log(VISE_LOG_INFO, std::string_view(init_msg.data(), len));
        }
        return VISE_OK;
    } catch (...) {
        g_state.host = vise::Host{nullptr};
        return VISE_ERR_INTERNAL;
    }
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host)
{
    try {
        if (!g_state.host || g_state.host.get() != host)
            return;

        if (vise_handle_valid(g_state.ui_handle))
            (void)g_state.host.unregister_ui(g_state.ui_handle);

        const bool tick_unregistered =
            vise_handle_valid(g_state.tick_handle) &&
            g_state.host.unregister_tick(g_state.tick_handle) == VISE_OK;

        const vise::game::NativeInvoker inv(g_state.host);
        restore_all_mod_state(inv);

        if (tick_unregistered)
            g_state.host.log(VISE_LOG_INFO, "v032-showcase: shutdown restore complete");

        g_state.host = vise::Host{nullptr};
        g_state.tick_handle = {};
        g_state.ui_handle = {};
        g_state.logged_initial_status = false;
        g_state.preset_index = 0u;
        g_state.restore_flags.clear();
        g_state.f5_down = false;
        g_state.f6_down = false;
        g_state.f7_down = false;
        g_state.f8_down = false;
        g_state.f9_down = false;
        {
            std::lock_guard<std::mutex> lock(g_state.ui_mutex);
            g_state.cached_status_line.clear();
        }
    } catch (...) {
        g_state.host = vise::Host{nullptr};
    }
}
