// player_state_probe.asi — 玩家状态库的实机校验插件
//
// 用 player_state.hpp 每 0.5 秒读一次角色状态，写进 vise.log；
// 菜单里提供「每秒打印状态」开关和「打印一次」动作，方便和 larp 的透视面板对照。
//
// 菜单通过 vise-menu.asi 的 C ABI（vise_menu_ext_v1，ABI 1.0/1.1）注册；
// 不修改 vise-menu。构建产物直接落在 custom-plugins/ 下。
//
// 安装：复制 player_state_probe.asi 到 <Runner>/bin/plugins/，
//      F4 → 扩展与自定义菜单 → 玩家状态。

#include "player_state.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <Windows.h>

#include <atomic>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace {

// ---------------------------------------------------------------------------
// vise-menu.asi C ABI（与 plugins/vise-menu/src/plugin_menu_registry.hpp 对齐）
// ---------------------------------------------------------------------------

using ext_handle = std::uint64_t;
using ext_action_fn = void(VISE_CALL*)(void* user);
using ext_toggle_fn = void(VISE_CALL*)(void* user, std::int32_t enabled);

struct ExtAbi {
    std::uint32_t size;
    std::uint16_t abi_major;
    std::uint16_t abi_minor;

    vise_status_t(VISE_CALL* register_submenu)(const char* page_id, const char* title,
                                               const char* description, ext_handle* out_handle);
    vise_status_t(VISE_CALL* unregister_submenu)(ext_handle handle);
    vise_status_t(VISE_CALL* register_action)(const char* page_id, const char* label,
                                              const char* description, ext_action_fn fn,
                                              void* user, ext_handle* out_handle);
    vise_status_t(VISE_CALL* register_toggle)(const char* page_id, const char* label,
                                              const char* description, std::int32_t initial_value,
                                              ext_toggle_fn fn, void* user,
                                              ext_handle* out_handle);
    vise_status_t(VISE_CALL* unregister_item)(ext_handle handle);
    vise_status_t(VISE_CALL* set_toggle_state)(ext_handle handle, std::int32_t enabled);
    std::int32_t(VISE_CALL* is_menu_open)(void);
};

using ext_get_fn = const ExtAbi*(VISE_CALL*)(void);

constexpr const char* kPageId = "player_state_probe";
constexpr const char* kPageTitle = "玩家状态";
constexpr const char* kPageDesc = "角色状态底层支持库的实机校验：步行/载具、瞄准、潜行、拾取等（vise.log）";

// ---------------------------------------------------------------------------
// 运行时状态（菜单回调在渲染线程，只写原子量；读状态只在 tick 线程）
// ---------------------------------------------------------------------------

struct Runtime {
    const vise_host_api_v1* host = nullptr;
    HMODULE menu_module = nullptr;
    const ExtAbi* ext = nullptr;
    bool menu_ready = false;
    bool abi_warned = false;
    vise_handle_t tick_handle{};

    ext_handle submenu = 0u;
    ext_handle log_toggle = 0u;
    ext_handle print_action = 0u;
    ext_handle diag_action = 0u;

    std::atomic<std::int32_t> log_wanted{1};
    std::atomic<std::int32_t> print_once{0};
    std::atomic<std::int32_t> diag_once{0};

    double clock = 0.0;
    double next_print = 0.0;
    double next_menu_check = 0.0;

    bool last_ok = false;
    const char* last_error = "";
};

Runtime g_rt;
vise_ps::Reader g_reader;

void log(const char* fmt, ...) {
    char buf[512]{};
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    if (g_rt.host != nullptr) {
        vise::Host api(g_rt.host);
        api.log(VISE_LOG_INFO, buf);
    }
}

// ---------------------------------------------------------------------------
// 菜单注册
// ---------------------------------------------------------------------------

void VISE_CALL on_toggle(void*, std::int32_t enabled) {
    g_rt.log_wanted.store(enabled != 0 ? 1 : 0, std::memory_order_relaxed);
}

void VISE_CALL on_print(void*) {
    g_rt.print_once.store(1, std::memory_order_relaxed);
}

void VISE_CALL on_diag(void*) {
    g_rt.diag_once.store(1, std::memory_order_relaxed);
}

