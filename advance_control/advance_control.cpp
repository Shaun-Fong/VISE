// advance_control.asi — 【高级控制】：屏蔽游戏 / 启动器的键鼠与手柄输入。
//
// 打开后在本进程内挂钩 user32 的键盘、鼠标读取和 XInput：
//   - 启动器（larp、Victory 等）的键鼠映射、鼠标镜头读不到输入；
//   - 游戏自己的键盘 / 鼠标 / 手柄输入同样被挡掉；
//   - VISE 菜单（vise-menu.asi）、vise_core.dll 和本插件自己的读取按调用方模块放行，
//     所以菜单热键、菜单导航和日志里的调试状态都正常。
//
// 菜单里有六个开关：「开启高级控制」、独立的「屏蔽启动器按键图标」，以及步行 /
// 地面 / 飞机 / 船四类摄像机的自动回正开关，外加一行动态状态。图标屏蔽只切换
// 游戏加载按键提示影片时走原版（Xbox 图标）还是走启动器重画，和输入屏蔽无关，
// 所以可以边正常游玩边验证；相机开关默认打开（默认关闭自动回正），互不影响；
// 输入屏蔽时紧急恢复用热键 Ctrl+Alt+Shift+F12。
//
// 钩子用 MinHook（BSD-2-Clause，见 third_party/minhook）。参考实现：
// D:\GTA6WorkSpace\scripthook-vi\samples\better_control\better_control.cpp
//
// INI：插件同目录的 advance_control.ini
// （enabled / debug / icon_block / camera_walk_disable / camera_ground_disable /
//   camera_air_disable / camera_boat_disable）。icon_block=1 表示启动即屏蔽图标。

#include <vise.hpp>

#include <Windows.h>
#include <psapi.h>
#include <wincodec.h>
#include <xinput.h>
#include <GameInput.h>

#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "player_state.hpp"
#include "advance_abc.hpp"
#include "keymap.hpp"

#ifndef MH_STATIC
#define MH_STATIC
#endif
#include "MinHook.h"

#include <intrin.h>

#include "ac_common.hpp"

void write_keymap_diag(const char* reason);

// ---------------------------------------------------------------------------
// tick
// ---------------------------------------------------------------------------

SHORT real_key_state(int vk) {
    return g_real_get_async_key != nullptr ? g_real_get_async_key(vk) : GetAsyncKeyState(vk);
}

void check_panic_hotkey() {
    const bool down = (real_key_state(VK_CONTROL) & 0x8000) != 0 &&
                      (real_key_state(VK_MENU) & 0x8000) != 0 &&
                      (real_key_state(VK_SHIFT) & 0x8000) != 0 &&
                      (real_key_state(VK_F12) & 0x8000) != 0;
    if (down && !g_rt.combo_was_down && g_rt.block.load(std::memory_order_relaxed)) {
        log("advance_control: 检测到紧急关闭组合键，恢复输入");
        apply_blocking(false, true);
    }
    g_rt.combo_was_down = down;
}

void log_status() {
    int keys = 0;
    for (int vk = 1; vk < 255; ++vk) {
        if ((real_key_state(vk) & 0x8000) != 0) {
            ++keys;
        }
    }
    DWORD pad_result = ERROR_DEVICE_NOT_CONNECTED;
    XINPUT_STATE state{};
    if (g_real_xinput_get_state != nullptr) {
        pad_result = g_real_xinput_get_state(0, &state);
    }
    const bool pad_connected = pad_result == ERROR_SUCCESS;
    char pad_text[64]{};
    if (pad_connected) {
        std::snprintf(pad_text, sizeof(pad_text), "已连接 按键=0x%04X",
                      static_cast<unsigned>(state.Gamepad.wButtons));
    } else {
        std::snprintf(pad_text, sizeof(pad_text), "未连接");
    }
    log("advance_control: 屏蔽中 键盘按下=%d 手柄=%s", keys, pad_text);
}

// 相机钩子是否真的在按住，是判断“为什么没效果”的关键：只要计数在涨，说明
// detour 每帧都进了；计数不涨就是钩子没命中（模块 / 偏移问题）。
void log_camera_status() {
    if (!g_cam_hooked) {
        return;
    }
    bool changed = false;
    std::uint32_t delta[kKindCount]{};
    for (int kind = 0; kind < kKindCount; ++kind) {
        const auto holds = g_rt.camera_holds[kind].load(std::memory_order_relaxed);
        delta[kind] = holds - g_rt.reported_holds[kind];
        if (delta[kind] != 0) {
            changed = true;
        }
        g_rt.reported_holds[kind] = holds;
    }
    if (!changed) {
        return;
    }
    const int kind = g_rt.vehicle_kind.load(std::memory_order_relaxed);
    log("相机: 最近 2 秒按住 步行 %u / 地面载具 %u / 飞机 %u / 船 %u"
        "（开关 步行=%s 地面=%s 飞机=%s 船=%s，上下文=%s）",
        static_cast<unsigned>(delta[kKindWalking]), static_cast<unsigned>(delta[kKindGround]),
        static_cast<unsigned>(delta[kKindAircraft]), static_cast<unsigned>(delta[kKindBoat]),
        g_rt.camera_walk_disable.load(std::memory_order_relaxed) ? "开" : "关",
        g_rt.camera_ground_disable.load(std::memory_order_relaxed) ? "开" : "关",
        g_rt.camera_air_disable.load(std::memory_order_relaxed) ? "开" : "关",
        g_rt.camera_boat_disable.load(std::memory_order_relaxed) ? "开" : "关",
        kind_name(kind));
}

// detour 在相机的自旋锁里跑，不能调原生 / 读 ECS；所以在 tick 线程每 0.25 秒
// 判一次「步行 / 地面载具 / 飞机 / 船」，结果放进原子变量给 detour 读。
// 读不到时保留上一次的结果，避免过隧道 / 切场景时误切开关。
void set_vehicle_kind(int kind, bool known) {
    if (kind < 0 || kind >= kKindCount) {
        kind = kKindWalking;
    }
    const int previous = g_rt.vehicle_kind.exchange(kind, std::memory_order_relaxed);
    const bool first = !g_rt.context_known.exchange(true, std::memory_order_relaxed);
    if (known && (first || previous != kind)) {
        log("相机: 上下文 = %s（换开关后立即生效）", kind_name(kind));
    }
}

void update_vehicle_kind() {
    // 优先用 ECS 内存判定：原生 PLAYER_PED_ID + IS_PED_IN_ANY_VEHICLE 在这台
    // 机器上即使坐在车里也一直返回“步行”（日志里上下文从不变化），而 ECS 的
    // 数据是相机线程那一份，最接近游戏自己的判断；载具类型也只能从 ECS 读。
    const auto* game_base =
        reinterpret_cast<const std::uint8_t*>(g_game_base.load(std::memory_order_acquire));
    if (game_base != nullptr) {
        bool known = false;
        EcsDiag diag{};
        const int kind = ecs_vehicle_kind(game_base, &known, &diag);
        if (known) {
            if (!g_rt.context_source_logged) {
                g_rt.context_source_logged = true;
                log("相机: 步行/载具判定改用 ECS 内存（LOCAL_PLAYER + 模型类型），不再依赖原生");
            }
            if (!g_rt.ecs_diag_logged) {
                g_rt.ecs_diag_logged = true;
                log("相机: ECS 诊断 player=0x%llX handle=0x%08X comp47=%s0x%llX flags=0x%X "
                    "veh=0x%llX model_type=0x%X -> %s",
                    static_cast<unsigned long long>(diag.player),
                    static_cast<unsigned>(diag.handle),
                    diag.comp_found ? "" : "(未找到)",
                    static_cast<unsigned long long>(diag.comp_vehicle),
                    static_cast<unsigned>(diag.flags),
                    static_cast<unsigned long long>(diag.vehicle),
                    static_cast<unsigned>(diag.model_type), kind_name(kind));
            }
            set_vehicle_kind(kind, true);
            return;
        }
        if (!g_rt.ecs_fail_logged && g_rt.clock > 10.0) {
            g_rt.ecs_fail_logged = true;
            log("相机: ECS 读不到 LOCAL_PLAYER（偏移与 1.0.2.1 不一致？），退回原生判定");
        }
    }
    if (g_rt.host == nullptr) {
        return;
    }
    vise::Host api(g_rt.host);
    vise::NativeCall call;
    if (api.invoke_native(kHashPlayerPedId, call) != VISE_OK) {
        if (!g_rt.native_error_logged) {
            g_rt.native_error_logged = true;
            log("相机: 调用 PLAYER_PED_ID 失败，无法判断步行 / 载具，暂时按步行处理");
        }
        return;
    }
    const std::int64_t ped = call.return_i64(0);
    if (ped == 0) {
        // 还没生成玩家（加载中 / 主菜单）：当作步行，避免误用载具开关。
        if (!g_rt.ped_zero_logged) {
            g_rt.ped_zero_logged = true;
            log("相机: PLAYER_PED_ID 返回 0（ECS 也读不到本地玩家），暂时按步行处理");
        }
        set_vehicle_kind(kKindWalking, true);
        return;
    }
    g_rt.ped_zero_logged = false;
    call.reset();
    call.push_i64(ped);
    call.push_bool(false);
    if (api.invoke_native(kHashIsPedInAnyVehicle, call) != VISE_OK) {
        if (!g_rt.native_error_logged) {
            g_rt.native_error_logged = true;
            log("相机: 调用 IS_PED_IN_ANY_VEHICLE 失败，无法判断步行 / 载具，暂时按步行处理");
        }
        return;
    }
    g_rt.native_error_logged = false;
    // 原生路径只能给出“在不在载具里”，分不出发飞机还是船，按地面载具处理。
    set_vehicle_kind(call.return_bool(0) ? kKindGround : kKindWalking, true);
}

