#include "telemetry_math.hpp"

#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <string_view>

namespace {

int g_failures = 0;

void check_true(bool cond, const char* expr, int line)
{
    if (!cond) {
        std::fprintf(stderr, "FAIL [line %d]: %s\n", line, expr);
        ++g_failures;
    }
}

void check_near(float actual, float expected, float eps, const char* expr, int line)
{
    if (!std::isfinite(actual) || std::fabs(actual - expected) > eps) {
        std::fprintf(stderr, "FAIL [line %d]: %s -> actual=%.6f expected=%.6f (eps=%.6f)\n",
                     line, expr, static_cast<double>(actual), static_cast<double>(expected),
                     static_cast<double>(eps));
        ++g_failures;
    }
}

void check_str_eq(std::string_view actual, std::string_view expected, const char* expr, int line)
{
    if (actual != expected) {
        std::fprintf(stderr, "FAIL [line %d]: %s -> actual=\"%.*s\" expected=\"%.*s\"\n",
                     line, expr,
                     static_cast<int>(actual.size()), actual.data(),
                     static_cast<int>(expected.size()), expected.data());
        ++g_failures;
    }
}

#define CHECK(expr) check_true((expr), #expr, __LINE__)
#define CHECK_NEAR(actual, expected, eps) check_near((actual), (expected), (eps), #actual, __LINE__)
#define CHECK_STR(actual, expected) check_str_eq((actual), (expected), #actual, __LINE__)

void test_radians_and_compass()
{
    using namespace vise::telemetry;

    // Cardinal radian edge cases (ENTITY::GET_ENTITY_HEADING 0x91D0AAF83DCF226A returns radians)
    CHECK_NEAR(radians_to_degrees_360(0.0f), 0.0f, 1e-4f);
    CHECK_NEAR(radians_to_degrees_360(kPi * 0.5f), 90.0f, 1e-3f);
    CHECK_NEAR(radians_to_degrees_360(kPi), 180.0f, 1e-3f);
    CHECK_NEAR(radians_to_degrees_360(-kPi * 0.5f), 270.0f, 1e-3f);

    // Full-turn and multi-turn wraparound
    CHECK_NEAR(radians_to_degrees_360(kTwoPi), 0.0f, 1e-3f);
    CHECK_NEAR(radians_to_degrees_360(-kTwoPi), 0.0f, 1e-3f);
    CHECK_NEAR(radians_to_degrees_360(4.5f * kPi), 90.0f, 1e-3f);
    CHECK_NEAR(radians_to_degrees_360(-3.5f * kPi), 90.0f, 1e-3f);

    // Tiny negative float must not wrap to 360.0f
    const float tiny_neg = radians_to_degrees_360(-1.0e-9f);
    CHECK(tiny_neg >= 0.0f && tiny_neg < 360.0f);

    // Non-finite inputs must degrade safely to 0.0f / "N"
    CHECK_NEAR(radians_to_degrees_360(std::numeric_limits<float>::quiet_NaN()), 0.0f, 1e-6f);
    CHECK_NEAR(radians_to_degrees_360(std::numeric_limits<float>::infinity()), 0.0f, 1e-6f);
    CHECK_STR(compass_label_from_radians(std::numeric_limits<float>::quiet_NaN()), "N");

    // 8-way compass labels (RAGE CCW heading from +Y North)
    CHECK_STR(compass_label_from_radians(0.0f), "N");
    CHECK_STR(compass_label_from_radians(kPi * 0.25f), "NW");
    CHECK_STR(compass_label_from_radians(kPi * 0.5f), "W");
    CHECK_STR(compass_label_from_radians(kPi * 0.75f), "SW");
    CHECK_STR(compass_label_from_radians(kPi), "S");
    CHECK_STR(compass_label_from_radians(kPi * 1.25f), "SE");
    CHECK_STR(compass_label_from_radians(-kPi * 0.5f), "E");
    CHECK_STR(compass_label_from_radians(-kPi * 0.25f), "NE");
    CHECK_STR(compass_label_from_radians(kTwoPi), "N");

    // Sector boundary wraparound around 360 deg
    CHECK_STR(compass_label_from_degrees(359.0f), "N");
    CHECK_STR(compass_label_from_degrees(22.4f), "N");
    CHECK_STR(compass_label_from_degrees(22.6f), "NW");
    CHECK_STR(compass_label_from_degrees(337.4f), "NE");
    CHECK_STR(compass_label_from_degrees(337.6f), "N");

    // Clockwise navigational bearing helper (0=N, 90=E, 180=S, 270=W)
    CHECK_NEAR(heading_rad_to_compass_bearing_deg(0.0f), 0.0f, 1e-3f);
    CHECK_NEAR(heading_rad_to_compass_bearing_deg(-kPi * 0.5f), 90.0f, 1e-3f);
    CHECK_NEAR(heading_rad_to_compass_bearing_deg(kPi), 180.0f, 1e-3f);
    CHECK_NEAR(heading_rad_to_compass_bearing_deg(kPi * 0.5f), 270.0f, 1e-3f);
}

void test_speed_and_velocity()
{
    using namespace vise::telemetry;

    CHECK_NEAR(speed_mps_to_mph(0.0f), 0.0f, 1e-6f);
    CHECK_NEAR(speed_mps_to_kph(0.0f), 0.0f, 1e-6f);

    // 10 m/s == 36.0 km/h == ~22.3694 mph
    CHECK_NEAR(speed_mps_to_kph(10.0f), 36.0f, 1e-4f);
    CHECK_NEAR(speed_mps_to_mph(10.0f), 22.36936f, 1e-3f);

    // 3-4-12 Pythagorean quadruple -> |v| = 13 m/s
    CHECK_NEAR(velocity_magnitude_3d(3.0f, 4.0f, 12.0f), 13.0f, 1e-4f);
    CHECK_NEAR(velocity_magnitude_3d(-3.0f, -4.0f, 0.0f), 5.0f, 1e-4f);
    CHECK_NEAR(velocity_magnitude_3d(0.0f, 0.0f, 0.0f), 0.0f, 1e-6f);

    // Non-finite guards
    CHECK_NEAR(speed_mps_to_mph(std::numeric_limits<float>::quiet_NaN()), 0.0f, 1e-6f);
    CHECK_NEAR(speed_mps_to_kph(std::numeric_limits<float>::infinity()), 0.0f, 1e-6f);
    CHECK_NEAR(velocity_magnitude_3d(1.0f, std::numeric_limits<float>::quiet_NaN(), 2.0f), 0.0f, 1e-6f);
}

void test_leonida_regions()
{
    using namespace vise::telemetry;

    // Exact playable bounds corners
    CHECK(is_within_leonida_bounds(kLeonidaMinX, kLeonidaMinY));
    CHECK(is_within_leonida_bounds(kLeonidaMaxX, kLeonidaMaxY));
    CHECK(!is_within_leonida_bounds(kLeonidaMinX - 0.5f, 0.0f));
    CHECK(!is_within_leonida_bounds(kLeonidaMaxX + 0.5f, 0.0f));
    CHECK(!is_within_leonida_bounds(0.0f, kLeonidaMinY - 0.5f));
    CHECK(!is_within_leonida_bounds(0.0f, kLeonidaMaxY + 0.5f));
    CHECK(!is_within_leonida_bounds(std::numeric_limits<float>::quiet_NaN(), 0.0f));

    // Verified 1.0.2.1 Vice City landmarks
    CHECK_STR(classify_leonida_region(-1102.213f, 789.837f), "Vice City");
    CHECK_STR(classify_leonida_region(-488.0f, 1252.0f), "Vice City");
    CHECK_STR(classify_leonida_region(-16.9f, -905.0f), "Vice City");
    CHECK_STR(classify_leonida_region(-1745.37f, -1799.07f), "Vice City");

    // Verified 1.0.2.1 Vice Beach & Vice Keys landmarks
    CHECK_STR(classify_leonida_region(123.02f, -1631.72f), "Vice Beach / Keys");
    CHECK_STR(classify_leonida_region(-2275.58f, -5708.98f), "Vice Beach / Keys");
    CHECK_STR(classify_leonida_region(-998.343f, -5725.017f), "Vice Beach / Keys");

    // Verified 1.0.2.1 South Coast & Grassrivers landmarks
    CHECK_STR(classify_leonida_region(-3066.57f, -3686.25f), "South Coast");
    CHECK_STR(classify_leonida_region(-4495.0f, -3739.0f), "South Coast");

    // Verified 1.0.2.1 Port Gellhorn landmark
    CHECK_STR(classify_leonida_region(-6373.7f, 3844.0f), "Port Gellhorn");

    // Verified 1.0.2.1 Leonida Highlands / Ambrosia / Mt. Kalaga landmarks
    CHECK_STR(classify_leonida_region(-3028.18f, 3960.15f), "Leonida Highlands");
    CHECK_STR(classify_leonida_region(-5366.2f, 3482.3f), "Leonida Highlands");
    CHECK_STR(classify_leonida_region(-2868.0f, 6081.0f), "Leonida Highlands");

    // Out of bounds
    CHECK_STR(classify_leonida_region(-12000.0f, 0.0f), "Out of Bounds");
    CHECK_STR(classify_leonida_region(5000.0f, 0.0f), "Out of Bounds");
    CHECK_STR(classify_leonida_region(0.0f, -9000.0f), "Out of Bounds");
    CHECK_STR(classify_leonida_region(0.0f, 11000.0f), "Out of Bounds");
    CHECK_STR(classify_leonida_region(std::numeric_limits<float>::infinity(), 0.0f), "Out of Bounds");
}

void test_protagonist_mapping()
{
    using namespace vise::telemetry;

    CHECK_STR(protagonist_name_from_hash(0x072B3FF4u), "Jason");
    CHECK_STR(protagonist_name_from_hash(0xD058819Fu), "Lucia");
    CHECK_STR(protagonist_name_from_hash(0x00000000u), "Unknown");
    CHECK_STR(protagonist_name_from_hash(0xDEADBEEFu), "Unknown");
}

void test_formatting()
{
    using namespace vise::telemetry;

    TelemetrySnapshot snap{};
    snap.protagonist_hash = kPersCharLucia;
    snap.pos_x = -1102.2f;
    snap.pos_y = 789.8f;
    snap.pos_z = 5.5f;
    snap.vel_x = 12.0f;
    snap.vel_y = 16.0f;
    snap.vel_z = 0.0f;
    snap.heading_rad = -kPi * 0.5f; /* 270 deg CCW -> East */
    snap.vehicle_speed_mps = 25.0f; /* 90.0 KPH / ~55.9 MPH */
    snap.in_vehicle = true;
    snap.health = 185;
    snap.max_health = 200;
    snap.wanted_level = 2;
    snap.clock_hours = 18;
    snap.clock_minutes = 30;
    snap.valid = true;

    const std::string line = format_telemetry_line(snap);
    CHECK(line.find("Lucia") != std::string::npos);
    CHECK(line.find("Vice City") != std::string::npos);
    CHECK(line.find("270.0 deg (E)") != std::string::npos);
    CHECK(line.find("90.0 KPH") != std::string::npos);
    CHECK(line.find("[VEH]") != std::string::npos);
    CHECK(line.find("HP 185/200") != std::string::npos);
    CHECK(line.find("W2") != std::string::npos);
    CHECK(line.find("18:30") != std::string::npos);
    CHECK(line.find('\n') == std::string::npos);

    const std::string hud = format_telemetry_hud(snap);
    CHECK(hud.find("VISE TELEMETRY HUD") != std::string::npos);
    CHECK(hud.find("Lucia (0xD058819F)") != std::string::npos);
    CHECK(hud.find("Region      : Vice City") != std::string::npos);
    CHECK(hud.find("bearing 90.0 deg") != std::string::npos);
    CHECK(hud.find("Vehicle") != std::string::npos);
    CHECK(hud.find("|v|=20.00 m/s") != std::string::npos);
    CHECK(hud.find('\n') != std::string::npos);

    // On-foot Jason in Port Gellhorn
    TelemetrySnapshot foot{};
    foot.protagonist_hash = kPersCharJason;
    foot.pos_x = -6373.7f;
    foot.pos_y = 3844.0f;
    foot.pos_z = 17.5f;
    foot.vel_x = 3.0f;
    foot.vel_y = 4.0f;
    foot.vel_z = 0.0f;
    foot.heading_rad = 0.0f;
    foot.in_vehicle = false;
    foot.health = 200;
    foot.max_health = 200;
    foot.wanted_level = 0;
    foot.clock_hours = 9;
    foot.clock_minutes = 5;
    foot.valid = true;

    const std::string foot_line = format_telemetry_line(foot);
    CHECK(foot_line.find("Jason") != std::string::npos);
    CHECK(foot_line.find("Port Gellhorn") != std::string::npos);
    CHECK(foot_line.find("0.0 deg (N)") != std::string::npos);
    CHECK(foot_line.find("18.0 KPH") != std::string::npos);
    CHECK(foot_line.find("[FOOT]") != std::string::npos);
    CHECK(foot_line.find("09:05") != std::string::npos);

    // Adversarial non-finite coordinates, negative speed, and out-of-range clock must sanitize cleanly
    TelemetrySnapshot bad{};
    bad.pos_x = std::numeric_limits<float>::quiet_NaN();
    bad.pos_y = std::numeric_limits<float>::infinity();
    bad.pos_z = -std::numeric_limits<float>::infinity();
    bad.heading_rad = std::numeric_limits<float>::quiet_NaN();
    bad.vehicle_speed_mps = -15.0f;
    bad.in_vehicle = true;
    bad.clock_hours = 99;
    bad.clock_minutes = -4;

    const std::string bad_line = format_telemetry_line(bad);
    CHECK(bad_line.find("Out of Bounds") != std::string::npos);
    CHECK(bad_line.find("pos=(0.0, 0.0, 0.0)") != std::string::npos);
    CHECK(bad_line.find("0.0 MPH (0.0 KPH)") != std::string::npos);
    CHECK(bad_line.find("23:00") != std::string::npos);
    CHECK(bad_line.find("nan") == std::string::npos);
    CHECK(bad_line.find("inf") == std::string::npos);

    const std::string bad_hud = format_telemetry_hud(bad);
    CHECK(bad_hud.find("0.000 rad") != std::string::npos);
    CHECK(bad_hud.find("Clock 23:00") != std::string::npos);
    CHECK(bad_hud.find("nan") == std::string::npos);
    CHECK(bad_hud.find("inf") == std::string::npos);
}

} // namespace

int main()
{
    test_radians_and_compass();
    test_speed_and_velocity();
    test_leonida_regions();
    test_protagonist_mapping();
    test_formatting();

    if (g_failures != 0) {
        std::fprintf(stderr, "telemetry_math_tests: %d failure(s)\n", g_failures);
        return 1;
    }

    std::printf("telemetry_math_tests: all checks passed\n");
    return 0;
}
