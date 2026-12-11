/*
 * Core Native ABI & Fault-Tolerance Regression Tests.
 *
 * Portable C++20 suite (Windows + Linux, zero <Windows.h> dependency) covering:
 *  1. 128-byte (16-qword) 32-byte-aligned native return scratch safety (AVX2
 *     multi-cell struct returns up to 80B/128B without stack corruption),
 *     return_count clamping across the ABI 1.1 C boundary, and Windows SEH
 *     fault containment inside native trampolines.
 *  2. 16-byte NativeHandle + Vec3 round-trip marshaling through vise_native_ctx_v1
 *     (edge IEEE-754 float bits, multi-slot packing/unpacking, 32-arg capacity
 *     boundary, and multi-return 4-qword simultaneous decoding).
 *  3. vise_host_compatible(), vise::Host::check(), vise_handle_valid(), and
 *     vise_status_name() boundary cases.
 *  4. PE64 .pdata header & extract_gta6_native_hash_from_stub() edge cases
 *     (null/inverted bounds, cmp/js exact window limits, backward/forward OOB
 *     jumps, all 16 REX.W mov r64, imm64 encodings, decoy/zero immediates).
 *  5. NativeRegistry lookup/dispatch/unregister/rebind stress test loaded with
 *     all 6,829 entries from profiles/natives.1.0.2.1.json, including ABI 1.1
 *     Core::Plugin::resolve_native_name & invoke_native verification.
 *  6. Critical multi-cell struct return sizes (16B, 24B, 32B, 48B, 64B, 80B)
 *     verifying 128B AVX2-aligned return buffer integrity, canary guards, and
 *     zeroed trailing slots.
 *  7. 16-byte NativeHandle split/merged cell marshaling (alignas(16)
 *     AlignedHandle + AlignedVec3), including skipped-cell zero padding
 *     (8-cell GET_RANDOM_VEHICLE_NODE +0x18/+0x28 & 13-cell _CREATE_PED_OUTFIT +0x30).
 *  8. Packed 8-byte Vector2 cell-0 vs. unpacked 2-cell f32 argument layouts
 *     (IS_ROAD_NODE_REGION_LOADED vs. APPROX_HEIGHT_FOR_POINT / APPROX_FLOOR_FOR_POINT).
 *  9. 64-bit MurmurHash3 / u64 model hash preservation (no upper-32-bit truncation).
 * 10. Multi-arg boundary tests (0, 1, 16, 32 max capacity, and >32 rejection).
 */

#include <vise/fault_guard.hpp>
#include <vise/native_registry.hpp>
#include <vise/offline_core.hpp>
#include <vise.hpp>
#include <vise_game.hpp>
#include <vise_natives.hpp>

#include "linux_pdata_scanner.hpp"
#include "native_map_fixture_config.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

using vise::core::NativeCallContext;
using vise::core::NativeMapError;
using vise::core::NativeRegistry;
using vise::core::parse_native_map_json;
using vise::offline::Core;