// ---------------------------------------------------------------------------
// 按键映射：把玩家状态折算成 11 张键位表里的一张。
// 优先级：手机 > 菜单 > 电台（允许的表里按住 DpadLeft 时，松开退出）>
//         跳伞 > 游泳 > 自行车 > 载具（空中 / 地面）> 瞄准 > 近战 > 步行。
// 瞄准 / 近战只在步行时生效：坐在载具里按 LT 仍然是载具那一套。
// 手机排最前：手机 UI 打开时输入全归手机（在车里、跳伞前掏手机都一样），
// 手机拿在手上的判断全部由 PlayerState 负责（手机任务 / 手机相机 / 旧原生 / 手机道具）。
// 0.17.18 起不再用泛化的“锁定 + 搬运”推测手机：普通搬运 + 瞄准会被误判成手机，而且
// 切到 [phone] 后 LT 不再是瞄准键，锁定消失又会切回 on_foot，造成 150ms 级的往复震荡。
// ---------------------------------------------------------------------------
ac_keymap::State keymap_state_for(const vise_ps::PlayerState& st) {
    const auto has = [&st](vise_ps::PFlag flag) { return st.has(flag); };
    if (st.phone_table_active()) {
        return ac_keymap::State::Phone;
    }
    if (has(vise_ps::kParachute) || st.parachute_state == 1 || st.parachute_state == 2) {
        return ac_keymap::State::Parachute;
    }
    if (has(vise_ps::kSwim) || has(vise_ps::kDive) || has(vise_ps::kUnderwater)) {
        return ac_keymap::State::Swimming;
    }
    if (st.is_bicycle || st.vehicle_kind == vise_ps::VehicleKind::Bicycle) {
        return ac_keymap::State::Bicycle;
    }
    if (st.in_vehicle()) {
        return st.vehicle_kind == vise_ps::VehicleKind::Aircraft ? ac_keymap::State::VehicleAir
                                                                 : ac_keymap::State::VehicleLand;
    }
    if (has(vise_ps::kAiming) || has(vise_ps::kTargeting)) {
        return ac_keymap::State::Aiming;
    }
    if (has(vise_ps::kMelee)) {
        return ac_keymap::State::Melee;
    }
    return ac_keymap::State::OnFoot;
}

// 按住 DpadLeft 会打开电台界面的基态。瞄准时 DpadLeft 是换肩、菜单/手机里是导航、
// 自行车没有电台，这些状态不能触发 [radio]。
bool radio_base_allowed(ac_keymap::State state) {
    switch (state) {
        case ac_keymap::State::OnFoot:
        case ac_keymap::State::VehicleLand:
        case ac_keymap::State::VehicleAir:
        case ac_keymap::State::Swimming:
        case ac_keymap::State::Parachute:
            return true;
        default:
            return false;
    }
}

// 游戏菜单检测（不是 F4 那个 VISE 菜单）：启动器主菜单和游戏内暂停菜单通常会让
// 系统光标显示出来，但改装车等游戏内自绘界面不一定；相机是否停滞、ECS 是否读到
// 玩家也只是启发式。0.17.11 起再直接读 HUD Screen Table 的 ShopMenu / PauseMenu
// 可见性，作为 [menu] 的显式证据；0.17.25 起再读 Out-of-Play 暂停/前端标志（地图等
// 不一定让 HUD 菜单屏幕可见）。原有光标 / 相机 / ECS 判据保留，VISE 菜单开着时不算。
// 每个条件都记进诊断文件，哪条不满足能直接看出来。
std::atomic<bool> g_menu_open{false};
std::atomic<unsigned> g_gmenu_bits{0};
std::atomic<unsigned> g_gmenu_oop_mask{0};
std::atomic<unsigned long long> g_gmenu_cam_idle{0};

struct MenuProbe {
    bool shown = false;
    bool inside = false;
    bool fg_ours = false;
    bool win_visible = false;
    bool state_ok = false;
    unsigned long long cam_idle = 0;
    bool open = false;
};

