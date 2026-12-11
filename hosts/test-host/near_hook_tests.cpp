#include <vise/near_hook.hpp>

#include "hook_test_page.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <span>
#include <string>
#include <thread>

#if VISE_TEST_WIN64
#  include <tlhelp32.h>
#endif

namespace {

using vise::core::NearHook;

using TargetFn = int64_t (*)(int64_t);

TargetFn g_trampoline = nullptr;
int g_detour_calls = 0;
void* g_seen_context = nullptr;

// Called through the stub as detour(rcx, context).
int64_t detour_add_100(int64_t x, void* context)
{
    ++g_detour_calls;
    g_seen_context = context;
    const int64_t original_result = g_trampoline != nullptr ? g_trampoline(x) : 0;
    return original_result + 100;
}

bool test_argument_validation()
{
    NearHook hook;
    CHECK(!hook.installed());
    CHECK(hook.trampoline() == nullptr);
    CHECK(!hook.uninstall());

    alignas(16) std::array<uint8_t, 16> code{};
    std::string error;
    void* detour = reinterpret_cast<void*>(&detour_add_100);

    CHECK(!hook.install(nullptr, detour, nullptr, code, 5u, &error));
    CHECK(!error.empty());
    CHECK(!hook.install(code.data(), nullptr, nullptr, code, 5u, &error));
    CHECK(!error.empty());
    // move_len outside 5..16.
    CHECK(!hook.install(code.data(), detour, nullptr, code, 4u, &error));
    CHECK(!error.empty());
    CHECK(!hook.install(code.data(), detour, nullptr, code, 17u, &error));
    CHECK(!error.empty());
    // Fewer expected bytes than move_len, or more than 64 bytes.
    CHECK(!hook.install(code.data(), detour, nullptr, std::span<const uint8_t>(code.data(), 4u),
                        5u, &error));
    CHECK(!error.empty());
    std::array<uint8_t, 65> too_long{};
    CHECK(!hook.install(code.data(), detour, nullptr, too_long, 5u, &error));
    CHECK(!error.empty());
    // Self-hook (target == detour) is refused.
    CHECK(!hook.install(code.data(), code.data(), nullptr, code, 5u, &error));
    CHECK(error.find("same address") != std::string::npos);
    // Detour overlapping the 5-byte patched region (target, target + 5) is refused.
    error.clear();
    CHECK(!hook.install(code.data(), code.data() + 3u, nullptr, code, 5u, &error));
    CHECK(error.find("overlap") != std::string::npos);
    // Address-space overflow for target + expected_prologue.size() is refused.
    error.clear();
    void* near_max_target =
        reinterpret_cast<void*>(std::numeric_limits<std::uintptr_t>::max() - 7u);
    CHECK(!hook.install(near_max_target, detour, nullptr, code, 5u, &error));
    CHECK(error.find("overflow") != std::string::npos);
    // Targets whose first 5 bytes cross an aligned 8-byte word boundary are refused on all platforms.
    for (std::size_t unaligned_offset : {4u, 5u, 6u, 7u}) {
        error.clear();
        CHECK(!hook.install(code.data() + unaligned_offset, detour, nullptr,
                            std::span<const uint8_t>(code.data() + unaligned_offset, 5u),
                            5u, &error));
        CHECK(error.find("aligned 8-byte word") != std::string::npos);
    }
    CHECK(!hook.installed());
    return true;
}

#if VISE_TEST_WIN64

// Shaped like a GTA 6 native handler: push rsi ; sub rsp,30h first (the 5 bytes
// that move), then code that may not move (here a RIP-relative lea), so
// InlineHook couldn't take it. Returns rcx + 7.
constexpr uint8_t synthetic_code[] = {
    0x56,                         // push rsi
    0x48, 0x83, 0xEC, 0x30,       // sub rsp, 30h
    0x48, 0x8D, 0x05, 0x00, 0x00, 0x00, 0x00, // lea rax, [rip+0] (position-dependent)
    0x48, 0x8D, 0x41, 0x07,       // lea rax, [rcx + 7]
    0x48, 0x83, 0xC4, 0x30,       // add rsp, 30h
    0x5E,                         // pop rsi
    0xC3,                         // ret
};

struct CodePage {
    void* ptr = nullptr;
    ~CodePage()
    {
        if (ptr != nullptr)
            (void)VirtualFree(ptr, 0, MEM_RELEASE);
    }
};

bool load_code(CodePage& page, std::size_t offset)
{
    page.ptr = VirtualAlloc(nullptr, 4096u, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    CHECK(page.ptr != nullptr);
    std::memcpy(static_cast<uint8_t*>(page.ptr) + offset, synthetic_code, sizeof(synthetic_code));
    DWORD old_prot = 0;
    CHECK(VirtualProtect(page.ptr, 4096u, PAGE_EXECUTE_READ, &old_prot) != 0);
    (void)FlushInstructionCache(GetCurrentProcess(), page.ptr, 4096u);
    return true;
}

bool test_win64_near_hook_lifecycle()
{
    CodePage page;
    CHECK(load_code(page, 0u));
    auto* target = static_cast<uint8_t*>(page.ptr);
    const auto target_fn = reinterpret_cast<TargetFn>(page.ptr);
    CHECK(target_fn(10) == 17);

    const std::span<const uint8_t> prologue(synthetic_code, 12u);
    int context_marker = 0;

    // 1. A prologue mismatch changes nothing.
    {
        std::array<uint8_t, 12> wrong{};
        std::memcpy(wrong.data(), synthetic_code, wrong.size());
        wrong[11] ^= 0xFFu;
        NearHook hook;
        std::string error;
        CHECK(!hook.install(target, reinterpret_cast<void*>(&detour_add_100), &context_marker,
                            wrong, 5u, &error));
        CHECK(!error.empty());
        CHECK(std::memcmp(target, synthetic_code, sizeof(synthetic_code)) == 0);
        CHECK(target_fn(10) == 17);
    }

    // 2. Install: a jmp rel32 to a nearby stub; the detour sees the context;
    //    the trampoline runs the original; uninstall restores the bytes.
    {
        g_detour_calls = 0;
        g_seen_context = nullptr;
        NearHook hook;
        std::string error = "stale";
        CHECK(hook.install(target, reinterpret_cast<void*>(&detour_add_100), &context_marker,
                           prologue, 5u, &error));
        CHECK(error.empty());
        CHECK(hook.installed());
        CHECK(hook.trampoline() != nullptr);
        CHECK(target[0] == 0xE9u);
        CHECK(std::memcmp(target + 5u, synthetic_code + 5u, sizeof(synthetic_code) - 5u) == 0);

        g_trampoline = reinterpret_cast<TargetFn>(hook.trampoline());
        CHECK(target_fn(10) == 117);
        CHECK(g_detour_calls == 1);
        CHECK(g_seen_context == &context_marker);
        CHECK(target_fn(-7) == 100);
        CHECK(g_detour_calls == 2);

        // A second install on the same object fails and leaves the hook alone.
        CHECK(!hook.install(target, reinterpret_cast<void*>(&detour_add_100), &context_marker,
                            prologue, 5u, &error));
        CHECK(!error.empty());
        CHECK(target_fn(0) == 107);

        CHECK(hook.uninstall());
        CHECK(!hook.installed());
        CHECK(!hook.uninstall());
        g_trampoline = nullptr;
        CHECK(std::memcmp(target, synthetic_code, sizeof(synthetic_code)) == 0);
        CHECK(target_fn(10) == 17);
        CHECK(g_detour_calls == 3);
    }

    // 3. The destructor uninstalls. out_trampoline is published by install and
    //    stays set afterwards; a failed install leaves it alone.
    {
        g_detour_calls = 0;
        std::atomic<void*> published{nullptr};
        void* trampoline = nullptr;
        {
            NearHook hook;
            CHECK(hook.install(target, reinterpret_cast<void*>(&detour_add_100), nullptr,
                               prologue, 5u, nullptr, &published));
            trampoline = hook.trampoline();
            CHECK(trampoline != nullptr);
            CHECK(published.load() == trampoline);
            g_trampoline = reinterpret_cast<TargetFn>(published.load());
            CHECK(target_fn(20) == 127);

            NearHook second;
            std::array<uint8_t, 12> stale{};
            std::memcpy(stale.data(), synthetic_code, stale.size());
            CHECK(!second.install(target, reinterpret_cast<void*>(&detour_add_100), nullptr,
                                  stale, 5u, nullptr, &published));
            CHECK(published.load() == trampoline);
        }
        g_trampoline = nullptr;
        CHECK(published.load() == trampoline);
        CHECK(std::memcmp(target, synthetic_code, sizeof(synthetic_code)) == 0);
        CHECK(target_fn(20) == 27);
        CHECK(g_detour_calls == 1);
        // The retained trampoline still runs the original, for a thread that
        // was on its way through at uninstall.
        CHECK(reinterpret_cast<TargetFn>(trampoline)(20) == 27);
        CHECK(g_detour_calls == 1);
    }
    return true;
}

bool write_code_byte(uint8_t* at, uint8_t value)
{
    DWORD old_prot = 0;
    CHECK(VirtualProtect(at, 1u, PAGE_EXECUTE_READWRITE, &old_prot) != 0);
    *at = value;
    DWORD restore_prot = 0;
    CHECK(VirtualProtect(at, 1u, old_prot, &restore_prot) != 0);
    (void)FlushInstructionCache(GetCurrentProcess(), at, 1u);
    return true;
}

bool test_win64_uninstall_keeps_adjacent_bytes()
{
    // Another writer changes byte 7, in the same word as the 5-byte jump:
    // uninstall still restores its own 5 bytes and leaves byte 7 as it is.
    CodePage page;
    CHECK(load_code(page, 0u));
    auto* target = static_cast<uint8_t*>(page.ptr);
    NearHook hook;
    CHECK(hook.install(target, reinterpret_cast<void*>(&detour_add_100), nullptr,
                       std::span<const uint8_t>(synthetic_code, 12u), 5u));
    CHECK(write_code_byte(target + 7u, 0x90u));
    CHECK(hook.uninstall());
    CHECK(!hook.installed());
    CHECK(std::memcmp(target, synthetic_code, 5u) == 0);
    CHECK(target[7] == 0x90u);
    CHECK(write_code_byte(target + 7u, synthetic_code[7]));
    CHECK(reinterpret_cast<TargetFn>(page.ptr)(10) == 17);

    // With the jump itself replaced by someone else's, uninstall refuses.
    NearHook second;
    CHECK(second.install(target, reinterpret_cast<void*>(&detour_add_100), nullptr,
                         std::span<const uint8_t>(synthetic_code, 12u), 5u));
    const uint8_t jump_byte = target[1];
    CHECK(write_code_byte(target + 1u, static_cast<uint8_t>(jump_byte ^ 0x01u)));
    CHECK(!second.uninstall());
    CHECK(second.installed());
    CHECK(write_code_byte(target + 1u, jump_byte));
    CHECK(second.uninstall());
    CHECK(std::memcmp(target, synthetic_code, sizeof(synthetic_code)) == 0);
    return true;
}

DWORD WINAPI parked_thread(void*)
{
    return 0;
}

bool test_win64_thread_inside_patch_refused()
{
    // A thread stopped after push rsi (target + 1) would resume inside the
    // jump: install waits for it, gives up, and changes nothing.
    CodePage page;
    CHECK(load_code(page, 0u));
    auto* target = static_cast<uint8_t*>(page.ptr);
    HANDLE thread = CreateThread(nullptr, 0, &parked_thread, nullptr, CREATE_SUSPENDED, nullptr);
    CHECK(thread != nullptr);
    CONTEXT context{};
    context.ContextFlags = CONTEXT_CONTROL;
    bool refused = false;
    std::string error;
    if (GetThreadContext(thread, &context)) {
        context.Rip = reinterpret_cast<DWORD64>(target + 1u);
        if (SetThreadContext(thread, &context)) {
            NearHook hook;
            refused = !hook.install(target, reinterpret_cast<void*>(&detour_add_100), nullptr,
                                    std::span<const uint8_t>(synthetic_code, 12u), 5u, &error);
        }
    }
    (void)TerminateThread(thread, 0); // never resumed, so it never ran
    (void)WaitForSingleObject(thread, INFINITE);
    (void)CloseHandle(thread);
    CHECK(refused);
    // Refused for the parked thread itself, not because suspending failed.
    CHECK(error == "a thread stayed inside the near hook target's first 5 bytes");
    CHECK(std::memcmp(target, synthetic_code, sizeof(synthetic_code)) == 0);
    return true;
}

// One per install, passed as the hook's context and given to install() as the
// place to publish the trampoline, so a cycle never sees an earlier one's.
struct BusyCycle {
    std::atomic<void*> trampoline{nullptr};
    std::atomic<uint64_t> detoured{0u};
};
constexpr int busy_cycles = 50;
BusyCycle g_busy_cycles[busy_cycles];
std::atomic<bool> g_busy_stop{false};
std::atomic<uint64_t> g_busy_calls{0u};
std::atomic<uint64_t> g_busy_wrong{0u};
std::atomic<uint64_t> g_busy_no_trampoline{0u};

int64_t detour_busy(int64_t x, void* context)
{
    auto& cycle = *static_cast<BusyCycle*>(context);
    const auto original = reinterpret_cast<TargetFn>(cycle.trampoline.load(std::memory_order_acquire));
    if (original == nullptr) {
        // The jump went live before install published the trampoline.
        g_busy_no_trampoline.fetch_add(1u, std::memory_order_relaxed);
        return 0;
    }
    cycle.detoured.fetch_add(1u, std::memory_order_relaxed);
    return original(x) + 100;
}

DWORD WINAPI busy_caller(void* target)
{
    const auto fn = reinterpret_cast<TargetFn>(target);
    while (!g_busy_stop.load(std::memory_order_relaxed)) {
        const int64_t r = fn(10);
        if (r != 17 && r != 117)
            g_busy_wrong.fetch_add(1u, std::memory_order_relaxed);
        g_busy_calls.fetch_add(1u, std::memory_order_relaxed);
    }
    return 0;
}

bool test_win64_install_while_called()
{
    // Another thread calls the target without pause while it is hooked and
    // unhooked 50 times: every call returns the original's or the detour's
    // result, none lands inside a half-written jump, and calls do go through
    // the detour and trampoline. Each hook stays in place until a call has gone
    // through it or 200 ms have passed (on a busy CPU the caller may not run
    // in time), and at least one must have. (Each install often waits for that
    // thread to leave the patched bytes, ~15 ms a time.)
    CodePage page;
    CHECK(load_code(page, 0u));
    auto* target = static_cast<uint8_t*>(page.ptr);
    g_busy_stop = false;
    g_busy_calls = 0u;
    g_busy_wrong = 0u;
    g_busy_no_trampoline = 0u;
    HANDLE thread = CreateThread(nullptr, 0, &busy_caller, target, 0, nullptr);
    CHECK(thread != nullptr);
    bool all_ok = true;
    for (int i = 0; i < busy_cycles && all_ok; ++i) {
        BusyCycle& cycle = g_busy_cycles[i];
        NearHook hook;
        all_ok = hook.install(target, reinterpret_cast<void*>(&detour_busy), &cycle,
                              std::span<const uint8_t>(synthetic_code, 12u), 5u, nullptr,
                              &cycle.trampoline);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
        while (all_ok && cycle.detoured.load(std::memory_order_relaxed) == 0u &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::yield();
        }
        all_ok = all_ok && hook.uninstall();
    }
    uint64_t detoured = 0u;
    for (const BusyCycle& cycle : g_busy_cycles)
        detoured += cycle.detoured.load(std::memory_order_relaxed);
    g_busy_stop = true;
    (void)WaitForSingleObject(thread, INFINITE);
    (void)CloseHandle(thread);
    CHECK(all_ok);
    CHECK(g_busy_calls.load() > 0u);
    CHECK(g_busy_wrong.load() == 0u);
    CHECK(detoured > 0u);
    CHECK(g_busy_no_trampoline.load() == 0u);
    CHECK(std::memcmp(target, synthetic_code, sizeof(synthetic_code)) == 0);
    return true;
}

bool test_win64_unaligned_target_rejected()
{
    // Starting at offset 5 of an aligned word, the 5 patched bytes would span
    // two words, so no atomic write is possible: refused, nothing changed.
    CodePage page;
    CHECK(load_code(page, 5u));
    auto* target = static_cast<uint8_t*>(page.ptr) + 5u;
    NearHook hook;
    std::string error;
    CHECK(!hook.install(target, reinterpret_cast<void*>(&detour_add_100), nullptr,
                        std::span<const uint8_t>(synthetic_code, 12u), 5u, &error));
    CHECK(!error.empty());
    CHECK(std::memcmp(target, synthetic_code, sizeof(synthetic_code)) == 0);
    return true;
}

using VirtualProtectFn = BOOL(WINAPI*)(LPVOID, SIZE_T, DWORD, PDWORD);
using FlushInstructionCacheFn = BOOL(WINAPI*)(HANDLE, LPCVOID, SIZE_T);
using Thread32FirstFn = BOOL(WINAPI*)(HANDLE, LPTHREADENTRY32);
using Thread32NextFn = BOOL(WINAPI*)(HANDLE, LPTHREADENTRY32);

VirtualProtectFn g_real_virtual_protect = nullptr;
FlushInstructionCacheFn g_real_flush_icache = nullptr;
Thread32FirstFn g_real_thread32_first = nullptr;
Thread32NextFn g_real_thread32_next = nullptr;
void* g_fail_word_addr = nullptr;
DWORD g_fail_prot = 0;
bool g_injected = true;
DWORD g_helper_thread_id = 0;
HANDLE g_helper_thread = nullptr;
bool g_helper_thread_seen = false;
DWORD g_helper_suspend_count = 0;

// Each shim fails the first matching call after g_injected is cleared, and sets it.
BOOL WINAPI fake_near_virtual_protect(LPVOID addr, SIZE_T size, DWORD new_prot, PDWORD old_prot)
{
    if (!g_injected && addr == g_fail_word_addr && size == sizeof(uint64_t) &&
        new_prot == g_fail_prot) {
        g_injected = true;
        SetLastError(ERROR_ACCESS_DENIED);
        return FALSE;
    }
    return g_real_virtual_protect(addr, size, new_prot, old_prot);
}

BOOL WINAPI fake_near_flush_icache(HANDLE process, LPCVOID addr, SIZE_T size)
{
    if (!g_injected && addr == g_fail_word_addr && size == sizeof(uint64_t)) {
        g_injected = true;
        SetLastError(ERROR_ACCESS_DENIED);
        return FALSE;
    }
    return g_real_flush_icache(process, addr, size);
}

BOOL WINAPI fake_thread32_first_fail(HANDLE, LPTHREADENTRY32)
{
    SetLastError(ERROR_GEN_FAILURE);
    return FALSE;
}

BOOL WINAPI fake_thread32_first_note(HANDLE snapshot, LPTHREADENTRY32 entry)
{
    if (!g_real_thread32_first(snapshot, entry))
        return FALSE;
    if (entry->th32ThreadID == g_helper_thread_id)
        g_helper_thread_seen = true;
    return TRUE;
}

// Fails the call after the one that listed the helper, by which time the
// patcher has suspended it; SuspendThread returns the count from before.
BOOL WINAPI fake_thread32_next_fail(HANDLE snapshot, LPTHREADENTRY32 entry)
{
    if (g_helper_thread_seen) {
        g_helper_suspend_count = SuspendThread(g_helper_thread);
        (void)ResumeThread(g_helper_thread);
        SetLastError(ERROR_GEN_FAILURE);
        return FALSE;
    }
    if (!g_real_thread32_next(snapshot, entry))
        return FALSE;
    if (entry->th32ThreadID == g_helper_thread_id)
        g_helper_thread_seen = true;
    return TRUE;
}

DWORD WINAPI wait_for_event_thread(void* event_handle)
{
    (void)WaitForSingleObject(static_cast<HANDLE>(event_handle), INFINITE);
    return 0;
}

bool test_win64_restore_and_flush_failures()
{
    const std::span<const uint8_t> prologue(synthetic_code, 12u);

    // 1. Install: VirtualProtect restore fails after commit. The hook is
    //    installed and reports the error, and uninstall restores the target.
    {
        CodePage page;
        CHECK(load_code(page, 0u));
        auto* target = static_cast<uint8_t*>(page.ptr);
        const auto target_fn = reinterpret_cast<TargetFn>(target);

        std::atomic<void*> published{nullptr};
        g_fail_word_addr = target;
        g_injected = false;
        g_fail_prot = PAGE_EXECUTE_READ;
        NearHook hook;
        std::string error;
        {
            hook_test::IatOverride vp;
            CHECK(vp.install("VirtualProtect", &fake_near_virtual_protect, g_real_virtual_protect));
            CHECK(hook.install(target, reinterpret_cast<void*>(&detour_add_100), nullptr,
                               prologue, 5u, &error, &published));
        }
        CHECK(error.find("installed") != std::string::npos);
        CHECK(error.find("page protection") != std::string::npos);
        CHECK(hook.installed());
        CHECK(published.load() != nullptr);
        g_trampoline = reinterpret_cast<TargetFn>(published.load());
        CHECK(target_fn(10) == 117);
        g_trampoline = nullptr;
        CHECK(hook.uninstall());
        CHECK(std::memcmp(target, synthetic_code, sizeof(synthetic_code)) == 0);
        CHECK(target_fn(10) == 17);
        DWORD ignored = 0;
        CHECK(VirtualProtect(target, 4096u, PAGE_EXECUTE_READ, &ignored) != 0);
    }

    // 2. Install: FlushInstructionCache fails after commit. Same rule.
    {
        CodePage page;
        CHECK(load_code(page, 0u));
        auto* target = static_cast<uint8_t*>(page.ptr);
        const auto target_fn = reinterpret_cast<TargetFn>(target);

        std::atomic<void*> published{nullptr};
        g_fail_word_addr = target;
        g_injected = false;
        NearHook hook;
        std::string error;
        {
            hook_test::IatOverride flush;
            CHECK(flush.install("FlushInstructionCache", &fake_near_flush_icache, g_real_flush_icache));
            CHECK(hook.install(target, reinterpret_cast<void*>(&detour_add_100), nullptr,
                               prologue, 5u, &error, &published));
        }
        CHECK(error.find("installed") != std::string::npos);
        CHECK(error.find("instruction cache") != std::string::npos);
        CHECK(hook.installed());
        CHECK(published.load() != nullptr);
        // The shim failed the flush; run the new bytes only after a real one.
        CHECK(FlushInstructionCache(GetCurrentProcess(), target, NearHook::patch_len) != 0);
        g_trampoline = reinterpret_cast<TargetFn>(published.load());
        CHECK(target_fn(10) == 117);
        g_trampoline = nullptr;
        CHECK(hook.uninstall());
        CHECK(std::memcmp(target, synthetic_code, sizeof(synthetic_code)) == 0);
        CHECK(target_fn(10) == 17);
    }

    // 3. Uninstall: FlushInstructionCache fails after restoring original bytes.
    {
        CodePage page;
        CHECK(load_code(page, 0u));
        auto* target = static_cast<uint8_t*>(page.ptr);
        const auto target_fn = reinterpret_cast<TargetFn>(target);

        NearHook hook;
        CHECK(hook.install(target, reinterpret_cast<void*>(&detour_add_100), nullptr,
                           prologue, 5u));
        g_fail_word_addr = target;
        g_injected = false;
        {
            hook_test::IatOverride flush;
            CHECK(flush.install("FlushInstructionCache", &fake_near_flush_icache, g_real_flush_icache));
            CHECK(hook.uninstall());
        }
        CHECK(g_injected);
        CHECK(!hook.installed());
        CHECK(std::memcmp(target, synthetic_code, sizeof(synthetic_code)) == 0);
        // The shim failed the flush; run the new bytes only after a real one.
        CHECK(FlushInstructionCache(GetCurrentProcess(), target, NearHook::patch_len) != 0);
        CHECK(target_fn(10) == 17);
    }

    // 4. Uninstall: making the word writable fails once. The retry restores it.
    {
        CodePage page;
        CHECK(load_code(page, 0u));
        auto* target = static_cast<uint8_t*>(page.ptr);
        const auto target_fn = reinterpret_cast<TargetFn>(target);

        NearHook hook;
        CHECK(hook.install(target, reinterpret_cast<void*>(&detour_add_100), nullptr,
                           prologue, 5u));
        g_fail_word_addr = target;
        g_injected = false;
        g_fail_prot = PAGE_EXECUTE_READWRITE;
        {
            hook_test::IatOverride vp;
            CHECK(vp.install("VirtualProtect", &fake_near_virtual_protect, g_real_virtual_protect));
            CHECK(hook.uninstall());
        }
        CHECK(g_injected);
        CHECK(!hook.installed());
        CHECK(std::memcmp(target, synthetic_code, sizeof(synthetic_code)) == 0);
        CHECK(target_fn(10) == 17);
    }

    // 5. Install: making the word writable fails. The refusal puts the
    //    previous output back.
    {
        CodePage page;
        CHECK(load_code(page, 0u));
        auto* target = static_cast<uint8_t*>(page.ptr);
        const auto target_fn = reinterpret_cast<TargetFn>(target);

        std::atomic<void*> published{target};
        g_fail_word_addr = target;
        g_injected = false;
        g_fail_prot = PAGE_EXECUTE_READWRITE;
        NearHook hook;
        std::string error;
        {
            hook_test::IatOverride vp;
            CHECK(vp.install("VirtualProtect", &fake_near_virtual_protect, g_real_virtual_protect));
            CHECK(!hook.install(target, reinterpret_cast<void*>(&detour_add_100), nullptr,
                                prologue, 5u, &error, &published));
        }
        CHECK(g_injected);
        CHECK(error.find("writable") != std::string::npos);
        CHECK(!hook.installed());
        CHECK(published.load() == target);
        CHECK(std::memcmp(target, synthetic_code, sizeof(synthetic_code)) == 0);
        CHECK(target_fn(10) == 17);
    }

    return true;
}

bool test_win64_incomplete_thread_enumeration_refused()
{
    const std::span<const uint8_t> prologue(synthetic_code, 12u);

    // 1. Thread32First failure must refuse install rather than patching unsuspended.
    {
        CodePage page;
        CHECK(load_code(page, 0u));
        auto* target = static_cast<uint8_t*>(page.ptr);
        NearHook hook;
        std::string error;
        {
            hook_test::IatOverride first;
            CHECK(first.install("Thread32First", &fake_thread32_first_fail, g_real_thread32_first));
            CHECK(!hook.install(target, reinterpret_cast<void*>(&detour_add_100), nullptr,
                                prologue, 5u, &error));
        }
        CHECK(error.find("suspended") != std::string::npos);
        CHECK(!hook.installed());
        CHECK(std::memcmp(target, synthetic_code, sizeof(synthetic_code)) == 0);
    }

    // 2. Thread32Next stopping without ERROR_NO_MORE_FILES must refuse install
    //    and resume any threads already suspended.
    {
        CodePage page;
        CHECK(load_code(page, 0u));
        auto* target = static_cast<uint8_t*>(page.ptr);
        HANDLE stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        CHECK(stop_event != nullptr);
        DWORD helper_id = 0;
        HANDLE helper =
            CreateThread(nullptr, 0, &wait_for_event_thread, stop_event, 0, &helper_id);
        CHECK(helper != nullptr);
        g_helper_thread_id = helper_id;
        g_helper_thread = helper;
        g_helper_thread_seen = false;
        g_helper_suspend_count = 0;

        NearHook hook;
        std::string error;
        {
            hook_test::IatOverride first;
            CHECK(first.install("Thread32First", &fake_thread32_first_note, g_real_thread32_first));
            hook_test::IatOverride next;
            CHECK(next.install("Thread32Next", &fake_thread32_next_fail, g_real_thread32_next));
            CHECK(!hook.install(target, reinterpret_cast<void*>(&detour_add_100), nullptr,
                                prologue, 5u, &error));
        }
        CHECK(error.find("suspended") != std::string::npos);
        CHECK(!hook.installed());
        CHECK(std::memcmp(target, synthetic_code, sizeof(synthetic_code)) == 0);
        CHECK(g_helper_suspend_count == 1u);

        CHECK(SetEvent(stop_event) != 0);
        const DWORD wait_status = WaitForSingleObject(helper, 2000);
        (void)CloseHandle(helper);
        (void)CloseHandle(stop_event);
        CHECK(wait_status == WAIT_OBJECT_0);
    }

    return true;
}

#endif // VISE_TEST_WIN64

} // namespace

int main()
{
    if (!test_argument_validation())
        return 1;
#if VISE_TEST_WIN64
    if (!test_win64_near_hook_lifecycle())
        return 1;
    if (!test_win64_unaligned_target_rejected())
        return 1;
    if (!test_win64_uninstall_keeps_adjacent_bytes())
        return 1;
    if (!test_win64_thread_inside_patch_refused())
        return 1;
    if (!test_win64_install_while_called())
        return 1;
    if (!test_win64_restore_and_flush_failures())
        return 1;
    if (!test_win64_incomplete_thread_enumeration_refused())
        return 1;
#endif
    std::puts("VISE near hook tests passed");
    return 0;
}