void drop_registration() {
    if (g_rt.ext != nullptr) {
        if (g_rt.diag_action != 0u) {
            g_rt.ext->unregister_item(g_rt.diag_action);
        }
        if (g_rt.print_action != 0u) {
            g_rt.ext->unregister_item(g_rt.print_action);
        }
        if (g_rt.log_toggle != 0u) {
            g_rt.ext->unregister_item(g_rt.log_toggle);
        }
        if (g_rt.submenu != 0u) {
            g_rt.ext->unregister_submenu(g_rt.submenu);
        }
    }
    g_rt.submenu = 0u;
    g_rt.log_toggle = 0u;
    g_rt.print_action = 0u;
    g_rt.diag_action = 0u;
    g_rt.ext = nullptr;
    g_rt.menu_ready = false;
}

void try_register_menu() {
    HMODULE module = GetModuleHandleW(L"vise-menu.asi");
    if (module == nullptr) {
        g_rt.menu_module = nullptr;
        return;
    }
    if (module == g_rt.menu_module && g_rt.menu_ready) {
        return;
    }
    g_rt.menu_module = module;
    auto get_ext = reinterpret_cast<ext_get_fn>(
        reinterpret_cast<void*>(GetProcAddress(module, "vise_menu_get_ext_v1")));
    if (get_ext == nullptr) {
        return;
    }
    const ExtAbi* ext = get_ext();
    if (ext == nullptr || ext->abi_major != 1u || ext->size < sizeof(ExtAbi) ||
        ext->register_submenu == nullptr || ext->register_action == nullptr ||
        ext->register_toggle == nullptr || ext->unregister_item == nullptr) {
        if (!g_rt.abi_warned) {
            g_rt.abi_warned = true;
            log("玩家状态: vise-menu 扩展 ABI 不兼容（需要 1.1+ 的 register_action/register_toggle），"
                "菜单无法注册");
        }
        return;
    }
    g_rt.ext = ext;
    if (ext->register_submenu(kPageId, kPageTitle, kPageDesc, &g_rt.submenu) != VISE_OK) {
        g_rt.ext = nullptr;
        return;
    }
    bool ok = ext->register_toggle(kPageId, "每秒打印状态", "每 0.5 秒把角色状态写进 vise.log",
                                   g_rt.log_wanted.load(std::memory_order_relaxed), &on_toggle,
                                   nullptr, &g_rt.log_toggle) == VISE_OK;
    ok = ok && ext->register_action(kPageId, "打印一次", "立刻把当前角色状态写进 vise.log",
                                    &on_print, nullptr, &g_rt.print_action) == VISE_OK;
    ok = ok && ext->register_action(kPageId, "诊断原始值",
                                    "打印 PLAYER_PED_ID 的原始 64 位值与几个谓词的原始返回，用于校准",
                                    &on_diag, nullptr, &g_rt.diag_action) == VISE_OK;
    if (!ok) {
        drop_registration();
        return;
    }
    g_rt.menu_ready = true;
    log("玩家状态菜单已注册（vise-menu ABI %u.%u）", static_cast<unsigned>(ext->abi_major),
        static_cast<unsigned>(ext->abi_minor));
}

// ---------------------------------------------------------------------------
// 状态读取
// ---------------------------------------------------------------------------

void print_state() {
    vise_ps::PlayerState st;
    if (g_reader.poll(st)) {
        log("玩家状态: %s | ped=0x%016llX%016llX", st.describe().c_str(),
            static_cast<unsigned long long>(st.ped.lo),
            static_cast<unsigned long long>(st.ped.hi));
        g_rt.last_ok = true;
        g_rt.last_error = "";
        return;
    }
    const char* err = g_reader.last_error();
    if (g_rt.last_ok || g_rt.last_error != err) {
        g_rt.last_ok = false;
        g_rt.last_error = err;
        log("玩家状态: 读取失败 — %s", err);
    }
}

