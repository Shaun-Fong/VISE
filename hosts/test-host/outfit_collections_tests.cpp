// VISE::_LOAD_OUTFIT_COLLECTION driven with a fake game function: what the
// game sees (collection, owner, two empty 32-byte callbacks), the result passed
// back, argument and thread checks, the native turning itself off after a
// fault, and the hook read from code pattern results.

#include <vise/outfit_collections.hpp>

#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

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
    uint32_t collection = 0u;
    uint8_t owner = 0u;
    bool callbacks_empty = false;
    bool callbacks_distinct = false;
    bool answer = true;
    bool thread_ok = true;
    bool fault = false;
    int faults = 0;
};

Fake g_fake;

bool all_zero(const void* bytes)
{
    if (!bytes)
        return false;
    const auto* b = static_cast<const unsigned char*>(bytes);
    for (int i = 0; i < 32; ++i) {
        if (b[i] != 0u)
            return false;
    }
    return true;
}

bool fake_request(uint32_t collection, uint8_t owner, const void* on_loaded, const void* on_failed)
{
    ++g_fake.calls;
    g_fake.collection = collection;
    g_fake.owner = owner;
    g_fake.callbacks_empty = all_zero(on_loaded) && all_zero(on_failed);
    g_fake.callbacks_distinct = on_loaded != on_failed;
    if (g_fake.fault) {
#if defined(_WIN32) && defined(_MSC_VER)
        // Only test_fault_disables sets this, under the same guard.
        volatile int* null_ptr = nullptr;
        *null_ptr = 1;
#endif
    }
    return g_fake.answer;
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

void make_native(OutfitCollectionsNative& native)
{
    native.game.request = fake_request;
    native.thread_ready = fake_thread_ready;
    native.on_fault = fake_on_fault;
}

void push_call(NativeCallContext& ctx, int32_t collection)
{
    ctx.push_i32(collection);
}

bool test_loads_the_collection()
{
    reset_fake();
    OutfitCollectionsNative native;
    make_native(native);
    NativeCallContext ctx;
    push_call(ctx, 65563);
    CHECK(outfit_collection_load_native(&native, ctx) == VISE_OK);
    CHECK(g_fake.calls == 1);
    CHECK(g_fake.collection == 65563u);
    CHECK(g_fake.owner == outfit_collection_load_owner);
    CHECK(g_fake.callbacks_empty);
    CHECK(g_fake.callbacks_distinct);
    CHECK(ctx.return_u64() == 1u);
    return true;
}

bool test_refused_load_returns_false()
{
    reset_fake();
    OutfitCollectionsNative native;
    make_native(native);
    g_fake.answer = false; // not a live, filled collection
    NativeCallContext ctx;
    push_call(ctx, -1);
    CHECK(outfit_collection_load_native(&native, ctx) == VISE_OK);
    CHECK(g_fake.collection == 0xFFFFFFFFu);
    CHECK(ctx.return_u64() == 0u);
    CHECK(!native.disabled.load());
    return true;
}

bool test_bad_arguments_touch_nothing()
{
    reset_fake();
    OutfitCollectionsNative native;
    make_native(native);
    NativeCallContext none;
    CHECK(outfit_collection_load_native(&native, none) == VISE_ERR_INVALID_ARG);
    NativeCallContext two;
    push_call(two, 1);
    push_call(two, 2);
    CHECK(outfit_collection_load_native(&native, two) == VISE_ERR_INVALID_ARG);
    CHECK(g_fake.calls == 0);
    return true;
}

bool test_wrong_thread()
{
    reset_fake();
    OutfitCollectionsNative native;
    make_native(native);
    g_fake.thread_ok = false;
    NativeCallContext ctx;
    push_call(ctx, 1);
    CHECK(outfit_collection_load_native(&native, ctx) == VISE_ERR_UNAVAILABLE);
    CHECK(g_fake.calls == 0);
    CHECK(!native.disabled.load());
    return true;
}

bool test_not_set_up()
{
    reset_fake();
    OutfitCollectionsNative native; // no game function
    native.thread_ready = fake_thread_ready;
    NativeCallContext ctx;
    push_call(ctx, 1);
    CHECK(outfit_collection_load_native(&native, ctx) == VISE_ERR_INTERNAL);
    CHECK(outfit_collection_load_native(nullptr, ctx) == VISE_ERR_INTERNAL);
    CHECK(g_fake.calls == 0);
    return true;
}

bool test_fault_disables()
{
#if defined(_WIN32) && defined(_MSC_VER)
    reset_fake();
    OutfitCollectionsNative native;
    make_native(native);
    g_fake.fault = true;
    NativeCallContext ctx;
    push_call(ctx, 1);
    CHECK(outfit_collection_load_native(&native, ctx) == VISE_ERR_INTERNAL);
    CHECK(g_fake.faults == 1);
    CHECK(native.disabled.load());

    reset_fake();
    NativeCallContext again;
    push_call(again, 1);
    CHECK(outfit_collection_load_native(&native, again) == VISE_ERR_UNAVAILABLE);
    CHECK(g_fake.calls == 0);
#endif
    return true;
}

// A core restart inside the same game builds a new state; the latch it is
// given keeps the native off after a fault, and a fresh latch starts it on.
bool test_fault_latch_outlives_the_state()
{
#if defined(_WIN32) && defined(_MSC_VER)
    reset_fake();
    std::atomic<bool> latch{false};
    {
        OutfitCollectionsNative first;
        make_native(first);
        first.fault_latch = &latch;
        g_fake.fault = true;
        NativeCallContext ctx;
        push_call(ctx, 1);
        CHECK(outfit_collection_load_native(&first, ctx) == VISE_ERR_INTERNAL);
        CHECK(latch.load());
    }

    reset_fake();
    OutfitCollectionsNative restarted;
    make_native(restarted);
    restarted.fault_latch = &latch;
    NativeCallContext again;
    push_call(again, 1);
    CHECK(outfit_collection_load_native(&restarted, again) == VISE_ERR_UNAVAILABLE);
    CHECK(g_fake.calls == 0);

    reset_fake();
    std::atomic<bool> fresh{false};
    OutfitCollectionsNative first_boot;
    make_native(first_boot);
    first_boot.fault_latch = &fresh;
    NativeCallContext ok;
    push_call(ok, 1);
    CHECK(outfit_collection_load_native(&first_boot, ok) == VISE_OK);
    CHECK(g_fake.calls == 1);
#endif
    return true;
}

bool test_resolve()
{
    OutfitCollectionsHook hook{};
    hook.request = 0x400;

    OutfitCollectionsGame game{};
    CHECK(resolve_outfit_collections(hook, 0x140000000ull, 0x1000u, game));
    CHECK(reinterpret_cast<uintptr_t>(game.request) == uintptr_t{0x140000400ull});

    OutfitCollectionsGame untouched{};
    CHECK(!resolve_outfit_collections(hook, 0x140000000ull, 0x400u, untouched)); // outside
    CHECK(untouched.request == nullptr);
    hook.request = 0u;
    CHECK(!resolve_outfit_collections(hook, 0x140000000ull, 0x1000u, untouched));
    CHECK(untouched.request == nullptr);

    // Reject null image_base and 64-bit address wraparound.
    hook.request = 0x400u;
    CHECK(!resolve_outfit_collections(hook, 0ull, 0x1000u, untouched));
    CHECK(untouched.request == nullptr);
    CHECK(!resolve_outfit_collections(
        hook, std::numeric_limits<uint64_t>::max() - 0x100ull, 0x1000u, untouched));
    CHECK(untouched.request == nullptr);
    return true;
}

bool test_from_located()
{
    LocatorResult located{};
    located.ok = true;
    located.found.push_back({"request", 0x27993D0u});
    OutfitCollectionsHook hook{};
    CHECK(outfit_collections_from_located(located, hook));
    CHECK(hook.request == 0x27993D0u);

    LocatorResult other{};
    other.ok = true;
    other.found.push_back({"something_else", 0x100u});
    OutfitCollectionsHook untouched{};
    CHECK(!outfit_collections_from_located(other, untouched));
    LocatorResult failed{};
    CHECK(!outfit_collections_from_located(failed, untouched));
    CHECK(untouched.request == 0u);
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
        {"loads_the_collection", test_loads_the_collection},
        {"refused_load_returns_false", test_refused_load_returns_false},
        {"bad_arguments_touch_nothing", test_bad_arguments_touch_nothing},
        {"wrong_thread", test_wrong_thread},
        {"not_set_up", test_not_set_up},
        {"fault_disables", test_fault_disables},
        {"fault_latch_outlives_the_state", test_fault_latch_outlives_the_state},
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