// 前台窗口不是本进程时（比如玩家切出去看网页），退回到本进程第一个可见窗口。
HWND our_visible_window() {
    struct Context {
        DWORD pid;
        HWND found;
    } context{GetCurrentProcessId(), nullptr};
    EnumWindows(
        [](HWND hwnd, LPARAM param) -> BOOL {
            auto* ctx = reinterpret_cast<Context*>(param);
            DWORD pid = 0;
            GetWindowThreadProcessId(hwnd, &pid);
            if (pid == ctx->pid && IsWindowVisible(hwnd) != 0) {
                ctx->found = hwnd;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&context));
    return context.found;
}

MenuProbe probe_menu(bool state_ok) {
    MenuProbe probe;
    probe.state_ok = state_ok;
    CURSORINFO cursor{};
    cursor.cbSize = sizeof(cursor);
    POINT pos{};
    const bool got_cursor = GetCursorInfo(&cursor) != 0;
    if (got_cursor) {
        probe.shown = (cursor.flags & CURSOR_SHOWING) != 0;
        pos = cursor.ptScreenPos;
    }
    HWND window = GetForegroundWindow();
    if (window != nullptr) {
        DWORD pid = 0;
        GetWindowThreadProcessId(window, &pid);
        probe.fg_ours = pid == GetCurrentProcessId();
    }
    if (!probe.fg_ours) {
        window = our_visible_window();
    }
    RECT rect{};
    if (window != nullptr && GetWindowRect(window, &rect) != 0) {
        probe.win_visible = IsWindowVisible(window) != 0;
        probe.inside = got_cursor && PtInRect(&rect, pos) != 0;
    }
    // 启动器主菜单用的是自绘光标，系统光标是隐藏的，所以“光标可见”只能当加分项。
    // 真正可靠的信号是：世界还没起来（ECS 读不到）或者相机更新停了（暂停/菜单）。
    const unsigned long long last_cam = g_camera_last_ms.load(std::memory_order_relaxed);
    const unsigned long long now_ms = GetTickCount64();
    const unsigned long long cam_idle = last_cam == 0 ? 0xFFFFFFFFull : (now_ms - last_cam);
    probe.cam_idle = cam_idle;
    const bool world_ready = state_ok;
    const bool camera_stalled = g_cam_hooked && (last_cam == 0 || cam_idle > 700ull);
    const bool cursor_menu = probe.shown && probe.inside && probe.win_visible;
    // 游戏自己的暂停/商店菜单屏幕：直接读 HUD Screen Table，不依赖系统光标和相机。
    const unsigned screen_mask = game_menu_screen_mask();
    const bool screen_menu = (screen_mask & (kGameMenuScreenShop | kGameMenuScreenPause)) != 0;
    // 0.17.25：地图/暂停界面不一定让 PauseMenu 屏幕可见；Out-of-Play 暂停标志非零也直接判菜单。
    const unsigned oop_mask = game_menu_out_of_play_mask();
    const bool oop_menu = oop_mask != 0;
    // F4 菜单开着时不切到游戏菜单状态：两个菜单归两套逻辑。
    probe.open = !g_rt.menu_visible.load(std::memory_order_relaxed) &&
                 (!world_ready || camera_stalled || cursor_menu || screen_menu || oop_menu);
    unsigned bits = 0;
    bits |= probe.shown ? 1u : 0u;
    bits |= probe.inside ? 2u : 0u;
    bits |= probe.fg_ours ? 4u : 0u;
    bits |= probe.open ? 8u : 0u;
    bits |= state_ok ? 16u : 0u;
    bits |= camera_stalled ? 32u : 0u;
    bits |= cursor_menu ? 64u : 0u;
    bits |= (screen_mask & kGameMenuScreenShop) != 0 ? 128u : 0u;
    bits |= (screen_mask & kGameMenuScreenPause) != 0 ? 256u : 0u;
    g_gmenu_bits.store(bits, std::memory_order_relaxed);
    g_gmenu_oop_mask.store(oop_mask, std::memory_order_relaxed);
    g_gmenu_cam_idle.store(cam_idle, std::memory_order_relaxed);
    return probe;
}

bool detect_menu_open(bool state_ok) {
    return probe_menu(state_ok).open;
}

void poll_keymap_state(bool allow_radio_enter) {
    vise_ps::PlayerState st;
    const bool state_ok = g_rt.state_reader.poll(st);
    if (state_ok) {
        g_rt.world_ready.store(true, std::memory_order_relaxed);
    }
    g_rt.ps_text = state_ok ? st.describe() : std::string("状态: 无效（没读到玩家）");
    const bool menu_open = detect_menu_open(state_ok);
    g_menu_open.store(menu_open, std::memory_order_relaxed);
    // 手机 UI 的注册对象是“界面打开”的信号；手机拿在手上的判断由 PlayerState 提供。
    // 手机优先于菜单检测和 !state_ok：
    // - 0.17.7：phone home 钩子，UI 打开时优先 [phone]；
    // - 0.17.14：拿出手机并锁定目标（AI爽窥 / 车辆解锁）也按手机，复用 [phone] 表；
    // - 0.17.15：实机锁定中 phone_in_use() 也可能为 0，加 phone_lock_mode() 兜底；
    // - 0.17.16：实机取消锁定后手机还在手里，但 UI 钩子已清零、锁定标志消失，只剩
    //   步行 + 搬运；phone_in_use() 改含 IS_PED_RUNNING_MOBILE_PHONE_TASK，拿着手机就
    //   压过菜单，否则会掉回 on_foot（退出键被按成步行表的 LCtrl）；
    // - 0.17.17：手机相机（AI爽窥）也并入 phone_in_use()；
    // - 0.17.18：实机旧兜底把“搬运 + 锁定”误当成手机，而且切到 [phone] 后 Mouse2(LT)
    //   不再映射到瞄准，锁定标志消失又切回 on_foot，形成 150ms 级震荡。移除该兜底，
    //   改用“当前手持/搬运实体的模型 == 手机模型”的持久手机道具信号。
    // - 0.17.20：手机图标在 0.17.19 日志里仍会在状态轮询前 14-45ms 被查询，
    //   所以手机进出改为每个 tick 用 poll_phone 快速探测，不再等 150ms 轮询。
    const bool phone_held = state_ok && st.phone_table_active();
    const bool phone_open = phone_ui_open() || phone_held;
    const ac_keymap::State current = ac_keymap::state();
    const ac_keymap::State base =
        state_ok ? keymap_state_for(st) : ac_keymap::State::OnFoot;
    ac_keymap::State next = ac_keymap::State::OnFoot;
    if (phone_open) {
        g_menu_open.store(false, std::memory_order_relaxed);
        next = ac_keymap::State::Phone;
    } else if (menu_open) {
        next = ac_keymap::State::Menu;
    } else if (state_ok) {
        next = base;
        const bool dpad_left = ac_keymap::sampled_button_down(ac_keymap::kDpadLeft);
        if (current == ac_keymap::State::Radio && dpad_left && radio_base_allowed(base)) {
            // DpadLeft 还按着：电台界面没关，继续用进入时的基态表，不能切回载具表
            // 把 DpadLeft 换掉。
            next = ac_keymap::State::Radio;
        } else if (current != ac_keymap::State::Radio && allow_radio_enter && dpad_left &&
                   !g_rt.menu_visible.load(std::memory_order_relaxed) &&
                   radio_base_allowed(base)) {
            ac_keymap::set_radio_base_state(base);
            next = ac_keymap::State::Radio;
        }
    }
    ac_keymap::set_state(next);
    if (state_ok) {
        // 菜单里的状态行已经移除；映射状态或玩家状态文字变化时在游戏里弹 GameUI toast。
        // 开头附映射状态在 keymap.ini 里的段名（如 [on_foot] / [menu] / [phone]）。
        gameui_note_state_text(ac_keymap::state_key(next), compact_player_state(st));
    }
}

// 把状态切换写进日志和诊断文件。快速手机探测绕过了 150ms 轮询，也必须走这里，
// 否则新日志里会看不到手机切换发生在图标查询之前还是之后。
void note_keymap_state_change() {
    const ac_keymap::State current = ac_keymap::state();
    if (current == g_rt.keymap_state) {
        return;
    }
    g_rt.keymap_state = current;
    if (g_rt.clock >= g_rt.next_keymap_log) {
        g_rt.next_keymap_log = g_rt.clock + 2.0;
        log("按键映射: 状态表 → %s", ac_keymap::state_name(current));
    }
    // 每次切换都写完整诊断。原来 write_keymap_diag("state") 也在上面的 2 秒
    // 日志节流里，0.15s 一次的 phone/on_foot 来回切换会被吞掉，事后看文件会
    // 误以为状态一直没变（0.17.16 实机日志里手机状态只零星出现，就是这个原因）。
    write_keymap_diag("state");
}

// 每个 tick 都探测手机：AI爽窥打开时手机任务/手机道具会先于图标查询出现，
// 150ms 轮询会让同一批图标有的按步行解析、有的按手机解析（0.17.19 实机日志）。
// 只读手机字段，且只在脚本 tick 线程调用；getDefinition 钩子里绝对不能调原生。
bool fast_phone_active() {
    if (phone_ui_open()) {
        return true;
    }
    vise_ps::PlayerState st;
    if (!g_rt.state_reader.poll_phone(st)) {
        return false;
    }
    return st.phone_table_active();
}

// 游戏暂停/商店菜单屏幕（设置菜单位于暂停菜单里）和 Out-of-Play 暂停/前端标志用
// 每帧显式探测。图标影片在菜单打开时就会按当前状态取键，等 0.15s 完整轮询会被烤成
// 进入菜单前的按钮；手机在 0.17.20、HUD 菜单屏幕在 0.17.23、Out-of-Play 标志在
// 0.17.25 起每 tick 快检。F4 的 VISE 菜单不算。
bool fast_game_menu_screen_open() {
    if (g_rt.menu_visible.load(std::memory_order_relaxed)) {
        return false;
    }
    if (game_menu_out_of_play_mask() != 0) {
        return true;
    }
    const unsigned mask = game_menu_screen_mask();
    return (mask & (kGameMenuScreenShop | kGameMenuScreenPause)) != 0;
}

// 按键映射诊断：把“当前状态表 / 合成出来的手柄状态 / 每条绑定按键的按下情况”
// 追加写到 advance_control-keymap.txt，不用猜日志就能确认映射有没有生效。
// 进程里已加载的输入相关模块（诊断用）：名字里带 input/hid/sdl/steam/x360 的都列出来。
std::string input_module_list() {
    static std::string cached;
    if (!cached.empty()) {
        return cached;
    }
    HMODULE modules[512]{};
    DWORD needed = 0;
    if (EnumProcessModules(GetCurrentProcess(), modules, sizeof(modules), &needed) == 0) {
        return {};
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
        char name[128]{};
        WideCharToMultiByte(CP_UTF8, 0, base, -1, name, sizeof(name), nullptr, nullptr);
        std::string lower(name);
        for (char& character : lower) {
            character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
        }
        if (lower.find("input") == std::string::npos && lower.find("hid") == std::string::npos &&
            lower.find("sdl") == std::string::npos &&
            lower.find("steam") == std::string::npos &&
            lower.find("x360") == std::string::npos) {
            continue;
        }
        if (!cached.empty()) {
            cached += ", ";
        }
        cached += name;
    }
    return cached;
}

std::atomic<unsigned long long> g_diag_last_hash{0};
std::atomic<double> g_diag_last_write{0.0};

// 前台窗口属于别的进程时，把那个进程的 exe 名字查出来（判断菜单是不是在另一个进程里）。
std::string process_image_name(DWORD pid) {
    if (pid == 0) {
        return {};
    }
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (process == nullptr) {
        return {};
    }
    wchar_t path[MAX_PATH]{};
    DWORD size = MAX_PATH;
    std::string name;
    if (QueryFullProcessImageNameW(process, 0, path, &size) != 0) {
        const wchar_t* base = path;
        for (const wchar_t* cursor = path; *cursor != L'\0'; ++cursor) {
            if (*cursor == L'\\' || *cursor == L'/') {
                base = cursor + 1;
            }
        }
        name = utf8_from_wide(base);
    }
    CloseHandle(process);
    return name;
}

// 诊断文件表头的第一行。版本变了就把旧日志清掉重写：一直往旧文件追加的话，
// 表头会永远停在装第一版时的版本号上，看日志的人会以为跑的还在老版本。
constexpr char kDiagHeader[] = "# advance_control 0.17.25";

void write_keymap_diag(const char* reason) {
    if (!g_rt.debug.load(std::memory_order_relaxed)) {
        return;
    }
    const std::wstring path = data_path(L"advance_control-keymap.txt");
    if (path.empty()) {
        return;
    }
    // 有变化才写：把状态表、合成出的手柄、按键按下状态和各类计数的“有没有动过”
    // 压成一个哈希，和上次写过的一样就直接返回。事件型写入（block/load/state）
    // 不受限，保证关键节点一定留一条。
    const bool event = std::strcmp(reason, "tick") != 0;
    {
        unsigned long long hash = 1469598103934665603ull;
        auto mix = [&hash](unsigned long long value) {
            hash ^= value;
            hash *= 1099511628211ull;
        };
        mix(blocking() ? 1ull : 0ull);
        mix(ac_keymap::loaded() ? 1ull : 0ull);
        mix(g_menu_open.load(std::memory_order_relaxed) ? 1ull : 0ull);
        mix(phone_ui_open() ? 1ull : 0ull);
        mix(phone_hooks_active() ? 1ull : 0ull);
        mix(g_gmenu_bits.load(std::memory_order_relaxed));
        mix(g_gmenu_oop_mask.load(std::memory_order_relaxed));
        for (const char c : ac_keymap::describe()) {
            mix(static_cast<unsigned char>(c));
        }
        auto moved = [&mix](unsigned long long value) { mix(value != 0 ? 1ull : 0ull); };
        moved(g_xinput_block_calls.load(std::memory_order_relaxed));
        moved(g_keymap_applied.load(std::memory_order_relaxed));
        moved(g_gi_read_mouse.load(std::memory_order_relaxed));
        moved(g_gi_read_gamepad.load(std::memory_order_relaxed));
        moved(g_gi_read_keyboard.load(std::memory_order_relaxed));
        moved(g_gi_mouse_calls.load(std::memory_order_relaxed));
        moved(g_gi_mouse_zeroed.load(std::memory_order_relaxed));
        moved(g_gi_raw_calls.load(std::memory_order_relaxed));
        moved(g_dinput8_calls.load(std::memory_order_relaxed));
        moved(g_kb_calls.load(std::memory_order_relaxed));
        moved(g_raw_seen.load(std::memory_order_relaxed));
        moved(g_raw_mouse_pass.load(std::memory_order_relaxed));
        if (!event) {
            // 内容没变也每 2 秒写一条：菜单/界面上什么都不动的时候（比如刚启动还没读
            // 到玩家），只看“有没有变化”会让文件停在加载那一块，事后完全看不出来
            // 图标请求到底来过没有。调试时要的就是这条时间线。
            const bool changed = hash != g_diag_last_hash.load(std::memory_order_relaxed);
            const double idle =
                g_rt.clock - g_diag_last_write.load(std::memory_order_relaxed);
            if (!changed && idle < 2.0) {
                return;
            }
            if (changed && idle < 1.0) {
                return;
            }
        }
        g_diag_last_hash.store(hash, std::memory_order_relaxed);
        g_diag_last_write.store(g_rt.clock, std::memory_order_relaxed);
    }
    // 文件超过 1 MB 就清空重来，避免长时间游玩把磁盘写满。
    WIN32_FILE_ATTRIBUTE_DATA info{};
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info) != 0 &&
        info.nFileSizeHigh == 0 && info.nFileSizeLow > 1024u * 1024u) {
        std::FILE* truncate = nullptr;
        if (_wfopen_s(&truncate, path.c_str(), L"wb") == 0 && truncate != nullptr) {
            std::fclose(truncate);
        }
    }
    // 新文件（或旧版本留下的无 BOM 文件）先清空，后面会补 UTF-8 BOM + 表头：
    // 没有 BOM 时记事本按 ANSI 解码中文，看起来就是一团乱码。
    bool need_header = false;
    WIN32_FILE_ATTRIBUTE_DATA info2{};
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info2) == 0 ||
        (info2.nFileSizeHigh == 0 && info2.nFileSizeLow == 0)) {
        need_header = true;
    } else {
        std::FILE* probe = nullptr;
        if (_wfopen_s(&probe, path.c_str(), L"rb") == 0 && probe != nullptr) {
            unsigned char head[64] = {};
            const std::size_t got = std::fread(head, 1, sizeof(head), probe);
            std::fclose(probe);
            const bool has_bom =
                got >= 3 && head[0] == 0xEF && head[1] == 0xBB && head[2] == 0xBF;
            need_header = !has_bom || got < 3 + sizeof(kDiagHeader) ||
                          std::memcmp(head + 3, kDiagHeader, sizeof(kDiagHeader) - 1) != 0;
        }
        if (need_header) {
            std::FILE* truncate = nullptr;
            if (_wfopen_s(&truncate, path.c_str(), L"wb") == 0 && truncate != nullptr) {
                std::fclose(truncate);
            }
        }
    }
    std::FILE* file = nullptr;
    if (_wfopen_s(&file, path.c_str(), L"ab") != 0 || file == nullptr) {
        return;
    }
    if (need_header) {
        std::fputs("\xEF\xBB\xBF", file);
        std::fputs(kDiagHeader, file);
        std::fputs(" 按键映射诊断（UTF-8，记事本可直接打开）\n"
                   "# block=1 表示【高级控制】开着（输入屏蔽生效）；loaded=1 表示 keymap 已加载\n"
                   "# ps: 角色状态一行；手机相关字段在任一手机信号或 搬运 时显示：手机任务=PED::IS_PED_RUNNING_\n"
                   "#     MOBILE_PHONE_TASK（第二参数 FALSE，手机拿在手里，锁定/未锁定都为 1）；\n"
                   "#     手机相机=MOBILE::_IS_CELL_CAM_ACTIVE_FOR_PED（0.17.17，AI爽窥/手机相机）；\n"
                   "#     手机=1(状态N) 是旧的两个手机原生（举起瞬间 / 界面相位）；手机模式=MOBILE::\n"
                   "#     _GET_PLAYER_MOBILE_PHONE_MODE（0.17.17 诊断）；手机道具=1 表示当前手持/搬运\n"
                   "#     实体的模型等于手机模型（0.17.18）；手机模型/手持模型/搬运模型是原始 64 位模型哈希。\n"
                   "#     手机任务/相机/道具/旧原生任一为真都走 [phone]。\n"
                   "#     同一手机任务传 TRUE 的宽松诊断只在和 FALSE 不同时显示为“任务宽松=1”。\n"
                   "#     状态文字变化会发 GameUI toast（Toast 显示的正是这段文字）\n"
                   "# phone: 手机 home 对象追踪（0.17.7 起判断手机 UI 是否打开；0.17.16 起 [phone]\n"
                   "#        还包含手机任务拿在手上；0.17.17 加入手机相机；0.17.18 加入手机道具模型匹配）\n"
                   "#        hooks=1 已接管注册/注销\n"
                   "#        ui=1 表示 phone home 已注册（手机界面打开）home=该对象 calls=register/unregister 次数\n"
                   "# gameui: 状态变化 toast 所用的 VISE GameUI 桥 api=已定位的表地址 available=1 可用\n"
                   "#         toasts=成功发送次数 fails=发送失败次数\n"
                   "# gmenu: 游戏菜单检测（open=1 才切 [menu]）show=系统光标可见 inside=光标在游戏窗口内\n"
                   "#        fg_ours=前台窗口属于本进程 state_ok=ECS 玩家状态读到了\n"
                   "#        cam_stall=相机更新停了（暂停/菜单）cam_idle=距上次相机更新的毫秒数\n"
                   "#        cursor_menu=光标可见+在窗口内；F4 的 VISE 菜单不算\n"
                   "#        hud_shop/hud_pause=HUD Screen Table 中 ShopMenu/PauseMenu 可见（0.17.11 起任一为真）\n"
                   "#        oop=Out-of-Play 暂停/前端标志掩码（0.17.25，任一非零也算菜单）：\n"
                   "#            bit0 front end, bit1 user pause, bit2 menu pause, bit3 system pause,\n"
                   "#            bit4 extra pause, bit5 modal/alert screen\n"
                   "# hooks: ok=输入钩子装上 failed=装失败 msgs=窗口消息过滤器装上 menu_mod=认出菜单模块\n"
                   "#        menu_vis=菜单自己说它开着（开着时所有输入都放行，HUD 与菜单都能正常操作）\n"
                   "# input: kb=键盘 API 调用总次数 kb_block=其中被挡掉的次数（都 0 = 游戏根本没读键盘）\n"
                   "#        raw_seen=GetRawInputData 调用次数 raw_mouse=被挡的鼠标原始输入 raw_pass=位移放行次数\n"
                   "# gameinput: read_m=游戏读鼠标次数 mouse=真正读鼠标状态次数 zeroed=被清掉按键的帧数\n"
                   "#            dinput_state=DirectInput 设备读状态次数 dinput_zero=被清掉按键次数\n"
                   "#            msg=PeekMessage 调用次数 msg_drop=被丢掉的鼠标按键消息条数\n"
                   "#            若 read_m 不涨说明游戏根本没请求鼠标读数，要另找输入路径\n"
                   "# padchg: n=游戏看到的按钮位变化总次数 dt=最近几次变化的间隔（毫秒，旧→新）\n"
                   "#         按住一个键不松时 n 只该 +1；n 一直涨说明输出在抖，不是游戏的锅\n"
                   "# icon: 按键图标接管状态 hook=1 才可能改写影片 art_hit/art_miss=有图/缺图次数\n"
                   "#       bypass=高级控制关时原样放行的次数 served=已改写并交回的影片次数\n"
                   "#       pre=1 表示把指针槽里原来那个取影片函数本身也钩住了（游戏缓存了函数指针也能拦）\n"
                   "# icon_keys: 每个手柄按钮取的是哪个键的图标（有/缺）；0.17.17 起图标状态与\n"
                   "#            输入绑定同在 ac_keymap 状态上，不再单独按 UI/菜单提前判断；\n"
                   "#            缺的照这张表往 advance_control\\icon\\ 里放 <键名>.png\n"
                   "# icon_map: 游戏请求的图标类 -> 按钮 -> 键 -> 图片文件（一个图标类一行）\n"
                   "# icon_flow: 0.17.19 图标流程诊断；req=按名请求 input_icons 影片；build=按状态新建改写变体\n"
                   "#            （kind0/kind3 都计）；getdef/hit/miss=图标类 getDefinition 按状态查询/命中/落空\n"
                   "#            （方括号内是 状态=次数，只列非零）；getdef_all/hit_all/miss_all=全部类查询/命中/落空\n"
                   "# icon_event: 最近 8 条图标流程事件（本地时间 类型(状态) 详情），核对图标请求/查询\n"
                   "#             发生在哪次状态切换前后；icon_keys 只是当前状态配置，不代表屏幕上的旧影片\n"
                   "# 0.17.24 起电台状态摇杆优先：bind: 行里被同键摇杆占用的按钮键后标 (摇杆占用)，\n"
                   "#   这些键不再触发按钮、不计入 stat:，图标按键也跳过它们（DpadLeft 始终保留）\n"
                   "# 0.17.25 起 Out-of-Play 暂停/前端标志非零也立即按菜单切换状态表，gmenu: 多 oop= 掩码\n"
                   "# 最新的一块在最下面；文件超过 1 MB 会自动清空重写\n",
                   file);
    }
    SYSTEMTIME now{};
    GetLocalTime(&now);
    const unsigned long long calls = g_xinput_block_calls.load(std::memory_order_relaxed);
    const unsigned long long applied = g_keymap_applied.load(std::memory_order_relaxed);
    std::fprintf(file, "[%02u:%02u:%02u.%03u] %s block=%d loaded=%d calls=%llu applied=%llu\n",
                 static_cast<unsigned>(now.wHour), static_cast<unsigned>(now.wMinute),
                 static_cast<unsigned>(now.wSecond), static_cast<unsigned>(now.wMilliseconds),
                 reason, blocking() ? 1 : 0, ac_keymap::loaded() ? 1 : 0, calls, applied);
    // 角色状态一行（含手机）：手机任务/相机等字段出现时说明检测本身生效了。
    if (!g_rt.ps_text.empty()) {
        std::fprintf(file, "  ps: %s\n", g_rt.ps_text.c_str());
    }
    // 谁在读手柄、走的是哪条 API：用来判定“游戏到底看不看得到我们合成的手柄”。
    std::fprintf(file, "  xinput: state=%llu state_ex=%llu caps=%llu blocked_caps=%llu\n",
                 g_xinput_block_calls.load(std::memory_order_relaxed),
                 g_xinput_state_ex_calls.load(std::memory_order_relaxed),
                 g_xinput_caps_calls.load(std::memory_order_relaxed),
                 g_xinput_caps_blocked.load(std::memory_order_relaxed));
    bool any_caller = false;
    for (const CallerSlot& slot : g_callers) {
        const void* address = slot.address.load(std::memory_order_relaxed);
        if (address == nullptr) {
            continue;
        }
        any_caller = true;
        std::fprintf(file, "  caller: %s x%llu\n", slot.module,
                     slot.count.load(std::memory_order_relaxed));
    }
    if (!any_caller) {
        std::fprintf(file, "  caller: (无)\n");
    }
    // 键盘被挡掉时的调用点（按模块归类）：看看到底是谁在读按键。
    {
        bool any_key_caller = false;
        for (const CallerSlot& slot : g_kb_callers) {
            if (slot.address.load(std::memory_order_relaxed) == nullptr) {
                continue;
            }
            any_key_caller = true;
            std::fprintf(file, "  kb_caller: %s x%llu\n", slot.module,
                         slot.count.load(std::memory_order_relaxed));
        }
        if (!any_key_caller) {
            std::fprintf(file, "  kb_caller: (无)\n");
        }
    }
    // 运行时主模块：路径、基址、PE 身份、looa_pull 处 8 字节。
    // look=preset 表示和 1.0.2.1 磁盘镜像一致；mismatch 说明运行的是别的镜像/被壳改过，
    // 这时靠特征码兜底（日志里写“按 24 字节特征码找到”）。
    {
        std::wstring exe(MAX_PATH, L'\0');
        const DWORD length = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
        std::string exe_utf8;
        if (length > 0) {
            exe.resize(length);
            exe_utf8 = utf8_from_wide(exe);
        }
        const auto* base = reinterpret_cast<const std::uint8_t*>(GetModuleHandleW(nullptr));
        const auto game_base = reinterpret_cast<const std::uint8_t*>(
            g_game_base.load(std::memory_order_relaxed));
        PeIdentity identity{};
        const bool pe_ok = base != nullptr && read_pe_identity(base, &identity);
        std::uint8_t look[8]{};
        const bool look_read =
            base != nullptr && read_guarded(base + kLookPullRva, look, sizeof(look));
        const bool look_match =
            look_read && std::memcmp(look, kLookPullPrologue, sizeof(look)) == 0;
        std::fprintf(file,
                     "  exe: %s base=0x%llX pe=%d size=0x%X ts=0x%08X look=%s "
                     "bytes=%02X%02X%02X%02X%02X%02X%02X%02X\n",
                     exe_utf8.c_str(),
                     static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(base)),
                     pe_ok ? 1 : 0, identity.image_size, identity.timestamp,
                     look_match ? "preset" : "mismatch", look[0], look[1], look[2], look[3],
                     look[4], look[5], look[6], look[7]);
        std::uint8_t game_look[8]{};
        const bool game_look_read =
            game_base != nullptr && read_guarded(game_base + kLookPullRva, game_look, sizeof(game_look));
        std::fprintf(file,
                     "  game: base=0x%llX look=%s look_bytes=%02X%02X%02X%02X hooked=%d "
                     "src=%d calls=%llu applied=%llu jump=0x%llX\n",
                     static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(game_base)),
                     (game_look_read &&
                      std::memcmp(game_look, kLookPullPrologue, sizeof(game_look)) == 0)
                         ? "match" : "mismatch",
                     game_look[0], game_look[1], game_look[2], game_look[3],
                     g_look_hooked.load(std::memory_order_relaxed) ? 1 : 0,
                     g_look_src.load(std::memory_order_relaxed),
                     g_look_calls.load(std::memory_order_relaxed),
                     g_look_applied.load(std::memory_order_relaxed),
                     static_cast<unsigned long long>(g_look_jump.load(std::memory_order_relaxed)));
    }
    std::fprintf(file, "  modules: xinput1_4=%d xinput1_3=%d xinput9_1_0=%d GameInput=%d "
                       "dinput8=%d\n",
                 GetModuleHandleW(L"xinput1_4.dll") != nullptr ? 1 : 0,
                 GetModuleHandleW(L"xinput1_3.dll") != nullptr ? 1 : 0,
                 GetModuleHandleW(L"xinput9_1_0.dll") != nullptr ? 1 : 0,
                 GetModuleHandleW(L"GameInput.dll") != nullptr ? 1 : 0,
                 GetModuleHandleW(L"dinput8.dll") != nullptr ? 1 : 0);
    // 游戏有没有读键盘 / 原始输入：全 0 说明它根本不走这些 API（可能直接读 HID 或 DirectInput）。
    // kb=键盘 API 被调用总次数，kb_block=其中被挡掉的次数（区分“没调用”和“挡掉了”）。
    // raw_pass=鼠标位移被原样放行的次数（look_pull 钩子挂不上时的 1:1 备用通路）。
    std::fprintf(file,
                 "  input: kb=%llu kb_block=%llu raw_kbd=%llu raw_mouse=%llu raw_pass=%llu "
                 "raw_hid=%llu raw_buf=%llu raw_seen=%llu\n",
                 g_kb_calls.load(std::memory_order_relaxed),
                 g_kb_block_calls.load(std::memory_order_relaxed),
                 g_raw_kbd_calls.load(std::memory_order_relaxed),
                 g_raw_mouse_calls.load(std::memory_order_relaxed),
                 g_raw_mouse_pass.load(std::memory_order_relaxed),
                 g_raw_hid_calls.load(std::memory_order_relaxed),
                 g_raw_buffer_calls.load(std::memory_order_relaxed),
                 g_raw_seen.load(std::memory_order_relaxed));
    // 游戏实际看到的按钮位变化：n=总变化次数，dt=最近 7 次变化的间隔（毫秒，旧→新）。
    // 按住一个键不松时 n 应该只 +1；如果 n 一直涨，就是我们的输出在抖，而不是游戏的锅。
    {
        const unsigned changes = pad_change_count();
        std::fprintf(file, "  padchg: n=%u dt=", changes);
        const unsigned shown = changes < 8u ? (changes > 1u ? changes - 1u : 0u) : 7u;
        for (unsigned i = shown; i > 0; --i) {
            const long long newer = pad_change_at(i - 1u);
            const long long older = pad_change_at(i);
            if (newer >= 0 && older >= 0) {
                std::fprintf(file, "%lld,", newer - older);
            }
        }
        std::fprintf(file, "\n");
    }
    std::fprintf(file, "  mods: %s\n", input_module_list().c_str());
    // 游戏菜单检测的每个条件分开写：open=1 才会切到 [menu] 表。show 是系统光标是否
    // 显示，inside 是光标是否在游戏窗口里，fg_ours 是前台窗口是否属于本进程，
    // state_ok 是 ECS 玩家状态是否读到了。HUD 屏幕表的 ShopMenu/PauseMenu 任一可见也会
    // 判成菜单（0.17.11）；F4 的 VISE 菜单不算游戏菜单。
    const unsigned gmenu = g_gmenu_bits.load(std::memory_order_relaxed);
    std::fprintf(file,
                 "  gmenu: open=%d show=%d inside=%d fg_ours=%d state_ok=%d cam_stall=%d "
                 "cam_idle=%llums cursor_menu=%d hud_shop=%d hud_pause=%d oop=0x%02X\n",
                 (gmenu & 8u) != 0 ? 1 : 0, (gmenu & 1u) != 0 ? 1 : 0,
                 (gmenu & 2u) != 0 ? 1 : 0, (gmenu & 4u) != 0 ? 1 : 0,
                 (gmenu & 16u) != 0 ? 1 : 0, (gmenu & 32u) != 0 ? 1 : 0,
                 g_gmenu_cam_idle.load(std::memory_order_relaxed),
                 (gmenu & 64u) != 0 ? 1 : 0, (gmenu & 128u) != 0 ? 1 : 0,
                 (gmenu & 256u) != 0 ? 1 : 0,
                 g_gmenu_oop_mask.load(std::memory_order_relaxed));
    // menu_mod=1 表示认出了菜单模块（菜单自己的 GetAsyncKeyState 才不会被挡）；
    // 另外 F4 / Insert 属于菜单热键，任何情况下都放行。
    std::fprintf(file, "  hooks: ok=%d failed=%d msgs=%d menu_mod=%d menu_vis=%d world=%d\n",
                 g_rt.hooks_ok ? 1 : 0, g_rt.hooks_failed ? 1 : 0,
                 g_msg_filter_installed.load(std::memory_order_relaxed) ? 1 : 0,
                 g_rt.menu_module.load(std::memory_order_relaxed) != nullptr ? 1 : 0,
                 g_rt.menu_visible.load(std::memory_order_relaxed) ? 1 : 0,
                 g_rt.world_ready.load(std::memory_order_relaxed) ? 1 : 0);
    // 0.17.22 电台菜单保护：raw=1 表示挂上了 VISE 的原始 XInput 导出，sdl=1 表示挂上了
    // SDL_GetGamepadButton；blocks 是真正从菜单读到的肩键里清掉/拦下的次数。
    std::fprintf(file, "  radio_guard: raw=%d sdl=%d blocks=%llu\n",
                 g_radio_guard_raw_hooked.load(std::memory_order_relaxed) ? 1 : 0,
                 g_radio_guard_sdl_hooked.load(std::memory_order_relaxed) ? 1 : 0,
                 g_radio_guard_blocks.load(std::memory_order_relaxed));
    // 原生 1:1 瞄准：hook=1 才说明 look_pull 挂上了；applied 是真正注入鼠标位移的帧数。
    std::fprintf(file,
                 "  native: hook=%d src=%d mh=%d calls=%llu applied=%llu sens_x=%.5f sens_y=%.5f "
                 "invert=%d\n",
                 g_look_hooked.load(std::memory_order_relaxed) ? 1 : 0,
                 g_look_src.load(std::memory_order_relaxed),
                 g_look_mh_status.load(std::memory_order_relaxed),
                 g_look_calls.load(std::memory_order_relaxed),
                 g_look_applied.load(std::memory_order_relaxed),
                 static_cast<double>(ac_keymap::aim_sensitivity_x()),
                 static_cast<double>(ac_keymap::aim_sensitivity_y()),
                 ac_keymap::mouse_invert_y() ? 1 : 0);
    // GameInput 鼠标：hooked=1 说明读数已接管；read_m 是游戏请求“鼠标读数”的次数，
    // mouse 是真正调 GetMouseState 的次数，zeroed 是被清掉按键的帧数；raw 是游戏自己
    // 解析 HID 报文的次数（不为 0 说明它绕过 GetMouseState）。dinput 是 DInput8Create 次数，
    // dinput_state/dinput_zero 是 DirectInput 设备读状态 / 清按键次数；msg/msg_drop 是
    // PeekMessage 的鼠标按键消息计数 / 被丢弃条数。
    std::fprintf(file,
                 "  gameinput: hooked=%d read_m=%llu read_p=%llu read_k=%llu mouse=%llu "
                 "zeroed=%llu key=%llu trimmed=%llu raw=%llu dinput=%llu dinput_state=%llu "
                 "dinput_zero=%llu msg=%llu msg_drop=%llu dll=%d block=%d\n",
                 g_gi_hooked.load(std::memory_order_relaxed) ? 1 : 0,
                 g_gi_read_mouse.load(std::memory_order_relaxed),
                 g_gi_read_gamepad.load(std::memory_order_relaxed),
                 g_gi_read_keyboard.load(std::memory_order_relaxed),
                 g_gi_mouse_calls.load(std::memory_order_relaxed),
                 g_gi_mouse_zeroed.load(std::memory_order_relaxed),
                 g_gi_key_calls.load(std::memory_order_relaxed),
                 g_gi_key_trimmed.load(std::memory_order_relaxed),
                 g_gi_raw_calls.load(std::memory_order_relaxed),
                 g_dinput8_calls.load(std::memory_order_relaxed),
                 g_dinput_state_calls.load(std::memory_order_relaxed),
                 g_dinput_buttons_zeroed.load(std::memory_order_relaxed),
                 g_msg_peek_calls.load(std::memory_order_relaxed),
                 g_msg_dropped.load(std::memory_order_relaxed),
                 GetModuleHandleW(L"GameInput.dll") != nullptr ? 1 : 0,
                 g_rt.block.load(std::memory_order_relaxed) ? 1 : 0);
    std::fputs(phone_diag_text().c_str(), file);
    std::fputs(gameui_diag_text().c_str(), file);
    std::fputs(icon_diag_text().c_str(), file);
    const std::string body = ac_keymap::describe();
    std::fprintf(file, "%s\n", body.c_str());
    std::fclose(file);
}

