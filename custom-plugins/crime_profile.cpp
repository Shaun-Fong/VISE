// crime_profile.asi — 犯罪侧写（杰森 / 露西亚）读取、写入与锁定
//
// 原生插件版：不经过 Luau，直接用 host API 调用
//   PLAYER::_GET_STORY_CHARACTER_TEMPERAMENT_LEVEL            (u32 -> i32)
//   PLAYER::_SET_STORY_CHARACTER_TEMPERAMENT_VALUE            (u32, f32 -> )
//   PLAYER::_GET_STORY_CHARACTER_TEMPERAMENT_CONDITION        (i32 -> i32)
//   PLAYER::_SET_STORY_CHARACTER_TEMPERAMENT_CONDITION        (i32, i32 -> )
//   PLAYER::_ADD_STORY_CHARACTER_TEMPERAMENT_EVENT            (i32, i32, handle -> )
//
// 菜单通过 vise-menu.asi 的 C ABI（vise_menu_ext_v1，ABI 1.0/1.1）注册；
// 分组标题用不执行任何操作的动作行（空 action）代替，不修改 vise-menu。
//
// 构建：custom-plugins/CMakeLists.txt，产物 crime_profile.asi 直接落在本目录；
// 复制到 <Runner>/bin/plugins/ 后 F4 → 扩展与自定义菜单 → 犯罪侧写。

#include <vise.hpp>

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

constexpr const char* kPageId = "crime_profile";
constexpr const char* kPageTitle = "犯罪侧写";
constexpr const char* kPageDesc = "杰森 / 露西亚 犯罪侧写等级：读取、写入与锁定（原生插件版）";

// ---------------------------------------------------------------------------
// 原生哈希与常量
// ---------------------------------------------------------------------------

constexpr std::uint64_t kGetLevel = 0x6FD083FFCF8D1155u;
constexpr std::uint64_t kSetValue = 0x4FA3A918D3A62600u;
constexpr std::uint64_t kGetCondition = 0x8E7E5529D775CC9Fu;
constexpr std::uint64_t kSetCondition = 0xB99BA0E3611EFFBBu;
constexpr std::uint64_t kAddEvent = 0x708516B9C4A33070u;

constexpr std::int32_t kEventSevere = static_cast<std::int32_t>(0x5BF31C91u);
constexpr std::int32_t kEventLighter = static_cast<std::int32_t>(0xA03E7082u);
constexpr std::int32_t kEventFromViolent = static_cast<std::int32_t>(0x6D9937B9u);

constexpr std::uint32_t kJasonKey = 0x257E5BACu;
constexpr std::uint32_t kLuciaKey = 0x2FE5AF54u;

constexpr double kStepInterval = 1.5;
constexpr int kMaxEventSteps = 6;
constexpr double kRecheckInterval = 1.0;
constexpr double kStartupDelay = 2.0;
constexpr int kReadFailed = -1000;

// 游戏枚举 -> 档位（1 = 最轻 … 4 = 最重，5 = 比可选档位更重 / 无记录）。
int map_tier(int level) {
    switch (level) {
    case 7: return 1;
    case 5: return 2;
    case 4: return 3;
    case 2: return 4;
    case 1:
    case 0:
    case -1: return 5;
    default: return 0; // 6 / 未知
    }
}

const char* rank_label(int tier) {
    switch (tier) {
    case 1: return "1 级 专业 (Professional)";
    case 2: return "2 级 老练 (Hardened)";
    case 3: return "3 级 暴力 (Violent)";
    case 4: return "4 级 精神病态 (Psycho)";
    case 5: return "无可救药 (Irredeemable，不可选)";
    default: return "未知";
    }
}

float tier_score(int tier) {
    switch (tier) {
    case 1: return 0.0f;
    case 2: return -26.0f;
    case 3: return -56.0f;
    case 4: return -85.0f;
    default: return -1000.0f;
    }
}

// ---------------------------------------------------------------------------
// 运行时状态
// ---------------------------------------------------------------------------

struct CharState {
    std::uint32_t key = 0u;
    const char* id = "";
    const char* name = "";
    const char* group_title = "";

    int target = 3;
    int steps = 0;
    int stall = 0;
    int last_mapped = 0;
    bool running = false;
    bool flipped = false;
    bool reset_sent = false;
    bool fallback = false;
    bool reported = false;
    double due = 0.0;
};

