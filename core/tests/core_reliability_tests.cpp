#include <vise/profile.hpp>
#include <vise/script_tick_scheduler.hpp>

#include "core_test_paths.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <string_view>
#include <system_error>

extern "C" int vise_core_runtime_c11_header_check(void);

namespace {

using vise::core::ProfileDirectoryLoadResult;
using vise::core::RichThreadPin;
using vise::core::ScriptTickDecision;
using vise::core::ScriptTickScheduler;
using vise::core::is_dispatch_decision;
using vise::core::is_json_schema_document;
using vise::core::is_native_map_filename;
using vise::core::is_profile_schema_filename;
using vise::core::load_profiles_from_directory;

using Clock = ScriptTickScheduler::Clock;
using Duration = ScriptTickScheduler::Duration;
using TimePoint = ScriptTickScheduler::TimePoint;
using ms = std::chrono::milliseconds;
using us = std::chrono::microseconds;

#define CHECK(...)                                                                \
    do {                                                                          \
        if (!(__VA_ARGS__)) {                                                     \
            std::fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #__VA_ARGS__); \
            return false;                                                         \
        }                                                                         \
    } while (false)

constexpr std::string_view kValidProfileJson = R"json({
  "schema": "vise.profile.v1",
  "build": "1.0.2.1",
  "executable": "game_scarlett_master.exe",
  "sha256": "e95020b2fa4a721db3df59fdecf75621730ac559d8835252f6c3b658d5a08993",
  "pe_image_size": 184995840,
  "coff_timestamp": "0x6AF783D4",
  "validation": {
    "identity": "local_file_verified",
    "integration": "not_verified"
  },
  "host": {
    "adapter": null,
    "approved_runner_builds": []
  },
  "capabilities": []
}
)json";

constexpr std::string_view kJsonSchemaDoc = R"json({
  "$schema": "https://json-schema.org/draft/2020-12/schema",
  "title": "VISE build profile",
  "type": "object"
}
)json";

constexpr std::string_view kNativeMapDoc = R"json({
  "schema": "vise.natives.v1",
  "build": "1.0.2.1",
  "natives": []
}
)json";

class ScopedTempDir {
public:
    ScopedTempDir() = default;

    ~ScopedTempDir()
    {
        if (!path_.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(path_, ec);
        }
    }

    ScopedTempDir(const ScopedTempDir&) = delete;
    ScopedTempDir& operator=(const ScopedTempDir&) = delete;

    bool create(std::string_view prefix)
    {
        std::error_code ec;
        const auto base = std::filesystem::temp_directory_path(ec);
        if (ec)
            return false;

        const auto stamp = static_cast<unsigned long long>(
            Clock::now().time_since_epoch().count());
        for (unsigned attempt = 0; attempt < 128u; ++attempt) {
            const auto candidate = base / (std::string(prefix) + "-" +
                                           std::to_string(stamp) + "-" +
                                           std::to_string(attempt));
            if (std::filesystem::create_directory(candidate, ec) && !ec) {
                path_ = candidate;
                return true;
            }
            ec.clear();
        }
        return false;
    }

    const std::filesystem::path& path() const noexcept
    {
        return path_;
    }

private:
    std::filesystem::path path_;
};

bool write_text_file(const std::filesystem::path& path, std::string_view content)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out)
        return false;
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    return out.good();
}

ScriptTickScheduler make_60hz_scheduler()
{
    ScriptTickScheduler sched{};
    const auto interval = std::chrono::duration_cast<ScriptTickScheduler::Duration>(
        std::chrono::duration<double>(1.0 / 60.0));
    sched.reset(interval);
    return sched;
}

bool test_scheduler_60fps()
{
    auto sched = make_60hz_scheduler();
    const TimePoint t0 = TimePoint{} + ms(1000);

    // Frame 0: ambient script arrives first -> defers; rich script 1ms later -> dispatches immediately.
    CHECK(sched.evaluate(t0, true, false, false) == ScriptTickDecision::defer);
    CHECK(sched.deferring);
    CHECK(sched.deferred_calls == 1u);

    CHECK(sched.evaluate(t0 + ms(1), true, true, true) == ScriptTickDecision::dispatch_rich);
    CHECK(!sched.deferring);
    CHECK(sched.deferred_calls == 0u);
    const double dt0 = sched.commit_dispatch(t0 + ms(1));
    CHECK(dt0 >= 0.001 && dt0 <= 0.25);

    // Within the 16.6ms tick interval: not due even for a rich script.
    CHECK(sched.evaluate(t0 + ms(10), true, true, true) == ScriptTickDecision::not_due);
    CHECK(!sched.deferring);

    // Frame 1 at +17ms: rich script arrives first -> dispatches immediately without deferring.
    const TimePoint f1 = t0 + ms(18);
    CHECK(sched.evaluate(f1, true, true, true) == ScriptTickDecision::dispatch_rich);
    const double dt1 = sched.commit_dispatch(f1);
    CHECK(dt1 > 0.015 && dt1 < 0.020);

    return true;
}

