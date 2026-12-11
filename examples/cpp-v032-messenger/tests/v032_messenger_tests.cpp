#include "v032_messenger.hpp"

#include <vise.h>

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

extern "C" {
vise_status_t VISE_CALL vise_plugin_init(const vise_host_api_v1* host, vise_plugin_info_v1* info);
void VISE_CALL vise_plugin_shutdown(const vise_host_api_v1* host);
}

namespace {

int g_failures = 0;

void check_true(bool cond, const char* expr, int line)
{
    if (!cond) {
        std::fprintf(stderr, "FAIL [line %d]: %s\n", line, expr);
        ++g_failures;
    }
}

#define CHECK(expr) check_true((expr), #expr, __LINE__)

struct MockHostState {
    bool has_script_tick = true;
    bool has_natives = true;
    bool resolve_names = true;
    bool accept_text_message = true;
    bool accept_text_label = true;
    int32_t next_hint_id = 42;

    vise_tick_fn registered_tick = nullptr;
    void* registered_tick_user = nullptr;
    vise_handle_t tick_handle{7u, 1u};
    bool tick_registered = false;
    int unregister_tick_calls = 0;

    std::vector<std::string> logs;
    std::string last_hint_title;
    std::string last_hint_body;
    float last_hint_seconds = -1.0f;
    int clear_hint_calls = 0;
    int32_t last_cleared_hint_type = 0;
    int32_t last_cleared_hint_id = 0;