// 打印原始值：区分“高位是垃圾”与“调用约定不对”。
void diagnose() {
    if (g_rt.host == nullptr) {
        return;
    }
    vise::Host api(g_rt.host);
    if (!api.has_natives()) {
        log("诊断: 原生不可用");
        return;
    }
    vise::NativeCall c;
    if (api.invoke_native(vise_ps::detail::kNPlayerPedId, c) != VISE_OK) {
        log("诊断: PLAYER_PED_ID 调用失败");
        return;
    }
    const std::uint64_t lo = c.return_u64(0);
    const std::uint64_t hi = c.return_u64(1);
    log("诊断: PLAYER_PED_ID 返回[0]=0x%016llX 返回[1]=0x%016llX",
        static_cast<unsigned long long>(lo), static_cast<unsigned long long>(hi));

    auto probe = [&api, lo, hi](const char* name, std::uint64_t hash, int extra) {
        vise::NativeCall nc;
        nc.push_u64(lo);
        nc.push_u64(hi);
        if (extra == 1) {
            nc.push_bool(false);
        } else if (extra == 2) {
            nc.push_i32(0);
        }
        if (api.invoke_native(hash, nc) != VISE_OK) {
            log("诊断: %s 调用失败", name);
            return;
        }
        log("诊断: %s = 0x%016llX（bool=%d）", name,
            static_cast<unsigned long long>(nc.return_u64(0)),
            nc.return_bool(0) ? 1 : 0);
    };
    probe("ENTITY_HEALTH", 0x158C3F087DC97878ull, 0);
    probe("IS_PED_DEAD_OR_DYING", vise_ps::detail::kNIsPedDeadOrDying, 1);
    probe("IS_PED_AIMING", vise_ps::detail::kNIsPedAiming, 0);
    probe("IS_PED_SPRINTING", vise_ps::detail::kNIsPedSprinting, 0);
    probe("IS_PED_USING_ACTION_MODE", vise_ps::detail::kNIsPedUsingActionMode, 0);
    probe("IS_PED_IN_ANY_VEHICLE", vise_ps::detail::kNIsPedInAnyVehicle, 1);
}

void VISE_CALL on_tick(void*, double dt_seconds) {
    if (dt_seconds > 0.0) {
        g_rt.clock += dt_seconds;
    }
    if (g_rt.host == nullptr) {
        return;
    }
    if (g_rt.clock >= g_rt.next_menu_check) {
        g_rt.next_menu_check = g_rt.clock + 1.0;
        try_register_menu();
    }
    if (g_rt.diag_once.exchange(0, std::memory_order_relaxed) != 0) {
        diagnose();
    }
    const bool poll_now = g_rt.print_once.exchange(0, std::memory_order_relaxed) != 0 ||
                          (g_rt.log_wanted.load(std::memory_order_relaxed) != 0 &&
                           g_rt.clock >= g_rt.next_print);
    if (poll_now) {
        g_rt.next_print = g_rt.clock + 0.5;
        print_state();
    }
}

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info) {
    if (vise::fill_info(info, "player_state_probe", "0.1.0", "ShaunFong") != VISE_OK) {
        return VISE_ERR_INVALID_ARG;
    }
    g_rt.host = host;
    if (host == nullptr) {
        return VISE_ERR_INVALID_ARG;
    }
    g_reader.bind(host);
    vise::Host api(host);
    if (api.register_tick(&on_tick, nullptr, &g_rt.tick_handle) != VISE_OK) {
        g_rt.host = nullptr;
        return VISE_ERR_UNAVAILABLE;
    }
    log("player_state_probe 已加载（0.1.0）");
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN() {
    drop_registration();
    if (g_rt.host != nullptr) {
        vise::Host(g_rt.host).unregister_tick(g_rt.tick_handle);
        vise::Host(g_rt.host).log(VISE_LOG_INFO, "player_state_probe 已卸载");
    }
    g_rt.host = nullptr;
}

// 给其他原生插件/工具用的只读查询接口（可选）：
//   auto fn = reinterpret_cast<bool(VISE_CALL*)(vise_ps::PlayerState*)>(
//       GetProcAddress(GetModuleHandleW(L"player_state_probe.asi"), "vise_player_state_get"));
extern "C" __declspec(dllexport) bool VISE_CALL
vise_player_state_get(vise_ps::PlayerState* out) {
    if (out == nullptr) {
        return false;
    }
    return g_reader.poll(*out);
}
