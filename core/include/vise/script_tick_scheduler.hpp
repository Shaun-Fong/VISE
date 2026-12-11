#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <limits>

namespace vise::core {

enum class ScriptTickDecision {
    not_due,
    defer,
    dispatch_rich,
    dispatch_ped_only,
    dispatch_fallback,
};

// Decides which script thread is worth probing once a full rich thread
// (ped + object + vehicle, and a tick that actually dispatched as rich)
// has been seen. The script-tick hook is single-threaded under the bridge
// lock; this type has no atomics and is reset with the bridge.
//
// Two stamps, on purpose:
//   last_seen       — the pinned thread was entered (including ticks that
//                     were not due). Refreshed so a live thread is not
//                     treated as gone between dues.
//   last_qualified  — the pinned thread last dispatched as rich.
//                     A script_context miss does not refresh either stamp's
//                     qualification, so a thread that keeps running but no
//                     longer has a container drops the pin after the window.
// A due visit of the pinned pointer always probes. If that address was
// reused by a non-rich script, the pin clears on that visit.
struct RichThreadPin {
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;
    using Duration = Clock::duration;

    static constexpr int kFallbackIntervals = 3;
    static constexpr auto kMinFallback = std::chrono::milliseconds(50);

    enum class Gate : uint8_t {
        skip,     // due, pin held, this is not the pinned thread: do not probe
        proceed,  // caller applies the normal due / not-due path
    };

    uintptr_t pinned = 0u;
    TimePoint last_seen{};
    TimePoint last_qualified{};
    bool seen_valid = false;
    bool qualified_valid = false;

    void reset() noexcept
    {
        pinned = 0u;
        last_seen = TimePoint{};
        last_qualified = TimePoint{};
        seen_valid = false;
        qualified_valid = false;
    }

    static Duration fallback_window(Duration tick_interval) noexcept
    {
        const Duration floor = std::chrono::duration_cast<Duration>(kMinFallback);
        if (tick_interval <= Duration::zero())
            return floor;
        if (tick_interval >= Duration::max() / kFallbackIntervals)
            return Duration::max();
        const Duration scaled = tick_interval * kFallbackIntervals;
        return (scaled > floor) ? scaled : floor;
    }

    // `due` is the same predicate the hook uses (`!initialized || now >= next_tick`).
    Gate observe(TimePoint now, Duration tick_interval, uintptr_t thread, bool due) noexcept
    {
        if (pinned != 0u && thread == pinned) {
            if (!due) {
                if (!seen_valid || now > last_seen) {
                    last_seen = now;
                    seen_valid = true;
                }
                if (qualified_aged(now, tick_interval))
                    reset();
            }
            return Gate::proceed;
        }

        if (!due || pinned == 0u)
            return Gate::proceed;

        if (held(now, tick_interval))
            return Gate::skip;

        reset();
        return Gate::proceed;
    }

    // Due tick reached this thread, but TLS or script_context refused it.
    // Does not refresh the pin. Drops it once the qualify window has elapsed
    // so later threads in the same burst can be acquired.
    void note_context_blocked(TimePoint now, Duration tick_interval, uintptr_t thread) noexcept
    {
        if (pinned != 0u && thread == pinned && qualified_aged(now, tick_interval))
            reset();
    }

    // Result of a real probe of `thread` on a due tick.
    // `rich` means this call dispatched as a full ped+obj+veh script.
    void note_probed(TimePoint now, uintptr_t thread, bool rich) noexcept
    {
        if (rich && thread != 0u) {
            pinned = thread;
            last_seen = now;
            last_qualified = now;
            seen_valid = true;
            qualified_valid = true;
            return;
        }
        if (pinned != 0u && thread == pinned)
            reset();
    }

    bool held(TimePoint now, Duration tick_interval) const noexcept
    {
        return pinned != 0u && seen_valid && qualified_valid &&
               !aged(now, last_seen, tick_interval) &&
               !aged(now, last_qualified, tick_interval);
    }

private:
    bool qualified_aged(TimePoint now, Duration tick_interval) const noexcept
    {
        if (!qualified_valid)
            return true;
        return aged(now, last_qualified, tick_interval);
    }

    static bool aged(TimePoint now, TimePoint stamp, Duration tick_interval) noexcept
    {
        if (now < stamp)
            return false;
        const Duration window = fallback_window(tick_interval);
        if (stamp > TimePoint::max() - window)
            return false;
        return now >= stamp + window;
    }
};

constexpr bool is_dispatch_decision(ScriptTickDecision decision) noexcept
{
    return decision == ScriptTickDecision::dispatch_rich ||
           decision == ScriptTickDecision::dispatch_ped_only ||
           decision == ScriptTickDecision::dispatch_fallback;
}

// Frame-rate-independent deferral state machine for script-thread tick dispatch.
//
// When a tick is due (`now >= next_tick`), a full rich script (running VM with
// ped, object, and vehicle task tokens) dispatches immediately. Non-rich scripts
// start a burst deferral window anchored at `first_deferred_at` (the first
// due call of the current burst, independent of the inter-frame gap). This
// guarantees that even at 5-20 FPS (50-200ms frame times), ambient scripts at
// the start of a frame burst do not preempt the rich gameplay script arriving
// 1-3ms later, while main-menu / loading screens still fall back cleanly after
// `fallback_defer_wait` or `fallback_max_deferred_calls`.
struct ScriptTickScheduler {
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;
    using Duration = Clock::duration;

