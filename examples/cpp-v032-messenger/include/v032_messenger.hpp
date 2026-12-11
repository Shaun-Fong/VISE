#pragma once

/*
 * Pure C++20 header-only client for VISE v0.3.2 built-in native UI and
 * phone text message capabilities over the public C11 ABI (<vise.h> / <vise.hpp>):
 *
 *   - VISE::_SHOW_HINT          (0x56495345484E5431) + HUD::_CLEAR_MESSAGE_REQUEST
 *   - VISE::_SET_TEXT_LABEL     (0x5649534554584C31)
 *   - VISE::_CLEAR_TEXT_LABEL   (0x5649534554584C30)
 *   - VISE::_ADD_TEXT_MESSAGE   (0x5649534554584D31)
 *
 * Allocation-free, exception-free, and directly unit-testable offline against
 * a mock vise_host_api_v1 vtable.
 */

#include <vise.hpp>
#include <vise_natives.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace vise::messenger {

inline constexpr std::string_view kNativeNameShowHint = "VISE::_SHOW_HINT";
inline constexpr std::string_view kNativeNameSetTextLabel = "VISE::_SET_TEXT_LABEL";
inline constexpr std::string_view kNativeNameClearTextLabel = "VISE::_CLEAR_TEXT_LABEL";
inline constexpr std::string_view kNativeNameAddTextMessage = "VISE::_ADD_TEXT_MESSAGE";

inline constexpr uint64_t kNativeHashShowHint = 0x56495345484E5431ULL;       /* "VISEHNT1" */
inline constexpr uint64_t kNativeHashSetTextLabel = 0x5649534554584C31ULL;   /* "VISETXL1" */
inline constexpr uint64_t kNativeHashClearTextLabel = 0x5649534554584C30ULL; /* "VISETXL0" */
inline constexpr uint64_t kNativeHashAddTextMessage = 0x5649534554584D31ULL; /* "VISETXM1" */

inline constexpr int32_t kHudHintMessageType = 7;
inline constexpr std::size_t kMaxTextBytes = 255u;
inline constexpr float kMaxHintSeconds = 60.0f;

/* Example message hash from scripts/examples/text_message.luau (GTA VI 1.0.2.1). */
inline constexpr uint32_t kSamplePhoneMessageHash = 0xF26D2F0Fu;

/*
 * Sanitizes UTF-8 text for VISE::_SHOW_HINT and VISE::_SET_TEXT_LABEL:
 *  - Replaces ASCII control characters (< 0x20, 0x7F) with spaces.
 *  - Enforces the 255-byte VISE core cap (and out_cap - 1) without splitting
 *    a trailing multi-byte UTF-8 sequence.
 *  - Always NUL-terminates when out_buf != nullptr && out_cap > 0.
 * Returns the number of bytes written (excluding NUL).
 */
[[nodiscard]] inline std::size_t sanitize_text(std::string_view input,
                                               char* out_buf,
                                               std::size_t out_cap) noexcept
{
    if (!out_buf || out_cap == 0u)
        return 0u;

    const std::size_t max_bytes =
        (out_cap - 1u) < kMaxTextBytes ? (out_cap - 1u) : kMaxTextBytes;
    const std::size_t limit = input.size() < max_bytes ? input.size() : max_bytes;

    std::size_t len = 0u;
    for (std::size_t i = 0u; i < limit; ++i) {
        const auto ch = static_cast<unsigned char>(input[i]);
        if (ch < 0x20u || ch == 0x7Fu) {
            out_buf[len++] = ' ';
        } else {
            out_buf[len++] = static_cast<char>(ch);
        }
    }

    // If truncation occurred mid-sequence, back up to the start of the incomplete UTF-8 char.
    if (limit < input.size() && len > 0u) {
        std::size_t back = len;
        while (back > 0u &&
               (static_cast<unsigned char>(out_buf[back - 1u]) & 0xC0u) == 0x80u) {
            --back;
        }
        if (back > 0u) {
            const auto lead = static_cast<unsigned char>(out_buf[back - 1u]);
            std::size_t expected = 1u;
            if ((lead & 0xE0u) == 0xC0u)
                expected = 2u;
            else if ((lead & 0xF0u) == 0xE0u)
                expected = 3u;
            else if ((lead & 0xF8u) == 0xF0u)
                expected = 4u;

            if (len - (back - 1u) < expected)
                len = back - 1u;
        }
    }

    out_buf[len] = '\0';
    return len;
}

