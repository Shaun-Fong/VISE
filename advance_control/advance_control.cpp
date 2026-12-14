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
// 按键映射：把玩家状态折算成 10 张键位表里的一张。
// 优先级：手机 > 跳伞 > 游泳 > 自行车 > 载具（空中 / 地面）> 瞄准 > 近战 > 步行。
// 瞄准 / 近战只在步行时生效：坐在载具里按 LT 仍然是载具那一套。
// 手机排最前：手机 UI 打开时输入全归手机（在车里、跳伞前掏手机都一样）。
// ---------------------------------------------------------------------------
ac_keymap::State keymap_state_for(const vise_ps::PlayerState& st) {
    const auto has = [&st](vise_ps::PFlag flag) { return st.has(flag); };
    if (st.phone_in_use()) {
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

// 游戏菜单检测（不是 F4 那个 VISE 菜单）：启动器主菜单和游戏内暂停菜单都会把系统
// 光标显示出来并放开裁剪区；正常游玩时游戏把光标藏起来并锁在窗口里。
// 判据 = 光标可见 + 落在一个属于本进程的可见窗口里；VISE 菜单开着时不算游戏菜单。
// 每个条件都记进诊断文件，哪条不满足能直接看出来。
std::atomic<bool> g_menu_open{false};
std::atomic<unsigned> g_gmenu_bits{0};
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
    // F4 菜单开着时不切到游戏菜单状态：两个菜单归两套逻辑。
    probe.open = !g_rt.menu_visible.load(std::memory_order_relaxed) &&
                 (!world_ready || camera_stalled || cursor_menu);
    unsigned bits = 0;
    bits |= probe.shown ? 1u : 0u;
    bits |= probe.inside ? 2u : 0u;
    bits |= probe.fg_ours ? 4u : 0u;
    bits |= probe.open ? 8u : 0u;
    bits |= state_ok ? 16u : 0u;
    bits |= camera_stalled ? 32u : 0u;
    bits |= cursor_menu ? 64u : 0u;
    g_gmenu_bits.store(bits, std::memory_order_relaxed);
    g_gmenu_cam_idle.store(cam_idle, std::memory_order_relaxed);
    return probe;
}

bool detect_menu_open(bool state_ok) {
    return probe_menu(state_ok).open;
}

void poll_keymap_state() {
    vise_ps::PlayerState st;
    const bool state_ok = g_rt.state_reader.poll(st);
    if (state_ok) {
        g_rt.world_ready.store(true, std::memory_order_relaxed);
    }
    g_rt.ps_text = state_ok ? st.describe() : std::string("状态: 无效（没读到玩家）");
    g_menu_open.store(detect_menu_open(state_ok), std::memory_order_relaxed);
    if (g_menu_open.load(std::memory_order_relaxed)) {
        ac_keymap::set_state(ac_keymap::State::Menu);
        return;
    }
    if (!state_ok) {
        ac_keymap::set_state(ac_keymap::State::OnFoot);
        return;
    }
    ac_keymap::set_state(keymap_state_for(st));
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

void write_keymap_diag(const char* reason) {
    const std::wstring path = plugin_path(L"advance_control-keymap.txt");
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
        mix(g_gmenu_bits.load(std::memory_order_relaxed));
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
            if (hash == g_diag_last_hash.load(std::memory_order_relaxed)) {
                return;
            }
            if (g_rt.clock - g_diag_last_write.load(std::memory_order_relaxed) < 1.0) {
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
            unsigned char head[3] = {};
            const std::size_t got = std::fread(head, 1, sizeof(head), probe);
            std::fclose(probe);
            need_header = got < sizeof(head) || head[0] != 0xEF || head[1] != 0xBB ||
                          head[2] != 0xBF;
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
        std::fputs("# advance_control 0.16.1 按键映射诊断（UTF-8，记事本可直接打开）\n"
                   "# block=1 表示【高级控制】开着（输入屏蔽生效）；loaded=1 表示 keymap 已加载\n"
                   "# ps: 角色状态一行；手机界面开着时出现“手机=1(状态9)”，此时按 [phone] 表映射\n"
                   "# gmenu: 游戏菜单检测（open=1 才切 [menu]）show=系统光标可见 inside=光标在游戏窗口内\n"
                   "#        fg_ours=前台窗口属于本进程 state_ok=ECS 玩家状态读到了\n"
                   "#        cam_stall=相机更新停了（暂停/菜单）cam_idle=距上次相机更新的毫秒数\n"
                   "#        cursor_menu=光标可见+在窗口内；F4 的 VISE 菜单不算\n"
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
    // 角色状态一行（含手机）：手机打开时这里会出现“手机=1”，用来确认检测本身生效了。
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
    // state_ok 是 ECS 玩家状态是否读到了。F4 的 VISE 菜单不算游戏菜单。
    const unsigned gmenu = g_gmenu_bits.load(std::memory_order_relaxed);
    std::fprintf(file,
                 "  gmenu: open=%d show=%d inside=%d fg_ours=%d state_ok=%d cam_stall=%d "
                 "cam_idle=%llums cursor_menu=%d\n",
                 (gmenu & 8u) != 0 ? 1 : 0, (gmenu & 1u) != 0 ? 1 : 0,
                 (gmenu & 2u) != 0 ? 1 : 0, (gmenu & 4u) != 0 ? 1 : 0,
                 (gmenu & 16u) != 0 ? 1 : 0, (gmenu & 32u) != 0 ? 1 : 0,
                 g_gmenu_cam_idle.load(std::memory_order_relaxed),
                 (gmenu & 64u) != 0 ? 1 : 0);
    // menu_mod=1 表示认出了菜单模块（菜单自己的 GetAsyncKeyState 才不会被挡）；
    // 另外 F4 / Insert 属于菜单热键，任何情况下都放行。
    std::fprintf(file, "  hooks: ok=%d failed=%d msgs=%d menu_mod=%d menu_vis=%d world=%d\n",
                 g_rt.hooks_ok ? 1 : 0, g_rt.hooks_failed ? 1 : 0,
                 g_msg_filter_installed.load(std::memory_order_relaxed) ? 1 : 0,
                 g_rt.menu_module.load(std::memory_order_relaxed) != nullptr ? 1 : 0,
                 g_rt.menu_visible.load(std::memory_order_relaxed) ? 1 : 0,
                 g_rt.world_ready.load(std::memory_order_relaxed) ? 1 : 0);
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

    const int icon_test_pending = g_rt.icon_test_pending.exchange(0, std::memory_order_relaxed);
    if (icon_test_pending > 0) {
        apply_icon_test(true, true);
    } else if (icon_test_pending < 0) {
        apply_icon_test(false, true);
    }

    for (int kind = 0; kind < kKindCount; ++kind) {
        const int toggle_pending = g_rt.camera_pending[kind].exchange(0, std::memory_order_relaxed);
        if (toggle_pending > 0) {
            apply_camera_toggle(kind, true, true);
        } else if (toggle_pending < 0) {
            apply_camera_toggle(kind, false, true);
        }
    }

    // 每帧采样键盘，手柄 detour 直接读这份结果；状态表 150ms 更新一次。
    ac_keymap::update();
    if (g_rt.clock >= g_rt.next_menu_vis) {
        g_rt.next_menu_vis = g_rt.clock + 0.15;
        refresh_menu_visibility();
    }
    if (g_rt.clock >= g_rt.next_keymap_state_poll) {
        g_rt.next_keymap_state_poll = g_rt.clock + 0.15;
        poll_keymap_state();
        const ac_keymap::State current = ac_keymap::state();
        if (current != g_rt.keymap_state) {
            g_rt.keymap_state = current;
            if (g_rt.clock >= g_rt.next_keymap_log) {
                g_rt.next_keymap_log = g_rt.clock + 2.0;
                log("按键映射: 状态表 → %s", ac_keymap::state_name(current));
                write_keymap_diag("state");
            }
        }
    }
    if (g_rt.clock >= g_rt.next_keymap_reload) {
        g_rt.next_keymap_reload = g_rt.clock + 1.0;
        if (ac_keymap::loaded()) {
            ac_keymap::reload_if_changed();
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

    if (g_rt.clock >= g_rt.next_state_poll) {
        g_rt.next_state_poll = g_rt.clock + 0.5;
        refresh_state_row();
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
            g_rt.icon_test_toggle = 0u;
            g_rt.state_row = 0u;
            g_rt.keymap_reload_item = 0u;
            g_rt.state_label.clear();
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
        if (!g_icon_active) {
            install_icon_hook();
            if (g_icon_active && g_rt.icon_block.load(std::memory_order_relaxed)) {
                g_icon_block.store(true, std::memory_order_relaxed);
            }
        } else {
            refresh_icon_slot();
            if (g_rt.icon_test.load(std::memory_order_relaxed) && !g_get_definition_active) {
                install_get_definition_hook(g_icon_base);
            }
        }
        const std::uint64_t icons = g_icon_request_count.exchange(0, std::memory_order_relaxed);
        flush_movie_names();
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

    // 【图标替换测试】诊断：只在 debug=1 时打；有替换/命中变化立刻打，否则 10 秒一条。
    const std::int64_t getdef_calls = g_getdef_calls.load(std::memory_order_relaxed);
    const std::int64_t getdef_hits = g_test_redirect_hits.load(std::memory_order_relaxed);
    const std::int64_t test_served = g_test_served.load(std::memory_order_relaxed);
    const bool icon_test_activity = getdef_hits != g_rt.reported_getdef_hits ||
                                    test_served != g_rt.reported_test_served;
    if (g_rt.debug.load(std::memory_order_relaxed) &&
        (icon_test_activity || g_rt.clock >= g_rt.next_icon_test_log)) {
        g_rt.next_icon_test_log = g_rt.clock + (icon_test_activity ? 2.0 : 10.0);
        g_rt.reported_getdef_calls = getdef_calls;
        g_rt.reported_getdef_hits = getdef_hits;
        g_rt.reported_test_served = test_served;
        log("图标测试: 影片替换=%llu 次，getDefinition 调用=%llu（命中 %llu / 未命中 %llu）",
            static_cast<unsigned long long>(test_served),
            static_cast<unsigned long long>(getdef_calls),
            static_cast<unsigned long long>(getdef_hits),
            static_cast<unsigned long long>(
                g_test_redirect_misses.load(std::memory_order_relaxed)));
        const int names = g_getdef_name_count.load(std::memory_order_relaxed);
        for (int i = 0; i < names && i < 3; ++i) {
            log("图标测试: getDefinition 查询示例 %d = %s", i + 1, g_getdef_names[i]);
        }
        const int vm_count = g_vm_stat_count.load(std::memory_order_relaxed);
        for (int i = 0; i < vm_count; ++i) {
            VmLookupStat stat{};
            {
                std::lock_guard<std::mutex> guard(g_vm_stat_mutex);
                stat = g_vm_stats[i];
            }
            log("图标测试: 查询 vm=%p 命中=%llu 未命中=%llu", stat.vm,
                static_cast<unsigned long long>(stat.hits),
                static_cast<unsigned long long>(stat.misses));
        }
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

// 按键映射文件：优先 keymap.ini；也接受模板里写的 advance_control-keymap.ini；
// 都没改名时退回仓库里的 keymap.template.ini。
void load_keymap_file() {
    const wchar_t* kCandidates[] = {L"keymap.ini", L"advance_control-keymap.ini",
                                    L"keymap.template.ini"};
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
        log("按键映射: 插件目录里没有 keymap.ini，按键映射未启用");
    }
}

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info) {
    if (vise::fill_info(info, "advance_control", "0.16.1", "ShaunFong") != VISE_OK) {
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
    // 上一轮存下来的游戏原版图标影片（有的话）：启动器影片里没有原版美术，靠它还原。
    load_icon_art_file();
    reset_trace_file();
    refresh_module_cache();
    load_config();
    // 图标屏蔽没有独立开关了：高级控制一开就必须立刻生效，ini 里的 icon_block 只作兼容保留。
    g_rt.icon_block.store(g_rt.block.load(std::memory_order_relaxed), std::memory_order_relaxed);
    g_icon_block.store(g_rt.icon_block.load(std::memory_order_relaxed), std::memory_order_relaxed);
    // 按键映射要一直可用：输入钩子本身不屏蔽任何输入（屏蔽只由 g_rt.block 决定），
    // 先装上才能拿到真实的 GetAsyncKeyState，再读 keymap.ini。
    install_hooks();
    // 游戏的鼠标读数走 GameInput（XInput/raw input 都拦不到左右键），尽早接管。
    install_gameinput_hook();
    install_dinput_probe();
    load_keymap_file();
    // 【图标替换测试】：改写器先自检（纯内存，不需要游戏），失败就永远不启用。
    ensure_test_image();
    g_test_ready.store(gfx_self_test(), std::memory_order_relaxed);
    // 测试必须配合图标屏蔽：屏蔽关着时影片是启动器画的，ini 里只写 icon_test=1 不生效。
    if (g_rt.icon_test.load(std::memory_order_relaxed) &&
        !g_icon_block.load(std::memory_order_relaxed)) {
        g_rt.icon_test.store(false, std::memory_order_relaxed);
        log("图标测试: ini 里 icon_test=1 但高级控制没开，已按关闭处理（测试要配合高级控制）");
    }
    g_test_enabled.store(g_rt.icon_test.load(std::memory_order_relaxed) &&
                             g_test_ready.load(std::memory_order_relaxed),
                         std::memory_order_relaxed);
    install_icon_hook();  // 接管指针槽 + getDefinition；是否屏蔽/替换由两个开关决定
    if (g_rt.icon_block.load(std::memory_order_relaxed)) {
        log("图标: 高级控制已开启（ini enabled=1），启动即屏蔽启动器图标；"
            "要恢复启动器图标请把 enabled 改成 0 并重启");
    }
    if (g_rt.icon_test.load(std::memory_order_relaxed)) {
        log("图标测试: ini 里 icon_test=1，启动即把按键图标换成测试图片（只影响图标影片）");
        log("图标测试: 图片模式=%d（0=字母 1=字母+位图标签 2=位图填充 3=色块拼图 4=单色块 "
            "5=四分格 诊断），不透明度/统一尺寸自动处理，图片=%s %dx%d 格子=%d",
            g_test_image_mode.load(std::memory_order_relaxed), g_test_image.source.c_str(),
            g_test_image.width, g_test_image.height,
            g_test_cell_override.load(std::memory_order_relaxed));
        if (g_icon_keep_original.load(std::memory_order_relaxed)) {
            log("图标测试: 只做重定向（icon_test_keep_original=1）—— 不改原字符定义，"
                "关掉开关后所有界面都能恢复原版，但设置页这类缓存了原始类实例的界面保持原版");
        }
    }
    if (g_rt.icon_test.load(std::memory_order_relaxed) && g_icon_active) {
        install_get_definition_hook(g_icon_base);
    }

    log("advance_control 已加载（enabled=%d debug=%d 图标屏蔽=%d 图标测试=%d "
        "相机：步行=%d 地面=%d 飞机=%d 船=%d）",
        g_rt.block.load(std::memory_order_relaxed) ? 1 : 0,
        g_rt.debug.load(std::memory_order_relaxed) ? 1 : 0,
        g_rt.icon_block.load(std::memory_order_relaxed) ? 1 : 0,
        g_rt.icon_test.load(std::memory_order_relaxed) ? 1 : 0,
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
        log("advance_control: 注册 tick 失败，菜单状态不会刷新");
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
    if (g_minhook_owner) {
        MH_Uninitialize();
        g_minhook_owner = false;
    }
    log("advance_control 已卸载");
    g_rt.host = nullptr;
}


