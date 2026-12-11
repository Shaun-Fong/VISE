#pragma once

#include "mnk_config.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

namespace vise_mnk {

// Documented Windows XInput gamepad button bitmasks.
inline constexpr std::uint16_t kBtnDpadUp        = 0x0001u;
inline constexpr std::uint16_t kBtnDpadDown      = 0x0002u;
inline constexpr std::uint16_t kBtnDpadLeft      = 0x0004u;
inline constexpr std::uint16_t kBtnDpadRight     = 0x0008u;
inline constexpr std::uint16_t kBtnStart         = 0x0010u;
inline constexpr std::uint16_t kBtnBack          = 0x0020u;
inline constexpr std::uint16_t kBtnLeftThumb     = 0x0040u;
inline constexpr std::uint16_t kBtnRightThumb    = 0x0080u;
inline constexpr std::uint16_t kBtnLeftShoulder  = 0x0100u;
inline constexpr std::uint16_t kBtnRightShoulder = 0x0200u;
inline constexpr std::uint16_t kBtnA             = 0x1000u;
inline constexpr std::uint16_t kBtnB             = 0x2000u;
inline constexpr std::uint16_t kBtnX             = 0x4000u;
inline constexpr std::uint16_t kBtnY             = 0x8000u;

// Exact POD layout matching Windows XINPUT_GAMEPAD (12 bytes).
struct VirtualGamepad {
    std::uint16_t wButtons = 0u;
    std::uint8_t bLeftTrigger = 0u;
    std::uint8_t bRightTrigger = 0u;
    std::int16_t sThumbLX = 0;
    std::int16_t sThumbLY = 0;
    std::int16_t sThumbRX = 0;
    std::int16_t sThumbRY = 0;

    [[nodiscard]] bool operator==(const VirtualGamepad&) const noexcept = default;
};

static_assert(sizeof(VirtualGamepad) == 12u, "VirtualGamepad must match XINPUT_GAMEPAD");

// Saturating 64-bit accumulator for Windows Raw Input relative mouse & wheel deltas.
// Eliminates signed 32-bit overflow UB when multiple WM_INPUT packets arrive in one poll window.
struct RawMouseAccumulator {
    static constexpr std::int64_t kMaxDeltaAccum = 1'000'000;
    static constexpr std::int64_t kMaxWheelAccum = 1'000'000;

    std::int64_t dx = 0;
    std::int64_t dy = 0;
    std::int64_t wheel = 0;

    static constexpr std::int64_t saturating_add_clamped(
        std::int64_t cur, std::int64_t delta, std::int64_t limit) noexcept {
        if (delta > 0 && cur > limit - delta) {
            return limit;
        }
        if (delta < 0 && cur < -limit - delta) {
            return -limit;
        }
        return std::clamp(cur + delta, -limit, limit);
    }

    constexpr void add_delta(std::int64_t rel_x, std::int64_t rel_y) noexcept {
        dx = saturating_add_clamped(dx, rel_x, kMaxDeltaAccum);
        dy = saturating_add_clamped(dy, rel_y, kMaxDeltaAccum);
    }

    constexpr void add_wheel(std::int64_t delta) noexcept {
        wheel = saturating_add_clamped(wheel, delta, kMaxWheelAccum);
    }

    constexpr void clear() noexcept {
        dx = 0;
        dy = 0;
        wheel = 0;
    }

    constexpr void consume(float& out_dx, float& out_dy, int& out_wheel) noexcept {
        out_dx = static_cast<float>(dx);
        out_dy = static_cast<float>(dy);
        out_wheel = (wheel > 0) ? 1 : ((wheel < 0) ? -1 : 0);
        clear();
    }
};

// Portable keyboard & mouse snapshot consumed by MnkMapper.
struct MnkInputSnapshot {
    bool focused = true;
    bool menu_open = false;
    bool mouse_look_active = false;
    bool mouse_buttons_allowed = true;

    // Movement (Left Stick)
    bool key_w = false;
    bool key_s = false;
    bool key_a = false;
    bool key_d = false;
    bool key_left_alt = false;

    // Keyboard camera fallback (Right Stick)
    bool key_i = false;
    bool key_j = false;
    bool key_k = false;
    bool key_l = false;