[[nodiscard]] inline float clamp_hint_seconds(float seconds) noexcept
{
    if (!std::isfinite(seconds) || seconds < 0.0f)
        return 0.0f;
    if (seconds > kMaxHintSeconds)
        return kMaxHintSeconds;
    return seconds;
}

struct DeliveryResult {
    bool label_overridden = false;
    bool label_rolled_back = false;
    bool message_added = false;
    vise_status_t status = VISE_ERR_UNAVAILABLE;
};

class MessengerClient {
public:
    static constexpr std::size_t kMaxTrackedLabels = 16u;

    explicit MessengerClient(vise::Host host = vise::Host{nullptr}) noexcept : host_(host) {}

    void reset(vise::Host host = vise::Host{nullptr}) noexcept
    {
        host_ = host;
        active_hint_id_ = 0;
        tracked_label_count_ = 0u;
        tracked_labels_.fill(0u);
    }

    [[nodiscard]] bool ready() const noexcept { return static_cast<bool>(host_) && host_.has_natives(); }

    [[nodiscard]] int32_t active_hint_id() const noexcept { return active_hint_id_; }

    [[nodiscard]] std::size_t tracked_label_count() const noexcept { return tracked_label_count_; }

    [[nodiscard]] bool is_label_tracked(uint32_t label_hash) const noexcept
    {
        for (std::size_t i = 0u; i < tracked_label_count_; ++i) {
            if (tracked_labels_[i] == label_hash)
                return true;
        }
        return false;
    }

    [[nodiscard]] uint64_t resolve_or_fallback(std::string_view name,
                                               uint64_t fallback_hash) const noexcept
    {
        uint64_t resolved = 0u;
        if (host_ && host_.resolve_native_name(name, &resolved) == VISE_OK && resolved != 0u)
            return resolved;
        return fallback_hash;
    }

    /*
     * Dismisses the currently tracked HUD hint box (type 7) via
     * HUD::_CLEAR_MESSAGE_REQUEST(7, active_hint_id_).
     */
    bool clear_active_hint() noexcept
    {
        if (active_hint_id_ == 0)
            return false;

        const int32_t id = active_hint_id_;
        active_hint_id_ = 0;

        if (!ready())
            return false;

        vise::NativeCall call{};
        (void)call.push_i32(kHudHintMessageType);
        (void)call.push_i32(id);
        return host_.invoke_native(vise::natives::HUD::_CLEAR_MESSAGE_REQUEST, call) == VISE_OK;
    }

