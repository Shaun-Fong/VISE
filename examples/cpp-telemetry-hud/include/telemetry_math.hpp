#pragma once

/*
 * Pure C++20 telemetry math, compass conversion, Leonida region classification,
 * protagonist identification, and HUD formatting for GTA VI 1.0.2.1 (Scarlett).
 *
 * Verified 1.0.2.1 conventions encoded here:
 *  - ENTITY::GET_ENTITY_HEADING (0x91D0AAF83DCF226A) returns RADIANS (not degrees),
 *    measured counter-clockwise around +Z from +Y (North):
 *      0 rad     ->   0 deg -> N  (forward = ( 0, +1))
 *      +pi/2 rad ->  90 deg -> W  (forward = (-1,  0))
 *      +pi rad   -> 180 deg -> S  (forward = ( 0, -1))
 *      -pi/2 rad -> 270 deg -> E  (forward = (+1,  0))
 *  - Playable Leonida world XY clamp bounds (game_scarlett_master.exe 1.0.2.1,
 *    0x142949508..0x142949532): X in [-10156, +4712], Y in [-8574, +10742].
 *  - PLAYER::_GET_PLAYER_CHARACTER_HASH (0x6BB683FC651CCE47) returns the active
 *    protagonist's 32-bit persCharHash:
 *      0x072B3FF4 -> Jason (joaat32("player_jason"))
 *      0xD058819F -> Lucia (joaat32("player_lucia"))
 */

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

