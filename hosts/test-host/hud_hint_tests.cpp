// VISE::_SHOW_HINT driven with fake game functions: the order of the game
// calls, the message they see, the lock always given back, argument checks,
// and the native turning itself off after a fault.

#include <vise/hud_hint.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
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
    std::vector<std::string> calls;
    int lock_depth = 0;
    std::array<uint8_t, 0x100> message{};
    uint8_t manager_object = 0;
    uint8_t lock_object = 0;
    uint8_t vtable_object = 0;
    uint8_t vtable2_object = 0;
    bool no_manager = false;
    bool fault_in_post = false;
    bool thread_ok = true;
    uint32_t post_result = 0x1234u;
    std::vector<std::size_t> part_offsets;
    std::string title;
    std::string body;
    bool title_set = false;
    // The message as post saw it.
    std::array<uint8_t, 0x100> posted{};
    void* posted_manager = nullptr;
    uint32_t posted_type = 0u;
    std::vector<std::string> faults;
};

Fake g_fake;

std::size_t offset_in_message(const void* p)
{
    return static_cast<std::size_t>(static_cast<const uint8_t*>(p) - g_fake.message.data());
}

void fake_lock(void* lock)
{
    g_fake.calls.push_back(lock == &g_fake.lock_object ? "lock" : "lock?");
    ++g_fake.lock_depth;
}

void fake_unlock(void* lock)
{
    g_fake.calls.push_back(lock == &g_fake.lock_object ? "unlock" : "unlock?");
    --g_fake.lock_depth;
}

void* fake_manager()
{
    g_fake.calls.push_back("manager");
    return g_fake.no_manager ? nullptr : &g_fake.manager_object;
}

void* fake_allocate(uint64_t size)
{
    g_fake.calls.push_back("allocate " + std::to_string(size));
    g_fake.message.fill(0xCC);
    return g_fake.message.data();
}

void* fake_base_init(void* message, uint32_t type, void* source_ref, void* source)
{
    g_fake.calls.push_back("base_init");
    // As the game: reads *source_ref, and with no source leaves its fields 0.
    void* const ref_value = *static_cast<void**>(source_ref);
    (void)ref_value;
    auto* m = static_cast<uint8_t*>(message);
    std::memset(m, 0, 0x58);
    std::memcpy(m + 0x48, &type, sizeof(type));
    m[0x52] = 1;
    if (source != nullptr)
        g_fake.calls.push_back("base_init had a source");
    return message;
}

void* fake_part_init(void* part)
{
    g_fake.part_offsets.push_back(offset_in_message(part));
    std::memset(part, 0, 0x10);
    return part;
}

void fake_set_string(void* field, const char* text)
{
    const std::size_t offset = offset_in_message(field);
    g_fake.calls.push_back("set_string " + std::to_string(offset));
    if (offset == 0x60u) {
        g_fake.title = text;
        g_fake.title_set = true;
    } else if (offset == 0x70u) {
        g_fake.body = text;
    }
    // The game stores its own copy; any non-zero pointer will do here.
    const uint64_t copy = 0xC0FFEEu;
    std::memcpy(field, &copy, sizeof(copy));
}

uint32_t fake_post(void* manager, uint32_t type, void* message)
{
    g_fake.calls.push_back("post");
    g_fake.posted_manager = manager;
    g_fake.posted_type = type;
    std::memcpy(g_fake.posted.data(), message, g_fake.posted.size());
    if (g_fake.fault_in_post) {
#if defined(_WIN32) && defined(_MSC_VER)
        // Only test_fault_unlocks_and_disables sets this, under the same guard.
        volatile int* null_ptr = nullptr;
        *null_ptr = 1;
#endif
    }
    return g_fake.post_result;
}

bool fake_thread_ready() noexcept
{
    return g_fake.thread_ok;
}

void fake_on_fault(const char* step, const void*, const FaultReport&) noexcept
{
    g_fake.faults.emplace_back(step);
}

void reset_fake()
{
    g_fake = Fake{};
}

void make_native(HudHintNative& native)
{
    native.game.native_lock = &g_fake.lock_object;
    native.game.lock = fake_lock;
    native.game.unlock = fake_unlock;
    native.game.message_manager = fake_manager;
    native.game.allocate = fake_allocate;
    native.game.base_init = fake_base_init;
    native.game.part_init = fake_part_init;
    native.game.set_string = fake_set_string;
    native.game.post = fake_post;
    native.game.vtable = &g_fake.vtable_object;
    native.game.vtable2 = &g_fake.vtable2_object;
    native.thread_ready = fake_thread_ready;
    native.on_fault = fake_on_fault;
}

