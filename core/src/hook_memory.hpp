#pragma once

#include <vise/near_hook.hpp>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>

#if VISE_NEAR_HOOK_WIN64
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>

namespace vise::core::hook_memory {

constexpr std::size_t block_size = 4096u;
constexpr int patch_attempts = 50;

enum class SwapStatus {
    ok,
    protect_failed,
    changed,
    restore_protect_failed,
    flush_failed,
};

struct SwapResult {
    SwapStatus status = SwapStatus::ok;
    bool committed = false;
};

struct PatchResult {
    const char* error = nullptr;
    bool committed = false;

    bool ok() const noexcept { return error == nullptr; }
};

void* alloc_near(std::uintptr_t target) noexcept;
void write_abs_jmp64(uint8_t* dst, std::uintptr_t address) noexcept;
uint64_t read_code_word(std::uintptr_t word_addr) noexcept;
SwapResult swap_code_word(std::uintptr_t word_addr, uint64_t expected, uint64_t desired) noexcept;

bool rel32(std::uintptr_t end, std::uintptr_t target, int32_t& out) noexcept;
std::uintptr_t rel32_target(std::uintptr_t end, const uint8_t* operand) noexcept;

class ExecutableBlock {
public:
    explicit ExecutableBlock(std::uintptr_t address) noexcept
        : data_(address != 0u ? alloc_near(address) : nullptr) {}
    ~ExecutableBlock() noexcept;
    ExecutableBlock(const ExecutableBlock&) = delete;
    ExecutableBlock& operator=(const ExecutableBlock&) = delete;

    uint8_t* data() const noexcept { return static_cast<uint8_t*>(data_); }
    bool make_executable() const noexcept;
    // Keep the block mapped for any threads still on their way through it.
    void retain() noexcept { data_ = nullptr; }

private:
    void* data_;
};

// Checks all expected bytes while suspended, then writes only the replacement
// at offset in one atomic 8-byte compare-exchange; the caller ensures
// [site + offset, site + offset + replacement.size()) lies within one aligned
// 8-byte word. Publishes the original or trampoline before making the patch
// live. If the compare-exchange commits but restoring page protection or
// flushing the instruction cache fails, returns committed=true with an error
// message and leaves the published value intact.
PatchResult patch_code(uint8_t* site, std::span<const uint8_t> expected, std::size_t offset,
                       std::span<const uint8_t> replacement, std::atomic<void*>* published = nullptr,
                       void* value = nullptr) noexcept;

// The handles live in a fixed array so patching never allocates or takes a
// lock while another thread is suspended.
class OtherThreadsSuspended {
public:
    OtherThreadsSuspended() noexcept = default;
    ~OtherThreadsSuspended() noexcept { resume(); }
    OtherThreadsSuspended(const OtherThreadsSuspended&) = delete;
    OtherThreadsSuspended& operator=(const OtherThreadsSuspended&) = delete;

    bool suspend() noexcept;
    bool any_inside(std::uintptr_t lo, std::uintptr_t hi) const noexcept;
    void resume() noexcept;

private:
    bool suspend_one(DWORD pid, DWORD id) noexcept;

    std::array<HANDLE, 2048> threads_{};
    std::size_t count_ = 0;
};

} // namespace vise::core::hook_memory

#endif