struct Runtime {
    const vise_host_api_v1* host = nullptr;
    HMODULE menu_module = nullptr;
    const ExtAbi* ext = nullptr;
    bool menu_ready = false;
    bool abi_warned = false;
    bool natives_ok = false;
    double clock = 0.0;
    double next_menu_check = 0.0;
    vise_handle_t tick_handle{};

    ext_handle submenu = 0u;
    ext_handle lock_item[2]{0u, 0u};
    ext_handle dec_item[2]{0u, 0u};
    ext_handle inc_item[2]{0u, 0u};

    std::atomic<bool> lock_wanted[2]{};
    std::atomic<int> target[2]{};
    std::atomic<bool> restart[2]{};

    CharState chars[2]{};

    // 原子量让 Runtime 不可拷贝，用显式 reset() 代替赋值清零。
    void reset() {
        host = nullptr;
        menu_module = nullptr;
        ext = nullptr;
        menu_ready = false;
        abi_warned = false;
        natives_ok = false;
        clock = 0.0;
        next_menu_check = 0.0;
        tick_handle = {};
        submenu = 0u;
        for (int i = 0; i < 2; ++i) {
            lock_item[i] = 0u;
            dec_item[i] = 0u;
            inc_item[i] = 0u;
            lock_wanted[i].store(false, std::memory_order_relaxed);
            target[i].store(0, std::memory_order_relaxed);
            restart[i].store(false, std::memory_order_relaxed);
            chars[i] = CharState{};
        }
    }
};

Runtime g_rt;

// 菜单回调从渲染线程进来，只写原子量；状态机只在 tick 线程跑。
struct ItemCtx {
    int index;
    int delta;
};

ItemCtx g_lock_ctx[2]{{0, 0}, {1, 0}};
ItemCtx g_dec_ctx[2]{{0, -1}, {1, -1}};
ItemCtx g_inc_ctx[2]{{0, 1}, {1, 1}};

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
// 原生调用（只能在 tick 线程执行）
// ---------------------------------------------------------------------------

using vise::NativeCall;
using vise::NativeHandle;

int read_level(std::uint32_t key) {
    NativeCall call;
    call.push_i32(static_cast<std::int32_t>(key));
    if (vise::Host(g_rt.host).invoke_native(kGetLevel, call) != VISE_OK) {
        return kReadFailed;
    }
    return call.return_i32();
}

bool write_value(std::uint32_t key, int tier) {
    NativeCall call;
    call.push_i32(static_cast<std::int32_t>(key));
    call.push_f32(tier_score(tier));
    return vise::Host(g_rt.host).invoke_native(kSetValue, call) == VISE_OK;
}

int read_condition(std::uint32_t key) {
    NativeCall call;
    call.push_i32(static_cast<std::int32_t>(key));
    if (vise::Host(g_rt.host).invoke_native(kGetCondition, call) != VISE_OK) {
        return kReadFailed;
    }
    return call.return_i32();
}

bool set_condition(std::uint32_t key, int value) {
    NativeCall call;
    call.push_i32(static_cast<std::int32_t>(key));
    call.push_i32(value);
    return vise::Host(g_rt.host).invoke_native(kSetCondition, call) == VISE_OK;
}

bool fire_event(std::uint32_t key, std::int32_t action) {
    NativeCall call;
    call.push_i32(static_cast<std::int32_t>(key));
    call.push_i32(action);
    call.push_handle(NativeHandle{0u, 0u}); // 空实体引用
    return vise::Host(g_rt.host).invoke_native(kAddEvent, call) == VISE_OK;
}

// ---------------------------------------------------------------------------
// 菜单注册
// ---------------------------------------------------------------------------

HMODULE menu_module_handle() {
    return GetModuleHandleW(L"vise-menu.asi");
}

const ExtAbi* query_menu_abi(HMODULE* module_out) {
    HMODULE module = menu_module_handle();
    if (module == nullptr) {
        return nullptr;
    }
    const auto getter =
        reinterpret_cast<ext_get_fn>(GetProcAddress(module, "vise_menu_get_ext_v1"));
    if (getter == nullptr) {
        return nullptr;
    }
    const ExtAbi* ext = getter();
    if (ext == nullptr || ext->abi_major != 1u || ext->size < sizeof(ExtAbi) ||
        ext->register_submenu == nullptr || ext->register_action == nullptr ||
        ext->register_toggle == nullptr || ext->unregister_item == nullptr) {
        return nullptr;
    }
    if (module_out != nullptr) {
        *module_out = module;
    }
    return ext;
}