void push_call(NativeCallContext& ctx, const char* title, const char* body, float seconds,
               uint32_t f34 = 0u, uint32_t f38 = 0u, uint32_t f3c = 0u, uint32_t f40 = 0u)
{
    ctx.push_ptr(title);
    ctx.push_ptr(body);
    ctx.push_f32(seconds);
    ctx.push_u64(f34);
    ctx.push_u64(f38);
    ctx.push_u64(f3c);
    ctx.push_u64(f40);
}

template <typename T>
T read_at(const std::array<uint8_t, 0x100>& bytes, std::size_t offset)
{
    T value{};
    std::memcpy(&value, bytes.data() + offset, sizeof(value));
    return value;
}

bool test_posts_the_message()
{
    reset_fake();
    HudHintNative native;
    make_native(native);

    NativeCallContext ctx;
    push_call(ctx, "Hint", "Press the button to continue.", 6.0f, 1u, 2u, 3u, 4u);
    CHECK(hud_hint_native(&native, ctx) == VISE_OK);
    CHECK(ctx.return_i32(0) == 0x1234);

    const std::vector<std::string> expected = {
        "lock", "manager", "allocate 248", "base_init", "set_string 96", "set_string 112",
        "post", "unlock",
    };
    CHECK(g_fake.calls == expected);
    CHECK(g_fake.lock_depth == 0);
    CHECK(g_fake.title == "Hint");
    CHECK(g_fake.body == "Press the button to continue.");

    const std::vector<std::size_t> parts = {0x78, 0x88, 0x98, 0xA8, 0xB8, 0xC8, 0xD8, 0xE8};
    CHECK(g_fake.part_offsets == parts);

    CHECK(g_fake.posted_manager == &g_fake.manager_object);
    CHECK(g_fake.posted_type == 7u);
    const auto& m = g_fake.posted;
    CHECK(read_at<const void*>(m, 0x00) == &g_fake.vtable_object);
    CHECK(read_at<const void*>(m, 0x10) == &g_fake.vtable2_object);
    CHECK(read_at<uint32_t>(m, 0x34) == 1u);
    CHECK(read_at<uint32_t>(m, 0x38) == 2u);
    CHECK(read_at<uint32_t>(m, 0x3C) == 3u);
    CHECK(read_at<uint32_t>(m, 0x40) == 4u);
    CHECK(read_at<uint32_t>(m, 0x48) == 7u);
    CHECK(read_at<float>(m, 0x4C) == 6.0f);
    CHECK(m[0x52] == 1u); // base_init's own field is kept
    CHECK(read_at<uint32_t>(m, 0x58) == 0u); // no title label
    CHECK(read_at<uint64_t>(m, 0x60) == 0xC0FFEEu);
    CHECK(read_at<uint32_t>(m, 0x68) == 0u); // no body label
    CHECK(read_at<uint64_t>(m, 0x70) == 0xC0FFEEu);
    for (std::size_t offset = 0x78; offset < 0xF8; offset += 0x10)
        CHECK(read_at<uint64_t>(m, offset) == 0u);
    CHECK(g_fake.faults.empty());
    return true;
}

bool test_empty_title_is_left_unset()
{
    reset_fake();
    HudHintNative native;
    make_native(native);
    NativeCallContext ctx;
    push_call(ctx, "", "Saved", 0.0f);
    CHECK(hud_hint_native(&native, ctx) == VISE_OK);
    CHECK(!g_fake.title_set);
    CHECK(g_fake.body == "Saved");
    CHECK(read_at<uint64_t>(g_fake.posted, 0x60) == 0u);
    CHECK(g_fake.lock_depth == 0);
    return true;
}

bool test_zero_seconds_stays_until_cleared()
{
    reset_fake();
    HudHintNative native;
    make_native(native);
    NativeCallContext ctx;
    push_call(ctx, "Hint", "Stays up.", 0.0f);
    CHECK(hud_hint_native(&native, ctx) == VISE_OK);
    // The game counts +0x4C down and drops a message at 0 before showing it,
    // so 0 asks for the long time the game gives a message its code takes down.
    CHECK(read_at<float>(g_fake.posted, 0x4C) == hud_hint_until_cleared_seconds);
    static_assert(hud_hint_until_cleared_seconds == 5000.0f);

    reset_fake();
    NativeCallContext longest;
    push_call(longest, "Hint", "Up for a minute.", hud_hint_max_seconds);
    CHECK(hud_hint_native(&native, longest) == VISE_OK);
    CHECK(read_at<float>(g_fake.posted, 0x4C) == hud_hint_max_seconds);
    return true;
}

