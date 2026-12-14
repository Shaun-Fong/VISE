// 菜单注册与各开关的落地（屏蔽、图标、相机），以及状态行的文字。

#include "ac_common.hpp"


// ---------------------------------------------------------------------------
// 菜单
// ---------------------------------------------------------------------------

// 找菜单模块：名字可能不是 vise-menu.asi（不同安装叫 .dll、或改了前缀），
// 先按两个常见名字查，再扫一遍已加载模块的文件名，最后用导出函数反查。
HMODULE find_menu_module() {
    HMODULE known = GetModuleHandleW(L"vise-menu.asi");
    if (known != nullptr) {
        return known;
    }
    known = GetModuleHandleW(L"vise-menu.dll");
    if (known != nullptr) {
        return known;
    }
    HMODULE modules[512]{};
    DWORD needed = 0;
    if (EnumProcessModules(GetCurrentProcess(), modules, sizeof(modules), &needed) == 0) {
        return nullptr;
    }
    const DWORD count = needed / sizeof(HMODULE);
    for (DWORD i = 0; i < count && i < 512; ++i) {
        wchar_t path[MAX_PATH]{};
        if (GetModuleFileNameW(modules[i], path, MAX_PATH) == 0) {
            continue;
        }
        const wchar_t* base = path;
        for (const wchar_t* cursor = path; *cursor != L'\0'; ++cursor) {
            if (*cursor == L'\\' || *cursor == L'/') {
                base = cursor + 1;
            }
        }
        std::wstring lower(base);
        for (wchar_t& character : lower) {
            character = static_cast<wchar_t>(towlower(character));
        }
        if (lower.find(L"vise-menu") != std::wstring::npos ||
            lower.find(L"vise_menu") != std::wstring::npos ||
            lower.find(L"visemenu") != std::wstring::npos) {
            return modules[i];
        }
        if (GetProcAddress(modules[i], "vise_menu_get_ext_v1") != nullptr) {
            return modules[i];
        }
    }
    return nullptr;
}

HMODULE menu_module_handle() {
    return find_menu_module();
}

void refresh_module_cache() {
    g_rt.menu_module.store(find_menu_module(), std::memory_order_relaxed);
    g_rt.core_module.store(GetModuleHandleW(L"vise_core.dll"), std::memory_order_relaxed);
}