bool test_scheduler_20fps()
{
    auto sched = make_60hz_scheduler();
    TimePoint now = TimePoint{} + ms(1000);

    // Initial rich tick to establish clock cadence.
    CHECK(sched.evaluate(now, true, true, true) == ScriptTickDecision::dispatch_rich);
    (void)sched.commit_dispatch(now);

    // Simulate 10 consecutive 20 FPS (50ms frame time) frames.
    // On every frame, `now - next_tick` is ~33ms..50ms (would have triggered old 3*tick fallback!).
    for (int frame = 0; frame < 10; ++frame) {
        now += ms(50);

        // Multiple ambient scripts tick at the start of the frame burst.
        CHECK(sched.evaluate(now, true, false, false) == ScriptTickDecision::defer);
        CHECK(sched.deferring);
        CHECK(sched.deferred_calls == 1u);

        CHECK(sched.evaluate(now + us(500), true, false, false) == ScriptTickDecision::defer);
        CHECK(sched.evaluate(now + ms(1), true, false, false) == ScriptTickDecision::defer);

        // Rich gameplay script arrives 2ms into the burst and must STILL be chosen.
        const TimePoint rich_at = now + ms(2);
        CHECK(sched.evaluate(rich_at, true, true, true) == ScriptTickDecision::dispatch_rich);
        CHECK(!sched.deferring);
        CHECK(sched.deferred_calls == 0u);

        const double dt = sched.commit_dispatch(rich_at);
        CHECK(dt >= 0.049 && dt <= 0.055);
    }

    return true;
}

bool test_scheduler_5fps()
{
    auto sched = make_60hz_scheduler();
    TimePoint now = TimePoint{} + ms(1000);

    CHECK(sched.evaluate(now, true, true, true) == ScriptTickDecision::dispatch_rich);
    (void)sched.commit_dispatch(now);

    // Simulate 5 FPS (200ms frame gap): `now - next_tick` is ~183ms!
    for (int frame = 0; frame < 5; ++frame) {
        now += ms(200);

        // Ambient scripts arrive at +0ms, +1ms after the 200ms gap -> MUST defer, NOT fallback!
        CHECK(sched.evaluate(now, true, false, false) == ScriptTickDecision::defer);
        CHECK(sched.evaluate(now + ms(1), true, false, false) == ScriptTickDecision::defer);
        CHECK(sched.deferring);
        CHECK(sched.deferred_calls == 2u);

        // Rich script arriving 2ms after the 200ms gap MUST still win over ambient scripts!
        const TimePoint rich_at = now + ms(2);
        CHECK(sched.evaluate(rich_at, true, true, true) == ScriptTickDecision::dispatch_rich);
        CHECK(!sched.deferring);
        CHECK(sched.deferred_calls == 0u);

        const double dt = sched.commit_dispatch(rich_at);
        CHECK(dt >= 0.199 && dt <= 0.205);
    }

    return true;
}

bool test_scheduler_ped_only_deferral()
{
    auto sched = make_60hz_scheduler();
    const TimePoint t0 = TimePoint{} + ms(5000);

    // First call is ped-only -> starts deferring to give a full ped+obj script a chance.
    CHECK(sched.evaluate(t0, true, true, false) == ScriptTickDecision::defer);
    CHECK(sched.evaluate(t0 + ms(14), true, true, false) == ScriptTickDecision::defer);

    // At >= 15ms since first_deferred_at, ped-only script dispatches cleanly.
    CHECK(sched.evaluate(t0 + ms(15), true, true, false) == ScriptTickDecision::dispatch_ped_only);
    CHECK(!sched.deferring);
    CHECK(sched.deferred_calls == 0u);
    (void)sched.commit_dispatch(t0 + ms(15));

    return true;
}

bool test_scheduler_veh_task_preference()
{
    auto sched = make_60hz_scheduler();
    const TimePoint t0 = TimePoint{} + ms(6000);

    // Script with ped+obj but WITHOUT veh_task (needed by VI_GIVE_ITEM_TO_PED_ASYNC)
    // must defer initially so a full ped+obj+veh script wins.
    CHECK(sched.evaluate(t0, true, true, true, false) == ScriptTickDecision::defer);
    CHECK(sched.deferring);
    CHECK(sched.evaluate(t0 + ms(2), true, true, true, true) == ScriptTickDecision::dispatch_rich);
    CHECK(!sched.deferring);
    (void)sched.commit_dispatch(t0 + ms(2));

    // If no full ped+obj+veh script arrives within 15ms, partial ped+obj still dispatches.
    const TimePoint t1 = t0 + ms(30);
    CHECK(sched.evaluate(t1, true, true, true, false) == ScriptTickDecision::defer);
    CHECK(sched.evaluate(t1 + ms(14), true, true, true, false) == ScriptTickDecision::defer);
    CHECK(sched.evaluate(t1 + ms(15), true, true, true, false) == ScriptTickDecision::dispatch_ped_only);
    (void)sched.commit_dispatch(t1 + ms(15));

    return true;
}

bool test_scheduler_main_menu_time_fallback()
{
    auto sched = make_60hz_scheduler();
    const TimePoint t0 = TimePoint{} + ms(2000);

    // Even after an arbitrarily large gap, the first non-rich call anchors `first_deferred_at`.
    CHECK(sched.evaluate(t0, true, false, false) == ScriptTickDecision::defer);
    CHECK(sched.evaluate(t0 + ms(35), true, false, false) == ScriptTickDecision::defer);
    CHECK(sched.evaluate(t0 + ms(79), true, false, false) == ScriptTickDecision::defer);

    // At >= 80ms real wall-clock wait within deferral window, fallback fires.
    const auto decision = sched.evaluate(t0 + ms(80), true, false, false);
    CHECK(decision == ScriptTickDecision::dispatch_fallback);
    CHECK(is_dispatch_decision(decision));
    CHECK(!sched.deferring);
    CHECK(sched.deferred_calls == 0u);
    (void)sched.commit_dispatch(t0 + ms(80));

    return true;
}

