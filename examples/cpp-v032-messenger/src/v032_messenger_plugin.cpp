// VISE v0.3.2 C++20 Phone Messenger & Native Hint Reference Plugin
// (cpp_v032_messenger.asi / .so)
//
// Demonstrates pure C++20 usage of VISE v0.3.2 built-in synthetic natives
// over the public C11 ABI (<vise.h> / <vise.hpp>) without touching sdk/include/vise.h:
//   - VISE::_SET_TEXT_LABEL / VISE::_CLEAR_TEXT_LABEL (custom localized words)
//   - VISE::_ADD_TEXT_MESSAGE (deliver phone text messages & start new conversations)
//   - VISE::_SHOW_HINT + HUD::_CLEAR_MESSAGE_REQUEST (native GTA VI type-7 hint box)
//   - Exception-safe ABI boundary, offline-host standby, and deterministic shutdown cleanup
//
// Hotkeys (live runtime with "natives" capability):
//   F6 : Deliver a custom phone text message via VISE::_SET_TEXT_LABEL + VISE::_ADD_TEXT_MESSAGE
//   F7 : Display a native GTA VI type-7 HUD hint via VISE::_SHOW_HINT
//   F8 : Dismiss active HUD hint and restore all custom text labels

#include "v032_messenger.hpp"

#include <vise.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string_view>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

constexpr int kVkF6 = 0x75;
constexpr int kVkF7 = 0x76;
constexpr int kVkF8 = 0x77;

struct MessengerPluginState {
    vise::Host host{nullptr};
    vise_handle_t tick_handle{};
    vise::messenger::MessengerClient client{};
    bool logged_initial_status = false;
    bool f6_down = false;
    bool f7_down = false;
    bool f8_down = false;
};

MessengerPluginState g_state{};

bool is_key_down(int vk) noexcept
{
#ifdef _WIN32
    using GetAsyncKeyStateFn = SHORT(WINAPI*)(int);
    const HMODULE user32 = ::GetModuleHandleW(L"user32.dll");
    if (!user32)
        return false;
    const auto fn =
        reinterpret_cast<GetAsyncKeyStateFn>(::GetProcAddress(user32, "GetAsyncKeyState"));
    return fn != nullptr && (fn(vk) & 0x8000) != 0;
#else
    (void)vk;
    return false;
#endif
}

bool key_just_pressed(int vk, bool& was_down) noexcept
{
    const bool down = is_key_down(vk);
    const bool edge = down && !was_down;
    was_down = down;
    return edge;
}

void VISE_CALL on_tick(void* /*user*/, double dt_seconds)
{
    try {
        if (!g_state.host || !std::isfinite(dt_seconds) || dt_seconds <= 0.0)
            return;

        if (!g_state.client.ready()) {
            if (!g_state.logged_initial_status) {
                g_state.logged_initial_status = true;
                g_state.host.log(VISE_LOG_INFO,
                                 "cpp-v032-messenger: tick active (offline mode, natives unavailable)");
            }
            return;
        }

        if (!g_state.logged_initial_status) {
            g_state.logged_initial_status = true;
            g_state.host.log(
                VISE_LOG_INFO,
                "cpp-v032-messenger: live natives ready (F6=Phone Text, F7=HUD Hint, F8=Clear)");
        }

        if (key_just_pressed(kVkF6, g_state.f6_down)) {
            const auto res = g_state.client.deliver_custom_message(
                vise::messenger::kSamplePhoneMessageHash,
                "Meet me at the pier.");
            if (res.message_added) {
                g_state.host.log(VISE_LOG_INFO,
                                 "cpp-v032-messenger: phone text message delivered; open Messages to view");
                (void)g_state.client.show_hint(
                    "Phone Message Delivered",
                    "Open the Messages app to read the new text message.",
                    4.0f);
            } else {
                g_state.host.log(VISE_LOG_WARN,
                                 "cpp-v032-messenger: VISE::_ADD_TEXT_MESSAGE refused or unavailable");
            }
        }

        if (key_just_pressed(kVkF7, g_state.f7_down)) {
            if (g_state.client.show_hint(
                    "VISE v0.3.2 Native Hint",
                    "Posted directly from C++20 via VISE::_SHOW_HINT.",
                    4.5f)) {
                g_state.host.log(VISE_LOG_INFO, "cpp-v032-messenger: native HUD hint displayed");
            } else {
                g_state.host.log(VISE_LOG_WARN, "cpp-v032-messenger: VISE::_SHOW_HINT declined");
            }
        }

        if (key_just_pressed(kVkF8, g_state.f8_down)) {
            g_state.client.clear_all();
            g_state.host.log(VISE_LOG_INFO,
                             "cpp-v032-messenger: cleared active hint and custom text labels");
        }
    } catch (...) {
        // Never allow C++ exceptions to cross the C11 VISE ABI boundary.
    }
}

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info)
{
    try {
        const vise::Host api(host);
        if (const auto status = api.check(); status != VISE_OK)
            return status;
        if (g_state.host)
            return VISE_ERR_ALREADY_REGISTERED;
        if (!api.has_capability("script_tick"))
            return VISE_ERR_NOT_SUPPORTED;
        if (const auto status = vise::fill_info(info, "cpp-v032-messenger", "0.3.2", "VISE");
            status != VISE_OK) {
            return status;
        }

        g_state = MessengerPluginState{};
        g_state.host = api;
        g_state.client.reset(api);

        vise_handle_t handle{};
        if (const auto status = api.register_tick(&on_tick, nullptr, &handle); status != VISE_OK) {
            g_state = MessengerPluginState{};
            return status;
        }
        g_state.tick_handle = handle;

        std::array<char, 160> init_msg{};
        const int written = std::snprintf(
            init_msg.data(), init_msg.size(),
            "cpp-v032-messenger: initialized (build %s, natives=%s)",
            vise::natives::kBuild,
            api.has_natives() ? "live" : "offline");
        if (written > 0) {
            const auto len = static_cast<std::size_t>(written) < init_msg.size()
                                 ? static_cast<std::size_t>(written)
                                 : init_msg.size() - 1u;
            api.log(VISE_LOG_INFO, std::string_view(init_msg.data(), len));
        }
        return VISE_OK;
    } catch (...) {
        g_state = MessengerPluginState{};
        return VISE_ERR_INTERNAL;
    }
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host)
{
    try {
        if (!g_state.host || g_state.host.get() != host)
            return;

        const bool tick_unregistered =
            vise_handle_valid(g_state.tick_handle) &&
            g_state.host.unregister_tick(g_state.tick_handle) == VISE_OK;

        g_state.client.clear_all();

        if (tick_unregistered)
            g_state.host.log(VISE_LOG_INFO, "cpp-v032-messenger: shutdown complete");

        g_state = MessengerPluginState{};
    } catch (...) {
        g_state = MessengerPluginState{};
    }
}
