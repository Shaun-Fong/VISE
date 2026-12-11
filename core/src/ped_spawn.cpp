#include <vise/ped_spawn.hpp>

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace vise::core {
namespace {

constexpr uint64_t kCreatePedOutfitVariantHash = 0x84FAC91ED5FE7B56ull;

// GTA VI native handlers take a context of two qword arrays. The same shape is
// in core_dll.cpp; keep this copy private so the core header stays C++-clean.
struct GameNativeCallCtx {
    uint64_t* args;
    uint64_t* result;
    int32_t arg_count;
    int32_t reserved;
};

using GameNativeHandler = void (*)(GameNativeCallCtx*);

constexpr std::size_t kMaxArgs = 32u;
// PED::_CREATE_PED_OUTFIT rejects |x| or |y| at or beyond this bound.
constexpr float kSpawnCoordLimit = 32768.0f;

float pos_x(uint64_t lo) noexcept
{
    return std::bit_cast<float>(static_cast<uint32_t>(lo));
}

float pos_y(uint64_t lo) noexcept
{
    return std::bit_cast<float>(static_cast<uint32_t>(lo >> 32u));
}

float pos_z(uint64_t hi) noexcept
{
    return std::bit_cast<float>(static_cast<uint32_t>(hi));
}

struct HandlerCall {
    GameNativeHandler handler = nullptr;
    GameNativeCallCtx ctx{};
};

void call_handler_thunk(void* user)
{
    auto& call = *static_cast<HandlerCall*>(user);
    call.handler(&call.ctx);
}

// The create call returns an async task object. Keep a bounded set of strong
// handles alive for the life of the process: a spawn is rare, and an early
// unpin is worse than a leaked handle (the collector must not free the task
// while the game's spawn still uses it). The title's own menu keeps one holder
// per task and unpins on completion; we never do, which is bounded by the
// number of spawns.
constexpr std::size_t kPinHolders = 32u;
std::array<std::array<uint64_t, 4>, kPinHolders> g_pin_holders{};
std::atomic<std::size_t> g_pin_next{0u};

struct PinCall {
    void (*fn)(void*, void*) = nullptr;
    void* holder = nullptr;
    void* task = nullptr;
};

void pin_thunk(void* user)
{
    auto& call = *static_cast<PinCall*>(user);
    call.fn(call.holder, call.task);
}

bool pin_task_guarded(const PedSpawnNative& native, const char* step, void* task) noexcept
{
    if (!native.pin_task || !task)
        return true;
    const std::size_t slot = g_pin_next.fetch_add(1u, std::memory_order_relaxed) % kPinHolders;
    auto& holder = g_pin_holders[slot];
    std::memset(holder.data(), 0, sizeof(holder));
    PinCall call{native.pin_task, holder.data(), task};
    const FaultReport report = invoke_guarded(pin_thunk, &call);
    if (report.faulted) {
        if (native.on_fault)
            native.on_fault(step, reinterpret_cast<const void*>(native.pin_task), report);
        return false;
    }
    return true;
}

bool call_handler(const PedSpawnNative& native, const char* step, void* handler,
                  uint64_t* args, uint32_t count, uint64_t* result) noexcept
{
    if (!handler || count > kMaxArgs || (count > 0u && !args))
        return false;
    alignas(32) uint64_t arg_cells[kMaxArgs]{};
    alignas(32) uint64_t result_cells[16]{};
    for (uint32_t i = 0u; i < count && i < kMaxArgs; ++i)
        arg_cells[i] = args[i];

    HandlerCall call{
        reinterpret_cast<GameNativeHandler>(handler),
        GameNativeCallCtx{arg_cells, result_cells, static_cast<int32_t>(count), 0},
    };
    const FaultReport report = invoke_guarded(call_handler_thunk, &call);
    if (report.faulted) {
        if (native.on_fault)
            native.on_fault(step, handler, report);
        return false;
    }
    if (result)
        *result = result_cells[0];
    return true;
}

} // namespace

vise_status_t ped_spawn_native(void* user, NativeCallContext& ctx) noexcept
{
    auto* const native_ptr = static_cast<PedSpawnNative*>(user);
    if (!native_ptr)
        return VISE_ERR_INTERNAL;
    auto& native = *native_ptr;
    if (native.disabled.load(std::memory_order_acquire))
        return VISE_ERR_UNAVAILABLE;
    if (!native.thread_ready || !native.thread_ready())
        return VISE_ERR_UNAVAILABLE;
    const bool use_variant_path =
        (native.natives != nullptr && native.find_ped_task_token != nullptr);
    if (!native.game.request_model || (!use_variant_path && !native.game.create_ped))
        return VISE_ERR_INTERNAL;
    if (ctx.arg_count < ped_spawn_native_args)
        return VISE_ERR_INVALID_ARG;

    const uint64_t model = ctx.arg_u64(0);
    const uint64_t pos_lo = ctx.arg_u64(1);
    const uint64_t pos_hi = ctx.arg_u64(2);
    const float heading = ctx.arg_f32(3);
    const float x = pos_x(pos_lo);
    const float y = pos_y(pos_lo);
    const float z = pos_z(pos_hi);
    if (model == 0u || !std::isfinite(x) || !std::isfinite(y) ||
        !std::isfinite(z) || !std::isfinite(heading)) {
        return VISE_ERR_INVALID_ARG;
    }
    // The game's validator refuses these coordinates, so report the refusal
    // without submitting a call the game would ignore.
    if (std::fabs(x) >= kSpawnCoordLimit || std::fabs(y) >= kSpawnCoordLimit) {
        ctx.set_return_i32(0);
        return VISE_OK;
    }

    // Ask streaming to bring the model in. A model that is not ready yet can
    // still be spawned; the game finishes the request on its own.
    uint64_t request_args[1]{model};
    if (!call_handler(native, "request_model", native.game.request_model,
                      request_args, 1u, nullptr)) {
        native.disabled.store(true, std::memory_order_release);
        return VISE_ERR_INTERNAL;
    }

    // Production path: go through the game's native dispatcher with the variant
    // native and the current script program's ped task token. The direct
    // handler below is kept for the offline tests; it returns a small task
    // handle, not the pinned task object the variant returns.
    if (native.natives && native.find_ped_task_token) {
        const uint32_t token = native.find_ped_task_token();
        if (token == 0u) {
            // No task token means the dispatcher cannot bind the spawn; refuse
            // it instead of submitting a call that corrupts the script heap.
            ctx.set_return_i32(0);
            return VISE_OK;
        }
        NativeCallContext inner{};
        inner.push_u64(model);
        inner.push_u64(pos_lo);
        inner.push_u64(pos_hi);
        inner.push_f32(heading);
        inner.push_u64(1u);
        inner.push_u64(0u);
        inner.push_u64(1u);
        inner.push_u64(0u);
        inner.push_u64(0u);
        inner.push_u64(static_cast<uint64_t>(static_cast<uint32_t>(-15793149)));
        inner.push_u64(1u);
        inner.push_u64(0u);
        inner.push_u64(0u);
        inner.push_u64(static_cast<uint64_t>(token));
        const vise_status_t status =
            native.natives->invoke(kCreatePedOutfitVariantHash, inner);
        if (status != VISE_OK) {
            ctx.set_return_i32(0);
            return VISE_OK;
        }
        const uint64_t task = inner.return_count != 0u ? inner.returns[0] : 0u;
        if (task >= 0x10000u &&
            !pin_task_guarded(native, "pin_task",
                              reinterpret_cast<void*>(static_cast<uintptr_t>(task)))) {
            native.disabled.store(true, std::memory_order_release);
            return VISE_ERR_INTERNAL;
        }
        ctx.set_return_i32(task != 0u ? 1 : 0);
        return VISE_OK;
    }

    // PED::_CREATE_PED_OUTFIT (13 cells), the same call vise-menu's async
    // spawner makes. The padded cell and the zero resource id are required.
    uint64_t create_args[13]{};
    create_args[0] = model;
    create_args[1] = pos_lo;
    create_args[2] = pos_hi;
    create_args[3] = static_cast<uint64_t>(
        std::bit_cast<uint32_t>(heading));
    create_args[4] = 0u; // bRegisterAsNetworkObject
    create_args[5] = 0u; // bScriptHostPed
    create_args[6] = 0u; // unread padding
    create_args[7] = 0u; // outfit spec, low
    create_args[8] = 0u; // outfit spec, high
    create_args[9] = 1u; // apply ground height offset
    create_args[10] = 0u; // optional meta tags
    create_args[11] = 0u; // callback handle
    create_args[12] = 0u; // script resource id: 0, never -1

    uint64_t task = 0u;
    if (!call_handler(native, "create_ped", native.game.create_ped,
                      create_args, 13u, &task)) {
        native.disabled.store(true, std::memory_order_release);
        return VISE_ERR_INTERNAL;
    }
    // The task object must stay reachable until the game finishes the spawn;
    // dropping it was the crash (the collector freed it under the async
    // spawn). Pin it like the title's own menu does.
    if (task != 0u && !pin_task_guarded(native, "pin_task",
                                        reinterpret_cast<void*>(static_cast<uintptr_t>(task)))) {
        native.disabled.store(true, std::memory_order_release);
        return VISE_ERR_INTERNAL;
    }

    // _CREATE_PED_OUTFIT returns its u64 async task handle; zero means no
    // request was queued, which the header reports as 0.
    ctx.set_return_i32(task != 0u ? 1 : 0);
    return VISE_OK;
}

} // namespace vise::core
