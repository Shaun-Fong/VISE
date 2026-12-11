// VISE C++20 Showcase Mod: Live Leonida Telemetry HUD (cpp_telemetry_hud.asi / .so)
//
// Demonstrates:
//  - VISE ABI 1.1 plugin lifecycle (VISE_PLUGIN_ENTRY / VISE_PLUGIN_SHUTDOWN)
//  - High-level C++20 SDK wrappers (<vise.hpp> + <vise_game.hpp> + <vise_natives.hpp>):
//      vise::game::NativeInvoker, vise::game::Player, vise::game::Protagonist,
//      vise::game::Entity, vise::game::Vehicle, vise::game::World
//  - Verified GTA VI 1.0.2.1 (Scarlett) conventions:
//      * ENTITY::GET_ENTITY_HEADING (0x91D0AAF83DCF226A) returns RADIANS
//      * PLAYER::_GET_PLAYER_CHARACTER_HASH (0x6BB683FC651CCE47) identifies
//        Jason (0x072B3FF4) vs Lucia (0xD058819F)
//      * Playable Leonida map region classification (X in [-10156, +4712],
//        Y in [-8574, +10742])
//  - ImGui-free SDK overlay registration via host->register_ui() (vise_ui_fn)
//    with lock-guarded snapshot handoff so natives are only ever invoked on
//    the active script thread.

#include "telemetry_math.hpp"

#include <vise.hpp>
#include <vise_game.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <string_view>

namespace {

constexpr double kTelemetryLogIntervalSeconds = 2.0;
constexpr double kMaxTickDtSeconds = 1.0;

struct TelemetryPluginState {
    vise::Host host{nullptr};
    vise_handle_t tick_handle{};
    vise_handle_t ui_handle{};

    bool logged_offline_notice = false;
    bool logged_first_sample = false;
    double elapsed_since_log = 0.0;

    vise::telemetry::LeonidaRegion last_logged_region = vise::telemetry::LeonidaRegion::OutOfBounds;
    uint32_t last_logged_protagonist = 0u;

