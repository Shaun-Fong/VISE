// VISE::_CREATE_VEHICLE driven with a fake game function: the request the game
// sees (model, position, heading and the fixed fields), the three results
// (taken, queue busy, refused), argument and thread checks, the native turning
// itself off after a fault, and the hook read from code pattern results.

#include <vise/vehicle_create.hpp>

#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>

namespace {

using namespace vise::core;

#define CHECK(...)                                                                \
    do {                                                                          \
        if (!(__VA_ARGS__)) {                                                     \
            std::fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #__VA_ARGS__); \
            return false;                                                         \
        }                                                                         \
    } while (false)

struct Fake {
    int calls = 0;
    VehicleCreateRequest seen{};
    bool request_aligned = false;
    bool callbacks_empty = false;
    bool status_zeroed_first = false;
    uint32_t answer_id = 7u;
    int32_t answer_status = vehicle_create_status_taken;
    bool thread_ok = true;
    bool fault = false;
    int faults = 0;
};

Fake g_fake;

uint32_t fake_submit(VehicleCreateRequest* request, const void* callbacks, int32_t* status)
{
    ++g_fake.calls;
    g_fake.request_aligned = (reinterpret_cast<uintptr_t>(request) % 16u) == 0u;
    std::memcpy(&g_fake.seen, request, sizeof(g_fake.seen));
    g_fake.callbacks_empty = false;
    if (callbacks) {
        const auto* b = static_cast<const unsigned char*>(callbacks);
        g_fake.callbacks_empty = true;
        for (std::size_t i = 0; i < vehicle_create_callback_bytes; ++i) {
            if (b[i] != 0u)
                g_fake.callbacks_empty = false;
        }
    }
    g_fake.status_zeroed_first = status && *status == 0;
    if (g_fake.fault) {
#if defined(_WIN32) && defined(_MSC_VER)
        // Only test_fault_disables sets this, under the same guard.
        volatile int* null_ptr = nullptr;
        *null_ptr = 1;
#endif
    }
    if (status)
        *status = g_fake.answer_status;
    return g_fake.answer_id;
}

bool fake_thread_ready() noexcept
{
    return g_fake.thread_ok;
}

void fake_on_fault(const void*, const FaultReport&) noexcept
{
    ++g_fake.faults;
}

void reset_fake()
{
    g_fake = Fake{};
}

void make_native(VehicleCreateNative& native)
{
    native.game.submit = fake_submit;
    native.thread_ready = fake_thread_ready;
    native.on_fault = fake_on_fault;
}

// The cells the Luau signature "u64,v3,f32->i32" makes: the model, the
// position as two cells (x | y << 32, z), the heading.
void push_call(NativeCallContext& ctx, uint64_t model, float x, float y, float z, float heading)
{
    ctx.push_u64(model);
    ctx.push_u64(static_cast<uint64_t>(std::bit_cast<uint32_t>(x)) |
                 (static_cast<uint64_t>(std::bit_cast<uint32_t>(y)) << 32u));
    ctx.push_u64(static_cast<uint64_t>(std::bit_cast<uint32_t>(z)));
    ctx.push_f32(heading);
}

constexpr uint64_t kModel = 0xBF0A70C52349C98Full;

bool test_submits_the_request()
{
    reset_fake();
    VehicleCreateNative native;
    make_native(native);
    NativeCallContext ctx;
    push_call(ctx, kModel, -2644.5f, -3518.25f, 12.0f, 1.5f);
    CHECK(vehicle_create_native(&native, ctx) == VISE_OK);
    CHECK(g_fake.calls == 1);
    CHECK(g_fake.request_aligned);
    CHECK(g_fake.callbacks_empty);
    CHECK(g_fake.status_zeroed_first);
    const VehicleCreateRequest& r = g_fake.seen;
    CHECK(r.model == kModel);
    CHECK(r.random_type == 0u);
    CHECK(r.variation == nullptr);
    CHECK(r.region == -1);
    CHECK(r.position.x == -2644.5f && r.position.y == -3518.25f && r.position.z == 12.0f);
    CHECK(r.position.pad == 0.0f);
    CHECK(r.heading == 1.5f);
    CHECK(r.flags[0x3Au - 0x38u] == 1u && r.flags[0x45u - 0x38u] == 1u);
    int set_flags = 0;
    for (uint8_t f : r.flags)
        set_flags += f != 0u ? 1 : 0;
    CHECK(set_flags == 2);
    CHECK(r.placement_radius == 3.0f);
    CHECK(r.mod_capacity == 9u && r.mod_count == 0u);
    CHECK(r.source_index == -1);
    CHECK(ctx.return_u64() == 1u);
    return true;
}

bool test_busy_queue_returns_zero()
{
    reset_fake();
    VehicleCreateNative native;
    make_native(native);
    g_fake.answer_id = 0xFFFFFFFFu;
    g_fake.answer_status = vehicle_create_status_busy;
    NativeCallContext ctx;
    push_call(ctx, kModel, 1.0f, 2.0f, 3.0f, 0.0f);
    CHECK(vehicle_create_native(&native, ctx) == VISE_OK);
    CHECK(static_cast<int32_t>(static_cast<uint32_t>(ctx.return_u64())) == 0);
    CHECK(!native.disabled.load());
    return true;
}

bool test_refused_returns_minus_one()
{
    reset_fake();
    VehicleCreateNative native;
    make_native(native);
    // Not a vehicle model, not loaded, or out of the world: no status 5.
    g_fake.answer_id = 0xFFFFFFFFu;
    g_fake.answer_status = 0;
    NativeCallContext ctx;
    push_call(ctx, kModel, 1.0f, 2.0f, 3.0f, 0.0f);
    CHECK(vehicle_create_native(&native, ctx) == VISE_OK);
    CHECK(static_cast<int32_t>(static_cast<uint32_t>(ctx.return_u64())) == -1);

    // Status 5 without a request id is not taken either.
    reset_fake();
    g_fake.answer_id = 0xFFFFFFFFu;
    NativeCallContext again;
    push_call(again, kModel, 1.0f, 2.0f, 3.0f, 0.0f);
    CHECK(vehicle_create_native(&native, again) == VISE_OK);
    CHECK(static_cast<int32_t>(static_cast<uint32_t>(again.return_u64())) == -1);
    CHECK(!native.disabled.load());
    return true;
}

bool test_bad_arguments_touch_nothing()
{
    reset_fake();
    VehicleCreateNative native;
    make_native(native);
    NativeCallContext none;
    CHECK(vehicle_create_native(&native, none) == VISE_ERR_INVALID_ARG);
    NativeCallContext three;
    three.push_u64(kModel);
    three.push_u64(0u);
    three.push_u64(0u);
    CHECK(vehicle_create_native(&native, three) == VISE_ERR_INVALID_ARG);
    NativeCallContext no_model;
    push_call(no_model, 0u, 1.0f, 2.0f, 3.0f, 0.0f);
    CHECK(vehicle_create_native(&native, no_model) == VISE_ERR_INVALID_ARG);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    NativeCallContext bad_pos;
    push_call(bad_pos, kModel, 1.0f, nan, 3.0f, 0.0f);
    CHECK(vehicle_create_native(&native, bad_pos) == VISE_ERR_INVALID_ARG);
    NativeCallContext bad_heading;
    push_call(bad_heading, kModel, 1.0f, 2.0f, 3.0f, inf);
    CHECK(vehicle_create_native(&native, bad_heading) == VISE_ERR_INVALID_ARG);
    CHECK(g_fake.calls == 0);
    return true;
}

bool test_wrong_thread()
{
    reset_fake();
    VehicleCreateNative native;
    make_native(native);
    g_fake.thread_ok = false;
    NativeCallContext ctx;
    push_call(ctx, kModel, 1.0f, 2.0f, 3.0f, 0.0f);
    CHECK(vehicle_create_native(&native, ctx) == VISE_ERR_UNAVAILABLE);
    CHECK(g_fake.calls == 0);
    CHECK(!native.disabled.load());
    return true;
}

bool test_not_set_up()
{
    reset_fake();
    VehicleCreateNative native; // no game function
    native.thread_ready = fake_thread_ready;
    NativeCallContext ctx;
    push_call(ctx, kModel, 1.0f, 2.0f, 3.0f, 0.0f);
    CHECK(vehicle_create_native(&native, ctx) == VISE_ERR_INTERNAL);
    CHECK(vehicle_create_native(nullptr, ctx) == VISE_ERR_INTERNAL);
    CHECK(g_fake.calls == 0);
    return true;
}

bool test_fault_disables()
{
#if defined(_WIN32) && defined(_MSC_VER)
    reset_fake();
    VehicleCreateNative native;
    make_native(native);
    g_fake.fault = true;
    NativeCallContext ctx;
    push_call(ctx, kModel, 1.0f, 2.0f, 3.0f, 0.0f);
    CHECK(vehicle_create_native(&native, ctx) == VISE_ERR_INTERNAL);
    CHECK(g_fake.faults == 1);
    CHECK(native.disabled.load());

    reset_fake();
    NativeCallContext again;
    push_call(again, kModel, 1.0f, 2.0f, 3.0f, 0.0f);
    CHECK(vehicle_create_native(&native, again) == VISE_ERR_UNAVAILABLE);
    CHECK(g_fake.calls == 0);
#endif
    return true;
}

bool test_resolve()
{
    VehicleCreateHook hook{};
    hook.submit = 0x400;

    VehicleCreateGame game{};
    CHECK(resolve_vehicle_create(hook, 0x140000000ull, 0x1000u, game));
    CHECK(reinterpret_cast<uintptr_t>(game.submit) == uintptr_t{0x140000400ull});

    VehicleCreateGame untouched{};
    CHECK(!resolve_vehicle_create(hook, 0x140000000ull, 0x400u, untouched)); // outside
    CHECK(untouched.submit == nullptr);
    hook.submit = 0u;
    CHECK(!resolve_vehicle_create(hook, 0x140000000ull, 0x1000u, untouched));
    CHECK(untouched.submit == nullptr);

    // Reject null image_base and 64-bit address wraparound.
    hook.submit = 0x400u;
    CHECK(!resolve_vehicle_create(hook, 0ull, 0x1000u, untouched));
    CHECK(untouched.submit == nullptr);
    CHECK(!resolve_vehicle_create(
        hook, std::numeric_limits<uint64_t>::max() - 0x100ull, 0x1000u, untouched));
    CHECK(untouched.submit == nullptr);
    return true;
}

bool test_from_located()
{
    LocatorResult located{};
    located.ok = true;
    located.found.push_back({"submit", 0x4ABE250u});
    VehicleCreateHook hook{};
    CHECK(vehicle_create_from_located(located, hook));
    CHECK(hook.submit == 0x4ABE250u);

    LocatorResult other{};
    other.ok = true;
    other.found.push_back({"something_else", 0x100u});
    VehicleCreateHook untouched{};
    CHECK(!vehicle_create_from_located(other, untouched));
    LocatorResult failed{};
    CHECK(!vehicle_create_from_located(failed, untouched));
    CHECK(untouched.submit == 0u);
    return true;
}

} // namespace

int main()
{
    struct Test {
        const char* name;
        bool (*fn)();
    };
    const Test tests[] = {
        {"submits_the_request", test_submits_the_request},
        {"busy_queue_returns_zero", test_busy_queue_returns_zero},
        {"refused_returns_minus_one", test_refused_returns_minus_one},
        {"bad_arguments_touch_nothing", test_bad_arguments_touch_nothing},
        {"wrong_thread", test_wrong_thread},
        {"not_set_up", test_not_set_up},
        {"fault_disables", test_fault_disables},
        {"resolve", test_resolve},
        {"from_located", test_from_located},
    };
    int failed = 0;
    for (const auto& test : tests) {
        const bool ok = test.fn();
        std::printf("%s: %s\n", test.name, ok ? "ok" : "FAILED");
        if (!ok)
            ++failed;
    }
    return failed == 0 ? 0 : 1;
}