void on_lock_toggle(void* user, std::int32_t enabled) {
    const auto* ctx = static_cast<const ItemCtx*>(user);
    if (ctx == nullptr || ctx->index < 0 || ctx->index > 1) {
        return;
    }
    g_rt.lock_wanted[ctx->index].store(enabled != 0, std::memory_order_relaxed);
    g_rt.restart[ctx->index].store(true, std::memory_order_relaxed);
}

void on_target_action(void* user) {
    const auto* ctx = static_cast<const ItemCtx*>(user);
    if (ctx == nullptr || ctx->index < 0 || ctx->index > 1) {
        return;
    }
    int next = g_rt.target[ctx->index].load(std::memory_order_relaxed) + ctx->delta;
    if (next < 1) {
        next = 4;
    } else if (next > 4) {
        next = 1;
    }
    g_rt.target[ctx->index].store(next, std::memory_order_relaxed);
    g_rt.chars[ctx->index].target = next;
    if (g_rt.lock_wanted[ctx->index].load(std::memory_order_relaxed)) {
        g_rt.restart[ctx->index].store(true, std::memory_order_relaxed);
    }
}

void sync_toggle_state() {
    if (g_rt.ext == nullptr || !g_rt.menu_ready) {
        return;
    }
    for (int i = 0; i < 2; ++i) {
        g_rt.ext->set_toggle_state(g_rt.lock_item[i],
                                   g_rt.lock_wanted[i].load(std::memory_order_relaxed) ? 1 : 0);
    }
}

void drop_registration(bool unregister_items) {
    const ExtAbi* ext = g_rt.ext;
    if (ext != nullptr && unregister_items) {
        for (int i = 0; i < 2; ++i) {
            if (g_rt.inc_item[i] != 0u) {
                ext->unregister_item(g_rt.inc_item[i]);
            }
            if (g_rt.dec_item[i] != 0u) {
                ext->unregister_item(g_rt.dec_item[i]);
            }
            if (g_rt.lock_item[i] != 0u) {
                ext->unregister_item(g_rt.lock_item[i]);
            }
            g_rt.inc_item[i] = 0u;
            g_rt.dec_item[i] = 0u;
            g_rt.lock_item[i] = 0u;
        }
        if (g_rt.submenu != 0u) {
            ext->unregister_submenu(g_rt.submenu);
        }
    }
    g_rt.submenu = 0u;
    g_rt.ext = nullptr;
    g_rt.menu_module = nullptr;
    g_rt.menu_ready = false;
}

// 分组标题用不执行任何操作的动作行代替（扩展 ABI 只有 action / toggle）。
void on_noop(void* /*user*/) {}

bool register_menu() {
    HMODULE module = nullptr;
    const ExtAbi* ext = query_menu_abi(&module);
    if (ext == nullptr) {
        if (!g_rt.abi_warned && menu_module_handle() != nullptr) {
            g_rt.abi_warned = true;
            log("vise-menu 扩展 ABI 不兼容（需要 1.1+ 的 register_action/register_toggle），"
                "菜单无法注册");
        }
        return false;
    }
    if (ext->register_submenu(kPageId, kPageTitle, kPageDesc, &g_rt.submenu) != VISE_OK) {
        g_rt.submenu = 0u;
        return false;
    }

    ext_handle scratch = 0u;
    bool ok = ext->register_action(kPageId, "By ShaunFong", "", &on_noop, nullptr,
                                   &scratch) == VISE_OK;

    for (int i = 0; i < 2 && ok; ++i) {
        const CharState& c = g_rt.chars[i];
        ok = ext->register_action(kPageId, c.group_title, "", &on_noop, nullptr,
                                  &scratch) == VISE_OK;
        ok = ok && ext->register_toggle(kPageId, "锁定侧写",
                                        "开启后持续把侧写维持在目标档：先走 ADD_EVENT 事件转换，"
                                        "6 步不到位就兜底写分数",
                                        0, &on_lock_toggle, &g_lock_ctx[i],
                                        &g_rt.lock_item[i]) == VISE_OK;
        ok = ok && ext->register_action(kPageId, "等级 -1", "把锁定目标下调一档（1 ↔ 4 循环）",
                                        &on_target_action, &g_dec_ctx[i],
                                        &g_rt.dec_item[i]) == VISE_OK;
        ok = ok && ext->register_action(kPageId, "等级 +1", "把锁定目标上调一档（4 ↔ 1 循环）",
                                        &on_target_action, &g_inc_ctx[i],
                                        &g_rt.inc_item[i]) == VISE_OK;
    }
    if (!ok) {
        g_rt.ext = ext;
        g_rt.menu_ready = true; // 让 drop_registration 能清理半成品
        drop_registration(true);
        return false;
    }

    g_rt.ext = ext;
    g_rt.menu_module = module;
    g_rt.menu_ready = true;
    log("犯罪侧写菜单已注册（vise-menu ABI 1.%u）", static_cast<unsigned>(ext->abi_minor));
    return true;
}

