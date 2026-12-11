#pragma once

// VISE::_SET_TEXT_LABEL and VISE::_CLEAR_TEXT_LABEL: give a game text label
// (a localized text, named by the joaat hash of its label) a mod's own words,
// and give it back the game's. Everywhere the game shows that label (prompts,
// menus, help text) then shows the new words.
//
// A loaded text table holds one 16-byte entry per label: a vtable and a
// pointer to the words, which the game reads each time it resolves the
// label. VISE looks the label up with the game's own lookup, under the lock
// the game holds for it, and points the entry at VISE's copy of the words; on
// clear it puts the game's pointer back. Copies of words are never freed, so
// the game can never be left pointing at freed memory. About once a second
// (keep_text_labels, on the game script thread) VISE looks each label up
// again and points it at its words once more if the game reloaded its tables;
// a label that is gone is dropped. VISE never writes through an entry it
// found earlier: every change looks the label up again first.
// The addresses come from the profile's hooks.text_labels (see
// vise::core::TextLabelsHook).
//
// Lua:
//   vise.native.call("VISE::_SET_TEXT_LABEL", "u32,buf->b", label, words)
//     label  the joaat hash of the text label, e.g. INTERACT_GREET.
//     words  a buffer holding NUL-terminated UTF-8 text, 1 to text_label_max
//            bytes, no control characters.
//     true when the label exists and now shows the words. Setting again
//     replaces the words.
//   vise.native.call("VISE::_CLEAR_TEXT_LABEL", "u32->b", label)
//     puts the game's own words back; true when the label had words set.
// Words stay until a script clears them or the game exits, whichever script
// set them: a script clears its own.

#include <vise.h>
#include <vise/fault_guard.hpp>
#include <vise/native_registry.hpp>
#include <vise/profile.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string_view>

namespace vise::core {

inline constexpr uint64_t text_label_set_native_hash = 0x5649534554584C31ull;   // "VISETXL1"
inline constexpr uint64_t text_label_clear_native_hash = 0x5649534554584C30ull; // "VISETXL0"
inline constexpr const char* text_label_set_native_name = "VISE::_SET_TEXT_LABEL";
inline constexpr const char* text_label_clear_native_name = "VISE::_CLEAR_TEXT_LABEL";
inline constexpr uint32_t text_label_set_native_args = 2u;
inline constexpr uint32_t text_label_clear_native_args = 1u;
inline constexpr std::size_t text_label_max = 255u;              // bytes, without the NUL
inline constexpr std::size_t text_label_store_cap = 64u * 1024u; // bytes of words ever kept
inline constexpr std::size_t text_label_max_overrides = 64u;     // labels with words set at once
inline constexpr std::chrono::milliseconds text_label_keep_every{1000};
// The lookup's table selector for "any loaded table".
inline constexpr uint64_t text_label_any_table = 0xFFFFFFFF00000000ull;

// A text entry as the game lays it out.
struct TextEntry {
    const void* const* vtable;
    const char* words;
};
static_assert(sizeof(TextEntry) == 16u);

// The game functions and data the natives use, at their addresses in the
// running game (or fakes, in tests).
struct TextLabelsGame {
    void* text_lock = nullptr;
    void (*lock)(void* lock) = nullptr;
    void (*unlock)(void* lock) = nullptr;
    // (selector, label hash, the label is a hash, nullptr): the label's entry
    // in the table the selector names, or null. Called with the lock held.
    TextEntry* (*find_entry)(uint64_t* selector, uint32_t label, bool is_hash,
                             void* unused) = nullptr;
    // vtable slot 1 of a plain text entry; other entry types are left alone.
    const void* get_words = nullptr;
};

// Fills `out` from a successful locate_code() run of hooks.text_labels.locate:
// each address field from the step of the same name. False when a field has
// no step.
bool text_labels_from_located(const LocatorResult& located, TextLabelsHook& out);

// Fills `out` with the hook's addresses relative to `image_base`. False when
// any of them is 0 or lies outside the image.
bool resolve_text_labels(const TextLabelsHook& hook, uint64_t image_base, uint32_t image_size,
                         TextLabelsGame& out) noexcept;

// Copies of words, each NUL-terminated and kept for the life of the process:
// the game may read a pointer it was given after the label changes again, and
// after VISE itself is gone. The same words give the same copy back, so a
// script that sets the same words over and over uses no more room.
class TextLabelWords {
public:
    TextLabelWords() noexcept = default;
    ~TextLabelWords() noexcept;
    TextLabelWords(const TextLabelWords&) = delete;
    TextLabelWords& operator=(const TextLabelWords&) = delete;

    // A copy of `words`; nullptr once text_label_store_cap bytes would be
    // exceeded, `words` contains an embedded NUL, or the room could not be had.
    const char* keep(std::string_view words) noexcept;
    // Bytes used, NULs included.
    std::size_t used() const noexcept { return used_; }
    // Reclaims newly appended bytes when a set fails before publishing to the game.
    void rewind(std::size_t to) noexcept
    {
        if (to < used_)
            used_ = to;
    }

private:
    char* store_ = nullptr; // text_label_store_cap bytes; retained on Windows for DLL-unload safety
    std::size_t used_ = 0u;
};

// What the natives need at run time; `user` of both natives.
struct TextLabelsNative {
    TextLabelsGame game{};
    // True on a thread where the game's functions may be called (the game
    // script thread). Required.
    bool (*thread_ready)() noexcept = nullptr;
    // Told about a fault in one step ("lock", "find_entry", "unlock").
    // Optional.
    void (*on_fault)(const char* step, const void* target, const FaultReport& report) noexcept =
        nullptr;
    // Set after any fault: the natives then refuse every call.
    std::atomic<bool> disabled{false};

    struct Override {
        uint32_t label = 0u;
        const char* ours = nullptr;     // in `words`
        const char* original = nullptr; // the game's words
        bool used = false;
    };
    std::mutex mutex; // guards everything below
    std::array<Override, text_label_max_overrides> overrides{};
    TextLabelWords words;
    std::chrono::steady_clock::time_point last_keep{};
    bool kept_once = false;
};

vise_status_t text_label_set_native(void* user, NativeCallContext& ctx) noexcept;
vise_status_t text_label_clear_native(void* user, NativeCallContext& ctx) noexcept;

// Points labels back at their words after the game reloads its tables, and
// drops labels that are gone. Does nothing until text_label_keep_every has
// passed since it last ran, while no label has words set, off the game script
// thread, or once the natives are off. Call it on the game script thread.
void keep_text_labels(TextLabelsNative& native, std::chrono::steady_clock::time_point now) noexcept;

} // namespace vise::core