void VISE_CALL on_tick(void*, double dt_seconds) {
    if (dt_seconds > 0.0) {
        g_rt.clock += dt_seconds;
    }

    const int pending = g_rt.pending.exchange(0, std::memory_order_relaxed);
    if (pending > 0) {
        apply_blocking(true, true);
    } else if (pending < 0) {
        apply_blocking(false, true);
    }

    const int icon_pending = g_rt.icon_pending.exchange(0, std::memory_order_relaxed);
    if (icon_pending > 0) {
        apply_icon_block(true, true);
    } else if (icon_pending < 0) {
        apply_icon_block(false, true);
    }

    for (int kind = 0; kind < kKindCount; ++kind) {
        const int toggle_pending = g_rt.camera_pending[kind].exchange(0, std::memory_order_relaxed);
        if (toggle_pending > 0) {
            apply_camera_toggle(kind, true, true);
        } else if (toggle_pending < 0) {
            apply_camera_toggle(kind, false, true);
        }
    }

    // 每帧采样键盘，手柄 detour 直接读这份结果；除手机、游戏菜单屏幕/暂停标志边缘和
    // 电台切换外，其它状态表仍 150ms 更新一次。手机、菜单的进出会和图标查询在
    // 同一帧内赛跑，0.17.20 手机 / 0.17.23 菜单屏幕 / 0.17.25 Out-of-Play 标志起
    // 改为每个 tick 快速探测；电台由 DpadLeft 的按下/松开边缘立即切换，不用等 150ms 轮询。
    ac_keymap::update();
    // 菜单可见性每帧刷新：0.17.22 的电台肩键保护只在菜单未打开时生效，F4 打开菜单后
    // 必须尽快恢复肩键读取，不能再等 0.15 秒的状态轮询。
    refresh_menu_visibility();
    {
        const bool phone_now = fast_phone_active();
        const ac_keymap::State current = ac_keymap::state();
        if (phone_now != (current == ac_keymap::State::Phone)) {
            poll_keymap_state(false);
            note_keymap_state_change();
            g_rt.next_keymap_state_poll = g_rt.clock + 0.15;
        }
    }
    {
        const bool menu_screen_now = fast_game_menu_screen_open();
        if (menu_screen_now != g_rt.game_menu_screen_open) {
            g_rt.game_menu_screen_open = menu_screen_now;
            // 显式菜单信号（HUD 屏幕或 Out-of-Play 暂停标志）出现/隐藏或 F4 菜单遮住/露出它时，
            // 立即完整采样一次，让图标取键和输入表切换落在同一帧，不再等 0.15 秒轮询
            // （0.17.23 菜单屏幕；0.17.25 加入 Out-of-Play 标志）。
            poll_keymap_state(false);
            note_keymap_state_change();
            g_rt.next_keymap_state_poll = g_rt.clock + 0.15;
        }
    }
    {
        const bool radio_dpad_now = ac_keymap::sampled_button_down(ac_keymap::kDpadLeft);
        if (radio_dpad_now != g_rt.radio_dpad_down) {
            g_rt.radio_dpad_down = radio_dpad_now;
            // 按下时立即尝试进入电台；松开时只有当前确实在电台才需要重新判定状态。
            if (radio_dpad_now || ac_keymap::state() == ac_keymap::State::Radio) {
                poll_keymap_state(radio_dpad_now);
                note_keymap_state_change();
                g_rt.next_keymap_state_poll = g_rt.clock + 0.15;
            }
        }
    }
    if (g_rt.clock >= g_rt.next_keymap_state_poll) {
        g_rt.next_keymap_state_poll = g_rt.clock + 0.15;
        poll_keymap_state(false);
        note_keymap_state_change();
    }
    // SDL3 可能在插件初始化之后才被菜单加载；每 tick 检查一次，加载后立即挂钩。
    ensure_menu_guard_hooks();
    if (g_rt.clock >= g_rt.next_keymap_reload) {
        g_rt.next_keymap_reload = g_rt.clock + 1.0;
        if (ac_keymap::loaded()) {
            if (ac_keymap::reload_if_changed()) {
                // 绑定变了，图标要按新绑定重新找图（缓存清掉后下一帧重新读盘）。
                refresh_icon_art();
            }
        } else {
            // 启动时没找到 keymap.ini（或文件名不对）：每秒重试候选文件名，
            // 用户后放进去的文件不用重启游戏也能生效。
            load_keymap_file();
        }
    }
    if (g_rt.clock >= g_rt.next_keymap_diag) {
        g_rt.next_keymap_diag = g_rt.clock + 0.5;
        write_keymap_diag("tick");
    }
    // 原生 1:1 瞄准：插件初始化早于游戏加载完，第一次找不到就每 3 秒重试；
    // 挂上以后一直保持，用 blocking()（高级控制开关）决定是否注入。
    if (ac_keymap::native_aim() && !g_look_hooked.load(std::memory_order_acquire) &&
        g_rt.clock >= g_rt.next_look_retry) {
        g_rt.next_look_retry = g_rt.clock + 3.0;
        install_look_hook();
    }
    // 钩子挂不上时走另一条路：屏蔽里把鼠标位移原样放行（只清按键），让游戏自己的
    // 视角计算去吃这段位移，这也是 1:1。两种情况都要让 RightStick 让路，免得双份。
    ac_keymap::set_native_aim_active(blocking() &&
                                     (g_look_hooked.load(std::memory_order_acquire) ||
                                      ac_keymap::native_aim()));
    // GameInput 是静态导入，插件加载时它已经在；万一没加载就每 3 秒重试。
    if (!g_gi_hooked.load(std::memory_order_acquire) && g_rt.clock >= g_rt.next_gi_retry) {
        g_rt.next_gi_retry = g_rt.clock + 3.0;
        install_gameinput_hook();
        install_dinput_probe();
    }
    const std::string keymap_log = ac_keymap::take_log();
    if (!keymap_log.empty()) {
        log("%s", keymap_log.c_str());
    }

    if (g_rt.clock >= g_rt.next_context) {
        g_rt.next_context = g_rt.clock + 0.25;
        update_vehicle_kind();
    }

    if (g_rt.clock >= g_rt.next_menu_check) {
        g_rt.next_menu_check = g_rt.clock + 1.0;
        refresh_module_cache();
        if (!g_rt.menu_ready) {
            register_menu();
        } else if (menu_module_handle() != g_rt.menu_module.load(std::memory_order_relaxed)) {
            // vise-menu 重新加载过：旧表失效，重新注册。
            g_rt.ext = nullptr;
            g_rt.menu_ready = false;
            g_rt.submenu = 0u;
            g_rt.toggle_item = 0u;
            g_rt.icon_toggle = 0u;
            g_rt.keymap_reload_item = 0u;
            for (int kind = 0; kind < kKindCount; ++kind) {
                g_rt.camera_toggle[kind] = 0u;
            }
            register_menu();
        }
    }

    if (g_rt.clock >= g_rt.next_hotkey) {
        g_rt.next_hotkey = g_rt.clock + 0.25;
        check_panic_hotkey();
    }

    if (g_rt.clock >= g_rt.next_icon_check) {
        // 还没接管时用 200 毫秒的节奏重试：插件可能在游戏镜像映射之前就加载了，
        // 而图标影片是启动后很快被加载的，1 秒一次可能来不及。
        g_rt.next_icon_check = g_rt.clock + (g_icon_active ? 1.0 : 0.2);
        install_phone_hooks();
        if (!g_icon_active) {
            install_icon_hook();
            if (g_icon_active && g_rt.icon_block.load(std::memory_order_relaxed)) {
                g_icon_block.store(true, std::memory_order_relaxed);
            }
        } else {
            refresh_icon_slot();
        }
        refresh_icon_redirect();
        const std::uint64_t icons = g_icon_request_count.exchange(0, std::memory_order_relaxed);
        flush_movie_names();
        // 游戏线程改写影片时登记的“图标类 -> 按钮 -> 键 -> 图片”，在这里统一打日志。
        flush_icon_probes();
        const std::uint64_t others = g_other_movie_count.exchange(0, std::memory_order_relaxed);
        const std::uint64_t bypassed =
            g_icon_bypass_count.exchange(0, std::memory_order_relaxed);
        const int samples = g_icon_name_sample_count.load(std::memory_order_relaxed);
        if (samples > 0 && !g_icon_names_logged.exchange(true, std::memory_order_relaxed)) {
            const std::uint64_t base = reinterpret_cast<std::uint64_t>(g_icon_base);
            const auto rva = [base](std::uint64_t frame) -> std::uint64_t {
                return (base != 0 && frame >= base) ? frame - base : frame;
            };
            for (int i = 0; i < samples && i < kIconNameSamples; ++i) {
                const IconRequestSample& sample = g_icon_samples[i];
                log("图标: 图标影片请求示例 kind=%u name=%s caller=+0x%llX 栈=+0x%llX/+0x%llX",
                    sample.kind, sample.name,
                    static_cast<unsigned long long>(rva(sample.frames[0])),
                    static_cast<unsigned long long>(rva(sample.frames[1])),
                    static_cast<unsigned long long>(rva(sample.frames[2])));
            }
        }
        if (icons > 0 || bypassed > 0) {
            log("图标: 本窗口影片请求 图标=%llu 其它=%llu（屏蔽=%s，直通原版图标=%llu）",
                static_cast<unsigned long long>(icons), static_cast<unsigned long long>(others),
                g_icon_block.load(std::memory_order_relaxed) ? "开" : "关",
                static_cast<unsigned long long>(bypassed));
        }
    }

    // 图标替换诊断：只在 debug=1 时打，10 秒一条。
    if (g_rt.debug.load(std::memory_order_relaxed) && g_rt.clock >= g_rt.next_icon_test_log) {
        g_rt.next_icon_test_log = g_rt.clock + 10.0;
        log("图标: 累计已替换图标影片 %llu 次（改写器自检=%d）",
            static_cast<unsigned long long>(g_test_served.load(std::memory_order_relaxed)),
            g_test_ready.load(std::memory_order_relaxed) ? 1 : 0);
    }

    if (g_rt.clock >= g_rt.next_status) {
        g_rt.next_status = g_rt.clock + 2.0;
        if (g_rt.debug.load(std::memory_order_relaxed)) {
            if (g_rt.block.load(std::memory_order_relaxed)) {
                log_status();
            }
            log_camera_status();
        }
    }
}