bool test_scheduler_main_menu_call_count_fallback()
{
    auto sched = make_60hz_scheduler();
    const TimePoint t0 = TimePoint{} + ms(3000);

    // 255 non-rich calls within < 3ms must all defer (handles 100+ active ambient scripts per frame).
    for (uint32_t i = 1u; i <= 255u; ++i) {
        const auto decision = sched.evaluate(t0 + us(i * 10u), true, false, false);
        CHECK(decision == ScriptTickDecision::defer);
        CHECK(sched.deferring);
        CHECK(sched.deferred_calls == i);
    }

    // 256th non-rich call triggers fallback even if < 80ms elapsed.
    const auto decision = sched.evaluate(t0 + us(2560u), true, false, false);
    CHECK(decision == ScriptTickDecision::dispatch_fallback);
    CHECK(!sched.deferring);
    CHECK(sched.deferred_calls == 0u);
    (void)sched.commit_dispatch(t0 + us(2560u));

    return true;
}

bool test_scheduler_non_running_vm_never_rich()
{
    auto sched = make_60hz_scheduler();
    const TimePoint t0 = TimePoint{} + ms(4000);

    // A non-running VM (vm_state != 1) must not be treated as rich even if task flags are set.
    CHECK(sched.evaluate(t0, false, true, true) == ScriptTickDecision::defer);
    CHECK(sched.evaluate(t0 + ms(16), false, true, false) == ScriptTickDecision::defer);
    CHECK(sched.evaluate(t0 + ms(80), false, false, false) == ScriptTickDecision::dispatch_fallback);
    return true;
}

constexpr uintptr_t kRichThreadA = 0xA100u;
constexpr uintptr_t kRichThreadB = 0xB200u;
constexpr uintptr_t kAmbientThread = 0xC300u;

bool test_rich_pin_skips_non_pinned_and_dispatches_pinned()
{
    auto sched = make_60hz_scheduler();
    auto& pin = sched.rich_pin;
    const auto interval = sched.tick_interval;
    const TimePoint t0 = TimePoint{} + ms(1000);

    int probes = 0;
    CHECK(pin.observe(t0, interval, kAmbientThread, true) == RichThreadPin::Gate::proceed);
    ++probes;
    pin.note_probed(t0, kAmbientThread, false);
    CHECK(pin.pinned == 0u);

    CHECK(pin.observe(t0 + ms(1), interval, kRichThreadA, true) == RichThreadPin::Gate::proceed);
    ++probes;
    CHECK(sched.evaluate(t0 + ms(1), true, true, true, true) == ScriptTickDecision::dispatch_rich);
    pin.note_probed(t0 + ms(1), kRichThreadA, true);
    (void)sched.commit_dispatch(t0 + ms(1));
    CHECK(pin.pinned == kRichThreadA);
    CHECK(pin.seen_valid);
    CHECK(pin.qualified_valid);

    const TimePoint t1 = t0 + ms(18);
    const int probes_before_skip = probes;
    CHECK(pin.observe(t1, interval, kAmbientThread, true) == RichThreadPin::Gate::skip);
    CHECK(pin.observe(t1 + us(100), interval, kRichThreadB, true) == RichThreadPin::Gate::skip);
    CHECK(probes == probes_before_skip);
    CHECK(pin.pinned == kRichThreadA);

    CHECK(pin.observe(t1 + us(200), interval, kRichThreadA, true) == RichThreadPin::Gate::proceed);
    ++probes;
    CHECK(sched.evaluate(t1 + us(200), true, true, true, true) == ScriptTickDecision::dispatch_rich);
    pin.note_probed(t1 + us(200), kRichThreadA, true);
    (void)sched.commit_dispatch(t1 + us(200));
    CHECK(pin.pinned == kRichThreadA);
    CHECK(probes == probes_before_skip + 1);

    // A tick that is not due must not be treated as a skip of the probe path,
    // and must not drop a live pin.
    CHECK(pin.observe(t1 + ms(1), interval, kAmbientThread, false) == RichThreadPin::Gate::proceed);
    CHECK(pin.pinned == kRichThreadA);
    return true;
}

bool test_rich_pin_fallback_reacquires()
{
    auto sched = make_60hz_scheduler();
    auto& pin = sched.rich_pin;
    const auto interval = sched.tick_interval;
    const auto window = RichThreadPin::fallback_window(interval);
    CHECK(window >= ms(50));
    CHECK(window >= interval * RichThreadPin::kFallbackIntervals);

    const TimePoint t0 = TimePoint{} + ms(2000);
    pin.note_probed(t0, kRichThreadA, true);

    const TimePoint inside = t0 + window - ms(1);
    CHECK(pin.observe(inside, interval, kAmbientThread, true) == RichThreadPin::Gate::skip);
    CHECK(pin.pinned == kRichThreadA);

    // The pinned thread never comes back (mission end, load, session change).
    const TimePoint expired = t0 + window;
    CHECK(pin.observe(expired, interval, kRichThreadB, true) == RichThreadPin::Gate::proceed);
    CHECK(pin.pinned == 0u);
    CHECK(!pin.qualified_valid);

    CHECK(sched.evaluate(expired, true, true, true, true) == ScriptTickDecision::dispatch_rich);
    pin.note_probed(expired, kRichThreadB, true);
    (void)sched.commit_dispatch(expired);
    CHECK(pin.pinned == kRichThreadB);
    CHECK(pin.observe(expired + ms(1), interval, kRichThreadA, true) == RichThreadPin::Gate::skip);
    CHECK(pin.observe(expired + ms(1), interval, kRichThreadB, true) == RichThreadPin::Gate::proceed);
    return true;
}

