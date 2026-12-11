#include <vise/call_hook.hpp>

#include "hook_test_page.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>

namespace {

using vise::core::CallHook;
using CallBytes = std::array<uint8_t, CallHook::patch_len>;
#if VISE_TEST_WIN64
using namespace hook_test;
#endif

bool test_requires_e8()
{
    alignas(8) CallBytes code{0xE9u};
    CallBytes detour{};
    CallHook hook;
    std::string error;
    std::atomic<void*> original{detour.data()};
    CHECK(!hook.install(code.data(), detour.data(), code, original, &error));
    CHECK(error.find("E8") != std::string::npos);
    CHECK(original.load() == detour.data());
#if !VISE_TEST_WIN64
    code.front() = 0xE8u;
    CHECK(!hook.install(code.data(), detour.data(), code, original, &error));
    CHECK(error.find("only supported on Windows x64") != std::string::npos);
#endif
    CHECK(!hook.installed());
    return true;
}

bool test_refuses_split_operand()
{
    alignas(8) std::array<uint8_t, 16> code{};
    CallBytes detour{};
    for (std::size_t offset : {4u, 5u, 6u}) {
        code.fill(0x90u);
        code[offset] = 0xE8u;
        CallHook hook;
        std::string error;
        std::atomic<void*> original{detour.data()};
        std::span<const uint8_t, CallHook::patch_len> expected(code.data() + offset,
                                                               CallHook::patch_len);
        CHECK(!hook.install(code.data() + offset, detour.data(), expected, original, &error));
        CHECK(error.find("aligned 8-byte word") != std::string::npos);
        CHECK(original.load() == detour.data());
        CHECK(!hook.installed());
    }
    return true;
}

#if VISE_TEST_WIN64

using TargetFn = int64_t (*)(int64_t, int64_t, int64_t);
std::atomic<void*> g_original{nullptr};

int64_t detour_forward(int64_t a, int64_t b, int64_t c)
{
    const auto original = reinterpret_cast<TargetFn>(g_original.load(std::memory_order_acquire));
    return original == nullptr ? -1 : original(a, b, c) + 100;
}

CallBytes write_caller(uint8_t* site, uint8_t* original)
{
    constexpr uint8_t before[] = {0x48, 0x83, 0xEC, 0x28};       // sub rsp, 28h
    constexpr uint8_t after[] = {0x48, 0x83, 0xC4, 0x28, 0xC3}; // add rsp, 28h; ret
    CallBytes call{0xE8u};
    const auto displacement = static_cast<int32_t>(original - (site + call.size()));
    std::memcpy(call.data() + 1u, &displacement, sizeof(displacement));
    std::memcpy(site - sizeof(before), before, sizeof(before));
    std::memcpy(site, call.data(), call.size());
    std::memcpy(site + call.size(), after, sizeof(after));
    return call;
}

constexpr uint8_t sum_args[] = {
    0x48, 0x89, 0xC8, // mov rax, rcx
    0x48, 0x01, 0xD0, // add rax, rdx
    0x4C, 0x01, 0xC0, // add rax, r8
    0xC3,
};

std::uintptr_t call_target(uint8_t* site)
{
    int32_t displacement = 0;
    std::memcpy(&displacement, site + 1u, sizeof(displacement));
    return reinterpret_cast<std::uintptr_t>(site + CallHook::patch_len) +
           static_cast<std::uintptr_t>(displacement);
}

bool test_checks_every_call_byte()
{
    CodePage page;
    CHECK(page.allocate());
    auto* site = page.bytes + 128u;
    auto* detour = page.bytes + 256u;
    const auto expected = write_caller(site, detour + 32u);
    std::atomic<void*> original{detour};
    for (std::size_t i = 0; i < expected.size(); ++i) {
        site[i] ^= 0x01u;
        CallHook hook;
        std::string error;
        CHECK(!hook.install(site, detour, expected, original, &error));
        CHECK(error.find("expected bytes") != std::string::npos);
        CHECK(site[i] == (expected[i] ^ 0x01u));
        CHECK(original.load() == detour);
        site[i] = expected[i];
    }
    return true;
}

bool test_direct_call_retargets_only_operand()
{
    CodePage page;
    CHECK(page.allocate());
    auto* site = page.bytes + 135u; // opcode in the word before the operand
    auto* original = page.bytes + 256u;
    auto* detour = page.bytes + 512u;
    constexpr uint8_t return_100[] = {0xB8, 0x64, 0x00, 0x00, 0x00, 0xC3}; // mov eax, 100; ret
    std::memcpy(original, sum_args, sizeof(sum_args));
    std::memcpy(detour, return_100, sizeof(return_100));
    const auto expected = write_caller(site, original);
    CHECK(page.protect(0u, CodePage::size, PAGE_EXECUTE_READ));
    const auto caller = reinterpret_cast<TargetFn>(site - 4u);
    CHECK(caller(1, 2, 3) == 6);

    std::atomic<void*> published{nullptr};
    {
        CallHook hook;
        CHECK(hook.install(site, detour, expected, published));
        CHECK(published.load() == original);
        CHECK(site[0] == 0xE8u);
        CHECK(call_target(site) == reinterpret_cast<std::uintptr_t>(detour));
        CHECK(caller(1, 2, 3) == 100);

        // A writer touching the opcode owns the call even though the
        // four displacement bytes still match.
        CHECK(write_code_byte(site, 0xE9u));
        CHECK(!hook.uninstall());
        CHECK(hook.installed());
        CHECK(site[0] == 0xE9u);
        CHECK(write_code_byte(site, 0xE8u));
        CHECK(write_code_byte(site + 8u, 0xCCu));
    }
    CHECK(site[8] == 0xCCu);
    CHECK(write_code_byte(site + 8u, 0x28u));
    CHECK(std::memcmp(site, expected.data(), expected.size()) == 0);
    CHECK(published.load() == original);
    CHECK(caller(1, 2, 3) == 6);
    return true;
}

bool allocate_far_page(CodePage& page, std::uintptr_t detour)
{
    for (std::uintptr_t address : {0x100000000ull, 0x200000000ull, 0x1000000000ull}) {
        if ((detour > address + 0x80010000ull || address > detour + 0x80010000ull) &&
            page.allocate(reinterpret_cast<void*>(address)))
            return true;
    }
    return false;
}

bool test_far_call_uses_nearby_stub()
{
    CodePage page;
    const auto detour = reinterpret_cast<std::uintptr_t>(&detour_forward);
    CHECK(allocate_far_page(page, detour));
    auto* original = page.bytes + 64u;
    auto* site = page.bytes + 128u;
    std::memcpy(original, sum_args, sizeof(sum_args));
    const auto expected = write_caller(site, original);
    CHECK(page.protect(0u, CodePage::size, PAGE_EXECUTE_READ));

    CallHook hook;
    g_original = nullptr;
    CHECK(hook.install(site, reinterpret_cast<void*>(detour), expected, g_original));
    CHECK(g_original.load() == original);
    CHECK(site[0] == 0xE8u);
    const auto stub = call_target(site);
    CHECK(stub != detour);
    const auto caller = reinterpret_cast<TargetFn>(site - 4u);
    CHECK(caller(1, 2, 3) == 106);

    const uint8_t saved_operand_byte = site[4];
    CHECK(write_code_byte(site + 4u, static_cast<uint8_t>(saved_operand_byte ^ 0x01u)));
    CHECK(!hook.uninstall());
    CHECK(site[4] == (saved_operand_byte ^ 0x01u));
    CHECK(write_code_byte(site + 4u, saved_operand_byte));
    CHECK(hook.uninstall());
    CHECK(std::memcmp(site, expected.data(), expected.size()) == 0);
    CHECK(caller(1, 2, 3) == 6);
    CHECK(reinterpret_cast<TargetFn>(stub)(1, 2, 3) == 106);
    return true;
}

bool test_win64_refuses_split_operand_preserves_state()
{
    CodePage page;
    CHECK(page.allocate());
    auto* original = page.bytes + 64u;
    auto* site = page.bytes + CodePage::size - 3u; // operand straddles word and page boundary
    auto* detour = page.bytes + 256u;
    std::memcpy(original, sum_args, sizeof(sum_args));
    const auto expected = write_caller(site, original);
    CHECK(page.protect(0u, CodePage::size, PAGE_EXECUTE_READ));
    // Page two keeps PAGE_EXECUTE_READWRITE for the check below, so flush it alone.
    CHECK(FlushInstructionCache(GetCurrentProcess(), page.bytes + CodePage::size,
                                CodePage::size) != 0);

    CallHook hook;
    std::string error;
    std::atomic<void*> published{detour};
    CHECK(!hook.install(site, detour, expected, published, &error));
    CHECK(error.find("aligned 8-byte word") != std::string::npos);
    CHECK(!hook.installed());
    CHECK(std::memcmp(site, expected.data(), expected.size()) == 0);
    CHECK(published.load() == detour);

    MEMORY_BASIC_INFORMATION first{};
    MEMORY_BASIC_INFORMATION second{};
    CHECK(VirtualQuery(site, &first, sizeof(first)) != 0);
    CHECK(VirtualQuery(site + 4u, &second, sizeof(second)) != 0);
    CHECK(first.Protect == PAGE_EXECUTE_READ);
    CHECK(second.Protect == PAGE_EXECUTE_READWRITE);
    const auto caller = reinterpret_cast<TargetFn>(site - 4u);
    CHECK(caller(1, 2, 3) == 6);
    return true;
}

bool test_call_refuses_threads_inside_patch()
{
    CodePage page;
    CHECK(page.allocate());
    auto* site = page.bytes + 128u;
    auto* original = page.bytes + 256u;
    auto* detour = page.bytes + 512u;
    const auto expected = write_caller(site, original);
    CallHook hook;
    std::string error;
    std::atomic<void*> published{nullptr};
    {
        ParkedThread thread;
        CHECK(thread.park_at(site + 4u));
        CHECK(!hook.install(site, detour, expected, published, &error));
        CHECK(error == "a thread stayed inside the hook patch");
        CHECK(std::memcmp(site, expected.data(), expected.size()) == 0);
        CHECK(published.load() == nullptr);
    }
    CHECK(hook.install(site, detour, expected, published, &error));
    {
        ParkedThread thread;
        CHECK(thread.park_at(site + 4u));
        CHECK(!hook.uninstall());
        CHECK(call_target(site) == reinterpret_cast<std::uintptr_t>(detour));
    }
    CHECK(hook.uninstall());
    return true;
}

using VirtualProtectFn = BOOL(WINAPI*)(LPVOID, SIZE_T, DWORD, PDWORD);
using FlushInstructionCacheFn = BOOL(WINAPI*)(HANDLE, LPCVOID, SIZE_T);

VirtualProtectFn g_real_virtual_protect = nullptr;
FlushInstructionCacheFn g_real_flush_icache = nullptr;
void* g_fail_word_addr = nullptr;
DWORD g_fail_restore_prot = 0;
bool g_injected = true;

// Each shim fails the first matching call after g_injected is cleared, and sets it.
BOOL WINAPI fake_virtual_protect(LPVOID addr, SIZE_T size, DWORD new_prot, PDWORD old_prot)
{
    if (!g_injected && addr == g_fail_word_addr && size == sizeof(uint64_t) &&
        new_prot == g_fail_restore_prot) {
        g_injected = true;
        SetLastError(ERROR_ACCESS_DENIED);
        return FALSE;
    }
    return g_real_virtual_protect(addr, size, new_prot, old_prot);
}

BOOL WINAPI fake_flush_icache(HANDLE process, LPCVOID addr, SIZE_T size)
{
    if (!g_injected && addr == g_fail_word_addr && size == sizeof(uint64_t)) {
        g_injected = true;
        SetLastError(ERROR_ACCESS_DENIED);
        return FALSE;
    }
    return g_real_flush_icache(process, addr, size);
}

bool test_call_reports_restore_and_flush_failures()
{
    const auto detour = reinterpret_cast<std::uintptr_t>(&detour_forward);

    // 1. Install: VirtualProtect restore fails after commit. The hook is
    //    installed and reports the error, and uninstall restores the call.
    {
        CodePage page;
        CHECK(allocate_far_page(page, detour));
        auto* original = page.bytes + 64u;
        auto* site = page.bytes + 128u;
        std::memcpy(original, sum_args, sizeof(sum_args));
        const auto expected = write_caller(site, original);
        CHECK(page.protect(0u, CodePage::size, PAGE_EXECUTE_READ));

        g_original = nullptr;
        g_fail_word_addr = site;
        g_injected = false;
        g_fail_restore_prot = PAGE_EXECUTE_READ;
        CallHook hook;
        std::string error;
        {
            IatOverride vp;
            CHECK(vp.install("VirtualProtect", &fake_virtual_protect, g_real_virtual_protect));
            CHECK(hook.install(site, reinterpret_cast<void*>(detour), expected, g_original, &error));
        }
        CHECK(error.find("installed") != std::string::npos);
        CHECK(error.find("page protection") != std::string::npos);
        CHECK(hook.installed());
        CHECK(g_original.load() == original);
        const auto caller = reinterpret_cast<TargetFn>(site - 4u);
        CHECK(caller(1, 2, 3) == 106);
        CHECK(hook.uninstall());
        CHECK(std::memcmp(site, expected.data(), expected.size()) == 0);
        CHECK(caller(1, 2, 3) == 6);
        CHECK(page.protect(0u, CodePage::size, PAGE_EXECUTE_READ));
    }

    // 2. Install: FlushInstructionCache fails after commit. Same rule.
    {
        CodePage page;
        CHECK(allocate_far_page(page, detour));
        auto* original = page.bytes + 64u;
        auto* site = page.bytes + 128u;
        std::memcpy(original, sum_args, sizeof(sum_args));
        const auto expected = write_caller(site, original);
        CHECK(page.protect(0u, CodePage::size, PAGE_EXECUTE_READ));

        g_original = nullptr;
        g_fail_word_addr = site;
        g_injected = false;
        CallHook hook;
        std::string error;
        {
            IatOverride flush;
            CHECK(flush.install("FlushInstructionCache", &fake_flush_icache, g_real_flush_icache));
            CHECK(hook.install(site, reinterpret_cast<void*>(detour), expected, g_original, &error));
        }
        CHECK(error.find("installed") != std::string::npos);
        CHECK(error.find("instruction cache") != std::string::npos);
        CHECK(hook.installed());
        CHECK(g_original.load() == original);
        // The shim failed the flush; run the new bytes only after a real one.
        CHECK(FlushInstructionCache(GetCurrentProcess(), site, CallHook::patch_len) != 0);
        const auto caller = reinterpret_cast<TargetFn>(site - 4u);
        CHECK(caller(1, 2, 3) == 106);
        CHECK(hook.uninstall());
        CHECK(std::memcmp(site, expected.data(), expected.size()) == 0);
        CHECK(caller(1, 2, 3) == 6);
    }

    // 3. Uninstall: FlushInstructionCache fails after restoring original bytes.
    {
        CodePage page;
        CHECK(allocate_far_page(page, detour));
        auto* original = page.bytes + 64u;
        auto* site = page.bytes + 128u;
        std::memcpy(original, sum_args, sizeof(sum_args));
        const auto expected = write_caller(site, original);
        CHECK(page.protect(0u, CodePage::size, PAGE_EXECUTE_READ));

        g_original = nullptr;
        CallHook hook;
        CHECK(hook.install(site, reinterpret_cast<void*>(detour), expected, g_original));
        g_fail_word_addr = site;
        g_injected = false;
        {
            IatOverride flush;
            CHECK(flush.install("FlushInstructionCache", &fake_flush_icache, g_real_flush_icache));
            CHECK(hook.uninstall());
        }
        CHECK(g_injected);
        CHECK(!hook.installed());
        CHECK(std::memcmp(site, expected.data(), expected.size()) == 0);
        // The shim failed the flush; run the new bytes only after a real one.
        CHECK(FlushInstructionCache(GetCurrentProcess(), site, CallHook::patch_len) != 0);
        const auto caller = reinterpret_cast<TargetFn>(site - 4u);
        CHECK(caller(1, 2, 3) == 6);
    }

    return true;
}

#endif

} // namespace

int main()
{
    if (!test_requires_e8() || !test_refuses_split_operand())
        return 1;
#if VISE_TEST_WIN64
    if (!test_checks_every_call_byte() || !test_direct_call_retargets_only_operand() ||
        !test_far_call_uses_nearby_stub() || !test_win64_refuses_split_operand_preserves_state() ||
        !test_call_refuses_threads_inside_patch() || !test_call_reports_restore_and_flush_failures())
        return 1;
#else
    std::puts("Windows x64 call hook execution tests skipped");
#endif
    std::puts("VISE call hook tests passed");
    return 0;
}