bool test_turned_down_and_no_manager()
{
    reset_fake();
    HudHintNative native;
    make_native(native);
    g_fake.post_result = 0u;
    NativeCallContext ctx;
    push_call(ctx, "", "x", 1.0f);
    CHECK(hud_hint_native(&native, ctx) == VISE_OK);
    CHECK(ctx.return_i32(0) == 0);

    reset_fake();
    g_fake.no_manager = true;
    NativeCallContext ctx2;
    push_call(ctx2, "", "x", 1.0f);
    CHECK(hud_hint_native(&native, ctx2) == VISE_OK);
    CHECK(ctx2.return_i32(0) == 0);
    const std::vector<std::string> expected = {"lock", "manager", "unlock"};
    CHECK(g_fake.calls == expected); // nothing allocated
    CHECK(!native.disabled.load());
    return true;
}

bool test_bad_arguments_touch_nothing()
{
    reset_fake();
    HudHintNative native;
    make_native(native);

    const auto refused = [&](NativeCallContext& ctx) {
        return hud_hint_native(&native, ctx) == VISE_ERR_INVALID_ARG && g_fake.calls.empty();
    };

    NativeCallContext few;
    few.push_ptr("t");
    few.push_ptr("b");
    few.push_f32(1.0f);
    CHECK(refused(few));

    NativeCallContext empty_body;
    push_call(empty_body, "t", "", 1.0f);
    CHECK(refused(empty_body));

    NativeCallContext null_body;
    push_call(null_body, "t", nullptr, 1.0f);
    CHECK(refused(null_body));

    NativeCallContext null_title;
    push_call(null_title, nullptr, "b", 1.0f);
    CHECK(refused(null_title));

    NativeCallContext control_char;
    push_call(control_char, "t", "line\nbreak", 1.0f);
    CHECK(refused(control_char));

    NativeCallContext delete_char;
    push_call(delete_char, "t", "del\x7F", 1.0f);
    CHECK(refused(delete_char));

    const std::string longest(hud_hint_max_text, 'a');
    NativeCallContext longest_ok;
    push_call(longest_ok, "", longest.c_str(), 1.0f);
    CHECK(hud_hint_native(&native, longest_ok) == VISE_OK);
    CHECK(g_fake.body == longest);
    reset_fake();

    const std::string too_long(hud_hint_max_text + 1u, 'a');
    NativeCallContext long_body;
    push_call(long_body, "", too_long.c_str(), 1.0f);
    CHECK(refused(long_body));

    for (const float bad : {-1.0f, 61.0f, std::numeric_limits<float>::quiet_NaN(),
                            std::numeric_limits<float>::infinity()}) {
        NativeCallContext ctx;
        push_call(ctx, "t", "b", bad);
        CHECK(refused(ctx));
    }
    return true;
}

bool test_wrong_thread()
{
    reset_fake();
    HudHintNative native;
    make_native(native);
    g_fake.thread_ok = false;
    NativeCallContext ctx;
    push_call(ctx, "t", "b", 1.0f);
    CHECK(hud_hint_native(&native, ctx) == VISE_ERR_UNAVAILABLE);
    CHECK(g_fake.calls.empty());
    CHECK(!native.disabled.load());
    return true;
}

bool test_fault_unlocks_and_disables()
{
#if defined(_WIN32) && defined(_MSC_VER)
    reset_fake();
    HudHintNative native;
    make_native(native);
    g_fake.fault_in_post = true;
    NativeCallContext ctx;
    push_call(ctx, "t", "b", 1.0f);
    CHECK(hud_hint_native(&native, ctx) == VISE_ERR_INTERNAL);
    CHECK(g_fake.calls.back() == "unlock");
    CHECK(g_fake.lock_depth == 0);
    CHECK(g_fake.faults == std::vector<std::string>{"build"});
    CHECK(native.disabled.load());

    reset_fake();
    NativeCallContext again;
    push_call(again, "t", "b", 1.0f);
    CHECK(hud_hint_native(&native, again) == VISE_ERR_UNAVAILABLE);
    CHECK(g_fake.calls.empty());
#endif
    return true;
}