bool test_rich_pin_clears_when_no_longer_rich_or_context_fails()
{
    auto sched = make_60hz_scheduler();
    auto& pin = sched.rich_pin;
    const auto interval = sched.tick_interval;
    const auto window = RichThreadPin::fallback_window(interval);
    const TimePoint t0 = TimePoint{} + ms(3000);

    // Reused address, or the script lost ped/obj/veh: the due probe of that
    // one pointer clears the pin before any other thread is considered.
    pin.note_probed(t0, kRichThreadA, true);
    CHECK(pin.observe(t0 + ms(16), interval, kRichThreadA, true) == RichThreadPin::Gate::proceed);
    pin.note_probed(t0 + ms(16), kRichThreadA, false);
    CHECK(pin.pinned == 0u);
    CHECK(pin.observe(t0 + ms(16), interval, kRichThreadB, true) == RichThreadPin::Gate::proceed);
    pin.note_probed(t0 + ms(16), kRichThreadB, true);
    CHECK(pin.pinned == kRichThreadB);

    // script_context misses must not refresh qualification. Not-due visits keep
    // the thread "seen" but the pin still dies at the fallback window.
    const TimePoint q = t0 + ms(100);
    pin.note_probed(q, kRichThreadA, true);
    CHECK(pin.pinned == kRichThreadA);
    const TimePoint almost = q + window - ms(1);
    CHECK(pin.observe(almost, interval, kRichThreadA, false) == RichThreadPin::Gate::proceed);
    CHECK(pin.pinned == kRichThreadA);
    CHECK(pin.observe(almost, interval, kAmbientThread, true) == RichThreadPin::Gate::skip);

    CHECK(pin.observe(almost, interval, kRichThreadA, true) == RichThreadPin::Gate::proceed);
    pin.note_context_blocked(almost, interval, kRichThreadA);
    CHECK(pin.pinned == kRichThreadA);

    const TimePoint expired = q + window;
    CHECK(pin.observe(expired, interval, kRichThreadA, true) == RichThreadPin::Gate::proceed);
    pin.note_context_blocked(expired, interval, kRichThreadA);
    CHECK(pin.pinned == 0u);
    CHECK(pin.observe(expired, interval, kAmbientThread, true) == RichThreadPin::Gate::proceed);

    // A not-due visit at the deadline drops the pin on its own.
    pin.note_probed(expired + ms(5), kRichThreadA, true);
    CHECK(pin.observe(expired + ms(5) + window, interval, kRichThreadA, false) ==
          RichThreadPin::Gate::proceed);
    CHECK(pin.pinned == 0u);
    return true;
}

bool test_rich_pin_reset_clears()
{
    auto sched = make_60hz_scheduler();
    const auto interval = sched.tick_interval;
    const TimePoint t0 = TimePoint{} + ms(4000);
    sched.rich_pin.note_probed(t0, kRichThreadA, true);
    CHECK(sched.rich_pin.pinned == kRichThreadA);

    sched.reset(interval);
    CHECK(sched.rich_pin.pinned == 0u);
    CHECK(!sched.rich_pin.seen_valid);
    CHECK(!sched.rich_pin.qualified_valid);
    CHECK(sched.rich_pin.observe(t0 + ms(1), interval, kAmbientThread, true) ==
          RichThreadPin::Gate::proceed);

    sched.rich_pin.note_probed(t0 + ms(2), kRichThreadB, true);
    sched.rich_pin.reset();
    CHECK(sched.rich_pin.pinned == 0u);
    CHECK(!sched.rich_pin.qualified_valid);
    return true;
}

bool test_rich_pin_fallback_window_bounds()
{
    const Duration floor = std::chrono::duration_cast<Duration>(RichThreadPin::kMinFallback);

    // Zero, small negative, and extreme negative tick intervals clamp to the 50ms floor without UB.
    CHECK(RichThreadPin::fallback_window(Duration::zero()) == floor);
    CHECK(RichThreadPin::fallback_window(ms(-1)) == floor);
    CHECK(RichThreadPin::fallback_window(ms(-1000)) == floor);
    CHECK(RichThreadPin::fallback_window(Duration::min()) == floor);

    // Positive intervals below floor / 3 clamp to floor; above floor / 3 scale by kFallbackIntervals.
    CHECK(RichThreadPin::fallback_window(ms(10)) == floor);
    CHECK(RichThreadPin::fallback_window(ms(25)) == ms(75));

    // Huge positive intervals saturate to Duration::max() without signed overflow UB.
    CHECK(RichThreadPin::fallback_window(Duration::max()) == Duration::max());
    CHECK(RichThreadPin::fallback_window(Duration::max() / RichThreadPin::kFallbackIntervals) ==
          Duration::max());

    // Live pin behavior with non-positive tick_interval still respects the 50ms floor window.
    RichThreadPin pin{};
    const TimePoint t0 = TimePoint{} + ms(5000);
    pin.note_probed(t0, kRichThreadA, true);
    CHECK(pin.held(t0 + ms(49), ms(-20)));
    CHECK(pin.observe(t0 + ms(49), ms(-20), kAmbientThread, true) == RichThreadPin::Gate::skip);
    CHECK(!pin.held(t0 + ms(50), ms(-20)));
    CHECK(pin.observe(t0 + ms(50), ms(-20), kAmbientThread, true) == RichThreadPin::Gate::proceed);
    CHECK(pin.pinned == 0u);
    return true;
}