    uint32_t last_set_label = 0u;
    std::string last_set_words;
    std::vector<uint32_t> cleared_labels;
    std::vector<uint32_t> added_messages;
};

void VISE_CALL mock_log(void* ctx, vise_log_level_t /*level*/, vise_str_view_t msg)
{
    auto* state = static_cast<MockHostState*>(ctx);
    if (msg.data && msg.len > 0u)
        state->logs.emplace_back(msg.data, msg.len);
}

vise_status_t VISE_CALL mock_register_tick(void* ctx,
                                           vise_tick_fn fn,
                                           void* user,
                                           vise_handle_t* out_handle)
{
    auto* state = static_cast<MockHostState*>(ctx);
    if (!fn || !out_handle)
        return VISE_ERR_INVALID_ARG;
    state->registered_tick = fn;
    state->registered_tick_user = user;
    state->tick_registered = true;
    *out_handle = state->tick_handle;
    return VISE_OK;
}

vise_status_t VISE_CALL mock_unregister_tick(void* ctx, vise_handle_t handle)
{
    auto* state = static_cast<MockHostState*>(ctx);
    if (!state->tick_registered || handle.id != state->tick_handle.id)
        return VISE_ERR_NOT_FOUND;
    state->tick_registered = false;
    state->registered_tick = nullptr;
    ++state->unregister_tick_calls;
    return VISE_OK;
}

vise_status_t VISE_CALL mock_query_capability(void* ctx,
                                              vise_str_view_t name,
                                              int32_t* out_present)
{
    auto* state = static_cast<MockHostState*>(ctx);
    if (!out_present)
        return VISE_ERR_INVALID_ARG;
    const std::string_view sv = (name.data && name.len > 0u)
                                    ? std::string_view(name.data, name.len)
                                    : std::string_view{};
    if (sv == "script_tick")
        *out_present = state->has_script_tick ? 1 : 0;
    else if (sv == "natives")
        *out_present = state->has_natives ? 1 : 0;
    else
        *out_present = 0;
    return VISE_OK;
}

vise_status_t VISE_CALL mock_resolve_native_name(void* ctx,
                                                 vise_str_view_t name,
                                                 uint64_t* out_hash)
{
    auto* state = static_cast<MockHostState*>(ctx);
    if (!out_hash)
        return VISE_ERR_INVALID_ARG;
    if (!state->resolve_names)
        return VISE_ERR_NOT_FOUND;

    const std::string_view sv = (name.data && name.len > 0u)
                                    ? std::string_view(name.data, name.len)
                                    : std::string_view{};
    if (sv == vise::messenger::kNativeNameShowHint) {
        *out_hash = vise::messenger::kNativeHashShowHint;
        return VISE_OK;
    }
    if (sv == vise::messenger::kNativeNameSetTextLabel) {
        *out_hash = vise::messenger::kNativeHashSetTextLabel;
        return VISE_OK;
    }
    if (sv == vise::messenger::kNativeNameClearTextLabel) {
        *out_hash = vise::messenger::kNativeHashClearTextLabel;
        return VISE_OK;
    }
    if (sv == vise::messenger::kNativeNameAddTextMessage) {
        *out_hash = vise::messenger::kNativeHashAddTextMessage;
        return VISE_OK;
    }
    return VISE_ERR_NOT_FOUND;
}

vise_status_t VISE_CALL mock_invoke_native(void* ctx,
                                           uint64_t native_hash,
                                           vise_native_ctx_v1* call_ctx)
{
    auto* state = static_cast<MockHostState*>(ctx);
    if (!state->has_natives)
        return VISE_ERR_UNAVAILABLE;
    if (!call_ctx || call_ctx->size != sizeof(vise_native_ctx_v1))
        return VISE_ERR_INVALID_ARG;

    if (native_hash == vise::messenger::kNativeHashShowHint) {
        if (call_ctx->arg_count != 7u)
            return VISE_ERR_INVALID_ARG;
        const auto* title =
            reinterpret_cast<const char*>(static_cast<std::uintptr_t>(call_ctx->args[0]));
        const auto* body =
            reinterpret_cast<const char*>(static_cast<std::uintptr_t>(call_ctx->args[1]));
        if (!title || !body || body[0] == '\0')
            return VISE_ERR_INVALID_ARG;
        state->last_hint_title = title;
        state->last_hint_body = body;
        state->last_hint_seconds =
            std::bit_cast<float>(static_cast<uint32_t>(call_ctx->args[2]));
        call_ctx->return_count = 1u;
        call_ctx->returns[0] = static_cast<uint64_t>(static_cast<uint32_t>(state->next_hint_id++));
        return VISE_OK;
    }

    if (native_hash == vise::natives::HUD::_CLEAR_MESSAGE_REQUEST) {
        if (call_ctx->arg_count != 2u)
            return VISE_ERR_INVALID_ARG;
        ++state->clear_hint_calls;
        state->last_cleared_hint_type = static_cast<int32_t>(static_cast<uint32_t>(call_ctx->args[0]));
        state->last_cleared_hint_id = static_cast<int32_t>(static_cast<uint32_t>(call_ctx->args[1]));
        call_ctx->return_count = 0u;
        return VISE_OK;
    }

    if (native_hash == vise::messenger::kNativeHashSetTextLabel) {
        if (call_ctx->arg_count != 2u)
            return VISE_ERR_INVALID_ARG;
        const auto label = static_cast<uint32_t>(call_ctx->args[0]);
        const auto* words =
            reinterpret_cast<const char*>(static_cast<std::uintptr_t>(call_ctx->args[1]));
        if (!words || words[0] == '\0')
            return VISE_ERR_INVALID_ARG;
        state->last_set_label = label;
        state->last_set_words = words;
        call_ctx->return_count = 1u;
        call_ctx->returns[0] = state->accept_text_label ? 1u : 0u;
        return VISE_OK;
    }

    if (native_hash == vise::messenger::kNativeHashClearTextLabel) {
        if (call_ctx->arg_count != 1u)
            return VISE_ERR_INVALID_ARG;
        const auto label = static_cast<uint32_t>(call_ctx->args[0]);
        state->cleared_labels.push_back(label);
        call_ctx->return_count = 1u;
        call_ctx->returns[0] = 1u;
        return VISE_OK;
    }

    if (native_hash == vise::messenger::kNativeHashAddTextMessage) {
        if (call_ctx->arg_count != 1u)
            return VISE_ERR_INVALID_ARG;
        const auto message = static_cast<uint32_t>(call_ctx->args[0]);
        state->added_messages.push_back(message);
        call_ctx->return_count = 1u;
        call_ctx->returns[0] = state->accept_text_message ? 1u : 0u;
        return VISE_OK;
    }

    return VISE_ERR_NOT_FOUND;
}

vise_host_api_v1 make_mock_api(MockHostState& state)
{
    vise_host_api_v1 api{};
    api.size = sizeof(vise_host_api_v1);
    api.abi_major = VISE_ABI_MAJOR;
    api.abi_minor = VISE_ABI_MINOR;
    api.ctx = &state;
    api.log = &mock_log;
    api.register_tick = &mock_register_tick;
    api.unregister_tick = &mock_unregister_tick;
    api.query_capability = &mock_query_capability;
    api.register_ui = nullptr;
    api.unregister_ui = nullptr;
    api.invoke_native = &mock_invoke_native;
    api.invoke_interface = nullptr;
    api.resolve_native_name = &mock_resolve_native_name;
    return api;
}

void test_sanitization_and_clamping()
{
    using namespace vise::messenger;

    // Control characters replaced with spaces, NUL-terminated.
    std::array<char, 64> buf{};
    const std::size_t n = sanitize_text("Hello\nWorld\t!\x7F", buf.data(), buf.size());
    CHECK(n == 14u);
    CHECK(std::string_view(buf.data(), n) == "Hello World ! ");

    // UTF-8 boundary-safe truncation: 3-byte euro sign "\xE2\x82\xAC" at end of 4-byte cap (3 payload bytes).
    std::array<char, 4> utf8_buf{};
    const std::size_t utf8_len = sanitize_text("A\xE2\x82\xAC", utf8_buf.data(), utf8_buf.size());
    CHECK(utf8_len == 1u);
    CHECK(std::string_view(utf8_buf.data(), utf8_len) == "A");

    // 255-byte VISE core cap enforced even on larger output buffer.
    std::string oversized(300u, 'x');
    std::array<char, 320> big_buf{};
    const std::size_t capped = sanitize_text(oversized, big_buf.data(), big_buf.size());
    CHECK(capped == kMaxTextBytes);
    CHECK(big_buf[capped] == '\0');

    // Hint duration clamping.
    CHECK(clamp_hint_seconds(-5.0f) == 0.0f);
    CHECK(clamp_hint_seconds(std::numeric_limits<float>::quiet_NaN()) == 0.0f);
    CHECK(clamp_hint_seconds(std::numeric_limits<float>::infinity()) == 0.0f);
    CHECK(clamp_hint_seconds(4.5f) == 4.5f);
    CHECK(clamp_hint_seconds(120.0f) == kMaxHintSeconds);
}

void test_hint_and_phone_messenger_client()
{
    MockHostState state{};
    const vise_host_api_v1 api = make_mock_api(state);
    vise::messenger::MessengerClient client{vise::Host(&api)};

    CHECK(client.ready());

    // Empty body rejected without invoking native.
    CHECK(!client.show_hint("Title", "", 3.0f));
    CHECK(client.active_hint_id() == 0);

    // Valid hint displayed and tracked.
    CHECK(client.show_hint("Notice\nLine", "Body\tText", 99.0f));
    CHECK(client.active_hint_id() == 42);
    CHECK(state.last_hint_title == "Notice Line");
    CHECK(state.last_hint_body == "Body Text");
    CHECK(std::fabs(state.last_hint_seconds - 60.0f) < 1e-4f);

    // Showing a second hint dismisses the first via HUD::_CLEAR_MESSAGE_REQUEST(7, 42).
    CHECK(client.show_hint("Second", "Updated", 5.0f));
    CHECK(state.clear_hint_calls == 1);
    CHECK(state.last_cleared_hint_type == vise::messenger::kHudHintMessageType);
    CHECK(state.last_cleared_hint_id == 42);
    CHECK(client.active_hint_id() == 43);

    // Deliver custom phone message: sets label first, adds message, keeps label tracked.
    const auto ok_res = client.deliver_custom_message(0xF26D2F0Fu, "Meet me at the pier.");
    CHECK(ok_res.status == VISE_OK);
    CHECK(ok_res.label_overridden);
    CHECK(!ok_res.label_rolled_back);
    CHECK(ok_res.message_added);
    CHECK(state.last_set_label == 0xF26D2F0Fu);
    CHECK(state.last_set_words == "Meet me at the pier.");
    CHECK(client.is_label_tracked(0xF26D2F0Fu));
    CHECK(client.tracked_label_count() == 1u);

    // Refused delivery rolls back newly overridden label so stock text isn't left altered.
    state.accept_text_message = false;
    const auto refused = client.deliver_custom_message(0x11223344u, "Should roll back");
    CHECK(refused.status == VISE_OK);
    CHECK(!refused.message_added);
    CHECK(refused.label_rolled_back);
    CHECK(!refused.label_overridden);
    CHECK(!client.is_label_tracked(0x11223344u));
    CHECK(state.cleared_labels.size() == 1u);
    CHECK(state.cleared_labels[0] == 0x11223344u);

    // clear_all() dismisses active hint and clears remaining tracked labels.
    client.clear_all();
    CHECK(client.active_hint_id() == 0);
    CHECK(client.tracked_label_count() == 0u);
    CHECK(state.clear_hint_calls == 2);
    CHECK(state.last_cleared_hint_id == 43);
    CHECK(state.cleared_labels.size() == 2u);
    CHECK(state.cleared_labels[1] == 0xF26D2F0Fu);
}

void test_plugin_abi_lifecycle()
{
    MockHostState state{};
    vise_host_api_v1 api = make_mock_api(state);
    vise_plugin_info_v1 info{};

    // Reject null host or ABI mismatch.
    CHECK(vise_plugin_init(nullptr, &info) == VISE_ERR_INVALID_ARG);
    api.abi_major = 99u;
    CHECK(vise_plugin_init(&api, &info) == VISE_ERR_ABI_MISMATCH);
    api.abi_major = VISE_ABI_MAJOR;

    // Reject missing script_tick capability.
    state.has_script_tick = false;
    CHECK(vise_plugin_init(&api, &info) == VISE_ERR_NOT_SUPPORTED);
    state.has_script_tick = true;

    // Reject null info pointer cleanly without leaking registration.
    CHECK(vise_plugin_init(&api, nullptr) == VISE_ERR_INVALID_ARG);
    CHECK(!state.tick_registered);

    // Offline mode (natives=false): initializes, logs once on tick, and shuts down cleanly.
    state.has_natives = false;
    CHECK(vise_plugin_init(&api, &info) == VISE_OK);
    CHECK(state.tick_registered);
    CHECK(vise::view(info.name) == "cpp-v032-messenger");
    CHECK(vise::view(info.version) == "0.3.2");

    // Double init must return VISE_ERR_ALREADY_REGISTERED.
    CHECK(vise_plugin_init(&api, &info) == VISE_ERR_ALREADY_REGISTERED);

    // Drive tick with invalid dt (ignored) and valid dt (logs offline notice once).
    const std::size_t logs_before = state.logs.size();
    state.registered_tick(state.registered_tick_user, std::numeric_limits<double>::quiet_NaN());
    state.registered_tick(state.registered_tick_user, -0.016);
    CHECK(state.logs.size() == logs_before);
    state.registered_tick(state.registered_tick_user, 0.016);
    CHECK(state.logs.size() == logs_before + 1u);
    state.registered_tick(state.registered_tick_user, 0.016);
    CHECK(state.logs.size() == logs_before + 1u);

    // Mismatched host pointer on shutdown is ignored.
    vise_host_api_v1 other_api = api;
    vise_plugin_shutdown(&other_api);
    CHECK(state.tick_registered);

    // Matching host pointer unregisters tick and cleans up.
    vise_plugin_shutdown(&api);
    CHECK(!state.tick_registered);
    CHECK(state.unregister_tick_calls == 1);

    // Can cleanly re-initialize in live mode after shutdown.
    state.has_natives = true;
    CHECK(vise_plugin_init(&api, &info) == VISE_OK);
    CHECK(state.tick_registered);
    state.registered_tick(state.registered_tick_user, 0.016);
    vise_plugin_shutdown(&api);
    CHECK(!state.tick_registered);
    CHECK(state.unregister_tick_calls == 2);
}

} // namespace

int main()
{
    test_sanitization_and_clamping();
    test_hint_and_phone_messenger_client();
    test_plugin_abi_lifecycle();

    if (g_failures != 0) {
        std::fprintf(stderr, "v032_messenger_tests: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("v032_messenger_tests: all checks passed\n");
    return 0;
}
