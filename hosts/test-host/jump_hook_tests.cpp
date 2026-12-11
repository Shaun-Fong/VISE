#include <vise/jump_hook.hpp>

#include "hook_test_page.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <string>

namespace {

using vise::core::JumpHook;
#if VISE_TEST_WIN64
using namespace hook_test;
#endif

bool test_checks_relocation_bounds()
{
    alignas(8) uint8_t code[] = {0x90, 0x48, 0x8B, 0x05, 0, 0, 0, 0, 0xC3, 0x90};
    uint8_t detour = 0;
    JumpHook hook;
    std::string error;
    std::atomic<void*> published{&detour};

    for (const auto relative : {JumpHook::RipRelative{1u, 5u},
                               JumpHook::RipRelative{0u, 16u},
                               JumpHook::RipRelative{std::numeric_limits<std::size_t>::max(), 7u},
                               JumpHook::RipRelative{2u, 7u}}) {
        CHECK(!hook.install(code, &detour, code, 8u, relative, &error, &published));
        CHECK(error.find("fit in the moved bytes") != std::string::npos);
    }
    CHECK(!hook.install(code, &detour, code, 0u, JumpHook::RipRelative{1u, 7u}, &error));
    CHECK(error.find("fit in the moved bytes") != std::string::npos);
    CHECK(!hook.install(code, &detour, code, 8u, JumpHook::RipRelative{0u, 7u}, &error));
    CHECK(error.find("ModRM and disp32") != std::string::npos);

    // movzx eax, byte ptr [rip + disp32]; ret, reading the first and the fifth
    // patched byte. The trampoline would read the jump there.
    alignas(8) uint8_t self_read[] = {0x0F, 0xB6, 0x05, 0, 0, 0, 0, 0xC3};
    for (const int32_t displacement : {-7, -3}) {
        std::memcpy(self_read + 3u, &displacement, sizeof(displacement));
        CHECK(!hook.install(self_read, &detour, self_read, 7u, JumpHook::RipRelative{0u, 7u},
                            &error, &published));
        CHECK(error.find("patched bytes") != std::string::npos);
    }
    CHECK(published.load() == &detour);
    CHECK(!hook.installed());
    return true;
}

bool test_checks_patch_bounds()
{
    alignas(8) std::array<uint8_t, 16> code{};
    uint8_t detour = 0;
    JumpHook hook;
    std::string error;
    CHECK(!hook.install(code.data(), &detour, std::span(code).first(4u), 0u, {}, &error));
    CHECK(error.find("cover the patch") != std::string::npos);
    CHECK(!hook.install(code.data() + 4u, &detour, std::span(code).subspan(4u), 0u, {}, &error));
    CHECK(error.find("aligned 8-byte word") != std::string::npos);
#if !VISE_TEST_WIN64
    CHECK(!hook.install(code.data(), &detour, code, 0u, {}, &error));
    CHECK(error.find("only supported on Windows x64") != std::string::npos);
#endif
    CHECK(!hook.installed());
    return true;
}

#if VISE_TEST_WIN64

constexpr uint8_t sum_args[] = {
    0x48, 0x89, 0xC8, // mov rax, rcx
    0x48, 0x01, 0xD0, // add rax, rdx
    0x4C, 0x01, 0xC0, // add rax, r8
    0xC3,
};

using TargetFn = int64_t (*)(int64_t, int64_t, int64_t);
std::atomic<void*> g_trampoline{nullptr};

int64_t detour_replace(int64_t a, int64_t b, int64_t c)
{
    return a + 10 * b + 100 * c;
}

int64_t detour_forward(int64_t a, int64_t b, int64_t c)
{
    const auto trampoline = reinterpret_cast<TargetFn>(g_trampoline.load(std::memory_order_acquire));
    return trampoline == nullptr ? -1 : trampoline(a, b, c) + 100;
}

bool test_three_argument_replacement()
{
    CodePage page;
    CHECK(page.allocate());
    auto* entry = page.bytes;
    std::memcpy(entry, sum_args, sizeof(sum_args));
    CHECK(page.protect(0u, CodePage::size, PAGE_EXECUTE_READ));
    const auto fn = reinterpret_cast<TargetFn>(entry);
    CHECK(fn(1, 2, 3) == 6);

    JumpHook hook;
    std::atomic<void*> published{entry};
    std::array<uint8_t, sizeof(sum_args)> wrong{};
    std::memcpy(wrong.data(), sum_args, wrong.size());
    wrong.back() ^= 0x01u;
    std::string error;
    auto* replacement = reinterpret_cast<void*>(&detour_replace);
    CHECK(!hook.install(entry, replacement, wrong, 0u, {}, &error, &published));
    CHECK(error.find("expected bytes") != std::string::npos);
    CHECK(published.load() == entry);
    CHECK(fn(1, 2, 3) == 6);

    CHECK(hook.install(entry, replacement, sum_args, 0u, {}, &error, &published));
    CHECK(hook.trampoline() == nullptr);
    CHECK(published.load() == nullptr);
    CHECK(entry[0] == 0xE9u);
    CHECK(std::memcmp(entry + 5u, sum_args + 5u, sizeof(sum_args) - 5u) == 0);
    CHECK(fn(1, 2, 3) == 321);
    CHECK(hook.uninstall());
    CHECK(fn(1, 2, 3) == 6);
    return true;
}

bool test_plain_trampoline_and_restore()
{
    CodePage page;
    CHECK(page.allocate());
    auto* entry = page.bytes;
    std::memcpy(entry, sum_args, sizeof(sum_args));
    CHECK(page.protect(0u, CodePage::size, PAGE_EXECUTE_READ));
    const auto fn = reinterpret_cast<TargetFn>(entry);
    JumpHook hook;
    g_trampoline = nullptr;
    CHECK(hook.install(entry, reinterpret_cast<void*>(&detour_forward), sum_args, 6u,
                       {}, nullptr, &g_trampoline));
    const auto trampoline = reinterpret_cast<TargetFn>(g_trampoline.load());
    CHECK(trampoline != nullptr);
    CHECK(trampoline == reinterpret_cast<TargetFn>(hook.trampoline()));
    CHECK(fn(1, 2, 3) == 106);

    const uint8_t saved_jump_byte = entry[4];
    CHECK(write_code_byte(entry + 4u, static_cast<uint8_t>(saved_jump_byte ^ 0x01u)));
    CHECK(!hook.uninstall());
    CHECK(entry[4] == (saved_jump_byte ^ 0x01u));
    CHECK(write_code_byte(entry + 4u, saved_jump_byte));

    // Byte 7 shares the atomic word but belongs to a different writer.
    CHECK(write_code_byte(entry + 7u, 0xCCu));
    CHECK(hook.uninstall());
    CHECK(!hook.installed());
    CHECK(entry[7] == 0xCCu);
    CHECK(write_code_byte(entry + 7u, sum_args[7]));
    CHECK(std::memcmp(entry, sum_args, sizeof(sum_args)) == 0);
    CHECK(fn(1, 2, 3) == 6);
    CHECK(reinterpret_cast<TargetFn>(g_trampoline.load()) == trampoline);
    CHECK(trampoline(1, 2, 3) == 6);
    return true;
}

bool test_relocates_rip_relative_load()
{
    CodePage page;
    CHECK(page.allocate());
    auto* entry = page.bytes + 128u;
    constexpr int64_t value = 39;
    std::memcpy(page.bytes, &value, sizeof(value));
    uint8_t code[] = {
        0x56, 0x57, 0x53,                         // push rsi; push rdi; push rbx
        0x4C, 0x8B, 0x0D, 0x00, 0x00, 0x00, 0x00, // mov r9, [rip + disp32]
        0x4A, 0x8D, 0x04, 0x0A,                   // lea rax, [rdx + r9]
        0x5B, 0x5F, 0x5E, 0xC3,                   // pop rbx; pop rdi; pop rsi; ret
    };
    constexpr std::size_t move_len = 10u;
    const auto displacement = static_cast<int32_t>(page.bytes - (entry + move_len));
    std::memcpy(code + 6u, &displacement, sizeof(displacement));
    std::memcpy(entry, code, sizeof(code));
    CHECK(page.protect(0u, CodePage::size, PAGE_EXECUTE_READ));
    const auto fn = reinterpret_cast<TargetFn>(entry);
    CHECK(fn(0, 3, 0) == 42);

    g_trampoline = nullptr;
    {
        JumpHook hook;
        CHECK(hook.install(entry, reinterpret_cast<void*>(&detour_forward), code, move_len,
                           JumpHook::RipRelative{3u, 7u}, nullptr, &g_trampoline));
        const auto* trampoline = static_cast<const uint8_t*>(hook.trampoline());
        int32_t relocated = 0;
        std::memcpy(&relocated, trampoline + 6u, sizeof(relocated));
        // Check the reference before executing so a broken fixup fails cleanly.
        CHECK(reinterpret_cast<std::uintptr_t>(trampoline + move_len) +
                  static_cast<std::uintptr_t>(relocated) ==
              reinterpret_cast<std::uintptr_t>(page.bytes));
        CHECK(fn(0, 3, 0) == 142);
    }
    CHECK(fn(0, 3, 0) == 42);
    return true;
}

bool test_relocated_operand_may_follow_patch()
{
    CodePage page;
    CHECK(page.allocate());
    auto* entry = page.bytes;
    constexpr uint8_t code[] = {0x0F, 0xB6, 0x05, 0xFE, 0xFF, 0xFF, 0xFF, // movzx eax, byte ptr [rip - 2]
                                0xC3};
    std::memcpy(entry, code, sizeof(code));
    CHECK(page.protect(0u, CodePage::size, PAGE_EXECUTE_READ));
    const auto fn = reinterpret_cast<TargetFn>(entry);
    CHECK(fn(0, 0, 0) == 0xFF);

    g_trampoline = nullptr;
    JumpHook hook;
    CHECK(hook.install(entry, reinterpret_cast<void*>(&detour_forward), code, 7u,
                       JumpHook::RipRelative{0u, 7u}, nullptr, &g_trampoline));
    CHECK(fn(0, 0, 0) == 0xFF + 100);
    return true;
}

bool test_jump_refuses_thread_inside_patch()
{
    CodePage page;
    CHECK(page.allocate());
    std::memcpy(page.bytes, sum_args, sizeof(sum_args));
    CHECK(page.protect(0u, CodePage::size, PAGE_EXECUTE_READ));
    ParkedThread thread;
    CHECK(thread.park_at(page.bytes + 3u));
    JumpHook hook;
    std::string error;
    CHECK(!hook.install(page.bytes, reinterpret_cast<void*>(&detour_replace), sum_args,
                        0u, {}, &error));
    CHECK(error == "a thread stayed inside the hook patch");
    CHECK(std::memcmp(page.bytes, sum_args, sizeof(sum_args)) == 0);
    return true;
}

using VirtualProtectFn = BOOL(WINAPI*)(LPVOID, SIZE_T, DWORD, PDWORD);
using FlushInstructionCacheFn = BOOL(WINAPI*)(HANDLE, LPCVOID, SIZE_T);

VirtualProtectFn g_real_virtual_protect = nullptr;
FlushInstructionCacheFn g_real_flush_icache = nullptr;
void* g_fail_word_addr = nullptr;
DWORD g_fail_prot = 0;
bool g_injected = true;

// Each shim fails the first matching call after g_injected is cleared, and sets it.
BOOL WINAPI fake_virtual_protect(LPVOID addr, SIZE_T size, DWORD new_prot, PDWORD old_prot)
{
    if (!g_injected && addr == g_fail_word_addr && size == sizeof(uint64_t) &&
        new_prot == g_fail_prot) {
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

bool test_jump_reports_restore_and_flush_failures()
{
    // 1. Install: VirtualProtect restore fails after commit. The hook is
    //    installed and reports the error, and uninstall restores the entry.
    {
        CodePage page;
        CHECK(page.allocate());
        auto* entry = page.bytes;
        std::memcpy(entry, sum_args, sizeof(sum_args));
        CHECK(page.protect(0u, CodePage::size, PAGE_EXECUTE_READ));

        g_trampoline = nullptr;
        g_fail_word_addr = entry;
        g_injected = false;
        g_fail_prot = PAGE_EXECUTE_READ;
        JumpHook hook;
        std::string error;
        {
            IatOverride vp;
            CHECK(vp.install("VirtualProtect", &fake_virtual_protect, g_real_virtual_protect));
            CHECK(hook.install(entry, reinterpret_cast<void*>(&detour_forward), sum_args, 6u,
                               {}, &error, &g_trampoline));
        }
        CHECK(error.find("installed") != std::string::npos);
        CHECK(error.find("page protection") != std::string::npos);
        CHECK(hook.installed());
        CHECK(g_trampoline.load() != nullptr);
        const auto fn = reinterpret_cast<TargetFn>(entry);
        CHECK(fn(1, 2, 3) == 106);
        CHECK(hook.uninstall());
        CHECK(std::memcmp(entry, sum_args, sizeof(sum_args)) == 0);
        CHECK(fn(1, 2, 3) == 6);
        CHECK(page.protect(0u, CodePage::size, PAGE_EXECUTE_READ));
    }

    // 2. Install: FlushInstructionCache fails after commit. Same rule.
    {
        CodePage page;
        CHECK(page.allocate());
        auto* entry = page.bytes;
        std::memcpy(entry, sum_args, sizeof(sum_args));
        CHECK(page.protect(0u, CodePage::size, PAGE_EXECUTE_READ));

        g_trampoline = nullptr;
        g_fail_word_addr = entry;
        g_injected = false;
        JumpHook hook;
        std::string error;
        {
            IatOverride flush;
            CHECK(flush.install("FlushInstructionCache", &fake_flush_icache, g_real_flush_icache));
            CHECK(hook.install(entry, reinterpret_cast<void*>(&detour_forward), sum_args, 6u,
                               {}, &error, &g_trampoline));
        }
        CHECK(error.find("installed") != std::string::npos);
        CHECK(error.find("instruction cache") != std::string::npos);
        CHECK(hook.installed());
        CHECK(g_trampoline.load() != nullptr);
        // The shim failed the flush; run the new bytes only after a real one.
        CHECK(FlushInstructionCache(GetCurrentProcess(), entry, JumpHook::patch_len) != 0);
        const auto fn = reinterpret_cast<TargetFn>(entry);
        CHECK(fn(1, 2, 3) == 106);
        CHECK(hook.uninstall());
        CHECK(std::memcmp(entry, sum_args, sizeof(sum_args)) == 0);
        CHECK(fn(1, 2, 3) == 6);
    }

    // 3. Uninstall: VirtualProtect restore fails after restoring original bytes.
    {
        CodePage page;
        CHECK(page.allocate());
        auto* entry = page.bytes;
        std::memcpy(entry, sum_args, sizeof(sum_args));
        CHECK(page.protect(0u, CodePage::size, PAGE_EXECUTE_READ));

        g_trampoline = nullptr;
        JumpHook hook;
        CHECK(hook.install(entry, reinterpret_cast<void*>(&detour_forward), sum_args, 6u,
                           {}, nullptr, &g_trampoline));
        g_fail_word_addr = entry;
        g_injected = false;
        g_fail_prot = PAGE_EXECUTE_READ;
        {
            IatOverride vp;
            CHECK(vp.install("VirtualProtect", &fake_virtual_protect, g_real_virtual_protect));
            CHECK(hook.uninstall());
        }
        CHECK(g_injected);
        CHECK(!hook.installed());
        CHECK(std::memcmp(entry, sum_args, sizeof(sum_args)) == 0);
        const auto fn = reinterpret_cast<TargetFn>(entry);
        CHECK(fn(1, 2, 3) == 6);
        CHECK(page.protect(0u, CodePage::size, PAGE_EXECUTE_READ));
    }

    // 4. Making the word writable fails: install puts the output back, and
    //    uninstall keeps the hook.
    {
        CodePage page;
        CHECK(page.allocate());
        auto* entry = page.bytes;
        std::memcpy(entry, sum_args, sizeof(sum_args));
        CHECK(page.protect(0u, CodePage::size, PAGE_EXECUTE_READ));

        g_trampoline = entry;
        g_fail_word_addr = entry;
        g_injected = false;
        g_fail_prot = PAGE_EXECUTE_READWRITE;
        JumpHook hook;
        std::string error;
        {
            IatOverride vp;
            CHECK(vp.install("VirtualProtect", &fake_virtual_protect, g_real_virtual_protect));
            CHECK(!hook.install(entry, reinterpret_cast<void*>(&detour_forward), sum_args, 6u,
                                {}, &error, &g_trampoline));
        }
        CHECK(error.find("writable") != std::string::npos);
        CHECK(!hook.installed());
        CHECK(g_trampoline.load() == entry);
        CHECK(std::memcmp(entry, sum_args, sizeof(sum_args)) == 0);

        CHECK(hook.install(entry, reinterpret_cast<void*>(&detour_forward), sum_args, 6u,
                           {}, nullptr, &g_trampoline));
        g_injected = false;
        {
            IatOverride vp;
            CHECK(vp.install("VirtualProtect", &fake_virtual_protect, g_real_virtual_protect));
            CHECK(!hook.uninstall());
        }
        CHECK(g_injected);
        CHECK(hook.installed());
        CHECK(entry[0] == 0xE9u);
        CHECK(hook.uninstall());
        CHECK(std::memcmp(entry, sum_args, sizeof(sum_args)) == 0);
    }

    return true;
}

#endif

} // namespace

int main()
{
    if (!test_checks_relocation_bounds() || !test_checks_patch_bounds())
        return 1;
#if VISE_TEST_WIN64
    if (!test_three_argument_replacement() || !test_plain_trampoline_and_restore() ||
        !test_relocates_rip_relative_load() || !test_relocated_operand_may_follow_patch() ||
        !test_jump_refuses_thread_inside_patch() ||
        !test_jump_reports_restore_and_flush_failures())
        return 1;
#else
    std::puts("Windows x64 jump hook execution tests skipped");
#endif
    std::puts("VISE jump hook tests passed");
    return 0;
}