// ---------------------------------------------------------------------------
// 锁定状态机
// ---------------------------------------------------------------------------

void reset_attempt(CharState& c) {
    c.steps = 0;
    c.stall = 0;
    c.flipped = false;
    c.reset_sent = false;
    c.fallback = false;
    c.reported = false;
    c.last_mapped = 0;
}

void stop_lock(int index, const char* reason) {
    g_rt.lock_wanted[index].store(false, std::memory_order_relaxed);
    g_rt.chars[index].running = false;
    reset_attempt(g_rt.chars[index]);
    sync_toggle_state();
    if (reason != nullptr) {
        log("%s：%s", g_rt.chars[index].name, reason);
    }
}

void reset_condition_once(CharState& c) {
    if (c.reset_sent) {
        return;
    }
    if (read_condition(c.key) == 3) {
        c.reset_sent = true;
        if (!set_condition(c.key, 0)) {
            log("%s：条件重置失败", c.name);
        }
    }
}

void tick_char(int index) {
    CharState& c = g_rt.chars[index];
    if (!g_rt.lock_wanted[index].load(std::memory_order_relaxed)) {
        c.running = false;
        return;
    }
    if (g_rt.restart[index].exchange(false, std::memory_order_relaxed)) {
        reset_attempt(c);
        c.due = g_rt.clock + 0.2;
    }
    if (!c.running) {
        c.running = true;
        reset_attempt(c);
        c.due = g_rt.clock + kStartupDelay;
        log("%s：锁定已开启 → %s", c.name, rank_label(c.target));
    }
    if (g_rt.clock < c.due) {
        return;
    }
    c.due = g_rt.clock + kRecheckInterval;

    const int level = read_level(c.key);
    if (level == kReadFailed) {
        return;
    }
    const int mapped = map_tier(level);
    if (mapped == 0) {
        char reason[96]{};
        std::snprintf(reason, sizeof(reason), "未知枚举 %d，已停止锁定", level);
        stop_lock(index, reason);
        return;
    }

    c.target = g_rt.target[index].load(std::memory_order_relaxed);
    if (mapped == c.target) {
        if (!c.reported) {
            c.reported = true;
            log("%s：已锁定为 %s", c.name, rank_label(c.target));
        }
        c.steps = 0;
        c.stall = 0;
        c.flipped = false;
        c.fallback = false;
        return;
    }

    if (c.fallback) {
        stop_lock(index, "游戏没有接受该档位，已停止锁定");
        return;
    }

    reset_condition_once(c);

    bool heavier = c.target > mapped;
    if (c.flipped) {
        heavier = !heavier;
    }
    if (mapped == c.last_mapped) {
        ++c.stall;
    } else {
        c.stall = 0;
        c.last_mapped = mapped;
    }
    if (c.stall >= 2 && !c.flipped) {
        c.flipped = true;
        c.stall = 0;
        heavier = !heavier;
        log("%s：转换方向没有明显效果，翻转一次", c.name);
    }

    std::int32_t action = kEventLighter;
    if (heavier) {
        action = kEventSevere;
    } else if (mapped == 4) {
        action = kEventFromViolent;
    }

    if (!fire_event(c.key, action)) {
        if (write_value(c.key, c.target)) {
            c.fallback = true;
            c.steps = 0;
            c.due = g_rt.clock + kStepInterval;
            log("%s：转换事件不可用，已改为直接写入分数", c.name);
        } else {
            stop_lock(index, "转换事件与写入都失败，已停止锁定");
        }
        return;
    }

    ++c.steps;
    if (c.steps >= kMaxEventSteps) {
        if (write_value(c.key, c.target)) {
            c.fallback = true;
            c.steps = 0;
            c.due = g_rt.clock + kStepInterval;
            log("%s：事件转换未生效，已直接写入分数", c.name);
        } else {
            stop_lock(index, "写入分数失败，已停止锁定");
        }
        return;
    }
    c.due = g_rt.clock + kStepInterval;
}