#define CHECK(...)                                                                           \
    do {                                                                                     \
        if (!(__VA_ARGS__)) {                                                                \
            std::fprintf(stderr, "%s:%d: FAILED: %s\n", __func__, __LINE__, #__VA_ARGS__);   \
            return false;                                                                    \
        }                                                                                    \
    } while (false)

// -----------------------------------------------------------------------------
// 1. 128-byte (16-qword) native return scratch safety & fault containment
// -----------------------------------------------------------------------------

struct SyntheticGta6NativeCtx {
    uint64_t* args;
    uint64_t* result;
    int32_t arg_count;
    int32_t reserved;
};

static_assert(sizeof(SyntheticGta6NativeCtx) == 24u);
static_assert(offsetof(SyntheticGta6NativeCtx, arg_count) == 16u);

using SyntheticGta6HandlerFn = void (*)(SyntheticGta6NativeCtx*);

struct GuardedNativeThunkState {
    SyntheticGta6HandlerFn handler = nullptr;
    SyntheticGta6NativeCtx* call_ctx = nullptr;
};

void invoke_synthetic_native_thunk(void* user)
{
    const auto& state = *static_cast<const GuardedNativeThunkState*>(user);
    state.handler(state.call_ctx);
}

struct CanaryGuardedScratch {
    static constexpr std::size_t kScratchQwords = 16u;
    static constexpr uint64_t kPreCanary = 0xA5A5A5A55A5A5A5AULL;
    static constexpr uint64_t kPostCanary = 0xDEADC0DEBEEFCAFEULL;

    alignas(32) std::array<uint64_t, 4> pre_guard{kPreCanary, kPreCanary, kPreCanary, kPreCanary};
    alignas(32) std::array<uint64_t, NativeCallContext::max_native_args> args_buf{};
    alignas(32) std::array<uint64_t, kScratchQwords> res_buf{};
    alignas(32) std::array<uint64_t, 4> post_guard{
        kPostCanary, kPostCanary, kPostCanary, kPostCanary};

    bool canaries_intact() const noexcept
    {
        for (uint64_t v : pre_guard) {
            if (v != kPreCanary)
                return false;
        }
        for (uint64_t v : post_guard) {
            if (v != kPostCanary)
                return false;
        }
        return true;
    }
};

static_assert(CanaryGuardedScratch::kScratchQwords * sizeof(uint64_t) == 128u);
static_assert(CanaryGuardedScratch::kScratchQwords >= NativeCallContext::max_native_returns);
static_assert(alignof(CanaryGuardedScratch) >= 32u);

struct TrampolineState {
    SyntheticGta6HandlerFn handler = nullptr;
    bool alignment_ok = false;
    bool canaries_ok = false;
    std::array<uint64_t, CanaryGuardedScratch::kScratchQwords> observed_scratch{};
};

vise_status_t guarded_128b_scratch_trampoline(void* user, NativeCallContext& ctx) noexcept
{
    auto* state = static_cast<TrampolineState*>(user);
    if (!state || !state->handler)
        return VISE_ERR_INTERNAL;

    CanaryGuardedScratch scratch{};
    const auto args_addr = reinterpret_cast<std::uintptr_t>(scratch.args_buf.data());
    const auto res_addr = reinterpret_cast<std::uintptr_t>(scratch.res_buf.data());
    state->alignment_ok = ((args_addr % 32u) == 0u) && ((res_addr % 32u) == 0u);

    const uint32_t count =
        ctx.arg_count <= NativeCallContext::max_native_args
            ? ctx.arg_count
            : static_cast<uint32_t>(NativeCallContext::max_native_args);
    for (uint32_t i = 0u; i < count; ++i)
        scratch.args_buf[i] = ctx.args[i];

    SyntheticGta6NativeCtx native_ctx{
        scratch.args_buf.data(),
        scratch.res_buf.data(),
        static_cast<int32_t>(count),
        0,
    };
    GuardedNativeThunkState thunk_state{state->handler, &native_ctx};
    const auto report = vise::core::invoke_guarded(invoke_synthetic_native_thunk, &thunk_state);

    state->canaries_ok = scratch.canaries_intact();
    state->observed_scratch = scratch.res_buf;
    if (report.faulted)
        return VISE_ERR_INTERNAL;

    ctx.return_count = static_cast<uint32_t>(NativeCallContext::max_native_returns);
    for (uint32_t i = 0u; i < ctx.return_count; ++i)
        ctx.returns[i] = scratch.res_buf[i];
    return VISE_OK;
}

// Simulates GTA VI 1.0.2.1 struct-returning natives (e.g. OBJECT::_COMPUTE_OBJECT_PATH_POINT
// 0xFCE6DF4CC56FA9C8) writing 80 bytes (10 qwords) into result.
void wide_80b_struct_handler(SyntheticGta6NativeCtx* ctx)
{
    const uint64_t seed = ctx->arg_count > 0 ? ctx->args[0] : 0u;
    for (std::size_t i = 0u; i < 10u; ++i)
        ctx->result[i] = seed + 0x100000000ULL * static_cast<uint64_t>(i + 1u) + i;
}

// Writes all 128 bytes (16 qwords) to test the exact upper bound of the scratch buffer.
void full_128b_struct_handler(SyntheticGta6NativeCtx* ctx)
{
    const uint64_t seed = ctx->arg_count > 0 ? ctx->args[0] : 0u;
    for (std::size_t i = 0u; i < 16u; ++i)
        ctx->result[i] = seed ^ (0xF00D000000000000ULL | static_cast<uint64_t>(i));
}

#if defined(_WIN32) && defined(_MSC_VER)
__declspec(noinline) void faulting_native_handler(SyntheticGta6NativeCtx* ctx)
{
    ctx->result[0] = 0x1234ULL;
    volatile std::uintptr_t null_addr = 0u;
    const auto* bad = reinterpret_cast<const volatile uint64_t*>(null_addr);
    ctx->result[1] = *bad;
}
#endif

// Deliberately reports an oversized return_count to verify Core::Plugin::invoke_native clamps it.
vise_status_t oversized_return_count_handler(void*, NativeCallContext& ctx) noexcept
{
    for (std::size_t i = 0u; i < NativeCallContext::max_native_returns; ++i)
        ctx.returns[i] = 0xABCD0000ULL + static_cast<uint64_t>(i);
    ctx.return_count = 16u;
    return VISE_OK;
}

const vise_host_api_v1* g_captured_host = nullptr;

vise_status_t VISE_CALL capture_host_init(const vise_host_api_v1* host, vise_plugin_info_v1* info)
{
    g_captured_host = host;
    return vise::fill_info(info, "abi-regression-test", "1.0", "vise-test");
}

struct TickRunner {
    bool (*fn)(const vise_host_api_v1*) = nullptr;
    const vise_host_api_v1* host = nullptr;
    bool ran = false;
    bool ok = false;
};

void VISE_CALL run_tick_cb(void* user, double)
{
    auto* runner = static_cast<TickRunner*>(user);
    runner->ran = true;
    runner->ok = runner->fn(runner->host);
}

bool run_inside_script_tick(NativeRegistry& registry, bool (*fn)(const vise_host_api_v1*))
{
    Core core;
    core.set_native_registry(&registry);
    Core::Plugin plugin(core);
    g_captured_host = nullptr;
    CHECK(plugin.start(capture_host_init) == VISE_OK);
    CHECK(g_captured_host != nullptr);

    TickRunner runner{fn, g_captured_host, false, false};
    vise_handle_t handle{};
    CHECK(vise::Host(g_captured_host).register_tick(run_tick_cb, &runner, &handle) == VISE_OK);
    CHECK(core.dispatch(0.016) == VISE_OK);
    CHECK(runner.ran);
    CHECK(runner.ok);

    plugin.stop();
    g_captured_host = nullptr;
    return true;
}

bool test_128byte_return_scratch_and_clamping()
{
    constexpr uint64_t kHash80B = 0xFCE6DF4CC56FA9C8ULL;
    constexpr uint64_t kHash128B = 0x123456789ABCDEF1ULL;
    constexpr uint64_t kHashOversized = 0x123456789ABCDEF2ULL;
    constexpr uint64_t kHashFault = 0x123456789ABCDEF3ULL;

    TrampolineState state_80b{wide_80b_struct_handler, false, false, {}};
    TrampolineState state_128b{full_128b_struct_handler, false, false, {}};
#if defined(_WIN32) && defined(_MSC_VER)
    TrampolineState state_fault{faulting_native_handler, false, false, {}};
#endif

    NativeRegistry registry;
    CHECK(registry.register_native(kHash80B, guarded_128b_scratch_trampoline, &state_80b,
                                   "OBJECT::_COMPUTE_OBJECT_PATH_POINT") == VISE_OK);
    CHECK(registry.register_native(kHash128B, guarded_128b_scratch_trampoline, &state_128b,
                                   "TEST::FULL_128B_RETURN") == VISE_OK);
    CHECK(registry.register_native(kHashOversized, oversized_return_count_handler, nullptr,
                                   "TEST::OVERSIZED_RETURN_COUNT") == VISE_OK);
#if defined(_WIN32) && defined(_MSC_VER)
    CHECK(registry.register_native(kHashFault, guarded_128b_scratch_trampoline, &state_fault,
                                   "TEST::FAULTING_NATIVE") == VISE_OK);
#else
    (void)kHashFault;
#endif

    struct CanaryWrappedNativeCtx {
        uint64_t pre = 0x1111222233334444ULL;
        vise_native_ctx_v1 ctx{sizeof(vise_native_ctx_v1), 0u, 0u, 0u, {}, {}};
        uint64_t post = 0x5555666677778888ULL;
    };

    auto body = [](const vise_host_api_v1* host) -> bool {
        const vise::Host api(host);

        // 80-byte (10-qword) write through 128-byte scratch must not corrupt stack or vise_native_ctx_v1.
        {
            CanaryWrappedNativeCtx wrapped{};
            wrapped.ctx.arg_count = 1u;
            wrapped.ctx.args[0] = 0x42ULL;
            CHECK(api.invoke_native(kHash80B, &wrapped.ctx) == VISE_OK);
            CHECK(wrapped.pre == 0x1111222233334444ULL);
            CHECK(wrapped.post == 0x5555666677778888ULL);
            CHECK(wrapped.ctx.return_count == VISE_NATIVE_MAX_RETURNS);
            for (uint32_t i = 0u; i < VISE_NATIVE_MAX_RETURNS; ++i) {
                const uint64_t expected =
                    0x42ULL + 0x100000000ULL * static_cast<uint64_t>(i + 1u) + i;
                CHECK(wrapped.ctx.returns[i] == expected);
            }
        }

        // Full 128-byte (16-qword) write through 128-byte scratch must keep canaries intact.
        {
            CanaryWrappedNativeCtx wrapped{};
            wrapped.ctx.arg_count = 1u;
            wrapped.ctx.args[0] = 0x7777ULL;
            CHECK(api.invoke_native(kHash128B, &wrapped.ctx) == VISE_OK);
            CHECK(wrapped.pre == 0x1111222233334444ULL);
            CHECK(wrapped.post == 0x5555666677778888ULL);
            CHECK(wrapped.ctx.return_count == VISE_NATIVE_MAX_RETURNS);
            for (uint32_t i = 0u; i < VISE_NATIVE_MAX_RETURNS; ++i) {
                CHECK(wrapped.ctx.returns[i] ==
                      (0x7777ULL ^ (0xF00D000000000000ULL | static_cast<uint64_t>(i))));
            }
        }

        // Core::Plugin::invoke_native must clamp oversized internal return_count to VISE_NATIVE_MAX_RETURNS.
        {
            CanaryWrappedNativeCtx wrapped{};
            CHECK(api.invoke_native(kHashOversized, &wrapped.ctx) == VISE_OK);
            CHECK(wrapped.pre == 0x1111222233334444ULL);
            CHECK(wrapped.post == 0x5555666677778888ULL);
            CHECK(wrapped.ctx.return_count == VISE_NATIVE_MAX_RETURNS);
            for (uint32_t i = 0u; i < VISE_NATIVE_MAX_RETURNS; ++i)
                CHECK(wrapped.ctx.returns[i] == 0xABCD0000ULL + static_cast<uint64_t>(i));
        }

#if defined(_WIN32) && defined(_MSC_VER)
        // Faulting handler is contained via SEH and returns VISE_ERR_INTERNAL; follow-up calls still succeed.
        {
            CanaryWrappedNativeCtx wrapped{};
            CHECK(api.invoke_native(kHashFault, &wrapped.ctx) == VISE_ERR_INTERNAL);
            CHECK(wrapped.pre == 0x1111222233334444ULL);
            CHECK(wrapped.post == 0x5555666677778888ULL);
            CHECK(wrapped.ctx.return_count == 0u);

            CanaryWrappedNativeCtx follow_up{};
            follow_up.ctx.arg_count = 1u;
            follow_up.ctx.args[0] = 0x99ULL;
            CHECK(api.invoke_native(kHash80B, &follow_up.ctx) == VISE_OK);
            CHECK(follow_up.ctx.returns[0] == 0x100000099ULL);
        }
#endif
        return true;
    };

    CHECK(run_inside_script_tick(registry, body));

    CHECK(state_80b.alignment_ok);
    CHECK(state_80b.canaries_ok);
    // Verify qwords 4..9 were actually written inside scratch and 10..15 remained zeroed.
    CHECK(state_80b.observed_scratch[9] == 0x42ULL + 0x100000000ULL * 10u + 9u ||
          state_80b.observed_scratch[9] == 0x99ULL + 0x100000000ULL * 10u + 9u);
    for (std::size_t i = 10u; i < CanaryGuardedScratch::kScratchQwords; ++i)
        CHECK(state_80b.observed_scratch[i] == 0u);

    CHECK(state_128b.alignment_ok);
    CHECK(state_128b.canaries_ok);
    CHECK(state_128b.observed_scratch[15] == (0x7777ULL ^ 0xF00D00000000000FULL));

#if defined(_WIN32) && defined(_MSC_VER)
    CHECK(state_fault.alignment_ok);
    CHECK(state_fault.canaries_ok);
#endif

    return true;
}

// -----------------------------------------------------------------------------
// 2. 16-byte NativeHandle + Vec3 round-trip marshaling through vise_native_ctx_v1
// -----------------------------------------------------------------------------

constexpr uint64_t kHashPackHandleAndVec3 = 0x2000000000000001ULL;
constexpr uint64_t kHashEchoMax32Args = 0x2000000000000002ULL;

vise_status_t handler_pack_handle_and_vec3(void*, NativeCallContext& ctx) noexcept
{
    // Args: [0..1] = NativeHandle, [2..3] = Vec3.
    // Returns: [0..1] = NativeHandle, [2..3] = Vec3 (4 qwords simultaneously).
    if (ctx.arg_count != 4u)
        return VISE_ERR_INVALID_ARG;
    for (std::size_t i = 0u; i < 4u; ++i) {
        if (!ctx.set_return_u64(ctx.arg_u64(i), i))
            return VISE_ERR_INTERNAL;
    }
    return VISE_OK;
}

vise_status_t handler_echo_max32_args(void*, NativeCallContext& ctx) noexcept
{
    if (ctx.arg_count != VISE_NATIVE_MAX_ARGS)
        return VISE_ERR_INVALID_ARG;
    // Return first handle [0..1] and last Vec3 [30..31].
    if (!ctx.set_return_u64(ctx.arg_u64(0u), 0u) || !ctx.set_return_u64(ctx.arg_u64(1u), 1u) ||
        !ctx.set_return_u64(ctx.arg_u64(30u), 2u) || !ctx.set_return_u64(ctx.arg_u64(31u), 3u)) {
        return VISE_ERR_INTERNAL;
    }
    return VISE_OK;
}

bool test_handle_and_vec3_marshaling()
{
    NativeRegistry registry;
    CHECK(registry.register_native(kHashPackHandleAndVec3, handler_pack_handle_and_vec3, nullptr,
                                   "TEST::PACK_HANDLE_AND_VEC3") == VISE_OK);
    CHECK(registry.register_native(kHashEchoMax32Args, handler_echo_max32_args, nullptr,
                                   "TEST::ECHO_MAX32_ARGS") == VISE_OK);

    auto body = [](const vise_host_api_v1* host) -> bool {
        const vise::Host api(host);

        const std::array<vise::NativeHandle, 5> handle_cases = {{
            {0u, 0u},
            {1u, 0u},
            {0u, 1u},
            {0xFFFFFFFFFFFFFFFFULL, 0xFFFFFFFFFFFFFFFFULL},
            {0xDEADBEEFCAFEBABEULL, 0x0123456789ABCDEFULL},
        }};

        const std::array<vise::Vec3, 6> vec_cases = {{
            {0.0f, -0.0f, 0.0f},
            {-1234.5f, 5678.25f, -0.125f},
            {std::numeric_limits<float>::denorm_min(), -std::numeric_limits<float>::denorm_min(),
             std::numeric_limits<float>::min()},
            {std::numeric_limits<float>::max(), std::numeric_limits<float>::lowest(), 1.0f},
            {std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(),
             std::bit_cast<float>(0x7FC01234u)}, // quiet NaN with payload
            {-2275.5f, -5708.25f, 4.5f},
        }};

        for (std::size_t hi = 0u; hi < handle_cases.size(); ++hi) {
            const auto& h = handle_cases[hi];
            CHECK(h.valid() == (h.lo != 0u || h.hi != 0u));

            for (const auto& v : vec_cases) {
                vise::NativeCall call{};
                CHECK(call.push_handle(h));
                CHECK(call.push_vec3(v));
                CHECK(call.ctx.arg_count == 4u);
                // Upper 32 bits of Vec3 hi slot must be zeroed.
                CHECK((call.ctx.args[3] >> 32u) == 0u);

                CHECK(api.invoke_native(kHashPackHandleAndVec3, call) == VISE_OK);
                CHECK(call.ctx.return_count == 4u);

                // Decode handle at index 0 and Vec3 at index 2 simultaneously.
                const auto got_h = call.return_handle(0u);
                CHECK(got_h.lo == h.lo && got_h.hi == h.hi);
                CHECK(got_h.valid() == h.valid());

                const auto got_v = call.return_vec3(2u);
                CHECK(std::bit_cast<uint32_t>(got_v.x) == std::bit_cast<uint32_t>(v.x));
                CHECK(std::bit_cast<uint32_t>(got_v.y) == std::bit_cast<uint32_t>(v.y));
                CHECK(std::bit_cast<uint32_t>(got_v.z) == std::bit_cast<uint32_t>(v.z));

                // Out-of-bounds multi-slot return indices must safely return zeroed values.
                const auto oob_h = call.return_handle(3u);
                CHECK(!oob_h.valid() && oob_h.lo == 0u && oob_h.hi == 0u);
                const auto oob_v = call.return_vec3(3u);
                CHECK(oob_v.x == 0.0f && oob_v.y == 0.0f && oob_v.z == 0.0f);
                const auto oob_h2 = call.return_handle(4u);
                CHECK(!oob_h2.valid());
            }
        }

        // Exact 32-slot capacity boundary: push 15 handles (30 slots) + 1 u64 (31 slots) ->
        // push_handle & push_vec3 must reject cleanly without mutating arg_count!
        {
            vise::NativeCall call{};
            for (int i = 0; i < 15; ++i) {
                CHECK(call.push_handle(
                    {0x100u + static_cast<uint64_t>(i), 0x200u + static_cast<uint64_t>(i)}));
            }
            CHECK(call.ctx.arg_count == 30u);
            CHECK(call.push_u64(0x999u));
            CHECK(call.ctx.arg_count == 31u);
            CHECK(!call.push_handle({1u, 2u}));
            CHECK(call.ctx.arg_count == 31u);
            CHECK(!call.push_vec3({1.0f, 2.0f, 3.0f}));
            CHECK(call.ctx.arg_count == 31u);
            CHECK(call.push_u64(0xAAAu));
            CHECK(call.ctx.arg_count == 32u);
            CHECK(!call.push_u64(0xBBBu));
            CHECK(call.ctx.arg_count == 32u);
        }

        // Exact 32-slot dispatch: 1 handle (0..1) + 28 scalars (2..29) + 1 Vec3 (30..31).
        {
            vise::NativeCall call{};
            const vise::NativeHandle h0{0xABCD0001ULL, 0xABCD0002ULL};
            const vise::Vec3 v_last{-9.5f, 18.75f, -0.0f};
            CHECK(call.push_handle(h0));
            for (int i = 0; i < 28; ++i)
                CHECK(call.push_i32(i - 14));
            CHECK(call.push_vec3(v_last));
            CHECK(call.ctx.arg_count == VISE_NATIVE_MAX_ARGS);

            CHECK(api.invoke_native(kHashEchoMax32Args, call) == VISE_OK);
            CHECK(call.ctx.return_count == 4u);
            const auto rh = call.return_handle(0u);
            CHECK(rh.lo == h0.lo && rh.hi == h0.hi);
            const auto rv = call.return_vec3(2u);
            CHECK(std::bit_cast<uint32_t>(rv.x) == std::bit_cast<uint32_t>(v_last.x));
            CHECK(std::bit_cast<uint32_t>(rv.y) == std::bit_cast<uint32_t>(v_last.y));
            CHECK(std::bit_cast<uint32_t>(rv.z) == std::bit_cast<uint32_t>(v_last.z));
        }

        return true;
    };

    return run_inside_script_tick(registry, body);
}

// -----------------------------------------------------------------------------
// 3. vise_host_compatible() and C ABI utility boundary cases
// -----------------------------------------------------------------------------

bool test_vise_host_compatible_boundaries()
{
    CHECK(vise_host_compatible(nullptr) == 0);
    CHECK(vise::Host(nullptr).check() == VISE_ERR_INVALID_ARG);

    vise_host_api_v1 api{};
    api.size = sizeof(vise_host_api_v1);
    api.abi_major = VISE_ABI_MAJOR;
    api.abi_minor = VISE_ABI_MINOR;
    CHECK(vise_host_compatible(&api) == 1);
    CHECK(vise::Host(&api).check() == VISE_OK);

    // Additive future host struct (larger size + higher minor) must be compatible.
    {
        vise_host_api_v1 newer = api;
        newer.size = sizeof(vise_host_api_v1) + 64u;
        newer.abi_minor = static_cast<uint16_t>(VISE_ABI_MINOR + 1u);
        CHECK(vise_host_compatible(&newer) == 1);
        CHECK(vise::Host(&newer).check() == VISE_OK);

        newer.abi_minor = std::numeric_limits<uint16_t>::max();
        CHECK(vise_host_compatible(&newer) == 1);
    }

    // Size below sizeof(vise_host_api_v1) must be rejected even with newer minor.
    {
        vise_host_api_v1 zero_size = api;
        zero_size.size = 0u;
        CHECK(vise_host_compatible(&zero_size) == 0);
        CHECK(vise::Host(&zero_size).check() == VISE_ERR_ABI_MISMATCH);

        vise_host_api_v1 short_by_one = api;
        short_by_one.size = static_cast<uint32_t>(sizeof(vise_host_api_v1) - 1u);
        short_by_one.abi_minor = static_cast<uint16_t>(VISE_ABI_MINOR + 5u);
        CHECK(vise_host_compatible(&short_by_one) == 0);
        CHECK(vise::Host(&short_by_one).check() == VISE_ERR_ABI_MISMATCH);
    }

    // Major mismatch (0, major + 1, 0xFFFF) must be rejected.
    for (uint16_t bad_major :
         std::array<uint16_t, 3>{0u, static_cast<uint16_t>(VISE_ABI_MAJOR + 1u), 0xFFFFu}) {
        vise_host_api_v1 mismatch = api;
        mismatch.abi_major = bad_major;
        CHECK(vise_host_compatible(&mismatch) == 0);
        CHECK(vise::Host(&mismatch).check() == VISE_ERR_ABI_MISMATCH);
    }

    // Minor older than compiled plugin minor (e.g. host 1.0 vs plugin 1.1) must be rejected.
    static_assert(VISE_ABI_MINOR >= 1);
    {
        vise_host_api_v1 older_minor = api;
        older_minor.abi_minor = static_cast<uint16_t>(VISE_ABI_MINOR - 1u);
        CHECK(vise_host_compatible(&older_minor) == 0);
        CHECK(vise::Host(&older_minor).check() == VISE_ERR_ABI_MISMATCH);
    }

    // vise_handle_valid() & vise_status_name() boundaries.
    CHECK(vise_handle_valid({0u, 0u}) == 0);
    CHECK(vise_handle_valid({0u, 42u}) == 0);
    CHECK(vise_handle_valid({1u, 0u}) == 1);
    CHECK(vise_handle_valid({0xFFFFFFFFu, 0xFFFFFFFFu}) == 1);

    CHECK(std::string_view(vise_status_name(VISE_OK)) == "ok");
    CHECK(std::string_view(vise_status_name(VISE_ERR_INVALID_ARG)) == "invalid_arg");
    CHECK(std::string_view(vise_status_name(VISE_ERR_ABI_MISMATCH)) == "abi_mismatch");
    CHECK(std::string_view(vise_status_name(VISE_ERR_NOT_SUPPORTED)) == "not_supported");
    CHECK(std::string_view(vise_status_name(VISE_ERR_ALREADY_REGISTERED)) == "already_registered");
    CHECK(std::string_view(vise_status_name(VISE_ERR_OUT_OF_MEMORY)) == "out_of_memory");
    CHECK(std::string_view(vise_status_name(VISE_ERR_NOT_FOUND)) == "not_found");
    CHECK(std::string_view(vise_status_name(VISE_ERR_UNAVAILABLE)) == "unavailable");
    CHECK(std::string_view(vise_status_name(VISE_ERR_INTERNAL)) == "internal");
    CHECK(std::string_view(vise_status_name(static_cast<vise_status_t>(999))) == "unknown");

    return true;
}

// -----------------------------------------------------------------------------
// 4. .pdata hash-extraction edge cases (extract_gta6_native_hash_from_stub)
// -----------------------------------------------------------------------------

template <typename T>
void write_le_bytes(std::vector<uint8_t>& buf, std::size_t offset, T value)
{
    std::memcpy(buf.data() + offset, &value, sizeof(T));
}

bool test_pdata_hash_extraction_edge_cases()
{
    using vise::linux_preload::extract_gta6_native_hash_from_stub;
    using vise::linux_preload::parse_pe64_pdata_directory;

    uint64_t out = 0u;
    std::vector<uint8_t> small_buf(64u, 0x90u);
    const uint8_t* begin = small_buf.data();
    const uint8_t* end = begin + small_buf.size();

    // Null & out-of-range pointer checks.
    CHECK(!extract_gta6_native_hash_from_stub(nullptr, begin, end, 0u, out));
    CHECK(!extract_gta6_native_hash_from_stub(begin, nullptr, end, 0u, out));
    CHECK(!extract_gta6_native_hash_from_stub(begin, begin, nullptr, 0u, out));
    CHECK(!extract_gta6_native_hash_from_stub(end, begin, end, 0u, out));
    CHECK(!extract_gta6_native_hash_from_stub(begin, begin + 10u, end, 0u, out));
    CHECK(!extract_gta6_native_hash_from_stub(end - 5u, begin, end, 0u, out)); // avail < 6
    CHECK(!extract_gta6_native_hash_from_stub(std::span<const uint8_t>{}, 0u, 0u, out));
    CHECK(!extract_gta6_native_hash_from_stub(small_buf, 64u, 0u, out));

    // Exact cmp window boundary: offset 60 (60+4=64) succeeds, offset 61 (61+4=65) fails.
    {
        std::vector<uint8_t> img(256u, 0x90u);
        constexpr uint64_t kHash = 0x1111AAAA2222BBBBULL;
        // Place cmp at offset 60, js short +10 at offset 64 (next IP = 66, target = 76).
        img[60] = 0x83u;
        img[61] = 0x79u;
        img[62] = 0x10u;
        img[63] = 0x00u;
        img[64] = 0x78u;
        img[65] = 0x0Au;
        img[76] = 0x48u;
        img[77] = 0xB8u;
        write_le_bytes<uint64_t>(img, 78u, kHash);

        out = 0u;
        CHECK(extract_gta6_native_hash_from_stub(img, 0u, 0u, out));
        CHECK(out == kHash);

        // Shift by +1 byte so cmp starts at offset 61 -> exceeds 64-byte prologue scan limit.
        std::vector<uint8_t> shifted(256u, 0x90u);
        std::memcpy(shifted.data() + 1u, img.data(), 100u);
        out = 0u;
        CHECK(!extract_gta6_native_hash_from_stub(shifted, 0u, 0u, out));
    }

    // Exact js search boundary: cmp_pos + 11 succeeds, cmp_pos + 12 fails.
    {
        std::vector<uint8_t> img(256u, 0x90u);
        constexpr uint64_t kHash = 0x3333CCCC4444DDDDULL;
        img[0] = 0x83u;
        img[1] = 0x79u;
        img[2] = 0x10u;
        img[3] = 0x00u;
        // cmp_pos = 4; place js short at 4 + 11 = 15 (next IP = 17, rel8 = +16 -> target = 33).
        img[15] = 0x78u;
        img[16] = 0x10u;
        img[33] = 0x48u;
        img[34] = 0xB9u;
        write_le_bytes<uint64_t>(img, 35u, kHash);
        out = 0u;
        CHECK(extract_gta6_native_hash_from_stub(img, 0u, 0u, out));
        CHECK(out == kHash);

        // Move js short to cmp_pos + 12 = 16 -> rejected.
        img[15] = 0x90u;
        img[16] = 0x78u;
        img[17] = 0x10u;
        img[34] = 0x48u;
        img[35] = 0xB9u;
        write_le_bytes<uint64_t>(img, 36u, kHash);
        out = 0u;
        CHECK(!extract_gta6_native_hash_from_stub(img, 0u, 0u, out));
    }

    // A handler that saves XMM registers before the check (the sprite draw natives,
    // GRAPHICS::_DRAW_SCRIPT_SPRITE_WITH_UV among them): push rsi; push rdi;
    // sub rsp, 0xB8; three vmovaps saves; then cmp at offset 36, mov rdi, rcx and a
    // js near at offset 43 whose 6 bytes end at 49, past the old 48-byte limit.
    {
        std::vector<uint8_t> img(512u, 0x90u);
        constexpr uint64_t kHash = 0x9F47B86CD5A28148ULL;
        const std::array<uint8_t, 49> prologue{
            0x56u, 0x57u, 0x48u, 0x81u, 0xECu, 0xB8u, 0x00u, 0x00u, 0x00u,
            0xC5u, 0x78u, 0x29u, 0x84u, 0x24u, 0xA0u, 0x00u, 0x00u, 0x00u,
            0xC5u, 0xF8u, 0x29u, 0xBCu, 0x24u, 0x90u, 0x00u, 0x00u, 0x00u,
            0xC5u, 0xF8u, 0x29u, 0xB4u, 0x24u, 0x80u, 0x00u, 0x00u, 0x00u,
            0x83u, 0x79u, 0x10u, 0x00u,                   // cmp dword ptr [rcx+10h], 0
            0x48u, 0x89u, 0xCFu,                          // mov rdi, rcx
            0x0Fu, 0x88u, 0xC4u, 0x00u, 0x00u, 0x00u,     // js +0xC4 -> 49 + 196 = 245
        };
        std::memcpy(img.data(), prologue.data(), prologue.size());
        img[245] = 0x48u;
        img[246] = 0xB9u;
        write_le_bytes<uint64_t>(img, 247u, kHash);
        out = 0u;
        CHECK(extract_gta6_native_hash_from_stub(img, 0u, kHash, out));
        CHECK(out == kHash);
        // Still exact: another expected hash is not matched.
        CHECK(!extract_gta6_native_hash_from_stub(img, 0u, kHash + 1u, out));
    }

    // Truncated `js near` (0F 88) at end of buffer must not OOB-read.
    {
        std::vector<uint8_t> trunc = {0x83u, 0x79u, 0x10u, 0x00u, 0x0Fu, 0x88u, 0x01u, 0x00u};
        CHECK(!extract_gta6_native_hash_from_stub(trunc, 0u, 0u, out));
    }

    // Backward jump before image_begin & forward jump leaving < 10 bytes before image_end.
    {
        std::vector<uint8_t> img(64u, 0x90u);
        // Entry at 0x04: cmp + js short -32 -> target = 4 + 6 - 32 = -22 (before image_begin).
        img[4] = 0x83u;
        img[5] = 0x79u;
        img[6] = 0x10u;
        img[7] = 0x00u;
        img[8] = 0x78u;
        img[9] = static_cast<uint8_t>(static_cast<int8_t>(-32));
        CHECK(!extract_gta6_native_hash_from_stub(img, 4u, 0u, out));

        // Forward jump to offset 55 (64 - 55 = 9 < 10 bytes left for mov r64, imm64).
        img[8] = 0x78u;
        img[9] = static_cast<uint8_t>(55 - 10);
        img[55] = 0x48u;
        img[56] = 0xB8u;
        CHECK(!extract_gta6_native_hash_from_stub(img, 4u, 0u, out));
    }

    // All 16 REX.W mov r64, imm64 register encodings (48 B8..BF and 49 B8..BF).
    for (uint8_t rex : std::array<uint8_t, 2>{0x48u, 0x49u}) {
        for (uint8_t op = 0xB8u; op <= 0xBFu; ++op) {
            std::vector<uint8_t> img(64u, 0x90u);
            const uint64_t expected =
                0xA000000000000000ULL | (static_cast<uint64_t>(rex) << 16u) | op;
            img[0] = 0x83u;
            img[1] = 0x79u;
            img[2] = 0x10u;
            img[3] = 0x00u;
            img[4] = 0x78u;
            img[5] = 0x0Au; // target = 16
            img[16] = rex;
            img[17] = op;
            write_le_bytes<uint64_t>(img, 18u, expected);
            out = 0u;
            CHECK(extract_gta6_native_hash_from_stub(img, 0u, 0u, out));
            CHECK(out == expected);
            out = 0u;
            CHECK(extract_gta6_native_hash_from_stub(img, 0u, expected, out));
            CHECK(out == expected);
        }
    }

    // Invalid REX / opcode encodings must be rejected.
    struct InvalidRexOp {
        uint8_t rex;
        uint8_t op;
    };
    for (const auto& [rex, op] : std::array<InvalidRexOp, 4>{
             {{0x40u, 0xB8u}, {0x4Au, 0xB8u}, {0x48u, 0xB7u}, {0x49u, 0xC0u}}}) {
        std::vector<uint8_t> img(64u, 0x90u);
        img[0] = 0x83u;
        img[1] = 0x79u;
        img[2] = 0x10u;
        img[3] = 0x00u;
        img[4] = 0x78u;
        img[5] = 0x0Au;
        img[16] = rex;
        img[17] = op;
        write_le_bytes<uint64_t>(img, 18u, 0xDEADBEEFCAFEBABEULL);
        CHECK(!extract_gta6_native_hash_from_stub(img, 0u, 0u, out));
    }

    // Hash block with decoy mov r64, imm64 before expected_hash, and exact 24-byte boundary (offset 14 vs 15).
    {
        std::vector<uint8_t> img(128u, 0x90u);
        constexpr uint64_t kDecoy = 0x0000000000000001ULL;
        constexpr uint64_t kTarget = 0x9E8F7D6C5B4A3928ULL;
        img[0] = 0x83u;
        img[1] = 0x79u;
        img[2] = 0x10u;
        img[3] = 0x00u;
        img[4] = 0x78u;
        img[5] = 0x0Au; // target = 16
        // Decoy at hash_block + 0 (bytes 0..9)
        img[16] = 0x48u;
        img[17] = 0xB8u;
        write_le_bytes<uint64_t>(img, 18u, kDecoy);
        // Real hash at hash_block + 14 (bytes 14..23, exact end of 24-byte window!)
        img[30] = 0x49u;
        img[31] = 0xBFu;
        write_le_bytes<uint64_t>(img, 32u, kTarget);

        // expected_hash == 0 returns first non-zero (kDecoy).
        out = 0u;
        CHECK(extract_gta6_native_hash_from_stub(img, 0u, 0u, out));
        CHECK(out == kDecoy);

        // expected_hash == kTarget skips kDecoy and matches at offset 14!
        out = 0u;
        CHECK(extract_gta6_native_hash_from_stub(img, 0u, kTarget, out));
        CHECK(out == kTarget);

        // Zero immediate in first slot is skipped when expected_hash == 0.
        write_le_bytes<uint64_t>(img, 18u, 0ULL);
        out = 0u;
        CHECK(extract_gta6_native_hash_from_stub(img, 0u, 0u, out));
        CHECK(out == kTarget);

        // Shift target to hash_block + 15 (bytes 15..24 -> exceeds 24-byte scan window) -> rejected!
        img[30] = 0x90u;
        img[31] = 0x49u;
        img[32] = 0xBFu;
        write_le_bytes<uint64_t>(img, 33u, kTarget);
        out = 0u;
        CHECK(!extract_gta6_native_hash_from_stub(img, 0u, kTarget, out));
    }

    // Malformed PE64 .pdata directory edge cases: negative e_lfanew, e_lfanew past buffer,
    // uint32 overflow on exc_rva + exc_size, and exc_size < sizeof(PeRuntimeFunction).
    {
        std::vector<uint8_t> pe(512u, 0u);
        write_le_bytes<uint16_t>(pe, 0u, vise::linux_preload::pe_dos_signature);

        // Negative e_lfanew
        write_le_bytes<int32_t>(pe, 60u, -16);
        CHECK(!parse_pe64_pdata_directory(pe).has_value());

        // e_lfanew past end of buffer
        write_le_bytes<int32_t>(pe, 60u, 480);
        CHECK(!parse_pe64_pdata_directory(pe).has_value());

        // Valid header structure with overflow / undersized exception directory
        write_le_bytes<int32_t>(pe, 60u, 0x80);
        write_le_bytes<uint32_t>(pe, 0x80u, vise::linux_preload::pe_nt_signature);
        write_le_bytes<uint16_t>(pe, 0x80u + 4u + 16u, 240u); // SizeOfOptionalHeader
        const std::size_t opt = 0x80u + 4u + 20u;
        write_le_bytes<uint16_t>(pe, opt + 0u, vise::linux_preload::pe_optional_hdr64_magic);
        write_le_bytes<uint32_t>(pe, opt + 56u, 0x10000u); // SizeOfImage
        write_le_bytes<uint32_t>(pe, opt + 108u, 16u);     // NumberOfRvaAndSizes

        const std::size_t exc = opt + 112u + 3u * 8u;
        // exc_size = 8 < 12 -> rejected
        write_le_bytes<uint32_t>(pe, exc + 0u, 0x1000u);
        write_le_bytes<uint32_t>(pe, exc + 4u, 8u);
        CHECK(!parse_pe64_pdata_directory(pe).has_value());

        // exc_rva + exc_size overflows uint32 -> rejected
        write_le_bytes<uint32_t>(pe, exc + 0u, 0xFFFFF000u);
        write_le_bytes<uint32_t>(pe, exc + 4u, 0x2000u);
        CHECK(!parse_pe64_pdata_directory(pe).has_value());

        // NumberOfRvaAndSizes == 3 (excludes index 3) -> rejected
        write_le_bytes<uint32_t>(pe, exc + 0u, 0x1000u);
        write_le_bytes<uint32_t>(pe, exc + 4u, 24u);
        write_le_bytes<uint32_t>(pe, opt + 108u, 3u);
        CHECK(!parse_pe64_pdata_directory(pe).has_value());

        // Valid exception directory -> succeeds
        write_le_bytes<uint32_t>(pe, opt + 108u, 16u);
        const auto dir = parse_pe64_pdata_directory(pe);
        CHECK(dir.has_value());
        CHECK(dir->exception_rva == 0x1000u);
        CHECK(dir->exception_size == 24u);
        CHECK(dir->image_size == 0x10000u);
    }

    return true;
}

// -----------------------------------------------------------------------------
// 5. 6,829-entry NativeRegistry stress test loaded from profiles/natives.1.0.2.1.json
// -----------------------------------------------------------------------------

vise_status_t stress_echo_entry_hash_handler(void* user, NativeCallContext& ctx) noexcept
{
    const auto* entry = static_cast<const vise::core::NativeMapEntry*>(user);
    if (!entry)
        return VISE_ERR_INTERNAL;
    if (!ctx.set_return_u64(entry->hash, 0u))
        return VISE_ERR_INTERNAL;
    if (!ctx.set_return_u64(entry->rva.value_or(0u), 1u))
        return VISE_ERR_INTERNAL;
    return VISE_OK;
}

bool test_6829_native_registry_stress()
{
    const auto path = std::filesystem::path(natives_1021_path);
    std::ifstream stream(path, std::ios::in | std::ios::binary);
    CHECK(stream.is_open());

    std::ostringstream buffer;
    buffer << stream.rdbuf();
    CHECK(!stream.bad());

    const auto parsed = parse_native_map_json(buffer.str());
    CHECK(static_cast<bool>(parsed));
    CHECK(parsed.error == NativeMapError::none);
    CHECK(parsed.schema == "vise.native_map.v1");
    CHECK(parsed.build == "1.0.2.1");
    CHECK(parsed.entries.size() >= 6829u);

    // Register every single one of the 6,829 entries into NativeRegistry.
    NativeRegistry registry;
    for (const auto& entry : parsed.entries) {
        CHECK(entry.hash != 0u);
        CHECK(!entry.name.empty());
        CHECK(entry.rva.has_value() && *entry.rva != 0u);
        CHECK(registry.register_native(entry.hash, stress_echo_entry_hash_handler,
                                       const_cast<vise::core::NativeMapEntry*>(&entry),
                                       entry.name) == VISE_OK);
    }
    CHECK(registry.count() == parsed.entries.size());

    // Look up & invoke EVERY entry by both hash and canonical name.
    NativeCallContext ctx{};
    for (const auto& entry : parsed.entries) {
        CHECK(registry.contains(entry.hash));
        const auto* desc = registry.find(entry.hash);
        CHECK(desc != nullptr && desc->hash == entry.hash && desc->name == entry.name);

        const auto by_name = registry.find_hash_by_name(entry.name);
        CHECK(by_name.has_value() && *by_name == entry.hash);

        ctx.reset();
        CHECK(registry.invoke(entry.hash, ctx) == VISE_OK);
        CHECK(ctx.return_count == 2u);
        CHECK(ctx.return_u64(0u) == entry.hash);
        CHECK(ctx.return_u64(1u) == *entry.rva);
    }

    // Stress-test unregistering 500 spread-out entries, verifying lookups, and re-registering (slot reuse).
    std::vector<std::size_t> removed_indices;
    removed_indices.reserve(500u);
    const std::size_t stride = parsed.entries.size() / 500u;
    for (std::size_t i = 0u; i < 500u; ++i)
        removed_indices.push_back(i * stride);

    for (std::size_t idx : removed_indices) {
        const auto& entry = parsed.entries[idx];
        CHECK(registry.unregister_native(entry.hash) == VISE_OK);
        CHECK(!registry.contains(entry.hash));
        CHECK(!registry.find_hash_by_name(entry.name).has_value());
        ctx.reset();
        CHECK(registry.invoke(entry.hash, ctx) == VISE_ERR_NOT_FOUND);
    }
    CHECK(registry.count() == parsed.entries.size() - removed_indices.size());

    // Re-register all 500 entries and verify full count + lookups restored.
    for (std::size_t idx : removed_indices) {
        const auto& entry = parsed.entries[idx];
        CHECK(registry.register_native(entry.hash, stress_echo_entry_hash_handler,
                                       const_cast<vise::core::NativeMapEntry*>(&entry),
                                       entry.name) == VISE_OK);
    }
    CHECK(registry.count() == parsed.entries.size());

    // Spot-check end-to-end ABI 1.1 resolve_native_name + invoke_native inside Core::dispatch
    // against the full 6,829-entry registry.
    auto tick_probe = [](const vise_host_api_v1* host) -> bool {
        const vise::Host api(host);
        CHECK(api.has_natives());
        for (std::string_view name :
             {"PLAYER::PLAYER_PED_ID",
              "ENTITY::GET_ENTITY_COORDS",
              "CLOCK::GET_CLOCK_HOURS",
              "VEHICLE::SET_VEHICLE_FORWARD_SPEED",
              "WEAPON::_SET_PED_INFINITE_AMMO_ALL",
              "MAP::_GET_WAYPOINT_COORDS",
              "MISC::SET_TIME_SCALE"}) {
            uint64_t hash = 0u;
            CHECK(api.resolve_native_name(name, &hash) == VISE_OK);
            CHECK(hash != 0u);
            vise::NativeCall call{};
            CHECK(api.invoke_native(hash, call) == VISE_OK);
            CHECK(call.ctx.return_count == 2u);
            CHECK(call.return_u64(0u) == hash);
            CHECK(call.return_u64(1u) != 0u);
        }
        return true;
    };

    CHECK(run_inside_script_tick(registry, tick_probe));
    return true;
}

// -----------------------------------------------------------------------------
// 6. Critical multi-cell struct return sizes (16B, 24B, 32B, 48B, 64B, 80B)
// -----------------------------------------------------------------------------

template <std::size_t ByteSize>
void multi_cell_struct_return_handler(SyntheticGta6NativeCtx* ctx)
{
    static_assert(ByteSize % sizeof(uint64_t) == 0u);
    static_assert(ByteSize / sizeof(uint64_t) <= CanaryGuardedScratch::kScratchQwords);
    constexpr std::size_t kQwords = ByteSize / sizeof(uint64_t);
    const uint64_t seed = ctx->arg_count > 0 ? ctx->args[0] : 0u;
    for (std::size_t i = 0u; i < kQwords; ++i) {
        ctx->result[i] =
            seed ^ (0x5500000000000000ULL | (static_cast<uint64_t>(ByteSize) << 32u) | i);
    }
}

// Simulates MISC::_TRANSFORM_WITH_SCALE_MULTIPLY (0xB58652BD3DB0AEAE):
// two 48B (6-qword) by-value struct args -> 48B (6-qword) struct return.
void transform_48b_byval_handler(SyntheticGta6NativeCtx* ctx)
{
    if (ctx->arg_count != 12)
        return;
    for (std::size_t i = 0u; i < 6u; ++i)
        ctx->result[i] = ctx->args[i] ^ ctx->args[6u + i];
}

bool test_multi_cell_struct_return_sizes()
{
    struct ReturnSizeCase {
        uint64_t hash;
        const char* name;
        std::size_t byte_size;
        SyntheticGta6HandlerFn handler;
        uint64_t seed;
    };

    const std::array<ReturnSizeCase, 6> cases = {{
        {0x2A34841C4E7BC6BEULL, "ITEMDATABASE::_GET_MODIFICATION_ITEM_LIST", 16u,
         multi_cell_struct_return_handler<16u>, 0x1010202030304040ULL},
        {0xC2CD1FDE5F355294ULL, "ITEMDATABASE::_GET_MODEL_PART_OFFSET", 24u,
         multi_cell_struct_return_handler<24u>, 0x2020303040405050ULL},
        {0x7E150FA21ADC5E1FULL, "MISC::_TRANSFORM_INVERT", 32u,
         multi_cell_struct_return_handler<32u>, 0x3030404050506060ULL},
        {0xB58652BD3DB0AEAEULL, "MISC::_TRANSFORM_WITH_SCALE_MULTIPLY_RET", 48u,
         multi_cell_struct_return_handler<48u>, 0x4040505060607070ULL},
        {0x6000000000000064ULL, "TEST::STRUCT_RETURN_64B", 64u,
         multi_cell_struct_return_handler<64u>, 0x5050606070708080ULL},
        {0xFCE6DF4CC56FA9C8ULL, "OBJECT::_COMPUTE_OBJECT_PATH_POINT", 80u,
         multi_cell_struct_return_handler<80u>, 0x6060707080809090ULL},
    }};

    static constexpr uint64_t kHashByVal48B = 0x6000000000000048ULL;

    std::array<TrampolineState, 6> states{};
    TrampolineState byval_48b_state{transform_48b_byval_handler, false, false, {}};

    NativeRegistry registry;
    for (std::size_t i = 0u; i < cases.size(); ++i) {
        states[i].handler = cases[i].handler;
        CHECK(registry.register_native(cases[i].hash, guarded_128b_scratch_trampoline, &states[i],
                                       cases[i].name) == VISE_OK);
    }
    CHECK(registry.register_native(kHashByVal48B, guarded_128b_scratch_trampoline, &byval_48b_state,
                                   "MISC::_TRANSFORM_WITH_SCALE_MULTIPLY_BYVAL") == VISE_OK);

    struct CanaryWrappedNativeCtx {
        uint64_t pre = 0xCAFEBABE11223344ULL;
        vise_native_ctx_v1 ctx{sizeof(vise_native_ctx_v1), 0u, 0u, 0u, {}, {}};
        uint64_t post = 0xDEADBEEF55667788ULL;
    };

    static const std::array<ReturnSizeCase, 6>* s_cases = nullptr;
    s_cases = &cases;

    auto body = [](const vise_host_api_v1* host) -> bool {
        const vise::Host api(host);

        for (const auto& tc : *s_cases) {
            CanaryWrappedNativeCtx wrapped{};
            wrapped.ctx.arg_count = 1u;
            wrapped.ctx.args[0] = tc.seed;
            CHECK(api.invoke_native(tc.hash, &wrapped.ctx) == VISE_OK);
            CHECK(wrapped.pre == 0xCAFEBABE11223344ULL);
            CHECK(wrapped.post == 0xDEADBEEF55667788ULL);
            CHECK(wrapped.ctx.return_count == VISE_NATIVE_MAX_RETURNS);

            const std::size_t written_qwords = tc.byte_size / sizeof(uint64_t);
            const std::size_t visible_qwords =
                std::min<std::size_t>(written_qwords, VISE_NATIVE_MAX_RETURNS);
            for (std::size_t q = 0u; q < visible_qwords; ++q) {
                const uint64_t expected =
                    tc.seed ^ (0x5500000000000000ULL | (static_cast<uint64_t>(tc.byte_size) << 32u) | q);
                CHECK(wrapped.ctx.returns[q] == expected);
            }
            // Any ABI return slots beyond written_qwords (e.g. 16B -> slots 2..3, 24B -> slot 3) must be zero.
            for (std::size_t q = visible_qwords; q < VISE_NATIVE_MAX_RETURNS; ++q)
                CHECK(wrapped.ctx.returns[q] == 0u);
        }

        // Verify 48B + 48B by-value struct args (12 cells) -> 48B struct return.
        {
            CanaryWrappedNativeCtx wrapped{};
            wrapped.ctx.arg_count = 12u;
            for (uint32_t i = 0u; i < 6u; ++i) {
                wrapped.ctx.args[i] = 0xAAAA000000000000ULL | (static_cast<uint64_t>(i) + 1u);
                wrapped.ctx.args[6u + i] = 0x0000BBBB00000000ULL | (static_cast<uint64_t>(i) * 3u);
            }
            CHECK(api.invoke_native(kHashByVal48B, &wrapped.ctx) == VISE_OK);
            CHECK(wrapped.pre == 0xCAFEBABE11223344ULL);
            CHECK(wrapped.post == 0xDEADBEEF55667788ULL);
            for (uint32_t i = 0u; i < VISE_NATIVE_MAX_RETURNS; ++i) {
                const uint64_t expected =
                    (0xAAAA000000000000ULL | (static_cast<uint64_t>(i) + 1u)) ^
                    (0x0000BBBB00000000ULL | (static_cast<uint64_t>(i) * 3u));
                CHECK(wrapped.ctx.returns[i] == expected);
            }
        }
        return true;
    };

    CHECK(run_inside_script_tick(registry, body));

    for (std::size_t i = 0u; i < cases.size(); ++i) {
        const auto& tc = cases[i];
        const auto& st = states[i];
        CHECK(st.alignment_ok);
        CHECK(st.canaries_ok);

        const std::size_t written_qwords = tc.byte_size / sizeof(uint64_t);
        for (std::size_t q = 0u; q < written_qwords; ++q) {
            const uint64_t expected =
                tc.seed ^ (0x5500000000000000ULL | (static_cast<uint64_t>(tc.byte_size) << 32u) | q);
            CHECK(st.observed_scratch[q] == expected);
        }
        // Trailing scratch slots past ByteSize must remain strictly zeroed.
        for (std::size_t q = written_qwords; q < CanaryGuardedScratch::kScratchQwords; ++q)
            CHECK(st.observed_scratch[q] == 0u);
    }

    CHECK(byval_48b_state.alignment_ok);
    CHECK(byval_48b_state.canaries_ok);
    for (uint32_t i = 0u; i < 6u; ++i) {
        const uint64_t expected =
            (0xAAAA000000000000ULL | (static_cast<uint64_t>(i) + 1u)) ^
            (0x0000BBBB00000000ULL | (static_cast<uint64_t>(i) * 3u));
        CHECK(byval_48b_state.observed_scratch[i] == expected);
    }
    for (std::size_t q = 6u; q < CanaryGuardedScratch::kScratchQwords; ++q)
        CHECK(byval_48b_state.observed_scratch[q] == 0u);

    return true;
}

// -----------------------------------------------------------------------------
// 7. 16-byte AlignedHandle + AlignedVec3 marshaling & skipped-cell zero padding
// -----------------------------------------------------------------------------

struct alignas(16) AlignedHandle {
    uint64_t lo = 0u;
    uint64_t hi = 0u;

    [[nodiscard]] constexpr vise::NativeHandle to_handle() const noexcept { return {lo, hi}; }
    [[nodiscard]] static constexpr AlignedHandle from_handle(vise::NativeHandle h) noexcept
    {
        return {h.lo, h.hi};
    }
};

static_assert(alignof(AlignedHandle) == 16u);
static_assert(sizeof(AlignedHandle) == 16u);
static_assert(alignof(vise::game::AlignedVec3) == 16u);
static_assert(sizeof(vise::game::AlignedVec3) == 16u);

// Simulates SHAPETEST::GET_SHAPE_TEST_RESULT_INCLUDING_MATERIAL (0xCB8BC0376085ADD5):
// (i32 handle, BOOL* hit, AlignedVec3* endCoords, AlignedVec3* surfaceNormal,
//  Hash* materialHash, AlignedHandle* entityHit) -> i32 status
// Verifies +0x20 and +0x28 are TWO separate 64-bit out-pointers (NOT one 16B handle)
// and that SIMD out-pointers are 16-byte aligned.
vise_status_t handler_shapetest_material(void*, NativeCallContext& ctx) noexcept
{
    if (ctx.arg_count != 6u)
        return VISE_ERR_INVALID_ARG;
    const int32_t shape_handle = ctx.arg_i32(0u);
    auto* hit = static_cast<int32_t*>(ctx.arg_ptr(1u));
    auto* end_coords = static_cast<vise::game::AlignedVec3*>(ctx.arg_ptr(2u));
    auto* surf_normal = static_cast<vise::game::AlignedVec3*>(ctx.arg_ptr(3u));
    auto* material_hash = static_cast<uint32_t*>(ctx.arg_ptr(4u));
    auto* entity_hit = static_cast<AlignedHandle*>(ctx.arg_ptr(5u));
    if (!hit || !end_coords || !surf_normal || !material_hash || !entity_hit)
        return VISE_ERR_INVALID_ARG;
    if ((reinterpret_cast<std::uintptr_t>(end_coords) % 16u) != 0u ||
        (reinterpret_cast<std::uintptr_t>(surf_normal) % 16u) != 0u ||
        (reinterpret_cast<std::uintptr_t>(entity_hit) % 16u) != 0u) {
        return VISE_ERR_INVALID_ARG;
    }

    *hit = 1;
    *end_coords = {12.5f, -34.25f, 56.75f, 0.0f};
    *surf_normal = {0.0f, 0.0f, 1.0f, 0.0f};
    *material_hash = 0x89ABCDEFu ^ static_cast<uint32_t>(shape_handle);
    *entity_hit = {0x1122334455667788ULL, 0x99AABBCCDDEEFF00ULL};
    return ctx.set_return_i32(2, 0u) ? VISE_OK : VISE_ERR_INTERNAL;
}

// Simulates MISC::_UPDATE_SCRIPT_INSTANCE_POSITION (0x2018D503E01EC7B9):
// (h instance @ +0x00..+0x0F, Vec3 pos @ +0x10..+0x1F) -> void (merged 16B xmm16 handle).
struct ObservedSplitMergedState {
    vise::NativeHandle handle{};
    vise::Vec3 pos{};
    bool called = false;
};

vise_status_t handler_update_script_instance_pos(void* user, NativeCallContext& ctx) noexcept
{
    auto* st = static_cast<ObservedSplitMergedState*>(user);
    if (!st || ctx.arg_count != 4u)
        return VISE_ERR_INVALID_ARG;
    st->handle = {ctx.arg_u64(0u), ctx.arg_u64(1u)};
    const uint64_t lo = ctx.arg_u64(2u);
    const uint64_t hi = ctx.arg_u64(3u);
    if ((hi >> 32u) != 0u)
        return VISE_ERR_INVALID_ARG;
    st->pos = {
        std::bit_cast<float>(static_cast<uint32_t>(lo & 0xFFFFFFFFu)),
        std::bit_cast<float>(static_cast<uint32_t>(lo >> 32u)),
        std::bit_cast<float>(static_cast<uint32_t>(hi & 0xFFFFFFFFu)),
    };
    st->called = true;
    return VISE_OK;
}

// Simulates 8-cell PATH::GET_RANDOM_VEHICLE_NODE (0xBF48C5826C1F247B):
// [0..1] (+0x00..+0x0F) Vec3 center, [2] (+0x10) f32 radius, [3] (+0x18) 0 pad,
// [4] (+0x20) BOOL avoidDeadEnds, [5] (+0x28) 0 pad,
// [6] (+0x30) AlignedVec3* outPos (16B-aligned), [7] (+0x38) i32* outNodeId -> BOOL
vise_status_t handler_get_random_vehicle_node(void*, NativeCallContext& ctx) noexcept
{
    if (ctx.arg_count != 8u)
        return VISE_ERR_INVALID_ARG;
    // Skipped cells +0x18 (cell 3) and +0x28 (cell 5) MUST be zero-padded.
    if (ctx.arg_u64(3u) != 0u || ctx.arg_u64(5u) != 0u)
        return VISE_ERR_INVALID_ARG;

    const uint64_t lo = ctx.arg_u64(0u);
    const uint64_t hi = ctx.arg_u64(1u);
    const float cx = std::bit_cast<float>(static_cast<uint32_t>(lo & 0xFFFFFFFFu));
    const float cy = std::bit_cast<float>(static_cast<uint32_t>(lo >> 32u));
    const float cz = std::bit_cast<float>(static_cast<uint32_t>(hi & 0xFFFFFFFFu));
    const float radius = ctx.arg_f32(2u);
    const bool avoid_dead_ends = (ctx.arg_u64(4u) & 0xFFFFFFFFu) != 0u;
    auto* out_pos = static_cast<vise::game::AlignedVec3*>(ctx.arg_ptr(6u));
    auto* out_node_id = static_cast<int32_t*>(ctx.arg_ptr(7u));

    if (!out_pos || !out_node_id)
        return VISE_ERR_INVALID_ARG;
    if ((reinterpret_cast<std::uintptr_t>(out_pos) % 16u) != 0u)
        return VISE_ERR_INVALID_ARG;

    *out_pos = {cx + radius, cy - radius, cz + (avoid_dead_ends ? 2.0f : 0.0f), 0.0f};
    *out_node_id = avoid_dead_ends ? 4242 : 1337;
    return ctx.set_return_i32(1, 0u) ? VISE_OK : VISE_ERR_INTERNAL;
}

// Simulates 13-cell PED::_CREATE_PED_OUTFIT (0xC3A8018F37C83A00) with skipped-cell +0x30 pad:
// [0] (+0x00) u64 modelHash, [1..2] (+0x08..+0x17) Vec3 coords, [3] (+0x18) f32 heading,
// [4] (+0x20) BOOL flag1, [5] (+0x28) BOOL flag2, [6] (+0x30) 0 pad (unread),
// [7] (+0x38) u64 outfitHash, [8] (+0x40) i32 flag3, [9] (+0x48) BOOL flag4,
// [10..11] (+0x50..+0x5F) NativeHandle cancelToken, [12] (+0x60) i32 typeHandle -> NativeHandle
vise_status_t handler_create_ped_outfit_13cell(void*, NativeCallContext& ctx) noexcept
{
    if (ctx.arg_count != 13u)
        return VISE_ERR_INVALID_ARG;
    // Skipped cell +0x30 (cell 6) MUST be zero-padded.
    if (ctx.arg_u64(6u) != 0u)
        return VISE_ERR_INVALID_ARG;

    const uint64_t model_hash = ctx.arg_u64(0u);
    const uint64_t outfit_hash = ctx.arg_u64(7u);
    const uint64_t cancel_lo = ctx.arg_u64(10u);
    const uint64_t cancel_hi = ctx.arg_u64(11u);
    const int32_t type_handle = ctx.arg_i32(12u);

    if (!ctx.set_return_u64(model_hash ^ cancel_lo, 0u) ||
        !ctx.set_return_u64(outfit_hash ^ cancel_hi ^ static_cast<uint64_t>(static_cast<uint32_t>(type_handle)), 1u)) {
        return VISE_ERR_INTERNAL;
    }
    return VISE_OK;
}

bool test_aligned_handle_vec3_and_skipped_cell_padding()
{
    static constexpr uint64_t kHashShapeTestMat = 0xCB8BC0376085ADD5ULL;
    static constexpr uint64_t kHashUpdateScriptPos = 0x2018D503E01EC7B9ULL;

    ObservedSplitMergedState split_merged{};

    NativeRegistry registry;
    CHECK(registry.register_native(kHashShapeTestMat, handler_shapetest_material, nullptr,
                                   "SHAPETEST::GET_SHAPE_TEST_RESULT_INCLUDING_MATERIAL") == VISE_OK);
    CHECK(registry.register_native(kHashUpdateScriptPos, handler_update_script_instance_pos,
                                   &split_merged, "MISC::_UPDATE_SCRIPT_INSTANCE_POSITION") == VISE_OK);
    CHECK(registry.register_native(vise::natives::PATH::GET_RANDOM_VEHICLE_NODE,
                                   handler_get_random_vehicle_node, nullptr,
                                   "PATH::GET_RANDOM_VEHICLE_NODE") == VISE_OK);
    CHECK(registry.register_native(vise::natives::PED::_CREATE_PED_OUTFIT,
                                   handler_create_ped_outfit_13cell, nullptr,
                                   "PED::_CREATE_PED_OUTFIT") == VISE_OK);

    auto body = [](const vise_host_api_v1* host) -> bool {
        const vise::Host api(host);
        const vise::game::NativeInvoker inv(api);

        // 1) AlignedVec3 + AlignedHandle out-pointers (split 2x u64 out-ptrs at +0x20/+0x28).
        {
            int32_t hit = 0;
            alignas(16) vise::game::AlignedVec3 end_coords{};
            alignas(16) vise::game::AlignedVec3 surf_normal{};
            uint32_t material_hash = 0u;
            alignas(16) AlignedHandle entity_hit{};

            vise::NativeCall call{};
            CHECK(call.push_i32(77));
            CHECK(call.push_u64(reinterpret_cast<std::uintptr_t>(&hit)));
            CHECK(call.push_u64(reinterpret_cast<std::uintptr_t>(&end_coords)));
            CHECK(call.push_u64(reinterpret_cast<std::uintptr_t>(&surf_normal)));
            CHECK(call.push_u64(reinterpret_cast<std::uintptr_t>(&material_hash)));
            CHECK(call.push_u64(reinterpret_cast<std::uintptr_t>(&entity_hit)));
            CHECK(call.ctx.arg_count == 6u);

            CHECK(api.invoke_native(kHashShapeTestMat, call) == VISE_OK);
            CHECK(call.return_i32() == 2);
            CHECK(hit == 1);
            CHECK(end_coords.x == 12.5f && end_coords.y == -34.25f && end_coords.z == 56.75f);
            CHECK(surf_normal.x == 0.0f && surf_normal.y == 0.0f && surf_normal.z == 1.0f);
            CHECK(material_hash == (0x89ABCDEFu ^ 77u));
            CHECK(entity_hit.lo == 0x1122334455667788ULL);
            CHECK(entity_hit.hi == 0x99AABBCCDDEEFF00ULL);
            CHECK(entity_hit.to_handle().valid());
        }

        // 2) Merged 16B NativeHandle + Vec3 (MISC::_UPDATE_SCRIPT_INSTANCE_POSITION).
        {
            const AlignedHandle h = AlignedHandle::from_handle({0xFEDCBA9876543210ULL, 0x0123456789ABCDEFULL});
            const vise::Vec3 pos{-100.25f, 250.5f, 12.125f};
            vise::NativeCall call{};
            CHECK(call.push_handle(h.to_handle()));
            CHECK(call.push_vec3(pos));
            CHECK(call.ctx.arg_count == 4u);
            CHECK(api.invoke_native(kHashUpdateScriptPos, call) == VISE_OK);
        }

        // 3) 8-cell PATH::GET_RANDOM_VEHICLE_NODE with +0x18 and +0x28 zero pads via Pathfind SDK.
        {
            const vise::game::Pathfind pathfind(inv);
            const auto node = pathfind.random_vehicle_node({10.0f, 20.0f, 30.0f}, 5.5f, true);
            CHECK(node.has_value());
            CHECK(node->pos.x == 15.5f);
            CHECK(node->pos.y == 14.5f);
            CHECK(node->pos.z == 32.0f);
            CHECK(node->node_id == 4242);

            // Non-zero pad at +0x18 must be caught by our strict handler.
            alignas(16) vise::game::AlignedVec3 out_pos{};
            int32_t out_node = 0;
            vise::NativeCall bad_pad{};
            CHECK(bad_pad.push_vec3({1.0f, 2.0f, 3.0f}));
            CHECK(bad_pad.push_f32(10.0f));
            CHECK(bad_pad.push_u64(0xDEADBEEFULL)); // non-zero pad at +0x18!
            CHECK(bad_pad.push_bool(true));
            CHECK(bad_pad.push_u64(0u));
            CHECK(bad_pad.push_u64(reinterpret_cast<std::uintptr_t>(&out_pos)));
            CHECK(bad_pad.push_u64(reinterpret_cast<std::uintptr_t>(&out_node)));
            CHECK(bad_pad.ctx.arg_count == 8u);
            CHECK(api.invoke_native(vise::natives::PATH::GET_RANDOM_VEHICLE_NODE, bad_pad) ==
                  VISE_ERR_INVALID_ARG);
        }

        // 4) 13-cell PED::_CREATE_PED_OUTFIT with +0x30 zero pad.
        {
            const uint64_t model_h = vise::game::model_hash64("a_m_y_hipster_01");
            const uint64_t outfit_h = vise::game::model_hash64("outfit_beach_01");
            const vise::NativeHandle cancel_tok{0x0A0B0C0D0E0F1011ULL, 0x2233445566778899ULL};
            constexpr int32_t kTypeHandle = 7;

            vise::NativeCall call{};
            CHECK(call.push_u64(model_h));       // [0] +0x00
            CHECK(call.push_vec3({1.f, 2.f, 3.f})); // [1..2] +0x08..+0x17
            CHECK(call.push_f32(1.5707963f));    // [3] +0x18
            CHECK(call.push_bool(true));         // [4] +0x20
            CHECK(call.push_bool(false));        // [5] +0x28
            CHECK(call.push_u64(0u));            // [6] +0x30 skipped-cell zero pad
            CHECK(call.push_u64(outfit_h));      // [7] +0x38
            CHECK(call.push_i32(3));             // [8] +0x40
            CHECK(call.push_bool(true));         // [9] +0x48
            CHECK(call.push_handle(cancel_tok)); // [10..11] +0x50..+0x5F
            CHECK(call.push_i32(kTypeHandle));   // [12] +0x60
            CHECK(call.ctx.arg_count == 13u);

            CHECK(api.invoke_native(vise::natives::PED::_CREATE_PED_OUTFIT, call) == VISE_OK);
            CHECK(call.ctx.return_count == 2u);
            const auto out_ped = call.return_handle(0u);
            CHECK(out_ped.lo == (model_h ^ cancel_tok.lo));
            CHECK(out_ped.hi == (outfit_h ^ cancel_tok.hi ^ static_cast<uint64_t>(kTypeHandle)));
        }

        return true;
    };

    CHECK(run_inside_script_tick(registry, body));
    CHECK(split_merged.called);
    CHECK(split_merged.handle.lo == 0xFEDCBA9876543210ULL);
    CHECK(split_merged.handle.hi == 0x0123456789ABCDEFULL);
    CHECK(split_merged.pos.x == -100.25f && split_merged.pos.y == 250.5f &&
          split_merged.pos.z == 12.125f);
    return true;
}

// -----------------------------------------------------------------------------
// 8. Packed 8-byte Vector2 cell-0 vs. unpacked 2-cell f32 patterns
// -----------------------------------------------------------------------------

struct ObservedVec2State {
    uint32_t packed_x_bits = 0u;
    uint32_t packed_y_bits = 0u;
    uint32_t unpacked_x_bits = 0u;
    uint32_t unpacked_y_bits = 0u;
    bool packed_called = false;
    bool unpacked_called = false;
};

// PATH::_IS_ROAD_NODE_REGION_LOADED (0x37E7EAF72A7ECC79): 1 cell, packed {f32 x, f32 y} in cell 0.
vise_status_t handler_packed_vec2_cell0(void* user, NativeCallContext& ctx) noexcept
{
    auto* st = static_cast<ObservedVec2State*>(user);
    if (!st || ctx.arg_count != 1u)
        return VISE_ERR_INVALID_ARG;
    const uint64_t cell0 = ctx.arg_u64(0u);
    st->packed_x_bits = static_cast<uint32_t>(cell0 & 0xFFFFFFFFu);
    st->packed_y_bits = static_cast<uint32_t>(cell0 >> 32u);
    st->packed_called = true;
    const float x = std::bit_cast<float>(st->packed_x_bits);
    const float y = std::bit_cast<float>(st->packed_y_bits);
    const bool loaded = (x >= -10000.0f && y <= 10000.0f);
    return ctx.set_return_i32(loaded ? 1 : 0, 0u) ? VISE_OK : VISE_ERR_INTERNAL;
}

// PATH::GET_APPROX_HEIGHT_FOR_POINT (0x12754704D63DB404): 2 cells, unpacked f32 x @ [0], f32 y @ [1].
vise_status_t handler_unpacked_2cell_f32(void* user, NativeCallContext& ctx) noexcept
{
    auto* st = static_cast<ObservedVec2State*>(user);
    if (!st || ctx.arg_count != 2u)
        return VISE_ERR_INVALID_ARG;
    // Upper 32 bits of each unpacked f32 cell MUST be zeroed.
    if ((ctx.arg_u64(0u) >> 32u) != 0u || (ctx.arg_u64(1u) >> 32u) != 0u)
        return VISE_ERR_INVALID_ARG;
    st->unpacked_x_bits = static_cast<uint32_t>(ctx.arg_u64(0u));
    st->unpacked_y_bits = static_cast<uint32_t>(ctx.arg_u64(1u));
    st->unpacked_called = true;
    const float x = ctx.arg_f32(0u);
    const float y = ctx.arg_f32(1u);
    return ctx.set_return_f32(x * 0.5f + y * 0.25f, 0u) ? VISE_OK : VISE_ERR_INTERNAL;
}

bool test_packed_vec2_vs_unpacked_f32()
{
    ObservedVec2State observed{};

    NativeRegistry registry;
    CHECK(registry.register_native(vise::natives::PATH::_IS_ROAD_NODE_REGION_LOADED,
                                   handler_packed_vec2_cell0, &observed,
                                   "PATH::_IS_ROAD_NODE_REGION_LOADED") == VISE_OK);
    CHECK(registry.register_native(vise::natives::PATH::GET_APPROX_HEIGHT_FOR_POINT,
                                   handler_unpacked_2cell_f32, &observed,
                                   "PATH::GET_APPROX_HEIGHT_FOR_POINT") == VISE_OK);

    static ObservedVec2State* s_obs = nullptr;
    s_obs = &observed;

    auto body = [](const vise_host_api_v1* host) -> bool {
        const vise::Host api(host);
        const vise::game::NativeInvoker inv(api);
        const vise::game::Pathfind pathfind(inv);

        const std::array<std::pair<float, float>, 4> pairs = {{
            {-2275.5f, -5708.25f},
            {0.0f, -0.0f},
            {std::numeric_limits<float>::denorm_min(), -std::numeric_limits<float>::denorm_min()},
            {4096.125f, -8192.75f},
        }};

        for (const auto& [x, y] : pairs) {
            // Packed 8-byte Vector2 cell-0 via Pathfind SDK.
            s_obs->packed_called = false;
            CHECK(pathfind.is_road_node_region_loaded(x, y));
            CHECK(s_obs->packed_called);
            CHECK(s_obs->packed_x_bits == std::bit_cast<uint32_t>(x));
            CHECK(s_obs->packed_y_bits == std::bit_cast<uint32_t>(y));

            // Unpacked 2-cell f32 via Pathfind SDK.
            s_obs->unpacked_called = false;
            const float h = pathfind.approx_height_for_point(x, y);
            CHECK(s_obs->unpacked_called);
            CHECK(s_obs->unpacked_x_bits == std::bit_cast<uint32_t>(x));
            CHECK(s_obs->unpacked_y_bits == std::bit_cast<uint32_t>(y));
            const float expected_h = x * 0.5f + y * 0.25f;
            CHECK(std::bit_cast<uint32_t>(h) == std::bit_cast<uint32_t>(expected_h));
        }

        // Cross-check mismatch rejection: passing 2 unpacked cells to packed cell-0 handler fails,
        // and passing 1 packed cell to unpacked 2-cell handler fails.
        {
            vise::NativeCall wrong_unpacked{};
            CHECK(wrong_unpacked.push_f32(10.0f));
            CHECK(wrong_unpacked.push_f32(20.0f));
            CHECK(api.invoke_native(vise::natives::PATH::_IS_ROAD_NODE_REGION_LOADED,
                                    wrong_unpacked) == VISE_ERR_INVALID_ARG);

            vise::NativeCall wrong_packed{};
            const uint64_t packed =
                static_cast<uint64_t>(std::bit_cast<uint32_t>(10.0f)) |
                (static_cast<uint64_t>(std::bit_cast<uint32_t>(20.0f)) << 32u);
            CHECK(wrong_packed.push_u64(packed));
            CHECK(api.invoke_native(vise::natives::PATH::GET_APPROX_HEIGHT_FOR_POINT,
                                    wrong_packed) == VISE_ERR_INVALID_ARG);
        }

        return true;
    };

    return run_inside_script_tick(registry, body);
}

// -----------------------------------------------------------------------------
// 9. 64-bit MurmurHash3 / u64 model hash preservation (no upper-32 truncation)
// -----------------------------------------------------------------------------

vise_status_t handler_echo_u64_model_hash(void*, NativeCallContext& ctx) noexcept
{
    if (ctx.arg_count != 1u)
        return VISE_ERR_INVALID_ARG;
    const uint64_t model_hash = ctx.arg_u64(0u);
    return ctx.set_return_u64(model_hash, 0u) ? VISE_OK : VISE_ERR_INTERNAL;
}

bool test_murmurhash3_u64_model_hash_preservation()
{
    // Verify case-insensitivity and backslash -> forward-slash normalization in model_hash64.
    CHECK(vise::game::model_hash64("VEHICLES\\ADDER") == vise::game::model_hash64("vehicles/adder"));
    CHECK(vise::game::model_hash64("Player_Zero") == vise::game::model_hash64("player_zero"));
    CHECK(vise::game::model_hash64("adder") != 0u);

    NativeRegistry registry;
    CHECK(registry.register_native(vise::natives::STREAMING::REQUEST_MODEL,
                                   handler_echo_u64_model_hash, nullptr,
                                   "STREAMING::REQUEST_MODEL") == VISE_OK);

    auto body = [](const vise_host_api_v1* host) -> bool {
        const vise::Host api(host);
        const vise::game::NativeInvoker inv(api);

        const std::array<uint64_t, 9> hashes = {{
            vise::game::model_hash64("player_zero"),
            vise::game::model_hash64("adder"),
            vise::game::model_hash64("a_m_y_hipster_01"),
            vise::game::model_hash64("prop_cs_burger_01"),
            vise::game::model_hash64("vehicles/infernus"),
            0xFFFFFFFF00000000ULL,
            0x8000000000000001ULL,
            0xDEADBEEFCAFEBABEULL,
            0xFFFFFFFFFFFFFFFFULL,
        }};

        for (uint64_t h : hashes) {
            // Every test hash must have non-zero upper 32 bits so any 32-bit truncation is caught.
            CHECK((h >> 32u) != 0u);

            // Raw vise::NativeCall round-trip.
            vise::NativeCall call{};
            CHECK(call.push_u64(h));
            CHECK(api.invoke_native(vise::natives::STREAMING::REQUEST_MODEL, call) == VISE_OK);
            CHECK(call.ctx.return_count == 1u);
            const uint64_t got_raw = call.return_u64(0u);
            CHECK(got_raw == h);
            CHECK((got_raw >> 32u) == (h >> 32u));

            // High-level NativeInvoker<uint64_t> round-trip.
            const uint64_t got_inv = inv.call<uint64_t>(vise::natives::STREAMING::REQUEST_MODEL, h);
            CHECK(got_inv == h);
            CHECK((got_inv >> 32u) == (h >> 32u));
        }

        return true;
    };

    return run_inside_script_tick(registry, body);
}

// -----------------------------------------------------------------------------
// 10. Multi-arg boundary tests (0, 1, 16, 32 max capacity, and >32 rejection)
// -----------------------------------------------------------------------------

struct ArgBoundaryCounter {
    uint32_t calls = 0u;
    uint32_t last_arg_count = 0xFFFFFFFFu;
};

vise_status_t handler_arg_boundary_verify(void* user, NativeCallContext& ctx) noexcept
{
    auto* counter = static_cast<ArgBoundaryCounter*>(user);
    if (!counter)
        return VISE_ERR_INTERNAL;
    ++counter->calls;
    counter->last_arg_count = ctx.arg_count;

    // Out-of-bounds arg_u64 beyond arg_count must always return 0.
    if (ctx.arg_u64(ctx.arg_count) != 0u)
        return VISE_ERR_INTERNAL;

    if (ctx.arg_count == 0u)
        return ctx.set_return_u64(0xCAFE000000000000ULL, 0u) ? VISE_OK : VISE_ERR_INTERNAL;

    // Verify deterministic pattern for every arg [0..arg_count-1].
    for (uint32_t i = 0u; i < ctx.arg_count; ++i) {
        const uint64_t expected = 0x9000000000000000ULL | (static_cast<uint64_t>(i) << 32u) |
                                  static_cast<uint64_t>(i + 1u);
        if (ctx.arg_u64(i) != expected)
            return VISE_ERR_INVALID_ARG;
    }

    if (ctx.arg_count == 1u)
        return ctx.set_return_u64(ctx.arg_u64(0u), 0u) ? VISE_OK : VISE_ERR_INTERNAL;

    if (ctx.arg_count == 16u) {
        if (!ctx.set_return_u64(ctx.arg_u64(0u), 0u) ||
            !ctx.set_return_u64(ctx.arg_u64(7u), 1u) ||
            !ctx.set_return_u64(ctx.arg_u64(15u), 2u)) {
            return VISE_ERR_INTERNAL;
        }
        return VISE_OK;
    }

    if (ctx.arg_count == VISE_NATIVE_MAX_ARGS) {
        if (!ctx.set_return_u64(ctx.arg_u64(0u), 0u) ||
            !ctx.set_return_u64(ctx.arg_u64(15u), 1u) ||
            !ctx.set_return_u64(ctx.arg_u64(16u), 2u) ||
            !ctx.set_return_u64(ctx.arg_u64(31u), 3u)) {
            return VISE_ERR_INTERNAL;
        }
        return VISE_OK;
    }

    return VISE_ERR_INVALID_ARG;
}

bool test_multi_arg_boundaries_and_rejection()
{
    static constexpr uint64_t kHashArgBoundary = 0x7000000000000001ULL;
    static constexpr uint32_t kIfaceBoundaryTypeId = 0x1234u;
    static constexpr uint32_t kIfaceBoundaryMethodSlot = 7u;
    static constexpr vise::core::InterfaceMethodKey kIfaceBoundary{kIfaceBoundaryTypeId,
                                                                   kIfaceBoundaryMethodSlot};

    ArgBoundaryCounter counter{};
    NativeRegistry registry;
    CHECK(registry.register_native(kHashArgBoundary, handler_arg_boundary_verify, &counter,
                                   "TEST::ARG_BOUNDARY") == VISE_OK);
    CHECK(registry.register_interface_method(kIfaceBoundary, handler_arg_boundary_verify, &counter,
                                             0u, "TEST::IFACE_ARG_BOUNDARY") == VISE_OK);

    static ArgBoundaryCounter* s_counter = nullptr;
    s_counter = &counter;

    auto body = [](const vise_host_api_v1* host) -> bool {
        const vise::Host api(host);
        auto make_arg = [](uint32_t i) -> uint64_t {
            return 0x9000000000000000ULL | (static_cast<uint64_t>(i) << 32u) |
                   static_cast<uint64_t>(i + 1u);
        };

        // 0 args
        {
            vise::NativeCall call{};
            CHECK(call.ctx.arg_count == 0u);
            CHECK(api.invoke_native(kHashArgBoundary, call) == VISE_OK);
            CHECK(call.ctx.return_count == 1u);
            CHECK(call.return_u64(0u) == 0xCAFE000000000000ULL);
            CHECK(s_counter->last_arg_count == 0u);
        }

        // 1 arg
        {
            vise::NativeCall call{};
            CHECK(call.push_u64(make_arg(0u)));
            CHECK(api.invoke_native(kHashArgBoundary, call) == VISE_OK);
            CHECK(call.ctx.return_count == 1u);
            CHECK(call.return_u64(0u) == make_arg(0u));
            CHECK(s_counter->last_arg_count == 1u);
        }

        // 16 args
        {
            vise::NativeCall call{};
            for (uint32_t i = 0u; i < 16u; ++i)
                CHECK(call.push_u64(make_arg(i)));
            CHECK(call.ctx.arg_count == 16u);
            CHECK(api.invoke_native(kHashArgBoundary, call) == VISE_OK);
            CHECK(call.ctx.return_count == 3u);
            CHECK(call.return_u64(0u) == make_arg(0u));
            CHECK(call.return_u64(1u) == make_arg(7u));
            CHECK(call.return_u64(2u) == make_arg(15u));
            CHECK(s_counter->last_arg_count == 16u);
        }

        // 32 args (exact max capacity)
        {
            vise::NativeCall call{};
            for (uint32_t i = 0u; i < VISE_NATIVE_MAX_ARGS; ++i)
                CHECK(call.push_u64(make_arg(i)));
            CHECK(call.ctx.arg_count == VISE_NATIVE_MAX_ARGS);
            // Pushing a 33rd arg must fail without mutating arg_count.
            CHECK(!call.push_u64(0xBADULL));
            CHECK(call.ctx.arg_count == VISE_NATIVE_MAX_ARGS);

            CHECK(api.invoke_native(kHashArgBoundary, call) == VISE_OK);
            CHECK(call.ctx.return_count == 4u);
            CHECK(call.return_u64(0u) == make_arg(0u));
            CHECK(call.return_u64(1u) == make_arg(15u));
            CHECK(call.return_u64(2u) == make_arg(16u));
            CHECK(call.return_u64(3u) == make_arg(31u));
            CHECK(s_counter->last_arg_count == VISE_NATIVE_MAX_ARGS);
        }

        const uint32_t calls_before_invalid = s_counter->calls;
        CHECK(calls_before_invalid == 4u);

        // >32 args rejection across C ABI (33, 64, UINT32_MAX) for both invoke_native & invoke_interface.
        for (uint32_t bad_count : std::array<uint32_t, 3>{33u, 64u, 0xFFFFFFFFu}) {
            vise_native_ctx_v1 bad_ctx{sizeof(vise_native_ctx_v1), bad_count, 0u, 0u, {}, {}};
            CHECK(api.invoke_native(kHashArgBoundary, &bad_ctx) == VISE_ERR_INVALID_ARG);
            CHECK(api.invoke_interface(kIfaceBoundaryTypeId, kIfaceBoundaryMethodSlot,
                                       &bad_ctx) == VISE_ERR_INVALID_ARG);
        }

        // Additional malformed ctx rejections: undersized struct, non-zero flags, zero hash, nullptr.
        {
            vise_native_ctx_v1 short_ctx{sizeof(vise_native_ctx_v1) - 1u, 0u, 0u, 0u, {}, {}};
            CHECK(api.invoke_native(kHashArgBoundary, &short_ctx) == VISE_ERR_INVALID_ARG);

            vise_native_ctx_v1 flagged_ctx{sizeof(vise_native_ctx_v1), 0u, 0u, 1u, {}, {}};
            CHECK(api.invoke_native(kHashArgBoundary, &flagged_ctx) == VISE_ERR_INVALID_ARG);

            vise_native_ctx_v1 ok_ctx{sizeof(vise_native_ctx_v1), 0u, 0u, 0u, {}, {}};
            CHECK(api.invoke_native(0u, &ok_ctx) == VISE_ERR_INVALID_ARG);
            CHECK(api.invoke_native(kHashArgBoundary, nullptr) == VISE_ERR_INVALID_ARG);
        }

        // Handler must NEVER have been invoked for any rejected call.
        CHECK(s_counter->calls == calls_before_invalid);
        return true;
    };

    return run_inside_script_tick(registry, body);
}


// -----------------------------------------------------------------------------
// 11. sdk/include/vise.hpp C++20 hardening, overflow, null-view & vtable tests
// -----------------------------------------------------------------------------

bool test_sdk_vise_hpp_hardening()
{
    // Type-trait and layout invariants (backwards-compatible aggregate/POD guarantees).
    static_assert(std::is_trivially_copyable_v<vise::NativeHandle>);
    static_assert(std::is_aggregate_v<vise::NativeHandle>);
    static_assert(sizeof(vise::NativeHandle) == 16u);
    static_assert(std::is_trivially_copyable_v<vise::Vec3>);
    static_assert(std::is_aggregate_v<vise::Vec3>);
    static_assert(sizeof(vise::Vec3) == 12u);
    static_assert(std::is_trivially_copyable_v<vise::Host>);

    // Constexpr evaluation of NativeHandle, NativeCall, view(), fill_info(), and Host.
    constexpr vise::NativeHandle h_empty{};
    constexpr vise::NativeHandle h_a{0x1122334455667788ULL, 0x99AABBCCDDEEFF00ULL};
    constexpr vise::NativeHandle h_b{0x1122334455667788ULL, 0x99AABBCCDDEEFF00ULL};
    static_assert(!h_empty.valid());
    static_assert(h_a.valid());
    static_assert(h_a == h_b);
    static_assert(h_a != h_empty);

    constexpr vise::Host default_host{};
    static_assert(!static_cast<bool>(default_host));
    static_assert(default_host.get() == nullptr);

    constexpr auto constexpr_roundtrip = []() constexpr noexcept -> bool {
        vise::NativeCall nc{};
        if (!nc.push_i64(-42) || !nc.push_u32(0xDEADBEEFu) || !nc.push_f32(-0.0f))
            return false;
        nc.ctx.return_count = 4u;
        nc.ctx.returns[0] = static_cast<uint64_t>(int64_t{-1234567890123LL});
        nc.ctx.returns[1] = 0xFFFFFFFF00000000ULL; // lower 32 bits == 0 -> bool false
        nc.ctx.returns[2] = 0x1122334455667788ULL;
        nc.ctx.returns[3] = 0x99AABBCCDDEEFF00ULL;
        if (nc.return_i64(0u) != -1234567890123LL)
            return false;
        if (nc.return_u32(1u) != 0u || nc.return_bool(1u))
            return false;
        const auto h = nc.return_handle(2u);
        return h.lo == 0x1122334455667788ULL && h.hi == 0x99AABBCCDDEEFF00ULL;
    };
    static_assert(constexpr_roundtrip());

    // 1. NativeCall::return_handle / return_vec3 uint32_t wrap-around overflow protection.
    {
        vise::NativeCall call{};
        call.ctx.return_count = 4u;
        call.ctx.returns[0] = 0x1111222233334444ULL;
        call.ctx.returns[1] = 0x5555666677778888ULL;
        call.ctx.returns[2] = static_cast<uint64_t>(std::bit_cast<uint32_t>(1.5f)) |
                              (static_cast<uint64_t>(std::bit_cast<uint32_t>(-2.5f)) << 32u);
        call.ctx.returns[3] = static_cast<uint64_t>(std::bit_cast<uint32_t>(3.25f));

        // Valid indices.
        const auto h0 = call.return_handle(0u);
        CHECK(h0.lo == 0x1111222233334444ULL && h0.hi == 0x5555666677778888ULL);
        const auto v2 = call.return_vec3(2u);
        CHECK(v2.x == 1.5f && v2.y == -2.5f && v2.z == 3.25f);

        // Overflow / OOB indices must return empty defaults without OOB reads.
        constexpr uint32_t u32_max = std::numeric_limits<uint32_t>::max();
        for (uint32_t bad_idx : std::array<uint32_t, 5>{3u, 4u, 100u, u32_max - 1u, u32_max}) {
            const auto bh = call.return_handle(bad_idx);
            CHECK(!bh.valid() && bh.lo == 0u && bh.hi == 0u);
            const auto bv = call.return_vec3(bad_idx);
            CHECK(bv.x == 0.0f && bv.y == 0.0f && bv.z == 0.0f);
        }

        // return_count == 0 or 1 cannot hold a 2-slot handle or vec3, even at index 0 or UINT32_MAX.
        for (uint32_t small_rc : std::array<uint32_t, 2>{0u, 1u}) {
            call.ctx.return_count = small_rc;
            for (uint32_t idx : std::array<uint32_t, 3>{0u, 1u, u32_max}) {
                CHECK(!call.return_handle(idx).valid());
                const auto bv = call.return_vec3(idx);
                CHECK(bv.x == 0.0f && bv.y == 0.0f && bv.z == 0.0f);
            }
        }

        // Corrupted return_count > VISE_NATIVE_MAX_RETURNS (including UINT32_MAX) must still clamp safely.
        for (uint32_t huge_rc : std::array<uint32_t, 3>{5u, 1024u, u32_max}) {
            call.ctx.return_count = huge_rc;
            CHECK(call.return_handle(2u).valid());
            CHECK(!call.return_handle(3u).valid());
            CHECK(!call.return_handle(u32_max).valid());
            const auto bv = call.return_vec3(u32_max);
            CHECK(bv.x == 0.0f && bv.y == 0.0f && bv.z == 0.0f);
            CHECK(call.return_u64(4u) == 0u);
            CHECK(call.return_u64(u32_max) == 0u);
            CHECK(call.return_i64(u32_max) == 0);
            CHECK(call.return_u32(u32_max) == 0u);
        }
    }

    // 2. NativeCall::push_handle / push_vec3 uint32_t wrap-around overflow protection.
    {
        constexpr uint32_t u32_max = std::numeric_limits<uint32_t>::max();
        for (uint32_t bad_ac : std::array<uint32_t, 4>{
                 VISE_NATIVE_MAX_ARGS - 1u, VISE_NATIVE_MAX_ARGS, u32_max - 1u, u32_max}) {
            vise::NativeCall call{};
            call.ctx.arg_count = bad_ac;
            CHECK(!call.push_handle({1u, 2u}));
            CHECK(call.ctx.arg_count == bad_ac);
            CHECK(!call.push_vec3({1.0f, 2.0f, 3.0f}));
            CHECK(call.ctx.arg_count == bad_ac);
        }

        // Exact boundary: arg_count == VISE_NATIVE_MAX_ARGS - 2 succeeds once, then rejects.
        vise::NativeCall exact{};
        exact.ctx.arg_count = VISE_NATIVE_MAX_ARGS - 2u;
        CHECK(exact.push_handle({0xAAu, 0xBBu}));
        CHECK(exact.ctx.arg_count == VISE_NATIVE_MAX_ARGS);
        CHECK(exact.ctx.args[VISE_NATIVE_MAX_ARGS - 2u] == 0xAAu);
        CHECK(exact.ctx.args[VISE_NATIVE_MAX_ARGS - 1u] == 0xBBu);
        CHECK(!exact.push_u64(0u));
        CHECK(!exact.push_handle({1u, 2u}));
        CHECK(!exact.push_vec3({1.0f, 2.0f, 3.0f}));
    }

    // 3. vise::view() null-data safety and fill_info() null guard.
    {
        const vise_str_view_t null_empty{nullptr, 0u};
        const auto sv_null_empty = vise::view(null_empty);
        CHECK(sv_null_empty.empty() && sv_null_empty.data() == nullptr && sv_null_empty.size() == 0u);

        // Corrupted C view with nullptr + non-zero len must NOT produce a non-empty null-data string_view.
        const vise_str_view_t null_nonzero{nullptr, 42u};
        const auto sv_null_nonzero = vise::view(null_nonzero);
        CHECK(sv_null_nonzero.empty() && sv_null_nonzero.data() == nullptr &&
              sv_null_nonzero.size() == 0u);

        const vise_str_view_t literal_empty{"", 0u};
        const auto sv_lit_empty = vise::view(literal_empty);
        CHECK(sv_lit_empty.empty() && sv_lit_empty.data() != nullptr);

        const vise_str_view_t hello{"hello", 5u};
        CHECK(vise::view(hello) == "hello");

        const vise_str_view_t from_default = vise::view(std::string_view{});
        CHECK(from_default.data == nullptr && from_default.len == 0u);

        CHECK(vise::fill_info(nullptr, "a", "b", "c") == VISE_ERR_INVALID_ARG);
        vise_plugin_info_v1 info{};
        CHECK(vise::fill_info(&info, "plugin", "1.2.3", "author") == VISE_OK);
        CHECK(info.size == sizeof(info));
        CHECK(info.abi_major == VISE_ABI_MAJOR);
        CHECK(info.abi_minor == VISE_ABI_MINOR);
        CHECK(vise::view(info.name) == "plugin");
        CHECK(vise::view(info.version) == "1.2.3");
        CHECK(vise::view(info.author) == "author");
    }

    // 4. vise::Host null-host, null-out-pointer, and copy/move/self-move semantics.
    {
        vise::Host empty{};
        CHECK(!static_cast<bool>(empty));
        CHECK(empty.check() == VISE_ERR_INVALID_ARG);
        empty.log(VISE_LOG_INFO, "ignored");
        int32_t present = 99;
        CHECK(empty.query_capability("natives", &present) == VISE_ERR_NOT_SUPPORTED);
        CHECK(!empty.has_capability("natives"));
        CHECK(!empty.has_natives());
        vise_handle_t h{};
        CHECK(empty.register_tick(nullptr, nullptr, &h) == VISE_ERR_NOT_SUPPORTED);
        CHECK(empty.unregister_tick(h) == VISE_ERR_NOT_SUPPORTED);
        CHECK(empty.register_ui("tab", nullptr, nullptr, &h) == VISE_ERR_NOT_SUPPORTED);
        CHECK(empty.unregister_ui(h) == VISE_ERR_NOT_SUPPORTED);
        vise::NativeCall nc{};
        CHECK(empty.invoke_native(1u, nc) == VISE_ERR_NOT_SUPPORTED);
        CHECK(empty.invoke_native(1u, nullptr) == VISE_ERR_NOT_SUPPORTED);
        CHECK(empty.invoke_interface(1u, 0u, nc) == VISE_ERR_NOT_SUPPORTED);
        CHECK(empty.invoke_interface(1u, 0u, nullptr) == VISE_ERR_NOT_SUPPORTED);
        uint64_t hash = 0u;
        CHECK(empty.resolve_native_name("FOO", &hash) == VISE_ERR_NOT_SUPPORTED);
        CHECK(empty.resolve_native_name("FOO", nullptr) == VISE_ERR_NOT_SUPPORTED);

        // Mock full-size host verifying null out/ctx pointers are rejected BEFORE invoking callbacks.
        struct MockState {
            uint32_t calls = 0u;
        } state{};

        vise_host_api_v1 full{};
        full.size = sizeof(full);
        full.abi_major = VISE_ABI_MAJOR;
        full.abi_minor = VISE_ABI_MINOR;
        full.ctx = &state;
        full.query_capability = [](void* ctx, vise_str_view_t, int32_t* out) -> vise_status_t {
            ++static_cast<MockState*>(ctx)->calls;
            *out = 1;
            return VISE_OK;
        };
        full.invoke_native = [](void* ctx, uint64_t, vise_native_ctx_v1*) -> vise_status_t {
            ++static_cast<MockState*>(ctx)->calls;
            return VISE_OK;
        };
        full.invoke_interface = [](void* ctx, uint32_t, uint32_t,
                                   vise_native_ctx_v1*) -> vise_status_t {
            ++static_cast<MockState*>(ctx)->calls;
            return VISE_OK;
        };
        full.resolve_native_name = [](void* ctx, vise_str_view_t, uint64_t* out) -> vise_status_t {
            ++static_cast<MockState*>(ctx)->calls;
            *out = 0x1234u;
            return VISE_OK;
        };

        vise::Host host(&full);
        CHECK(static_cast<bool>(host));
        CHECK(host.check() == VISE_OK);
        CHECK(host.query_capability("natives", nullptr) == VISE_ERR_INVALID_ARG);
        CHECK(host.invoke_native(1u, nullptr) == VISE_ERR_INVALID_ARG);
        CHECK(host.invoke_interface(1u, 0u, nullptr) == VISE_ERR_INVALID_ARG);
        CHECK(host.resolve_native_name("FOO", nullptr) == VISE_ERR_INVALID_ARG);
        CHECK(state.calls == 0u);

        // Copy, move, and self-move assignment.
        vise::Host copied = host;
        CHECK(copied.get() == &full);
        vise::Host moved = std::move(copied);
        CHECK(moved.get() == &full);
        vise::Host& alias = moved;
        moved = std::move(alias);
        CHECK(moved.get() == &full);
    }

    // 5. vise::Host vtable size-tag bounds protection against ABI 1.0 / truncated structs (ASan-checked).
    {
        struct Abi10MockState {
            uint32_t log_calls = 0u;
            uint32_t cap_calls = 0u;
        } abi10_state{};

        // Exact ABI 1.0 vtable prefix: ends right before invoke_native (64 bytes on x64).
        constexpr std::size_t kAbi10Size = offsetof(vise_host_api_v1, invoke_native);
        std::vector<std::byte> abi10_buf(kAbi10Size, std::byte{0});

        vise_host_api_v1 staging{};
        staging.size = static_cast<uint32_t>(kAbi10Size);
        staging.abi_major = VISE_ABI_MAJOR;
        staging.abi_minor = 0u;
        staging.ctx = &abi10_state;
        staging.log = [](void* ctx, vise_log_level_t, vise_str_view_t) {
            ++static_cast<Abi10MockState*>(ctx)->log_calls;
        };
        staging.query_capability = [](void* ctx, vise_str_view_t, int32_t* out) -> vise_status_t {
            ++static_cast<Abi10MockState*>(ctx)->cap_calls;
            *out = 1;
            return VISE_OK;
        };
        std::memcpy(abi10_buf.data(), &staging, kAbi10Size);

        const auto* abi10_ptr = reinterpret_cast<const vise_host_api_v1*>(abi10_buf.data());
        const vise::Host abi10_host(abi10_ptr);
        CHECK(abi10_host.check() == VISE_ERR_ABI_MISMATCH);

        // ABI 1.0 slots within declared size work normally.
        abi10_host.log(VISE_LOG_INFO, "abi10");
        CHECK(abi10_state.log_calls == 1u);
        CHECK(abi10_host.has_capability("script_tick"));
        CHECK(abi10_state.cap_calls == 1u);

        // ABI 1.1 slots beyond kAbi10Size MUST NOT be read (ASan would trap on OOB read).
        vise::NativeCall nc{};
        uint64_t hash = 0u;
        CHECK(abi10_host.invoke_native(1u, nc) == VISE_ERR_NOT_SUPPORTED);
        CHECK(abi10_host.invoke_interface(1u, 0u, nc) == VISE_ERR_NOT_SUPPORTED);
        CHECK(abi10_host.resolve_native_name("FOO", &hash) == VISE_ERR_NOT_SUPPORTED);

        // Minimal 4-byte truncated struct (size == sizeof(uint32_t)): all slots safely rejected.
        std::vector<std::byte> tiny_buf(sizeof(uint32_t), std::byte{0});
        const uint32_t tiny_size = sizeof(uint32_t);
        std::memcpy(tiny_buf.data(), &tiny_size, sizeof(tiny_size));
        const auto* tiny_ptr = reinterpret_cast<const vise_host_api_v1*>(tiny_buf.data());
        const vise::Host tiny_host(tiny_ptr);
        tiny_host.log(VISE_LOG_WARN, "ignored");
        int32_t present = 0;
        vise_handle_t handle{};
        CHECK(tiny_host.query_capability("natives", &present) == VISE_ERR_NOT_SUPPORTED);
        CHECK(tiny_host.register_tick(nullptr, nullptr, &handle) == VISE_ERR_NOT_SUPPORTED);
        CHECK(tiny_host.unregister_tick(handle) == VISE_ERR_NOT_SUPPORTED);
        CHECK(tiny_host.register_ui("tab", nullptr, nullptr, &handle) == VISE_ERR_NOT_SUPPORTED);
        CHECK(tiny_host.unregister_ui(handle) == VISE_ERR_NOT_SUPPORTED);
        CHECK(tiny_host.invoke_native(1u, nc) == VISE_ERR_NOT_SUPPORTED);
        CHECK(tiny_host.invoke_interface(1u, 0u, nc) == VISE_ERR_NOT_SUPPORTED);
        CHECK(tiny_host.resolve_native_name("FOO", &hash) == VISE_ERR_NOT_SUPPORTED);
    }

    return true;
}

} // namespace

int main()
{
    if (!test_128byte_return_scratch_and_clamping())
        return 1;
    if (!test_handle_and_vec3_marshaling())
        return 1;
    if (!test_vise_host_compatible_boundaries())
        return 1;
    if (!test_pdata_hash_extraction_edge_cases())
        return 1;
    if (!test_6829_native_registry_stress())
        return 1;
    if (!test_multi_cell_struct_return_sizes())
        return 1;
    if (!test_aligned_handle_vec3_and_skipped_cell_padding())
        return 1;
    if (!test_packed_vec2_vs_unpacked_f32())
        return 1;
    if (!test_murmurhash3_u64_model_hash_preservation())
        return 1;
    if (!test_multi_arg_boundaries_and_rejection())
        return 1;
    if (!test_sdk_vise_hpp_hardening())
        return 1;

    std::puts("VISE native ABI & fault-tolerance regression tests passed");
    return 0;
}