namespace vise::telemetry {

inline constexpr float kPi = 3.14159265358979323846f;
inline constexpr float kTwoPi = 6.28318530717958647692f;
inline constexpr float kRadToDeg = 180.0f / kPi;

inline constexpr float kMpsToMph = 2.2369362920544025f;
inline constexpr float kMpsToKph = 3.6f;

/* Verified GTA VI 1.0.2.1 native hashes referenced by telemetry helpers. */
inline constexpr uint64_t kNativeGetEntityHeading = 0x91D0AAF83DCF226AULL;
inline constexpr uint64_t kNativeGetPlayerCharacterHash = 0x6BB683FC651CCE47ULL;

/* Verified GTA VI 1.0.2.1 protagonist persCharHash identifiers. */
inline constexpr uint32_t kPersCharJason = 0x072B3FF4u; /* joaat32("player_jason") */
inline constexpr uint32_t kPersCharLucia = 0xD058819Fu; /* joaat32("player_lucia") */

/* Verified GTA VI 1.0.2.1 playable Leonida XY map clamp bounds. */
inline constexpr float kLeonidaMinX = -10156.0f;
inline constexpr float kLeonidaMaxX = 4712.0f;
inline constexpr float kLeonidaMinY = -8574.0f;
inline constexpr float kLeonidaMaxY = 10742.0f;

enum class LeonidaRegion : uint8_t {
    ViceCity = 0,
    ViceBeachKeys = 1,
    SouthCoast = 2,
    PortGellhorn = 3,
    LeonidaHighlands = 4,
    OutOfBounds = 5,
};

struct TelemetrySnapshot {
    uint32_t protagonist_hash = 0u;
    float pos_x = 0.0f;
    float pos_y = 0.0f;
    float pos_z = 0.0f;
    float vel_x = 0.0f;
    float vel_y = 0.0f;
    float vel_z = 0.0f;
    float heading_rad = 0.0f; /* Raw radians from ENTITY::GET_ENTITY_HEADING (0x91D0AAF83DCF226A) */
    float vehicle_speed_mps = 0.0f;
    bool in_vehicle = false;
    int32_t health = 0;
    int32_t max_health = 0;
    int32_t wanted_level = 0;
    int32_t clock_hours = 0;
    int32_t clock_minutes = 0;
    bool valid = false;
};

[[nodiscard]] inline float sanitize_finite(float value, float fallback = 0.0f) noexcept
{
    return std::isfinite(value) ? value : fallback;
}

[[nodiscard]] inline float sanitize_non_negative_speed(float mps) noexcept
{
    return (std::isfinite(mps) && mps > 0.0f) ? mps : 0.0f;
}

[[nodiscard]] constexpr int32_t clamp_clock_value(int32_t value, int32_t max_value) noexcept
{
    if (value < 0)
        return 0;
    if (value > max_value)
        return max_value;
    return value;
}

/*
 * Converts a GTA VI 1.0.2.1 heading angle in radians (as returned by
 * ENTITY::GET_ENTITY_HEADING, 0x91D0AAF83DCF226A) into normalized degrees
 * strictly in the half-open interval [0.0f, 360.0f).
 * Non-finite inputs return 0.0f.
 */
[[nodiscard]] inline float radians_to_degrees_360(float rad) noexcept
{
    if (!std::isfinite(rad))
        return 0.0f;

    float deg = std::fmod(rad * kRadToDeg, 360.0f);
    if (deg < 0.0f)
        deg += 360.0f;
    if (deg >= 360.0f || deg == 0.0f)
        deg = 0.0f;
    return deg;
}

/*
 * Converts a GTA VI 1.0.2.1 counter-clockwise heading (radians from +Y)
 * into a clockwise navigational compass bearing in [0.0f, 360.0f):
 * 0 deg = N, 90 deg = E, 180 deg = S, 270 deg = W.
 */
[[nodiscard]] inline float heading_rad_to_compass_bearing_deg(float rad) noexcept
{
    const float ccw_deg = radians_to_degrees_360(rad);
    float bearing = std::fmod(360.0f - ccw_deg, 360.0f);
    if (bearing < 0.0f)
        bearing += 360.0f;
    if (bearing >= 360.0f || bearing == 0.0f)
        bearing = 0.0f;
    return bearing;
}

/*
 * Maps a normalized RAGE heading in degrees (0 = N, 90 = W, 180 = S, 270 = E,
 * matching forward = (-sin(rad), cos(rad))) to an 8-way compass label:
 * N, NE, E, SE, S, SW, W, NW.
 */
[[nodiscard]] inline std::string_view compass_label_from_degrees(float heading_deg) noexcept
{
    if (!std::isfinite(heading_deg))
        return "N";

    float norm = std::fmod(heading_deg, 360.0f);
    if (norm < 0.0f)
        norm += 360.0f;
    if (norm >= 360.0f)
        norm = 0.0f;

    /* RAGE yaw increases counter-clockwise around +Z from North (+Y). */
    static constexpr std::array<std::string_view, 8> kDirections = {
        "N", "NW", "W", "SW", "S", "SE", "E", "NE",
    };

    const auto sector = static_cast<std::size_t>(std::floor((norm + 22.5f) / 45.0f)) % 8u;
    return kDirections[sector];
}

/*
 * Maps raw GTA VI 1.0.2.1 ENTITY::GET_ENTITY_HEADING (0x91D0AAF83DCF226A)
 * radians directly to an 8-way compass label.
 */
[[nodiscard]] inline std::string_view compass_label_from_radians(float heading_rad) noexcept
{
    return compass_label_from_degrees(radians_to_degrees_360(heading_rad));
}

[[nodiscard]] inline float speed_mps_to_mph(float mps) noexcept
{
    if (!std::isfinite(mps))
        return 0.0f;
    return mps * kMpsToMph;
}

[[nodiscard]] inline float speed_mps_to_kph(float mps) noexcept
{
    if (!std::isfinite(mps))
        return 0.0f;
    return mps * kMpsToKph;
}

[[nodiscard]] inline float velocity_magnitude_3d(float vx, float vy, float vz) noexcept
{
    if (!std::isfinite(vx) || !std::isfinite(vy) || !std::isfinite(vz))
        return 0.0f;
    return std::hypot(vx, vy, vz);
}

[[nodiscard]] inline bool is_within_leonida_bounds(float x, float y) noexcept
{
    if (!std::isfinite(x) || !std::isfinite(y))
        return false;
    return x >= kLeonidaMinX && x <= kLeonidaMaxX &&
           y >= kLeonidaMinY && y <= kLeonidaMaxY;
}

[[nodiscard]] constexpr std::string_view leonida_region_name(LeonidaRegion region) noexcept
{
    switch (region) {
    case LeonidaRegion::ViceCity:         return "Vice City";
    case LeonidaRegion::ViceBeachKeys:    return "Vice Beach / Keys";
    case LeonidaRegion::SouthCoast:       return "South Coast";
    case LeonidaRegion::PortGellhorn:     return "Port Gellhorn";
    case LeonidaRegion::LeonidaHighlands: return "Leonida Highlands";
    case LeonidaRegion::OutOfBounds:      return "Out of Bounds";
    }
    return "Out of Bounds";
}

/*
 * Classifies a world XY position into a Leonida region calibrated against
 * binary-verified GTA VI 1.0.2.1 landmarks and playable clamp bounds
 * (X in [-10156, +4712], Y in [-8574, +10742]).
 */
[[nodiscard]] inline LeonidaRegion classify_leonida_region_id(float x, float y) noexcept
{
    if (!is_within_leonida_bounds(x, y))
        return LeonidaRegion::OutOfBounds;

    /* Southern Vice Keys archipelago and Eastern Vice Beach / Bayfront strip. */
    if ((y <= -4600.0f && x >= -4000.0f) || (x >= 0.0f && y >= -4600.0f && y <= 2400.0f))
        return LeonidaRegion::ViceBeachKeys;

    /* South Coast shoreline, Grassrivers marshlands, and SW waters. */
    if (y < -2200.0f)
        return LeonidaRegion::SouthCoast;

    /* Far-west / Port Gellhorn industrial corridor. */
    if (x <= -5600.0f)
        return LeonidaRegion::PortGellhorn;

    /* Northern inland highlands, Ambrosia corridor, NW highlands, and Mt. Kalaga. */
    if (y >= 2400.0f)
        return LeonidaRegion::LeonidaHighlands;

    /* Central Vice City metropolitan core and surrounding urban corridors. */
    return LeonidaRegion::ViceCity;
}

[[nodiscard]] inline std::string_view classify_leonida_region(float x, float y) noexcept
{
    return leonida_region_name(classify_leonida_region_id(x, y));
}

/*
 * Maps GTA VI 1.0.2.1 PLAYER::_GET_PLAYER_CHARACTER_HASH (0x6BB683FC651CCE47)
 * persCharHash values to protagonist display names.
 */
[[nodiscard]] constexpr std::string_view protagonist_name_from_hash(uint32_t pers_char_hash) noexcept
{
    if (pers_char_hash == kPersCharJason)
        return "Jason";
    if (pers_char_hash == kPersCharLucia)
        return "Lucia";
    return "Unknown";
}

/*
 * Formats a concise single-line telemetry summary suitable for log lines or a
 * compact top-bar HUD strip.
 */
[[nodiscard]] inline std::string format_telemetry_line(const TelemetrySnapshot& snap)
{
    const std::string_view protagonist = protagonist_name_from_hash(snap.protagonist_hash);
    const std::string_view region = classify_leonida_region(snap.pos_x, snap.pos_y);
    const float pos_x = sanitize_finite(snap.pos_x);
    const float pos_y = sanitize_finite(snap.pos_y);
    const float pos_z = sanitize_finite(snap.pos_z);
    const float hdg_deg = radians_to_degrees_360(snap.heading_rad);
    const std::string_view compass = compass_label_from_degrees(hdg_deg);

    const float speed_mps = snap.in_vehicle
                                ? sanitize_non_negative_speed(snap.vehicle_speed_mps)
                                : velocity_magnitude_3d(snap.vel_x, snap.vel_y, snap.vel_z);
    const float mph = speed_mps_to_mph(speed_mps);
    const float kph = speed_mps_to_kph(speed_mps);
    const int32_t hours = clamp_clock_value(snap.clock_hours, 23);
    const int32_t minutes = clamp_clock_value(snap.clock_minutes, 59);

    std::array<char, 256> buf{};
    const int written = std::snprintf(
        buf.data(), buf.size(),
        "[%.*s | %.*s] pos=(%.1f, %.1f, %.1f) | hdg=%.1f deg (%.*s) | "
        "%.1f MPH (%.1f KPH) [%s] | HP %d/%d | W%d | %02d:%02d",
        static_cast<int>(protagonist.size()), protagonist.data(),
        static_cast<int>(region.size()), region.data(),
        static_cast<double>(pos_x), static_cast<double>(pos_y),
        static_cast<double>(pos_z),
        static_cast<double>(hdg_deg),
        static_cast<int>(compass.size()), compass.data(),
        static_cast<double>(mph), static_cast<double>(kph),
        snap.in_vehicle ? "VEH" : "FOOT",
        snap.health, snap.max_health,
        snap.wanted_level,
        hours, minutes);

    if (written <= 0)
        return {};
    const auto len = static_cast<std::size_t>(written) < buf.size()
                         ? static_cast<std::size_t>(written)
                         : buf.size() - 1u;
    return std::string(buf.data(), len);
}

/*
 * Formats a structured multi-line HUD card for overlay panels or diagnostics.
 */
[[nodiscard]] inline std::string format_telemetry_hud(const TelemetrySnapshot& snap)
{
    const std::string_view protagonist = protagonist_name_from_hash(snap.protagonist_hash);
    const std::string_view region = classify_leonida_region(snap.pos_x, snap.pos_y);
    const float pos_x = sanitize_finite(snap.pos_x);
    const float pos_y = sanitize_finite(snap.pos_y);
    const float pos_z = sanitize_finite(snap.pos_z);
    const float heading_rad = sanitize_finite(snap.heading_rad);
    const float hdg_deg = radians_to_degrees_360(heading_rad);
    const float bearing_deg = heading_rad_to_compass_bearing_deg(heading_rad);
    const std::string_view compass = compass_label_from_degrees(hdg_deg);

    const float vel_mag_mps = velocity_magnitude_3d(snap.vel_x, snap.vel_y, snap.vel_z);
    const float primary_mps =
        snap.in_vehicle ? sanitize_non_negative_speed(snap.vehicle_speed_mps) : vel_mag_mps;
    const float mph = speed_mps_to_mph(primary_mps);
    const float kph = speed_mps_to_kph(primary_mps);
    const int32_t hours = clamp_clock_value(snap.clock_hours, 23);
    const int32_t minutes = clamp_clock_value(snap.clock_minutes, 59);

    std::array<char, 512> buf{};
    const int written = std::snprintf(
        buf.data(), buf.size(),
        "VISE TELEMETRY HUD (GTA VI 1.0.2.1)\n"
        "Protagonist : %.*s (0x%08X)\n"
        "Region      : %.*s\n"
        "Position    : X=%.2f  Y=%.2f  Z=%.2f\n"
        "Heading     : %.1f deg %.*s (bearing %.1f deg | %.3f rad)\n"
        "Speed       : %.1f MPH / %.1f KPH (%s, |v|=%.2f m/s)\n"
        "Status      : HP %d/%d | Wanted %d | Clock %02d:%02d",
        static_cast<int>(protagonist.size()), protagonist.data(),
        snap.protagonist_hash,
        static_cast<int>(region.size()), region.data(),
        static_cast<double>(pos_x), static_cast<double>(pos_y),
        static_cast<double>(pos_z),
        static_cast<double>(hdg_deg),
        static_cast<int>(compass.size()), compass.data(),
        static_cast<double>(bearing_deg),
        static_cast<double>(heading_rad),
        static_cast<double>(mph), static_cast<double>(kph),
        snap.in_vehicle ? "Vehicle" : "On Foot",
        static_cast<double>(vel_mag_mps),
        snap.health, snap.max_health,
        snap.wanted_level,
        hours, minutes);

    if (written <= 0)
        return {};
    const auto len = static_cast<std::size_t>(written) < buf.size()
                         ? static_cast<std::size_t>(written)
                         : buf.size() - 1u;
    return std::string(buf.data(), len);
}

} /* namespace vise::telemetry */