void VISE_CALL on_tick(void*, double dt_seconds) {
    if (dt_seconds > 0.0) {
        g_rt.clock += dt_seconds;
    }
    if (g_rt.clock >= g_rt.next_menu_check) {
        g_rt.next_menu_check = g_rt.clock + 1.0;
        if (!g_rt.menu_ready) {
            register_menu();
        } else if (menu_module_handle() != g_rt.menu_module) {
            // vise-menu 重新加载过：旧表已失效，不碰旧指针，直接重新注册。
            g_rt.ext = nullptr;
            g_rt.menu_module = nullptr;
            g_rt.menu_ready = false;
            g_rt.submenu = 0u;
            for (int i = 0; i < 2; ++i) {
                g_rt.lock_item[i] = 0u;
                g_rt.dec_item[i] = 0u;
                g_rt.inc_item[i] = 0u;
            }
            register_menu();
        }
    }
    if (!g_rt.natives_ok) {
        return;
    }
    for (int i = 0; i < 2; ++i) {
        tick_char(i);
    }
}

} // namespace

// ---------------------------------------------------------------------------
// 插件入口
// ---------------------------------------------------------------------------

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info) {
    if (vise::fill_info(info, "crime_profile", "0.1.0", "ShaunFong") != VISE_OK) {
        return VISE_ERR_INVALID_ARG;
    }
    vise::Host api(host);
    if (api.check() != VISE_OK) {
        return VISE_ERR_ABI_MISMATCH;
    }

    g_rt.reset();
    g_rt.host = host;
    g_rt.natives_ok = api.has_natives();

    g_rt.chars[0].key = kJasonKey;
    g_rt.chars[0].id = "jason";
    g_rt.chars[0].name = "杰森";
    g_rt.chars[0].group_title = "杰森犯罪侧写";
    g_rt.chars[0].target = 3;

    g_rt.chars[1].key = kLuciaKey;
    g_rt.chars[1].id = "lucia";
    g_rt.chars[1].name = "露西亚";
    g_rt.chars[1].group_title = "露西亚犯罪侧写";
    g_rt.chars[1].target = 3;

    for (int i = 0; i < 2; ++i) {
        g_rt.target[i].store(3, std::memory_order_relaxed);
        g_rt.lock_wanted[i].store(false, std::memory_order_relaxed);
        g_rt.restart[i].store(false, std::memory_order_relaxed);
        g_lock_ctx[i].index = i;
        g_dec_ctx[i].index = i;
        g_inc_ctx[i].index = i;
    }

    log("crime_profile 已加载（natives=%d）", g_rt.natives_ok ? 1 : 0);
    if (!g_rt.natives_ok) {
        log("natives 能力不可用：菜单能显示，但读取 / 写入都会失败");
    }

    // 菜单可能在本插件之后才加载（按文件名排序 vise-menu 在 crime_profile 之后），
    // tick 里每秒重试一次注册，成功即停。
    register_menu();

    if (api.register_tick(&on_tick, nullptr, &g_rt.tick_handle) != VISE_OK) {
        log("注册 tick 失败：菜单不会生效");
    }
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host) {
    if (vise_handle_valid(g_rt.tick_handle)) {
        vise::Host(host != nullptr ? host : g_rt.host).unregister_tick(g_rt.tick_handle);
        g_rt.tick_handle = {};
    }
    drop_registration(true);
    const vise_host_api_v1* active = host != nullptr ? host : g_rt.host;
    g_rt.reset();
    if (active != nullptr) {
        vise::Host(active).log(VISE_LOG_INFO, "crime_profile 已卸载");
    }
}