bool test_not_set_up()
{
    reset_fake();
    HudHintNative empty{};
    empty.thread_ready = fake_thread_ready;
    NativeCallContext ctx;
    push_call(ctx, "t", "b", 1.0f);
    CHECK(hud_hint_native(&empty, ctx) == VISE_ERR_INTERNAL);
    CHECK(hud_hint_native(nullptr, ctx) == VISE_ERR_INTERNAL);

    HudHintNative partial{};
    make_native(partial);
    partial.game.post = nullptr;
    CHECK(hud_hint_native(&partial, ctx) == VISE_ERR_INTERNAL);
    partial.game.post = fake_post;
    partial.game.native_lock = nullptr;
    CHECK(hud_hint_native(&partial, ctx) == VISE_ERR_INTERNAL);
    CHECK(g_fake.calls.empty());
    return true;
}

bool test_invalid_utf8_refused()
{
    reset_fake();
    HudHintNative native;
    make_native(native);
    const auto bad = [&](const char* title, const char* body) {
        g_fake.calls.clear();
        NativeCallContext ctx;
        push_call(ctx, title, body, 1.0f);
        return hud_hint_native(&native, ctx) == VISE_ERR_INVALID_ARG && g_fake.calls.empty();
    };
    CHECK(bad("\x80", "ok"));
    CHECK(bad("ok", "\xC0\xAF"));
    CHECK(bad("ok", "\xED\xA0\x80"));
    CHECK(bad("ok", "\xF4\x90\x80\x80"));
    CHECK(bad("ok", "\xC2\x9F"));
    CHECK(bad("ok", "trunc\xE2\x9C"));

    NativeCallContext ok;
    push_call(ok, "CAF\xC3\x89", "Go \xF0\x9F\x9A\x97", 1.0f);
    CHECK(hud_hint_native(&native, ok) == VISE_OK);
    CHECK(g_fake.title == "CAF\xC3\x89");
    CHECK(g_fake.body == "Go \xF0\x9F\x9A\x97");
    return true;
}

bool test_resolve()
{
    HudHintHook hook{};
    hook.native_lock = 0x100;
    hook.lock = 0x200;
    hook.unlock = 0x300;
    hook.message_manager = 0x400;
    hook.allocate = 0x500;
    hook.base_init = 0x600;
    hook.part_init = 0x700;
    hook.set_string = 0x800;
    hook.post = 0x900;
    hook.vtable = 0xA00;
    hook.vtable2 = 0xB00;

    HudHintGame game{};
    CHECK(resolve_hud_hint(hook, 0x140000000ull, 0x1000u, game));
    CHECK(game.native_lock == reinterpret_cast<void*>(uintptr_t{0x140000100ull}));
    CHECK(reinterpret_cast<uintptr_t>(game.post) == uintptr_t{0x140000900ull});
    CHECK(game.vtable2 == reinterpret_cast<const void*>(uintptr_t{0x140000B00ull}));

    HudHintGame untouched{};
    CHECK(!resolve_hud_hint(hook, 0x140000000ull, 0xB00u, untouched)); // vtable2 outside
    CHECK(untouched.post == nullptr);
    hook.vtable2 = 0u;
    CHECK(!resolve_hud_hint(hook, 0x140000000ull, 0x1000u, untouched));
    hook.vtable2 = 0xBu * 0x100u;
    CHECK(!resolve_hud_hint(hook, 0ull, 0x1000u, untouched));
    CHECK(!resolve_hud_hint(hook, 0x140000000ull, 0u, untouched));
    CHECK(!resolve_hud_hint(hook, ~uint64_t{0u} - 0x100u, 0x1000u, untouched));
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
        {"posts_the_message", test_posts_the_message},
        {"empty_title_is_left_unset", test_empty_title_is_left_unset},
        {"zero_seconds_stays_until_cleared", test_zero_seconds_stays_until_cleared},
        {"turned_down_and_no_manager", test_turned_down_and_no_manager},
        {"bad_arguments_touch_nothing", test_bad_arguments_touch_nothing},
        {"wrong_thread", test_wrong_thread},
        {"fault_unlocks_and_disables", test_fault_unlocks_and_disables},
        {"not_set_up", test_not_set_up},
        {"invalid_utf8_refused", test_invalid_utf8_refused},
        {"resolve", test_resolve},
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