    // Mouse buttons & relative movement
    bool mouse_lmb = false;
    bool mouse_rmb = false;
    bool mouse_mmb = false;
    float mouse_dx = 0.0f;
    float mouse_dy = 0.0f;
    int mouse_wheel = 0; // +1 = wheel up, -1 = wheel down, 0 = none

    // Face buttons (X key maps ONLY to XINPUT_GAMEPAD_X — never right trigger!)
    bool key_x = false;
    bool key_space = false;
    bool key_shift = false;
    bool key_enter = false;
    bool key_r = false;
    bool key_backspace = false;
    bool key_f = false;

    // Bumpers & stick clicks
    bool key_tab = false;
    bool key_q = false;
    bool key_left_ctrl = false;
    bool key_c = false;

    // Menu & D-Pad
    bool key_v = false;
    bool key_esc = false;
    bool key_p = false;
    bool key_e = false;
    bool key_z = false;
    bool key_up = false;
    bool key_down = false;
    bool key_left = false;
    bool key_right = false;
};

// The pad a bridge's virtual controller sends while vise-mnk is idle (disabled in
// vise-menu or vise-mnk.ini, or standing aside for a physical controller). Once the
// virtual controller has been plugged in, it is never unplugged mid-session: when it is
// the game's only controller, unplugging it pauses the game with "controller
// disconnected". It stays connected at rest instead. A physical controller still takes
// over: the XInput proxy prefers a real pad on slot 0, and SDL runners join pads, to
// which a pad at rest adds nothing. `nullopt` leaves a never-plugged bridge untouched.
[[nodiscard]] constexpr std::optional<VirtualGamepad> idle_virtual_pad(bool was_plugged_in) noexcept {
    if (!was_plugged_in) {
        return std::nullopt;
    }
    return VirtualGamepad{};
}

class MnkMapper {
public:
    static constexpr float kInvSqrt2 = 0.7071067811865475f;
    static constexpr float kBaseMouseScale = 0.055f;
    static constexpr float kActiveEpsilon = 1e-6f;
    static constexpr float kDecayStopEpsilon = 0.008f;
    static constexpr int kMaxDecayTicks = 4;   // 4 * 8ms = 32ms max tail (bridges 30 FPS without drift)
    static constexpr int kWheelPulseTicks = 6; // 6 * 8ms = 48ms pulse (reliably caught at 20-30 FPS)

    void reset() noexcept {
        smooth_rx_ = 0.0f;
        smooth_ry_ = 0.0f;
        idle_ticks_ = 0;
        wheel_pulse_ticks_ = 0;
        wheel_pulse_btn_ = 0u;
    }