    static constexpr auto kDefaultPedOnlyDeferWait = std::chrono::milliseconds(15);
    static constexpr auto kDefaultFallbackDeferWait = std::chrono::milliseconds(80);
    static constexpr uint32_t kDefaultFallbackMaxDeferredCalls = 256u;

    Duration tick_interval = std::chrono::duration_cast<Duration>(
        std::chrono::duration<double>(1.0 / 60.0));
    Duration ped_only_defer_wait = kDefaultPedOnlyDeferWait;
    Duration fallback_defer_wait = kDefaultFallbackDeferWait;
    uint32_t fallback_max_deferred_calls = kDefaultFallbackMaxDeferredCalls;

    TimePoint last_tick{};
    TimePoint next_tick{};
    TimePoint first_deferred_at{};
    uint32_t deferred_calls = 0u;
    bool deferring = false;
    bool initialized_clock = false;
    RichThreadPin rich_pin{};

    void reset(Duration interval) noexcept
    {
        tick_interval = (interval > Duration::zero()) ? interval : Duration::zero();
        last_tick = TimePoint{};
        next_tick = TimePoint{};
        first_deferred_at = TimePoint{};
        deferred_calls = 0u;
        deferring = false;
        initialized_clock = false;
        rich_pin.reset();
    }

    ScriptTickDecision evaluate(TimePoint now,
                                bool vm_running,
                                bool has_ped_task,
                                bool has_obj_task) noexcept
    {
        return evaluate(now, vm_running, has_ped_task, has_obj_task, has_ped_task && has_obj_task);
    }

    ScriptTickDecision evaluate(TimePoint now,
                                bool vm_running,
                                bool has_ped_task,
                                bool has_obj_task,
                                bool has_veh_task) noexcept
    {
        if (!initialized_clock) {
            last_tick = now;
            next_tick = now;
            initialized_clock = true;
        }

        if (now < next_tick)
            return ScriptTickDecision::not_due;

        if (vm_running && has_ped_task && has_obj_task && has_veh_task) {
            clear_deferral();
            return ScriptTickDecision::dispatch_rich;
        }

        if (!deferring) {
            deferring = true;
            first_deferred_at = now;
            deferred_calls = 1u;
        } else if (deferred_calls < std::numeric_limits<uint32_t>::max()) {
            ++deferred_calls;
        }

        Duration deferred_for = Duration::zero();
        if (now > first_deferred_at) {
            if (first_deferred_at < TimePoint{} &&
                now > TimePoint::max() + first_deferred_at.time_since_epoch()) {
                deferred_for = Duration::max();
            } else {
                deferred_for = now - first_deferred_at;
            }
        }

        if (vm_running && (has_ped_task || has_veh_task) && deferred_for >= ped_only_defer_wait) {
            clear_deferral();
            return ScriptTickDecision::dispatch_ped_only;
        }

        if (deferred_for >= fallback_defer_wait ||
            deferred_calls >= fallback_max_deferred_calls) {
            clear_deferral();
            return ScriptTickDecision::dispatch_fallback;
        }

        return ScriptTickDecision::defer;
    }

    // Records a completed dispatch at `now`, advances `last_tick` / `next_tick`,
    // and returns the clamped frame delta in seconds `[0.001, 0.25]`.
    double commit_dispatch(TimePoint now) noexcept
    {
        double raw_dt = 0.0;
        if (initialized_clock && now > last_tick) {
            if (last_tick < TimePoint{} &&
                now > TimePoint::max() + last_tick.time_since_epoch()) {
                raw_dt = 0.25;
            } else {
                raw_dt = std::chrono::duration<double>(now - last_tick).count();
            }
        }
        const Duration step =
            (tick_interval > Duration::zero()) ? tick_interval : Duration::zero();
        last_tick = now;
        next_tick = (now <= TimePoint::max() - step) ? (now + step) : TimePoint::max();
        initialized_clock = true;
        clear_deferral();
        return std::clamp(raw_dt, 0.001, 0.25);
    }

private:
    void clear_deferral() noexcept
    {
        deferring = false;
        first_deferred_at = TimePoint{};
        deferred_calls = 0u;
    }
};

} // namespace vise::core