// ---------------------------------------------------------------------------
// 插件入口
// ---------------------------------------------------------------------------

// 按键映射文件：优先 advance_control\keymap.ini（0.17.0 起的统一数据目录）；
// 没改名时退回插件目录里的旧位置，方便老配置继续用。
void load_keymap_file() {
    const wchar_t* kCandidates[] = {L"advance_control\\keymap.ini", L"keymap.ini",
                                    L"advance_control-keymap.ini"};
    for (const wchar_t* leaf : kCandidates) {
        const std::wstring path = plugin_path(leaf);
        if (!path.empty() && GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
            ac_keymap::load(path);
            write_keymap_diag("load");
            return;
        }
    }
    static int miss_logs = 0;
    if (miss_logs < 3) {
        ++miss_logs;
        log("按键映射: 插件目录里没有 advance_control\\keymap.ini，按键映射未启用");
    }
}

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info) {
    if (vise::fill_info(info, "advance_control", "0.17.25", "ShaunFong") != VISE_OK) {
        return VISE_ERR_INVALID_ARG;
    }
    vise::Host api(host);
    if (api.check() != VISE_OK) {
        return VISE_ERR_ABI_MISMATCH;
    }

    g_rt.host = host;
    g_rt.state_reader.bind(host);
    g_self_module = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&on_tick), &g_self_module);
    resolve_ini_path();
    // 先读配置：后面的日志、诊断、trace/dump 是否输出都要看 debug。
    load_config();
    // 上一轮存下来的游戏原版图标影片（有的话）：启动器影片里没有原版美术，靠它还原。
    load_icon_art_file();
    reset_trace_file();
    refresh_module_cache();
    // 图标屏蔽没有独立开关了：高级控制一开就必须立刻生效，ini 里的 icon_block 只作兼容保留。
    g_rt.icon_block.store(g_rt.block.load(std::memory_order_relaxed), std::memory_order_relaxed);
    g_icon_block.store(g_rt.icon_block.load(std::memory_order_relaxed), std::memory_order_relaxed);
    // 按键映射要一直可用：输入钩子本身不屏蔽任何输入（屏蔽只由 g_rt.block 决定），
    // 先装上才能拿到真实的 GetAsyncKeyState，再读 keymap.ini。
    install_hooks();
    // 游戏的鼠标读数走 GameInput（XInput/raw input 都拦不到左右键），尽早接管。
    install_gameinput_hook();
    install_dinput_probe();
    // 启动主菜单阶段 VISE 的脚本 tick 可能还没跑，先把状态设成菜单，避免图标和诊断
    // 在拿到第一份 ECS 玩家状态前落到默认的 on_foot。
    ac_keymap::set_state(ac_keymap::State::Menu);
    load_keymap_file();
    // 按键图标替换：改写器先自检（纯内存，不需要游戏），失败就永远不启用。
    g_test_ready.store(gfx_self_test(), std::memory_order_relaxed);
    // 0.17.0 起没有【图标替换测试】这个开关：高级控制一打开就按 keymap 里每个按钮的
    // 第一条绑定键去 advance_control\icon 找图；没有图的按钮保持游戏原版图标。
    // 0.17.4 起 detour 也把指针槽里原来的函数钩住（pre=1），游戏若缓存了函数指针也能拦。
    // 0.17.3 起 g_test_enabled 表示“允许把图标类重定向到我们造的那一份”：菜单界面
    // 里的实例大多是影片建好之后才创建的，只有原地替换改不到它们。
    g_test_enabled.store(true, std::memory_order_relaxed);
    install_icon_hook();  // 接管指针槽；是否真的替换由 g_icon_block 决定（= 高级控制）
    // 手机 UI 判定：钩住 phone home 的注册/注销入口。core 的钩子先于插件加载，
    // 这里用 MinHook 套在 core 的 E9 上即可（游戏还没映射时由 tick 继续重试）。
    install_phone_hooks();
    // 状态 toast：VISE core 在加载插件前已经初始化 GameUI 桥，这里直接定位它的表。
    install_gameui_bridge();
    if (g_rt.icon_block.load(std::memory_order_relaxed)) {
        log("图标: 高级控制已开启，启动即接管启动器图标；按键图标按 %s 里的图片替换"
            "（文件名 = keymap 里该按钮的第一个键，如 E.png；没有图的按钮保持原版图标）",
            utf8_from_wide(icon_dir()).c_str());
    }
    if (!g_test_ready.load(std::memory_order_relaxed)) {
        log("图标: 影片改写器自检失败，本次不替换按键图标（见上面的日志）");
    }

    log("advance_control 已加载（enabled=%d debug=%d 图标接管=%d "
        "相机：步行=%d 地面=%d 飞机=%d 船=%d）",
        g_rt.block.load(std::memory_order_relaxed) ? 1 : 0,
        g_rt.debug.load(std::memory_order_relaxed) ? 1 : 0,
        g_rt.icon_block.load(std::memory_order_relaxed) ? 1 : 0,
        g_rt.camera_walk_disable.load(std::memory_order_relaxed) ? 1 : 0,
        g_rt.camera_ground_disable.load(std::memory_order_relaxed) ? 1 : 0,
        g_rt.camera_air_disable.load(std::memory_order_relaxed) ? 1 : 0,
        g_rt.camera_boat_disable.load(std::memory_order_relaxed) ? 1 : 0);

    bool any_camera = false;
    for (int kind = 0; kind < kKindCount; ++kind) {
        any_camera = any_camera || camera_flag(kind)->load(std::memory_order_relaxed);
    }
    if (any_camera) {
        if (install_camera_hook()) {
            log("advance_control: 已恢复关闭相机自动回正（步行=%d 地面=%d 飞机=%d 船=%d）",
                g_rt.camera_walk_disable.load(std::memory_order_relaxed) ? 1 : 0,
                g_rt.camera_ground_disable.load(std::memory_order_relaxed) ? 1 : 0,
                g_rt.camera_air_disable.load(std::memory_order_relaxed) ? 1 : 0,
                g_rt.camera_boat_disable.load(std::memory_order_relaxed) ? 1 : 0);
        } else {
            for (int kind = 0; kind < kKindCount; ++kind) {
                camera_flag(kind)->store(false, std::memory_order_relaxed);
            }
            log("advance_control: 无法恢复关闭相机自动回正（原因见上面的日志）");
        }
    }

    if (g_rt.block.load(std::memory_order_relaxed)) {
        log("advance_control: 上次退出时处于屏蔽状态，正在恢复");
        apply_blocking(true, false);
    }

    register_menu();
    if (api.register_tick(&on_tick, nullptr, &g_rt.tick_handle) != VISE_OK) {
        log("advance_control: 注册 tick 失败，按键状态与状态 toast 不会刷新");
    }
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host) {
    if (vise_handle_valid(g_rt.tick_handle)) {
        vise::Host(host != nullptr ? host : g_rt.host)
            .unregister_tick(g_rt.tick_handle);
        g_rt.tick_handle = {};
    }
    g_rt.block.store(false, std::memory_order_relaxed);
    for (int kind = 0; kind < kKindCount; ++kind) {
        camera_flag(kind)->store(false, std::memory_order_relaxed);
    }
    drop_registration(true);
    uninstall_hooks();
    uninstall_camera_hook();
    uninstall_icon_hook();
    uninstall_phone_hooks();
    uninstall_gameui_bridge();
    if (g_minhook_owner) {
        MH_Uninitialize();
        g_minhook_owner = false;
    }
    log("advance_control 已卸载");
    g_rt.host = nullptr;
}