    [[nodiscard]] VirtualGamepad update(const MnkInputSnapshot& in, const MnkConfig& cfg) noexcept {
        if (!cfg.enabled || !in.focused || in.menu_open) {
            reset();
            return VirtualGamepad{};
        }

        VirtualGamepad pad{};

        // --- Triggers ---
        const bool allow_mouse_btns = in.mouse_look_active || in.mouse_buttons_allowed;
        const bool aiming = allow_mouse_btns && in.mouse_rmb;
        const bool shooting = allow_mouse_btns && in.mouse_lmb;
        pad.bLeftTrigger = aiming ? 255u : 0u;
        pad.bRightTrigger = shooting ? 255u : 0u;

        // --- Face Buttons ---
        // X key maps strictly to Xbox X (0x4000) for QTEs / gun-struggle / vault, NEVER right trigger.
        std::uint16_t buttons = 0u;
        if (in.key_x || in.key_space) {
            buttons |= kBtnX;
        }
        if (in.key_shift || in.key_enter) {
            buttons |= kBtnA;
        }
        if (in.key_r || in.key_backspace) {
            buttons |= kBtnB;
        }
        if (in.key_f) {
            buttons |= kBtnY;
        }

        // --- Bumpers & Stick Clicks ---
        if (in.key_tab) {
            buttons |= kBtnLeftShoulder;
        }
        if (in.key_q) {
            buttons |= kBtnRightShoulder;
        }
        if (in.key_left_ctrl) {
            buttons |= kBtnLeftThumb;
        }
        if (in.key_c || (allow_mouse_btns && in.mouse_mmb)) {
            buttons |= kBtnRightThumb;
        }

        // --- Menu & D-Pad ---
        if (in.key_v) {
            buttons |= kBtnBack;
        }
        if (in.key_esc || in.key_p) {
            buttons |= kBtnStart;
        }
        if (in.key_up) {
            buttons |= kBtnDpadUp;
        }
        if (in.key_down || in.key_z) {
            buttons |= kBtnDpadDown;
        }
        if (in.key_left) {
            buttons |= kBtnDpadLeft;
        }
        if (in.key_right || in.key_e) {
            buttons |= kBtnDpadRight;
        }

        // --- Optional Mouse Wheel -> D-Pad Up / Down pulse (opt-in, OFF by default) ---
        if (!cfg.mouse_wheel_enabled) {
            wheel_pulse_ticks_ = 0;
            wheel_pulse_btn_ = 0u;
        } else if (allow_mouse_btns && in.mouse_wheel != 0) {
            wheel_pulse_btn_ = (in.mouse_wheel > 0) ? kBtnDpadUp : kBtnDpadDown;
            wheel_pulse_ticks_ = kWheelPulseTicks;
        }
        if (wheel_pulse_ticks_ > 0) {
            buttons |= wheel_pulse_btn_;
            --wheel_pulse_ticks_;
            if (wheel_pulse_ticks_ == 0) {
                wheel_pulse_btn_ = 0u;
            }
        }

        pad.wButtons = buttons;

        // --- Left Stick (WASD + optional Left Alt walk modifier) ---
        float lx = (in.key_d ? 1.0f : 0.0f) - (in.key_a ? 1.0f : 0.0f);
        float ly = (in.key_w ? 1.0f : 0.0f) - (in.key_s ? 1.0f : 0.0f);
        if (lx != 0.0f && ly != 0.0f) {
            lx *= kInvSqrt2;
            ly *= kInvSqrt2;
        }
        if (in.key_left_alt) {
            const float scale = detail::clamp_finite(
                cfg.walk_scale, kWalkScaleDefault, kWalkScaleMin, kWalkScaleMax);
            lx *= scale;
            ly *= scale;
        }
        pad.sThumbLX = float_to_axis(lx);
        pad.sThumbLY = float_to_axis(ly);

        // --- Right Stick (Mouse Look when active, else I/J/K/L keyboard camera fallback) ---
        float mouse_rx = 0.0f;
        float mouse_ry = 0.0f;
        if (in.mouse_look_active) {
            const float base_sens = detail::clamp_finite(
                cfg.sensitivity, kSensitivityDefault, kSensitivityMin, kSensitivityMax);
            const float aim_mult = detail::clamp_finite(
                cfg.aim_sens_mult, kAimSensMultDefault, kAimSensMultMin, kAimSensMultMax);
            const float smoothing = detail::clamp_finite(
                cfg.mouse_smoothing, kMouseSmoothingDefault, kMouseSmoothingMin, kMouseSmoothingMax);
            const float dz = detail::clamp_finite(
                cfg.deadzone_comp, kDeadzoneCompDefault, kDeadzoneCompMin, kDeadzoneCompMax);

            const float dx = std::isfinite(in.mouse_dx) ? in.mouse_dx : 0.0f;
            const float dy = std::isfinite(in.mouse_dy) ? in.mouse_dy : 0.0f;
            const bool has_delta = (dx != 0.0f || dy != 0.0f);

            if (has_delta) {
                const double sens = static_cast<double>(base_sens) *
                                    static_cast<double>(aiming ? aim_mult : 1.0f) *
                                    static_cast<double>(kBaseMouseScale);
                const double y_sign = cfg.invert_y ? 1.0 : -1.0;
                const double raw_x_d = static_cast<double>(dx) * sens;
                const double raw_y_d = static_cast<double>(dy) * sens * y_sign;

                // Clamp radially to unit circle in double precision so extreme flicks preserve exact 2D angle.
                float raw_x = 0.0f;
                float raw_y = 0.0f;
                const double raw_mag = std::hypot(raw_x_d, raw_y_d);
                if (std::isfinite(raw_mag) && raw_mag > 0.0) {
                    if (raw_mag > 1.0) {
                        raw_x = static_cast<float>(raw_x_d / raw_mag);
                        raw_y = static_cast<float>(raw_y_d / raw_mag);
                    } else {
                        raw_x = static_cast<float>(raw_x_d);
                        raw_y = static_cast<float>(raw_y_d);
                    }
                }

                const float prev_mag = std::hypot(smooth_rx_, smooth_ry_);
                const float dot = raw_x * smooth_rx_ + raw_y * smooth_ry_;
                if (smoothing <= 0.0f || prev_mag <= kActiveEpsilon || dot < 0.0f) {
                    // Instant zero-latency attack from rest and on sharp direction reversals.
                    smooth_rx_ = raw_x;
                    smooth_ry_ = raw_y;
                } else {
                    // Responsive EMA smooths 125Hz mouse deltas across 20-30 FPS game frames.
                    const float alpha = 1.0f - smoothing;
                    smooth_rx_ = raw_x * alpha + smooth_rx_ * smoothing;
                    smooth_ry_ = raw_y * alpha + smooth_ry_ * smoothing;
                }
                idle_ticks_ = 0;
            } else {
                // Smooth exponential decay across missed 8ms polls; hard-stop after kMaxDecayTicks
                // so stopping mouse movement never leaves lingering drift.
                if (idle_ticks_ <= kMaxDecayTicks) {
                    ++idle_ticks_;
                }
                if (smoothing <= 0.0f || idle_ticks_ > kMaxDecayTicks) {
                    smooth_rx_ = 0.0f;
                    smooth_ry_ = 0.0f;
                } else {
                    const float decay = 0.25f + 0.50f * smoothing;
                    smooth_rx_ *= decay;
                    smooth_ry_ *= decay;
                    if (std::hypot(smooth_rx_, smooth_ry_) < kDecayStopEpsilon) {
                        smooth_rx_ = 0.0f;
                        smooth_ry_ = 0.0f;
                    }
                }
            }

            // Remap non-zero deflection magnitude (0, 1] -> [effective_dz, 1] along exact 2D vector
            // so micro-aim clears console inner deadzones while exact (0, 0) stays drift-free.
            const float mag = std::hypot(smooth_rx_, smooth_ry_);
            if (std::isfinite(mag) && mag > kActiveEpsilon) {
                const float clamped_mag = std::min(mag, 1.0f);
                float effective_dz = dz;
                if (!has_delta && idle_ticks_ > 0) {
                    effective_dz *= std::pow(0.5f, static_cast<float>(idle_ticks_));
                }
                const float boosted_mag = effective_dz + clamped_mag * (1.0f - effective_dz);
                const float ratio = boosted_mag / mag;
                mouse_rx = std::clamp(smooth_rx_ * ratio, -1.0f, 1.0f);
                mouse_ry = std::clamp(smooth_ry_ * ratio, -1.0f, 1.0f);
            }
        } else {
            smooth_rx_ = 0.0f;
            smooth_ry_ = 0.0f;
            idle_ticks_ = 0;
        }

        float key_rx = (in.key_l ? 1.0f : 0.0f) - (in.key_j ? 1.0f : 0.0f);
        float key_ry = (in.key_i ? 1.0f : 0.0f) - (in.key_k ? 1.0f : 0.0f);
        if (key_rx != 0.0f && key_ry != 0.0f) {
            key_rx *= kInvSqrt2;
            key_ry *= kInvSqrt2;
        }

        const float rx = (mouse_rx != 0.0f || mouse_ry != 0.0f) ? mouse_rx : key_rx;
        const float ry = (mouse_rx != 0.0f || mouse_ry != 0.0f) ? mouse_ry : key_ry;
        pad.sThumbRX = float_to_axis(rx);
        pad.sThumbRY = float_to_axis(ry);

        return pad;
    }

private:
    [[nodiscard]] static std::int16_t float_to_axis(float v) noexcept {
        if (!std::isfinite(v)) {
            return 0;
        }
        const float clamped = std::clamp(v, -1.0f, 1.0f);
        const long rounded = std::lround(static_cast<double>(clamped) * 32767.0);
        return static_cast<std::int16_t>(std::clamp(rounded, -32767L, 32767L));
    }

    float smooth_rx_ = 0.0f;
    float smooth_ry_ = 0.0f;
    int idle_ticks_ = 0;
    int wheel_pulse_ticks_ = 0;
    std::uint16_t wheel_pulse_btn_ = 0u;
};

} // namespace vise_mnk