bool test_rich_pin_edge_cases()
{
    RichThreadPin pin{};
    const Duration interval = ms(16);
    const TimePoint t0 = TimePoint{} + ms(6000);

    // Zero thread pointer never pins and never clobbers an existing pin.
    pin.note_probed(t0, 0u, true);
    CHECK(pin.pinned == 0u);
    CHECK(!pin.seen_valid);
    CHECK(!pin.qualified_valid);

    pin.note_probed(t0, kRichThreadA, true);
    pin.note_probed(t0 + ms(1), 0u, true);
    CHECK(pin.pinned == kRichThreadA);
    CHECK(pin.last_qualified == t0);

    // Non-pinned thread failing probe or context check must not clear the pinned thread.
    pin.note_probed(t0 + ms(5), kAmbientThread, false);
    CHECK(pin.pinned == kRichThreadA);
    pin.note_context_blocked(t0 + ms(100), interval, kAmbientThread);
    CHECK(pin.pinned == kRichThreadA);

    // Out-of-order (non-monotonic) timestamp on a not-due visit must not regress last_seen.
    pin.note_probed(t0 + ms(20), kRichThreadA, true);
    const TimePoint expected_seen = t0 + ms(20);
    CHECK(pin.observe(t0 + ms(10), interval, kRichThreadA, false) == RichThreadPin::Gate::proceed);
    CHECK(pin.last_seen == expected_seen);
    CHECK(pin.held(t0 + ms(10), interval));
    CHECK(pin.observe(t0 + ms(10), interval, kAmbientThread, true) == RichThreadPin::Gate::skip);

    // Direct handoff to another rich thread updates all stamps atomically.
    pin.note_probed(t0 + ms(30), kRichThreadB, true);
    CHECK(pin.pinned == kRichThreadB);
    CHECK(pin.last_seen == t0 + ms(30));
    CHECK(pin.last_qualified == t0 + ms(30));

    // Near-max TimePoint must not overflow in aged() / held() / observe().
    const TimePoint near_max = TimePoint::max() - ms(10);
    pin.note_probed(near_max, kRichThreadA, true);
    CHECK(pin.held(TimePoint::max(), interval));
    CHECK(pin.observe(TimePoint::max(), interval, kAmbientThread, true) ==
          RichThreadPin::Gate::skip);

    // Inconsistent pin state (qualified_valid == false) is treated as unheld and resets cleanly.
    pin.reset();
    pin.pinned = kRichThreadA;
    pin.last_seen = t0;
    pin.seen_valid = true;
    pin.qualified_valid = false;
    CHECK(!pin.held(t0 + ms(1), interval));
    CHECK(pin.observe(t0 + ms(1), interval, kAmbientThread, true) == RichThreadPin::Gate::proceed);
    CHECK(pin.pinned == 0u);
    return true;
}

bool test_scheduler_veh_only_and_partial_task_matrix()
{
    auto sched = make_60hz_scheduler();
    const TimePoint t0 = TimePoint{} + ms(7000);

    // veh_task-only (no ped, no obj): defers before 15ms, yields to full ped+obj+veh.
    CHECK(sched.evaluate(t0, true, false, false, true) == ScriptTickDecision::defer);
    CHECK(sched.evaluate(t0 + ms(14), true, false, false, true) == ScriptTickDecision::defer);
    CHECK(sched.evaluate(t0 + ms(14) + us(500), true, true, true, true) ==
          ScriptTickDecision::dispatch_rich);
    CHECK(!sched.deferring);
    CHECK(sched.first_deferred_at == TimePoint{});
    (void)sched.commit_dispatch(t0 + ms(14) + us(500));

    // veh_task-only with no full rich script dispatches as dispatch_ped_only at >= 15ms.
    const TimePoint t1 = t0 + ms(40);
    CHECK(sched.evaluate(t1, true, false, false, true) == ScriptTickDecision::defer);
    CHECK(sched.evaluate(t1 + ms(14), true, false, false, true) == ScriptTickDecision::defer);
    CHECK(sched.evaluate(t1 + ms(15), true, false, false, true) ==
          ScriptTickDecision::dispatch_ped_only);
    CHECK(!sched.deferring);
    CHECK(sched.first_deferred_at == TimePoint{});
    (void)sched.commit_dispatch(t1 + ms(15));

    // Mixed burst: ped+obj without veh anchors deferral; veh-only at +14ms defers; veh-only at +15ms dispatches.
    const TimePoint t2 = t1 + ms(40);
    CHECK(sched.evaluate(t2, true, true, true, false) == ScriptTickDecision::defer);
    CHECK(sched.evaluate(t2 + ms(14), true, false, false, true) == ScriptTickDecision::defer);
    CHECK(sched.evaluate(t2 + ms(15), true, false, false, true) ==
          ScriptTickDecision::dispatch_ped_only);
    (void)sched.commit_dispatch(t2 + ms(15));

    // obj-only (no ped, no veh) must NOT dispatch at 15ms; it waits for fallback_defer_wait (80ms).
    const TimePoint t3 = t2 + ms(40);
    CHECK(sched.evaluate(t3, true, false, true, false) == ScriptTickDecision::defer);
    CHECK(sched.evaluate(t3 + ms(15), true, false, true, false) == ScriptTickDecision::defer);
    CHECK(sched.evaluate(t3 + ms(79), true, false, true, false) == ScriptTickDecision::defer);
    CHECK(sched.evaluate(t3 + ms(80), true, false, true, false) ==
          ScriptTickDecision::dispatch_fallback);
    (void)sched.commit_dispatch(t3 + ms(80));

    // obj+veh without ped defers < 15ms and dispatches dispatch_ped_only at >= 15ms.
    const TimePoint t4 = t3 + ms(120);
    CHECK(sched.evaluate(t4, true, false, true, true) == ScriptTickDecision::defer);
    CHECK(sched.evaluate(t4 + ms(15), true, false, true, true) ==
          ScriptTickDecision::dispatch_ped_only);
    (void)sched.commit_dispatch(t4 + ms(15));

    // Pinned rich thread losing veh_task (becoming ped+obj-without-veh) does not dispatch_rich
    // and clears its pin on the due probe.
    const TimePoint t5 = t4 + ms(40);
    CHECK(sched.evaluate(t5, true, true, true, true) == ScriptTickDecision::dispatch_rich);
    sched.rich_pin.note_probed(t5, kRichThreadA, true);
    (void)sched.commit_dispatch(t5);
    CHECK(sched.rich_pin.pinned == kRichThreadA);

    const TimePoint t6 = t5 + ms(20);
    CHECK(sched.rich_pin.observe(t6, sched.tick_interval, kRichThreadA, true) ==
          RichThreadPin::Gate::proceed);
    const auto degraded = sched.evaluate(t6, true, true, true, false);
    CHECK(degraded == ScriptTickDecision::defer);
    sched.rich_pin.note_probed(t6, kRichThreadA, degraded == ScriptTickDecision::dispatch_rich);
    CHECK(sched.rich_pin.pinned == 0u);

    // 4-arg overload compatibility: ped+obj implies veh=true, ped-only/obj-only imply veh=false.
    sched.reset(ms(16));
    const TimePoint t7 = t6 + ms(40);
    CHECK(sched.evaluate(t7, true, true, true) == ScriptTickDecision::dispatch_rich);
    (void)sched.commit_dispatch(t7);
    CHECK(sched.evaluate(t7 + ms(20), true, false, true) == ScriptTickDecision::defer);
    CHECK(sched.evaluate(t7 + ms(35), true, false, true) == ScriptTickDecision::defer);
    CHECK(sched.evaluate(t7 + ms(100), true, false, true) == ScriptTickDecision::dispatch_fallback);
    return true;
}