// 菜单开着的时候输入必须全部放行：菜单本身可能就在宿主进程里，按模块白名单根本
// 认不出来（实测 menu_mod=0），所以直接问菜单要不要输入。
void refresh_menu_visibility() {
    const ExtAbi* ext = g_rt.ext;
    const bool open = ext != nullptr && ext->is_menu_open != nullptr &&
                      ext->is_menu_open() != 0;
    g_rt.menu_visible.store(open, std::memory_order_relaxed);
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

void sync_toggle_state() {
    if (g_rt.ext == nullptr || !g_rt.menu_ready) {
        return;
    }
    const bool block = g_rt.block.load(std::memory_order_relaxed);
    if (g_rt.toggle_item != 0u) {
        g_rt.ext->set_toggle_state(g_rt.toggle_item, block ? 1 : 0);
    }
    if (g_rt.icon_toggle != 0u) {
        g_rt.ext->set_toggle_state(g_rt.icon_toggle,
                                   g_rt.icon_block.load(std::memory_order_relaxed) ? 1 : 0);
    }
    if (g_rt.icon_test_toggle != 0u) {
        g_rt.ext->set_toggle_state(g_rt.icon_test_toggle,
                                   g_rt.icon_test.load(std::memory_order_relaxed) ? 1 : 0);
    }
    for (int kind = 0; kind < kKindCount; ++kind) {
        if (g_rt.camera_toggle[kind] != 0u) {
            g_rt.ext->set_toggle_state(
                g_rt.camera_toggle[kind],
                camera_flag(kind)->load(std::memory_order_relaxed) ? 1 : 0);
        }
    }
}

void drop_registration(bool unregister_items) {
    const ExtAbi* ext = g_rt.ext;
    if (ext != nullptr && unregister_items) {
        for (int kind = 0; kind < kKindCount; ++kind) {
            if (g_rt.camera_toggle[kind] != 0u) {
                ext->unregister_item(g_rt.camera_toggle[kind]);
            }
        }
        if (g_rt.state_row != 0u) {
            ext->unregister_item(g_rt.state_row);
        }
        if (g_rt.keymap_reload_item != 0u) {
            ext->unregister_item(g_rt.keymap_reload_item);
        }
        if (g_rt.toggle_item != 0u) {
            ext->unregister_item(g_rt.toggle_item);
        }
        if (g_rt.icon_toggle != 0u) {
            ext->unregister_item(g_rt.icon_toggle);
        }
        if (g_rt.icon_test_toggle != 0u) {
            ext->unregister_item(g_rt.icon_test_toggle);
        }
        if (g_rt.submenu != 0u) {
            ext->unregister_submenu(g_rt.submenu);
        }
    }
    g_rt.submenu = 0u;
    g_rt.toggle_item = 0u;
    g_rt.icon_toggle = 0u;
    g_rt.icon_test_toggle = 0u;
    g_rt.state_row = 0u;
    g_rt.keymap_reload_item = 0u;
    g_rt.state_label.clear();
    for (int kind = 0; kind < kKindCount; ++kind) {
        g_rt.camera_toggle[kind] = 0u;
    }
    g_rt.ext = nullptr;
    g_rt.menu_ready = false;
}

void apply_blocking(bool on, bool save) {
    if (on && !g_rt.hooks_ok) {
        if (!install_hooks()) {
            g_rt.block.store(false, std::memory_order_relaxed);
            sync_toggle_state();
            log("advance_control: 开启失败：无法安装输入钩子");
            return;
        }
    }
    g_rt.block.store(on, std::memory_order_relaxed);
    // 【屏蔽启动器按键图标】已经从菜单移除：高级控制一打开就立刻屏蔽（用游戏原版 Xbox
    // 图标），关闭时恢复启动器的图标。变量保留，ini 里仍可写 icon_block。
    g_rt.icon_block.store(on, std::memory_order_relaxed);
    g_icon_block.store(on, std::memory_order_relaxed);
    sync_toggle_state();
    if (save) {
        save_config();
    }
    log("advance_control: %s", on ? "高级控制已开启（游戏与启动器读不到输入）"
                                    : "高级控制已关闭（输入已恢复）");
    write_keymap_diag("block");
}

// 图标屏蔽是独立开关：只切换 detour 走原函数还是走启动器，和输入屏蔽互不影响。
void on_toggle(void* /*user*/, std::int32_t enabled) {
    // 菜单回调在渲染线程：只登记请求，真正装钩子 / 改状态在 tick 线程做。
    if (enabled != 0) {
        g_rt.pending.store(1, std::memory_order_relaxed);
    } else {
        g_rt.block.store(false, std::memory_order_relaxed);  // 先恢复输入，不留一帧延迟
        g_rt.pending.store(-1, std::memory_order_relaxed);
    }
}

void on_camera_toggle(void* user, std::int32_t enabled) {
    auto* pending = static_cast<std::atomic<int>*>(user);
    pending->store(enabled != 0 ? 1 : -1, std::memory_order_relaxed);
}

// 相机开关：true = 关闭该类场景的自动回正。四类共用一个钩子，钩子只在第一次
// 打开任意一个开关时安装，关闭开关不拆钩子（detour 里直接跳过）。
void apply_camera_toggle(int kind, bool on, bool save) {
    if (on && !g_cam_hooked && !install_camera_hook()) {
        camera_flag(kind)->store(false, std::memory_order_relaxed);
        sync_toggle_state();
        log("advance_control: 关闭%s摄像机自动回正开启失败（钩子未安装，原因见上面的日志）",
            kind_name(kind));
        return;
    }
    camera_flag(kind)->store(on, std::memory_order_relaxed);
    sync_toggle_state();
    if (save) {
        save_config();
    }
    log("advance_control: %s%s摄像机自动回正", on ? "已关闭" : "已恢复", kind_name(kind));
}

void VISE_CALL on_state_action(void*) {
    // 状态行只用于显示，按下不做任何事。
}

void VISE_CALL on_keymap_reload_action(void*) {
    ac_keymap::force_reload();
}

std::string compact_state(const vise_ps::PlayerState& st) {
    std::string out;
    if (st.in_vehicle()) {
        out = "载具·";
        out += vise_ps::vehicle_kind_name(st.vehicle_kind);
    } else {
        out = "步行";
    }

    static const struct {
        vise_ps::PFlag flag;
        const char* name;
    } kNames[] = {
        {vise_ps::kSprint, "冲刺"},       {vise_ps::kJump, "跳跃"},
        {vise_ps::kFall, "下落"},         {vise_ps::kClimb, "攀爬"},
        {vise_ps::kSwim, "游泳"},         {vise_ps::kDive, "下潜"},
        {vise_ps::kUnderwater, "水下"},   {vise_ps::kParachute, "跳伞"},
        {vise_ps::kRagdoll, "布娃娃"},    {vise_ps::kDead, "死亡"},
        {vise_ps::kIncapacitated, "失能"}, {vise_ps::kArmed, "持枪"},
        {vise_ps::kAiming, "瞄准"},       {vise_ps::kTargeting, "锁定"},
        {vise_ps::kCombat, "战斗"},       {vise_ps::kMelee, "近战"},
        {vise_ps::kActionMode, "潜行"},   {vise_ps::kEnteringCover, "进掩体"},
        {vise_ps::kAimingFromCover, "掩体瞄准"}, {vise_ps::kCarrying, "搬运"},
        {vise_ps::kJumpingOutOfVehicle, "跳车"}, {vise_ps::kSittingInVehicle, "坐姿"},
    };

    int used = 0;
    for (const auto& entry : kNames) {
        if (st.has(entry.flag) && used < 6) {
            out += ' ';
            out += entry.name;
            ++used;
        }
    }
    return out;
}

// ext ABI 没有 set_label：换文字只能重新注册这一行。菜单页面行数少（<= 阈值），
// vise-menu 每帧都会重建，所以重新注册后下一帧就能看到新文字。
void refresh_state_row() {
    if (g_rt.ext == nullptr || !g_rt.menu_ready) {
        return;
    }
    vise_ps::PlayerState st;
    std::string label = "状态：未读到玩家";
    if (g_rt.state_reader.poll(st)) {
        label = "状态：";
        label += compact_state(st);
        if (g_state_debug.load(std::memory_order_relaxed) && g_rt.host != nullptr &&
            st.ped.valid()) {
            const auto raw_int = [&st](std::uint64_t hash) -> int {
                vise::NativeCall call;
                call.push_u64(st.ped.lo);
                call.push_u64(st.ped.hi);
                if (vise::Host(g_rt.host).invoke_native(hash, call) != VISE_OK) {
                    return -1;
                }
                return call.return_i32(0);
            };
            const int stealth_raw = raw_int(0x2F7A08BAFF18CB97ull);
            const int stealth_want = raw_int(0x518ED3FC144DF729ull);
            const int ped_mode = raw_int(0xC70D608404473FE8ull);
            const int combat_mov = raw_int(0x03514C0A2156DBEDull);
            const int combat_stance = raw_int(0xE986E78B94B9F40Full);
            char debug_text[256] = {};
            std::snprintf(debug_text, sizeof debug_text,
                          "潜行原生=%d 想潜=%d 模式=%d 战斗=%d 姿态=%d 载具类=%d "
                          "模型=0x%X 自行车=%d 摩托=%d 伞=%d 手机=%d(%d) flags=0x%X 菜单=%d",
                          stealth_raw, stealth_want, ped_mode, combat_mov, combat_stance,
                          st.vehicle_class, static_cast<unsigned>(st.vehicle_model),
                          st.is_bicycle ? 1 : 0, st.is_motorcycle ? 1 : 0,
                          st.parachute_state, st.phone_active ? 1 : 0, st.phone_state,
                          static_cast<unsigned>(st.flags),
                          g_menu_open.load(std::memory_order_relaxed) ? 1 : 0);
            label += " [";
            label += debug_text;
            label += "]";

            // 每 1 秒把同一组值写进日志，用户不用盯着菜单里的小字抄。
            static double last_debug_log = 0.0;
            if (g_rt.clock - last_debug_log >= 1.0) {
                last_debug_log = g_rt.clock;
                log("状态调试: %s", debug_text);
            }
        }
    }
    if (label == g_rt.state_label) {
        return;
    }

    if (g_rt.state_row != 0u) {
        g_rt.ext->unregister_item(g_rt.state_row);
        g_rt.state_row = 0u;
    }
    if (g_rt.ext->register_action(kPageId, label.c_str(),
                                  "每 0.5 秒刷新一次（只读，来自 player_state.hpp）",
                                  &on_state_action, nullptr, &g_rt.state_row) != VISE_OK) {
        g_rt.state_row = 0u;
        return;
    }
    g_rt.state_label = label;
}

bool register_menu() {
    HMODULE module = nullptr;
    const ExtAbi* ext = query_menu_abi(&module);
    if (ext == nullptr) {
        return false;
    }
    if (ext->register_submenu(kPageId, kPageTitle, kPageDesc, &g_rt.submenu) != VISE_OK) {
        g_rt.submenu = 0u;
        return false;
    }

    bool ok = ext->register_toggle(
                  kPageId, "开启高级控制",
                  "开启后键盘、鼠标和手柄输入全部屏蔽，只保留 VISE 菜单与 F4 热键；"
                  "关闭立即恢复。紧急关闭热键：Ctrl+Alt+Shift+F12。",
                  g_rt.block.load(std::memory_order_relaxed) ? 1 : 0, &on_toggle, nullptr,
                  &g_rt.toggle_item) == VISE_OK;
    if (!ok) {
        g_rt.ext = ext;
        g_rt.menu_ready = true;
        drop_registration(true);
        return false;
    }

    if (ext->register_toggle(
            kPageId, "图标替换测试（全换成测试图片）",
            "把按键图标换成一张测试图片：优先读插件目录的 advance_control-test-icon.png"
            "（也支持 .jpg / .bmp），没有就用内置四色图案。要配合【图标屏蔽】使用：屏蔽打开后"
            "再开测试，影片换成测试图片（包括设置页）；关掉测试回到原版。屏蔽关着时测试打不开。"
            "所有图标用同一尺寸、保持图片比例。游戏加载影片时，插件把每个图标的图形改写成测试"
            "图片的色块拼图，并以 vise_test.input_icons.Main_Button_<N> 的类名重新导出；"
            "getDefinition 钩子把原图标类的查询重定向过去。打开后重新加载的界面（包括设置页）"
            "显示测试图片。默认关闭。",
            g_rt.icon_test.load(std::memory_order_relaxed) ? 1 : 0, &on_icon_test_toggle, nullptr,
            &g_rt.icon_test_toggle) != VISE_OK) {
        g_rt.ext = ext;
        g_rt.menu_ready = true;
        drop_registration(true);
        return false;
    }

    static const char* const kLabels[kKindCount] = {
        "关闭步行摄像机自动回正",
        "关闭地面载具摄像机自动回正",
        "关闭飞机摄像机自动回正",
        "关闭船/潜艇摄像机自动回正",
    };
    static const char* const kDescriptions[kKindCount] = {
        "步行时每帧调用 auto_centre_update(0x00B69900) 后，把朝向/俯仰按回调用前的值，"
        "并清空四个回正弹簧；松开鼠标后步行相机不再自己转回去。默认打开。",
        "汽车、摩托、自行车等地面载具同样按住朝向/俯仰并清空回正弹簧，转弯或松开鼠标后"
        "镜头不再自己回正。默认打开。",
        "飞机和直升机的跟随相机也走同一个函数，按住后视角不再被自动拉回机头方向。默认打开。",
        "船和潜艇同理，松开鼠标后镜头保持在你转到的方向。默认打开。",
    };
    for (int kind = 0; kind < kKindCount; ++kind) {
        if (ext->register_toggle(kPageId, kLabels[kind], kDescriptions[kind],
                                 camera_flag(kind)->load(std::memory_order_relaxed) ? 1 : 0,
                                 &on_camera_toggle, &g_rt.camera_pending[kind],
                                 &g_rt.camera_toggle[kind]) != VISE_OK) {
            g_rt.ext = ext;
            g_rt.menu_ready = true;
            drop_registration(true);
            return false;
        }
    }

    g_rt.ext = ext;
    g_rt.menu_ready = true;
    if (ext->register_action(kPageId, "状态：读取中…",
                             "每 0.5 秒刷新一次（只读，来自 player_state.hpp）",
                             &on_state_action, nullptr, &g_rt.state_row) != VISE_OK) {
        drop_registration(true);
        return false;
    }
    g_rt.state_label = "状态：读取中…";
    if (ext->register_action(kPageId, "热重载按键绑定（keymap.ini）",
                             "改完 keymap.ini 存盘即可自动生效（插件每秒检查一次文件时间）；"
                             "点这一行也可以立即重载。映射只在【高级控制】打开时生效："
                             "屏蔽其它启动器的输入，游戏只收到这张表合成的按键。"
                             "按键支持 A-Z、0-9、F1-F24、Space、Shift、"
                             "Ctrl、Alt、鼠标 Mouse1-Mouse5、滚轮 WheelUp/WheelDown 等，多个键用逗号隔开。",
                             &on_keymap_reload_action, nullptr,
                             &g_rt.keymap_reload_item) != VISE_OK) {
        drop_registration(true);
        return false;
    }
    log("advance_control: 高级控制菜单已注册（vise-menu ABI 1.%u）",
        static_cast<unsigned>(ext->abi_minor));
    return true;
}
