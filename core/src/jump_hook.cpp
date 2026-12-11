#include <vise/jump_hook.hpp>

#include "hook_memory.hpp"

#include <algorithm>
#include <cstring>

namespace vise::core {
namespace {

bool fail(std::string* out_error, const char* message)
{
    if (out_error != nullptr)
        out_error->assign(message);
    return false;
}

} // namespace

JumpHook::~JumpHook() noexcept
{
    (void)uninstall();
}

bool JumpHook::install(void* target, void* detour, std::span<const uint8_t> expected_prologue,
                       std::size_t move_len, std::optional<RipRelative> rip_relative,
                       std::string* out_error, std::atomic<void*>* out_trampoline)
{
    if (out_error != nullptr)
        out_error->clear();
    if (installed())
        return fail(out_error, "jump hook is already installed");
    if (target == nullptr || detour == nullptr || target == detour)
        return fail(out_error, "jump hook needs distinct, non-null target and detour addresses");
    if (move_len != 0u && (move_len < patch_len || move_len > 16u))
        return fail(out_error, "jump hook move_len must be zero or between 5 and 16 bytes");
    if (expected_prologue.size() < std::max(patch_len, move_len) || expected_prologue.size() > 64u)
        return fail(out_error, "jump hook expected_prologue must cover the patch and moved bytes");

    const auto address = reinterpret_cast<std::uintptr_t>(target);
    if (address % sizeof(uint64_t) + patch_len > sizeof(uint64_t))
        return fail(out_error, "jump hook target's first 5 bytes must lie within one aligned 8-byte word");

    if (rip_relative) {
        const auto [offset, length] = *rip_relative;
        if (length < 6u || length > 15u || offset > move_len || length > move_len - offset)
            return fail(out_error, "jump hook RIP-relative instruction must fit in the moved bytes");
        const auto modrm = expected_prologue[offset + length - 5u];
        if ((modrm & 0xC7u) != 0x05u)
            return fail(out_error, "jump hook RIP-relative instruction must end in ModRM and disp32");
        // The relocated operand still refers to the target, whose first five
        // bytes become the jump.
        int32_t disp32 = 0;
        std::memcpy(&disp32, expected_prologue.data() + offset + length - sizeof(disp32),
                    sizeof(disp32));
        if (offset + length + static_cast<std::size_t>(disp32) < patch_len)
            return fail(out_error, "jump hook RIP-relative operand must not refer to the patched bytes");
    }

#if VISE_NEAR_HOOK_WIN64
    auto* target_bytes = static_cast<uint8_t*>(target);
    std::array<uint8_t, 64> snapshot{};
    std::memcpy(snapshot.data(), expected_prologue.data(), expected_prologue.size());
    if (std::memcmp(target_bytes, snapshot.data(), expected_prologue.size()) != 0)
        return fail(out_error, "jump hook target prologue does not match expected bytes");

    hook_memory::ExecutableBlock block(address);
    auto* stub = block.data();
    if (stub == nullptr)
        return fail(out_error, "no free memory within 2 GB of the jump hook target");

    int32_t displacement = 0;
    if (!hook_memory::rel32(address + patch_len, reinterpret_cast<std::uintptr_t>(stub), displacement))
        return fail(out_error, "jump hook stub is out of rel32 range");
    hook_memory::write_abs_jmp64(stub, reinterpret_cast<std::uintptr_t>(detour));

    uint8_t* trampoline = nullptr;
    if (move_len != 0u) {
        constexpr std::size_t trampoline_offset = 32u;
        trampoline = stub + trampoline_offset;
        std::memcpy(trampoline, snapshot.data(), move_len);
        if (rip_relative) {
            const std::size_t end = rip_relative->offset + rip_relative->length;
            auto* operand = trampoline + end - sizeof(int32_t);
            const auto reference = hook_memory::rel32_target(address + end, operand);
            int32_t relocated = 0;
            if (!hook_memory::rel32(reinterpret_cast<std::uintptr_t>(trampoline + end),
                                    reference, relocated))
                return fail(out_error, "jump hook RIP-relative operand is out of trampoline range");
            std::memcpy(operand, &relocated, sizeof(relocated));
        }
        hook_memory::write_abs_jmp64(trampoline + move_len, address + move_len);
    }
    if (!block.make_executable())
        return fail(out_error, "could not make the jump hook stub executable");

    std::array<uint8_t, patch_len> patch{0xE9u};
    std::memcpy(patch.data() + 1u, &displacement, sizeof(displacement));
    const auto result = hook_memory::patch_code(
        target_bytes, std::span(snapshot).first(expected_prologue.size()), 0u,
        patch, out_trampoline, trampoline);
    if (!result.committed)
        return fail(out_error, result.error);

    block.retain();
    target_ = target_bytes;
    trampoline_ = trampoline;
    std::copy_n(snapshot.begin(), patch_len, bytes_.original.begin());
    bytes_.patched = patch;
    if (!result.ok() && out_error != nullptr)
        out_error->assign(result.error);
    return true;
#else
    (void)out_trampoline;
    return fail(out_error, "jump hook is only supported on Windows x64");
#endif
}

bool JumpHook::uninstall() noexcept
{
#if VISE_NEAR_HOOK_WIN64
    if (!installed())
        return false;
    const auto result = hook_memory::patch_code(target_, bytes_.patched, 0u, bytes_.original);
    if (result.committed) {
        target_ = nullptr;
        trampoline_ = nullptr;
    }
    return result.committed;
#else
    return false;
#endif
}

} // namespace vise::core