bool test_scheduler_threshold_and_counter_edge_cases()
{
    CHECK(!is_dispatch_decision(ScriptTickDecision::not_due));
    CHECK(!is_dispatch_decision(ScriptTickDecision::defer));
    CHECK(is_dispatch_decision(ScriptTickDecision::dispatch_rich));
    CHECK(is_dispatch_decision(ScriptTickDecision::dispatch_ped_only));
    CHECK(is_dispatch_decision(ScriptTickDecision::dispatch_fallback));

    // fallback_max_deferred_calls <= 1 dispatches fallback on the very first non-rich due call.
    for (uint32_t limit : {0u, 1u}) {
        auto sched = make_60hz_scheduler();
        sched.fallback_max_deferred_calls = limit;
        const TimePoint t0 = TimePoint{} + ms(8000);
        CHECK(sched.evaluate(t0, true, false, false, false) ==
              ScriptTickDecision::dispatch_fallback);
        CHECK(!sched.deferring);
        CHECK(sched.deferred_calls == 0u);
        CHECK(sched.first_deferred_at == TimePoint{});
    }

    // Zero or negative ped_only_defer_wait dispatches partial ped/veh immediately on call 1.
    {
        auto sched = make_60hz_scheduler();
        sched.ped_only_defer_wait = Duration::zero();
        const TimePoint t0 = TimePoint{} + ms(8100);
        CHECK(sched.evaluate(t0, true, true, false, false) ==
              ScriptTickDecision::dispatch_ped_only);
        CHECK(!sched.deferring);
        CHECK(sched.deferred_calls == 0u);
    }

    // Zero or negative fallback_defer_wait dispatches fallback immediately on call 1.
    {
        auto sched = make_60hz_scheduler();
        sched.fallback_defer_wait = ms(-5);
        const TimePoint t0 = TimePoint{} + ms(8200);
        CHECK(sched.evaluate(t0, true, false, false, false) ==
              ScriptTickDecision::dispatch_fallback);
        CHECK(!sched.deferring);
        CHECK(sched.deferred_calls == 0u);
    }

    // deferred_calls saturates at UINT32_MAX without wrapping around to 0.
    {
        auto sched = make_60hz_scheduler();
        const TimePoint t0 = TimePoint{} + ms(8300);
        sched.fallback_max_deferred_calls = std::numeric_limits<uint32_t>::max();
        CHECK(sched.evaluate(t0, true, false, false, false) == ScriptTickDecision::defer);
        sched.deferred_calls = std::numeric_limits<uint32_t>::max() - 1u;
        CHECK(sched.evaluate(t0 + us(10), true, false, false, false) ==
              ScriptTickDecision::dispatch_fallback);
        CHECK(!sched.deferring);
        CHECK(sched.deferred_calls == 0u);
    }

    // Out-of-order timestamp (now < first_deferred_at) clamps deferred_for to zero.
    {
        auto sched = make_60hz_scheduler();
        const TimePoint t0 = TimePoint{} + ms(8400);
        CHECK(sched.evaluate(t0, true, false, false, false) == ScriptTickDecision::defer);
        // Slightly earlier than first_deferred_at but still >= next_tick (equal to t0):
        // set next_tick earlier to exercise now < first_deferred_at directly.
        sched.next_tick = t0 - ms(10);
        CHECK(sched.evaluate(t0 - ms(5), true, true, false, false) == ScriptTickDecision::defer);
        CHECK(sched.deferring);
        CHECK(sched.deferred_calls == 2u);
    }
    return true;
}