    std::mutex snapshot_mutex{};
    vise::Host ui_host{nullptr};
    vise::telemetry::TelemetrySnapshot latest_snapshot{};
    uint64_t snapshot_seq = 0u;
    uint64_t formatted_seq = 0u;
    std::string cached_hud_text{};
    uint64_t ui_frames = 0u;
    bool logged_first_ui_frame = false;
};

TelemetryPluginState g_state{};

vise::telemetry::TelemetrySnapshot sample_live_telemetry(const vise::game::NativeInvoker& inv) noexcept
{
    vise::telemetry::TelemetrySnapshot snap{};

    const auto player = vise::game::Player::local(inv);
    const auto ped = player.ped();
    if (!ped.valid() || !ped.exists())
        return snap;

    const auto veh = player.current_vehicle(false);
    const bool in_vehicle = veh.valid() && veh.exists();
    const vise::game::Entity active_entity =
        in_vehicle ? static_cast<vise::game::Entity>(veh) : static_cast<vise::game::Entity>(ped);

    const vise::Vec3 pos = ped.coords(true);
    if (!vise::game::is_finite(pos))
        return snap;

    const vise::Vec3 raw_vel = active_entity.get_velocity();
    const vise::Vec3 vel = vise::game::is_finite(raw_vel) ? raw_vel : vise::Vec3{};

    /* GTA VI 1.0.2.1 ENTITY::GET_ENTITY_HEADING (0x91D0AAF83DCF226A) returns radians. */
    const float raw_heading_rad = active_entity.heading_rad();
    const float heading_rad = std::isfinite(raw_heading_rad) ? raw_heading_rad : 0.0f;

    const float raw_speed_mps = in_vehicle ? veh.speed() : ped.speed();
    const float speed_mps =
        (std::isfinite(raw_speed_mps) && raw_speed_mps >= 0.0f) ? raw_speed_mps : 0.0f;

    const vise::game::Protagonist protagonist(inv);
    const uint32_t protagonist_hash = protagonist.get_character_hash(0u);

    const vise::game::World world(inv);
    const auto clock = world.clock_time();

    snap.protagonist_hash = protagonist_hash;
    snap.pos_x = pos.x;
    snap.pos_y = pos.y;
    snap.pos_z = pos.z;
    snap.vel_x = vel.x;
    snap.vel_y = vel.y;
    snap.vel_z = vel.z;
    snap.heading_rad = heading_rad;
    snap.vehicle_speed_mps = speed_mps;
    snap.in_vehicle = in_vehicle;
    snap.health = ped.health();
    snap.max_health = player.max_health();
    snap.wanted_level = player.wanted_level();
    snap.clock_hours = clock.hours;
    snap.clock_minutes = clock.minutes;
    snap.valid = true;
    return snap;
}

void VISE_CALL on_tick(void* /*user*/, double dt_seconds)
{
    try {
        if (!g_state.host || !std::isfinite(dt_seconds) || dt_seconds <= 0.0)
            return;

        const double clamped_dt = dt_seconds > kMaxTickDtSeconds ? kMaxTickDtSeconds : dt_seconds;

        const vise::game::NativeInvoker inv(g_state.host);
        if (!inv.ready()) {
            if (!g_state.logged_offline_notice) {
                g_state.logged_offline_notice = true;
                g_state.host.log(VISE_LOG_INFO,
                                 "cpp-telemetry-hud: tick active (offline mode, natives unavailable)");
            }
            return;
        }

        const auto snap = sample_live_telemetry(inv);
        if (!snap.valid)
            return;

        {
            std::lock_guard<std::mutex> lock(g_state.snapshot_mutex);
            g_state.latest_snapshot = snap;
            ++g_state.snapshot_seq;
        }

        const auto current_region =
            vise::telemetry::classify_leonida_region_id(snap.pos_x, snap.pos_y);

        g_state.elapsed_since_log += clamped_dt;
        const bool region_changed =
            g_state.logged_first_sample && current_region != g_state.last_logged_region;
        const bool protagonist_changed =
            g_state.logged_first_sample && snap.protagonist_hash != g_state.last_logged_protagonist;

        if (!g_state.logged_first_sample || region_changed || protagonist_changed ||
            g_state.elapsed_since_log >= kTelemetryLogIntervalSeconds) {
            g_state.logged_first_sample = true;
            g_state.elapsed_since_log = 0.0;
            g_state.last_logged_region = current_region;
            g_state.last_logged_protagonist = snap.protagonist_hash;

            const std::string line = vise::telemetry::format_telemetry_line(snap);
            if (!line.empty())
                g_state.host.log(VISE_LOG_INFO, line);
        }
    } catch (...) {
        // Never allow C++ exceptions to cross the C11 VISE ABI boundary.
    }
}

/*
 * Overlay-thread callback registered via host->register_ui() (zero ImGui dependency).
 * Per VISE ABI 1.1, natives must never be called from the overlay thread; this
 * callback reads only the lock-guarded TelemetrySnapshot produced by on_tick().
 */
void VISE_CALL on_ui(void* /*user*/)
{
    try {
        vise::Host host{nullptr};
        bool snap_valid = false;
        bool first_frame = false;

        {
            std::lock_guard<std::mutex> lock(g_state.snapshot_mutex);
            host = g_state.ui_host;
            if (!host)
                return;

            snap_valid = g_state.latest_snapshot.valid;
            ++g_state.ui_frames;
            first_frame = !g_state.logged_first_ui_frame;
            g_state.logged_first_ui_frame = true;

            if (snap_valid) {
                if (g_state.formatted_seq != g_state.snapshot_seq) {
                    g_state.cached_hud_text =
                        vise::telemetry::format_telemetry_hud(g_state.latest_snapshot);
                    g_state.formatted_seq = g_state.snapshot_seq;
                }
            } else if (g_state.cached_hud_text.empty()) {
                g_state.cached_hud_text =
                    "VISE TELEMETRY HUD (GTA VI 1.0.2.1)\nWaiting for live player ped...";
            }
        }

        if (first_frame) {
            host.log(VISE_LOG_INFO,
                     snap_valid ? "cpp-telemetry-hud: overlay callback active (live snapshot ready)"
                                : "cpp-telemetry-hud: overlay callback active (awaiting player ped)");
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
        if (const auto status = vise::fill_info(info, "cpp-telemetry-hud", "0.3.2", "VISE");
            status != VISE_OK) {
            return status;
        }

        g_state.host = api;
        g_state.tick_handle = {};
        g_state.ui_handle = {};
        g_state.logged_offline_notice = false;
        g_state.logged_first_sample = false;
        g_state.elapsed_since_log = 0.0;
        g_state.last_logged_region = vise::telemetry::LeonidaRegion::OutOfBounds;
        g_state.last_logged_protagonist = 0u;
        {
            std::lock_guard<std::mutex> lock(g_state.snapshot_mutex);
            g_state.ui_host = api;
            g_state.latest_snapshot = {};
            g_state.snapshot_seq = 0u;
            g_state.formatted_seq = 0u;
            g_state.cached_hud_text.clear();
            g_state.ui_frames = 0u;
            g_state.logged_first_ui_frame = false;
        }

        vise_handle_t tick_handle{};
        if (const auto status = api.register_tick(&on_tick, nullptr, &tick_handle);
            status != VISE_OK) {
            g_state.host = vise::Host{nullptr};
            std::lock_guard<std::mutex> lock(g_state.snapshot_mutex);
            g_state.ui_host = vise::Host{nullptr};
            return status;
        }
        g_state.tick_handle = tick_handle;

        vise_handle_t ui_handle{};
        bool ui_registered = false;
        if (api.has_capability("overlay")) {
            if (api.register_ui("Telemetry HUD", &on_ui, nullptr, &ui_handle) == VISE_OK) {
                g_state.ui_handle = ui_handle;
                ui_registered = true;
            }
        }

        std::array<char, 192> init_msg{};
        const int written = std::snprintf(
            init_msg.data(), init_msg.size(),
            "cpp-telemetry-hud: initialized (build %s, natives=%s, overlay=%s)",
            vise::natives::kBuild,
            api.has_natives() ? "live" : "offline",
            ui_registered ? "registered" : "headless");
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

        if (vise_handle_valid(g_state.tick_handle) &&
            g_state.host.unregister_tick(g_state.tick_handle) == VISE_OK) {
            g_state.host.log(VISE_LOG_INFO, "cpp-telemetry-hud: shutdown complete");
        }

        g_state.host = vise::Host{nullptr};
        g_state.tick_handle = {};
        g_state.ui_handle = {};
        g_state.logged_offline_notice = false;
        g_state.logged_first_sample = false;
        g_state.elapsed_since_log = 0.0;
        g_state.last_logged_region = vise::telemetry::LeonidaRegion::OutOfBounds;
        g_state.last_logged_protagonist = 0u;
        {
            std::lock_guard<std::mutex> lock(g_state.snapshot_mutex);
            g_state.ui_host = vise::Host{nullptr};
            g_state.latest_snapshot = {};
            g_state.snapshot_seq = 0u;
            g_state.formatted_seq = 0u;
            g_state.cached_hud_text.clear();
            g_state.ui_frames = 0u;
            g_state.logged_first_ui_frame = false;
        }
    } catch (...) {
        g_state.host = vise::Host{nullptr};
    }
}
