#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

namespace vise::core {

// Windows x64 function-entry hook. An indirect jump stub preserves registers
// and stack arguments so the detour can use the target's signature.
//
// The five patched bytes must fit in one aligned 8-byte word. Install and
// uninstall write them atomically with other threads suspended, retrying
// up to 50 times while a thread is inside the patch, past its first byte.
// Threads started after the snapshot are outside the suspension guarantee.
// The caller must serialize hook changes and keep the code mapped.
class JumpHook {
public:
    static constexpr std::size_t patch_len = 5u;

    struct RipRelative {
        std::size_t offset;
        std::size_t length;
    };

    JumpHook() noexcept = default;
    // Attempts uninstall() and ignores a refusal. Before releasing the detour
    // or the output, call uninstall() and check that it returned true. A call
    // already on its way into or inside the detour still uses the detour and
    // the output after that.
    ~JumpHook() noexcept;

    JumpHook(const JumpHook&) = delete;
    JumpHook& operator=(const JumpHook&) = delete;

    // Checks at least max(5, move_len) expected bytes and at most 64.
    // move_len == 0 replaces the function with no trampoline. Otherwise move
    // 5 to 16 bytes of whole instructions to a trampoline. Either way the
    // caller checks that no branch or return enters the patch: a call that
    // ends inside it leaves a return address there. The caller also checks
    // that the moved instructions are position-independent, except for one
    // optional RIP-relative operand.
    // rip_relative names that instruction within the moved bytes. Its ModRM
    // byte and disp32 must be the last five bytes of the instruction. Install
    // fails if the referenced address is one of the five patched bytes, and
    // the caller keeps the operand's whole memory range clear of them. Install
    // also fails if the trampoline cannot reach the original referenced address.
    // The trampoline has no unwind metadata.
    //
    // Publishes the trampoline (or nullptr for a replacement) before the
    // patch goes live. A refused install leaves out_trampoline alone. Once the
    // jump is written the hook is installed and install() returns true; if
    // restoring page protection or flushing the instruction cache then fails,
    // out_error says so. A detour that calls the original must load it from
    // out_trampoline. While a detour of this installation may still read that
    // output, leave its value alone: give it to no other hook and not to this
    // object's next install().
    bool install(void* target, void* detour, std::span<const uint8_t> expected_prologue,
                 std::size_t move_len = 0u, std::optional<RipRelative> rip_relative = std::nullopt,
                 std::string* out_error = nullptr, std::atomic<void*>* out_trampoline = nullptr);

    // Restores only this hook's jump, and returns true once it is restored,
    // even if restoring page protection or flushing the instruction cache then
    // fails. Any published trampoline and the jump stub stay mapped for
    // in-flight calls.
    bool uninstall() noexcept;

    // Set after the patch is live, so only the thread that installs and
    // uninstalls may read it.
    void* trampoline() const noexcept { return trampoline_; }
    bool installed() const noexcept { return target_ != nullptr; }

private:
    uint8_t* target_ = nullptr;
    uint8_t* trampoline_ = nullptr;
    struct {
        std::array<uint8_t, patch_len> original{};
        std::array<uint8_t, patch_len> patched{};
    } bytes_;
};

} // namespace vise::core