bool test_scheduler_commit_and_reset_invariants()
{
    // commit_dispatch() before evaluate() initializes clock, returns clamped 0.001,
    // and schedules next_tick = now + tick_interval.
    {
        auto sched = make_60hz_scheduler();
        const TimePoint t0 = TimePoint{} + ms(9000);
        const double dt = sched.commit_dispatch(t0);
        CHECK(dt == 0.001);
        CHECK(sched.initialized_clock);
        CHECK(sched.last_tick == t0);
        CHECK(sched.next_tick == t0 + sched.tick_interval);
        CHECK(sched.evaluate(t0 + ms(1), true, true, true, true) == ScriptTickDecision::not_due);
        CHECK(sched.evaluate(t0 + sched.tick_interval, true, true, true, true) ==
              ScriptTickDecision::dispatch_rich);
    }

    // commit_dispatch() clamps dt to [0.001, 0.25] for clock regression and huge pauses.
    {
        auto sched = make_60hz_scheduler();
        const TimePoint t0 = TimePoint{} + ms(9100);
        (void)sched.commit_dispatch(t0);
        CHECK(sched.commit_dispatch(t0 - ms(50)) == 0.001);
        CHECK(sched.commit_dispatch(t0 + ms(10000)) == 0.25);
    }

    // reset() clamps negative interval to zero and clears all runtime state + rich_pin,
    // while preserving configured deferral thresholds.
    {
        auto sched = make_60hz_scheduler();
        sched.ped_only_defer_wait = ms(22);
        sched.fallback_defer_wait = ms(95);
        sched.fallback_max_deferred_calls = 128u;
        const TimePoint t0 = TimePoint{} + ms(9200);
        CHECK(sched.evaluate(t0, true, false, false, false) == ScriptTickDecision::defer);
        sched.rich_pin.note_probed(t0, kRichThreadA, true);

        sched.reset(ms(-25));
        CHECK(sched.tick_interval == Duration::zero());
        CHECK(!sched.initialized_clock);
        CHECK(!sched.deferring);
        CHECK(sched.deferred_calls == 0u);
        CHECK(sched.last_tick == TimePoint{});
        CHECK(sched.next_tick == TimePoint{});
        CHECK(sched.first_deferred_at == TimePoint{});
        CHECK(sched.rich_pin.pinned == 0u);
        CHECK(sched.ped_only_defer_wait == ms(22));
        CHECK(sched.fallback_defer_wait == ms(95));
        CHECK(sched.fallback_max_deferred_calls == 128u);
    }

    // Direct negative or extreme tick_interval mutation in commit_dispatch() never moves
    // next_tick backwards or overflows TimePoint.
    {
        auto sched = make_60hz_scheduler();
        const TimePoint t0 = TimePoint{} + ms(9300);
        sched.tick_interval = ms(-100);
        (void)sched.commit_dispatch(t0);
        CHECK(sched.next_tick == t0);

        sched.tick_interval = Duration::max();
        (void)sched.commit_dispatch(t0);
        CHECK(sched.next_tick == TimePoint::max());
    }
    return true;
}

bool test_profile_schema_filename_helpers()
{
    CHECK(is_profile_schema_filename("schema.json"));
    CHECK(is_profile_schema_filename("SCHEMA.JSON"));
    CHECK(is_profile_schema_filename("profiles/Schema.Json"));
    CHECK(is_profile_schema_filename("profile.schema.json"));
    CHECK(is_profile_schema_filename("vise.profile.SCHEMA.JSON"));
    CHECK(is_profile_schema_filename("natives.schema.json"));

    CHECK(!is_profile_schema_filename("1.0.2.1.json"));
    CHECK(!is_profile_schema_filename("myschema.json"));
    CHECK(!is_profile_schema_filename("natives.1.0.2.1.json"));
    CHECK(!is_profile_schema_filename("schema.txt"));

    CHECK(is_native_map_filename("natives.1.0.2.1.json"));
    CHECK(is_native_map_filename("NATIVES.example.JSON"));
    CHECK(!is_native_map_filename("1.0.2.1.json"));

    CHECK(is_json_schema_document(kJsonSchemaDoc));
    CHECK(!is_json_schema_document(kValidProfileJson));
    CHECK(!is_json_schema_document("not valid json"));
    return true;
}