    /*
     * Posts a native GTA VI type-7 HUD hint box via VISE::_SHOW_HINT.
     * Body must be non-empty; title may be empty. Duration is clamped to [0..60] s.
     */
    bool show_hint(std::string_view title,
                   std::string_view body,
                   float duration_seconds) noexcept
    {
        if (!ready())
            return false;

        std::array<char, kMaxTextBytes + 1u> title_buf{};
        std::array<char, kMaxTextBytes + 1u> body_buf{};
        (void)sanitize_text(title, title_buf.data(), title_buf.size());
        const std::size_t body_len = sanitize_text(body, body_buf.data(), body_buf.size());
        if (body_len == 0u)
            return false;

        (void)clear_active_hint();

        const uint64_t hash = resolve_or_fallback(kNativeNameShowHint, kNativeHashShowHint);
        vise::NativeCall call{};
        (void)call.push_u64(static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(title_buf.data())));
        (void)call.push_u64(static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(body_buf.data())));
        (void)call.push_f32(clamp_hint_seconds(duration_seconds));
        (void)call.push_u32(0u);
        (void)call.push_u32(0u);
        (void)call.push_u32(0u);
        (void)call.push_u32(0u);

        if (host_.invoke_native(hash, call) != VISE_OK)
            return false;

        const int32_t msg_id = call.return_i32(0u);
        if (msg_id == 0)
            return false;

        active_hint_id_ = msg_id;
        return true;
    }

    /*
     * Overrides a localized game text label via VISE::_SET_TEXT_LABEL(label_hash, words).
     */
    bool set_text_label(uint32_t label_hash, std::string_view words) noexcept
    {
        if (!ready() || label_hash == 0u)
            return false;

        std::array<char, kMaxTextBytes + 1u> words_buf{};
        if (sanitize_text(words, words_buf.data(), words_buf.size()) == 0u)
            return false;

        const uint64_t hash = resolve_or_fallback(kNativeNameSetTextLabel, kNativeHashSetTextLabel);
        vise::NativeCall call{};
        (void)call.push_u32(label_hash);
        (void)call.push_u64(static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(words_buf.data())));

        if (host_.invoke_native(hash, call) != VISE_OK || !call.return_bool(0u))
            return false;

        track_label(label_hash);
        return true;
    }

    /*
     * Restores a game text label to its stock text via VISE::_CLEAR_TEXT_LABEL(label_hash).
     */
    bool clear_text_label(uint32_t label_hash) noexcept
    {
        if (label_hash == 0u)
            return false;

        untrack_label(label_hash);
        if (!ready())
            return false;

        const uint64_t hash =
            resolve_or_fallback(kNativeNameClearTextLabel, kNativeHashClearTextLabel);
        vise::NativeCall call{};
        (void)call.push_u32(label_hash);
        return host_.invoke_native(hash, call) == VISE_OK && call.return_bool(0u);
    }

    /*
     * Delivers a phone text message to its thread (or starts a new conversation)
     * via VISE::_ADD_TEXT_MESSAGE(message_hash).
     */
    vise_status_t add_text_message(uint32_t message_hash, bool& out_added) noexcept
    {
        out_added = false;
        if (!ready())
            return VISE_ERR_UNAVAILABLE;
        if (message_hash == 0u)
            return VISE_ERR_INVALID_ARG;

        const uint64_t hash =
            resolve_or_fallback(kNativeNameAddTextMessage, kNativeHashAddTextMessage);
        vise::NativeCall call{};
        (void)call.push_u32(message_hash);

        const vise_status_t st = host_.invoke_native(hash, call);
        if (st == VISE_OK)
            out_added = call.return_bool(0u);
        return st;
    }

    /*
     * Atomic high-level helper: sets the custom text label first (so the phone
     * never shows stock text), delivers the message via VISE::_ADD_TEXT_MESSAGE,
     * and rolls back the newly set label if the game refuses delivery.
     */
    DeliveryResult deliver_custom_message(uint32_t message_hash,
                                          std::string_view custom_words) noexcept
    {
        DeliveryResult result{};
        if (!ready()) {
            result.status = VISE_ERR_UNAVAILABLE;
            return result;
        }
        if (message_hash == 0u) {
            result.status = VISE_ERR_INVALID_ARG;
            return result;
        }

        const bool was_already_tracked = is_label_tracked(message_hash);
        if (!custom_words.empty()) {
            result.label_overridden = set_text_label(message_hash, custom_words);
        }

        result.status = add_text_message(message_hash, result.message_added);
        if (!result.message_added && result.label_overridden && !was_already_tracked) {
            result.label_rolled_back = clear_text_label(message_hash);
            if (result.label_rolled_back)
                result.label_overridden = false;
        }
        return result;
    }

    /*
     * Deterministic cleanup: dismisses any active HUD hint and clears every
     * text label override tracked by this client.
     */
    void clear_all() noexcept
    {
        (void)clear_active_hint();
        while (tracked_label_count_ > 0u) {
            const uint32_t label = tracked_labels_[tracked_label_count_ - 1u];
            (void)clear_text_label(label);
        }
    }

private:
    void track_label(uint32_t label_hash) noexcept
    {
        if (is_label_tracked(label_hash) || tracked_label_count_ >= kMaxTrackedLabels)
            return;
        tracked_labels_[tracked_label_count_++] = label_hash;
    }

    void untrack_label(uint32_t label_hash) noexcept
    {
        for (std::size_t i = 0u; i < tracked_label_count_; ++i) {
            if (tracked_labels_[i] == label_hash) {
                tracked_labels_[i] = tracked_labels_[tracked_label_count_ - 1u];
                tracked_labels_[tracked_label_count_ - 1u] = 0u;
                --tracked_label_count_;
                return;
            }
        }
    }

    vise::Host host_{nullptr};
    int32_t active_hint_id_ = 0;
    std::array<uint32_t, kMaxTrackedLabels> tracked_labels_{};
    std::size_t tracked_label_count_ = 0u;
};

} /* namespace vise::messenger */