bool test_profile_directory_skips_schemas_without_warnings()
{
    ScopedTempDir temp_dir;
    CHECK(temp_dir.create("vise-profile-dir-test"));

    CHECK(write_text_file(temp_dir.path() / "schema.json", kJsonSchemaDoc));
    CHECK(write_text_file(temp_dir.path() / "Profile.Schema.JSON", kJsonSchemaDoc));
    CHECK(write_text_file(temp_dir.path() / "custom_meta_def.json", kJsonSchemaDoc));
    CHECK(write_text_file(temp_dir.path() / "1.0.2.1.json", kValidProfileJson));
    CHECK(write_text_file(temp_dir.path() / "natives.1.0.2.1.json", kNativeMapDoc));
    CHECK(write_text_file(temp_dir.path() / "README.txt", "ignored"));

    const ProfileDirectoryLoadResult loaded = load_profiles_from_directory(temp_dir.path());
    CHECK(loaded.directory_available);
    CHECK(loaded.profiles.size() == 1u);
    CHECK(loaded.profiles[0].profile.build == "1.0.2.1");
    CHECK(loaded.native_map_paths.size() == 1u);
    CHECK(loaded.skipped_schema_paths.size() == 3u);
    CHECK(loaded.failures.empty());

    // Genuine malformed profiles still report failures so real bugs are never hidden.
    CHECK(write_text_file(temp_dir.path() / "broken.json", "{\"schema\": \"vise.profile.v1\", \"bad\": 1}"));
    const ProfileDirectoryLoadResult with_broken = load_profiles_from_directory(temp_dir.path());
    CHECK(with_broken.directory_available);
    CHECK(with_broken.profiles.size() == 1u);
    CHECK(with_broken.skipped_schema_paths.size() == 3u);
    CHECK(with_broken.failures.size() == 1u);
    CHECK(with_broken.failures[0].path.filename() == "broken.json");

    // Non-existent directory reports unavailable cleanly.
    const ProfileDirectoryLoadResult missing =
        load_profiles_from_directory(temp_dir.path() / "does-not-exist");
    CHECK(!missing.directory_available);
    CHECK(missing.profiles.empty());
    CHECK(missing.failures.empty());

    return true;
}

bool test_scheduler_commit_extreme_timestamp_overflow()
{
    ScriptTickScheduler sched = make_60hz_scheduler();

    // Forward overflow: TimePoint::min() -> TimePoint{} and TimePoint::max()
    // must not trigger signed duration overflow and must clamp to 0.25s.
    CHECK(sched.commit_dispatch(TimePoint::min()) == 0.001);
    CHECK(sched.commit_dispatch(TimePoint{}) == 0.25);

    sched.reset(ms(16));
    CHECK(sched.commit_dispatch(TimePoint::min()) == 0.001);
    CHECK(sched.commit_dispatch(TimePoint::max()) == 0.25);
    CHECK(sched.next_tick == TimePoint::max());

    // Backward underflow: TimePoint::max() -> TimePoint::min() must not
    // overflow signed subtraction and must clamp to 0.001s.
    CHECK(sched.commit_dispatch(TimePoint::min()) == 0.001);
    return true;
}

bool test_repo_profiles_directory_clean()
{
    const auto profiles_path = std::filesystem::path(repo_profiles_dir);
    const ProfileDirectoryLoadResult loaded = load_profiles_from_directory(profiles_path);
    CHECK(loaded.directory_available);
    CHECK(!loaded.profiles.empty());
    CHECK(!loaded.native_map_paths.empty());
    CHECK(!loaded.skipped_schema_paths.empty());
    CHECK(loaded.failures.empty());
    return true;
}

} // namespace

int main()
{
    struct TestCase {
        const char* name;
        bool (*fn)();
    };

    const TestCase cases[] = {
        {"core_runtime_c11_header", []() { return vise_core_runtime_c11_header_check() == 1; }},
        {"scheduler_60fps", test_scheduler_60fps},
        {"scheduler_20fps", test_scheduler_20fps},
        {"scheduler_5fps", test_scheduler_5fps},
        {"scheduler_ped_only_deferral", test_scheduler_ped_only_deferral},
        {"scheduler_veh_task_preference", test_scheduler_veh_task_preference},
        {"scheduler_main_menu_time_fallback", test_scheduler_main_menu_time_fallback},
        {"scheduler_main_menu_call_count_fallback", test_scheduler_main_menu_call_count_fallback},
        {"scheduler_non_running_vm_never_rich", test_scheduler_non_running_vm_never_rich},
        {"rich_pin_skips_non_pinned_and_dispatches_pinned",
         test_rich_pin_skips_non_pinned_and_dispatches_pinned},
        {"rich_pin_fallback_reacquires", test_rich_pin_fallback_reacquires},
        {"rich_pin_clears_when_no_longer_rich_or_context_fails",
         test_rich_pin_clears_when_no_longer_rich_or_context_fails},
        {"rich_pin_reset_clears", test_rich_pin_reset_clears},
        {"rich_pin_fallback_window_bounds", test_rich_pin_fallback_window_bounds},
        {"rich_pin_edge_cases", test_rich_pin_edge_cases},
        {"scheduler_veh_only_and_partial_task_matrix",
         test_scheduler_veh_only_and_partial_task_matrix},
        {"scheduler_threshold_and_counter_edge_cases",
         test_scheduler_threshold_and_counter_edge_cases},
        {"scheduler_commit_and_reset_invariants", test_scheduler_commit_and_reset_invariants},
        {"scheduler_commit_extreme_timestamp_overflow",
         test_scheduler_commit_extreme_timestamp_overflow},
        {"profile_schema_filename_helpers", test_profile_schema_filename_helpers},
        {"profile_directory_skips_schemas_without_warnings",
         test_profile_directory_skips_schemas_without_warnings},
        {"repo_profiles_directory_clean", test_repo_profiles_directory_clean},
    };

    int failed = 0;
    for (const auto& tc : cases) {
        if (!tc.fn()) {
            std::fprintf(stderr, "[FAIL] %s\n", tc.name);
            ++failed;
        }
    }

    if (failed != 0) {
        std::fprintf(stderr, "vise_core_reliability_tests: %d test(s) failed\n", failed);
        return 1;
    }

    std::printf("vise_core_reliability_tests: all %zu tests passed\n",
                sizeof(cases) / sizeof(cases[0]));
    return 0;
}
