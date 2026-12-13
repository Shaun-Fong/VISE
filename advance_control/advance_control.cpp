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

constexpr const char* kPageId = "advance_control";
constexpr const char* kPageTitle = "高级控制";
constexpr const char* kPageDesc = "开启后屏蔽启动器与游戏的键鼠 / 手柄输入，只保留 VISE 菜单";

// ---------------------------------------------------------------------------
// 运行状态
// ---------------------------------------------------------------------------

// 相机上下文：0x00B69900 同时服务步行、地面载具、飞机/直升机、船/潜艇四套
// 相机（larp/vodka 用 model type 的 0x62 / 0x0E00 掩码区分驾驶座）。
enum VehicleKind : int {
    kKindWalking = 0,
    kKindGround = 1,
    kKindAircraft = 2,
    kKindBoat = 3,
    kKindCount = 4,
};

const char* kind_name(int kind) {
    switch (kind) {
        case kKindGround:
            return "地面载具";
        case kKindAircraft:
            return "飞机";
        case kKindBoat:
            return "船/潜艇";
        default:
            return "步行";
    }
}

struct Runtime {
    const vise_host_api_v1* host = nullptr;
    vise_handle_t tick_handle{};

    std::atomic<bool> block{false};
    std::atomic<bool> debug{true};
    std::atomic<int> pending{0};  // 1 = 请求开启，-1 = 请求关闭（菜单回调在渲染线程）
    // 图标屏蔽（菜单开关已移除）：跟随 enabled —— 高级控制一开就生效。变量保留给图标代码用。
    std::atomic<bool> icon_block{false};
    // 虚拟手柄常驻：游戏只在启动时枚举设备，中途打开高级控制它不会再认。开着这一项时，
    // 0 号槽对游戏永远报“已连接”，高级控制关着就喂中立状态，打开就喂映射表。
    std::atomic<bool> virtual_pad{true};
    std::atomic<int> icon_pending{0};
    // 【图标替换测试】：把按键图标换成 “TEST”，用来验证动态替换通路。
    std::atomic<bool> icon_test{false};
    std::atomic<int> icon_test_pending{0};
    std::atomic<HMODULE> menu_module{nullptr};
    std::atomic<HMODULE> core_module{nullptr};

    // 相机：0x00B69900 同时服务步行 / 地面 / 飞机 / 船四套相机，detour 按
    // vehicle_kind 选开关。
    std::atomic<bool> camera_walk_disable{true};
    std::atomic<bool> camera_ground_disable{true};
    std::atomic<bool> camera_air_disable{true};
    std::atomic<bool> camera_boat_disable{true};
    std::atomic<int> vehicle_kind{kKindWalking};
    std::atomic<bool> context_known{false};
    std::atomic<int> camera_pending[kKindCount]{};
    std::atomic<std::uint32_t> camera_holds[kKindCount]{};
    std::uint32_t reported_holds[kKindCount]{};
    std::int64_t reported_getdef_calls = 0;
    std::int64_t reported_getdef_hits = 0;
    std::int64_t reported_test_served = 0;
    double next_icon_test_log = 0.0;
    bool native_error_logged = false;
    bool context_source_logged = false;
    bool ped_zero_logged = false;
    bool ecs_diag_logged = false;
    bool ecs_fail_logged = false;

    bool hooks_ok = false;
    bool hooks_failed = false;

    bool menu_ready = false;
    const ExtAbi* ext = nullptr;
    ext_handle submenu = 0;
    ext_handle toggle_item = 0;
    ext_handle icon_toggle = 0;
    ext_handle icon_test_toggle = 0;
    ext_handle camera_toggle[kKindCount]{};
    ext_handle state_row = 0;
    ext_handle keymap_reload_item = 0;
    std::string state_label;
    vise_ps::Reader state_reader;
    double next_state_poll = 0.0;

    // 按键映射：当前生效的状态表、采样节奏、热重载与日志节流。
    ac_keymap::State keymap_state = ac_keymap::State::OnFoot;
    double next_keymap_state_poll = 0.0;
    double next_keymap_reload = 0.0;
    double next_keymap_log = 0.0;
    double next_keymap_diag = 0.0;
    double next_look_retry = 0.0;
    double next_gi_retry = 0.0;

    double clock = 0.0;
    double next_menu_check = 0.0;
    double next_status = 0.0;
    double next_hotkey = 0.0;
    double next_context = 0.0;
    double next_icon_check = 0.0;
    bool combo_was_down = false;
};

Runtime g_rt;
HMODULE g_self_module = nullptr;
std::wstring g_ini_path;

std::atomic<bool>* camera_flag(int kind) {
    switch (kind) {
        case kKindGround:
            return &g_rt.camera_ground_disable;
        case kKindAircraft:
            return &g_rt.camera_air_disable;
        case kKindBoat:
            return &g_rt.camera_boat_disable;
        default:
            return &g_rt.camera_walk_disable;
    }
}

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

void write_keymap_diag(const char* reason);

// %ls 在 "C" locale 下转中文会失败并输出空串（Windows CRT 的 wcstombs），
// 日志里的宽字符串统一先转成 UTF-8 再用 %s。
std::string utf8_from_wide(const std::wstring& text) {
    if (text.empty()) {
        return {};
    }
    const int needed = WideCharToMultiByte(CP_UTF8, 0, text.c_str(),
                                           static_cast<int>(text.size()), nullptr, 0, nullptr,
                                           nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string out(static_cast<std::size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), out.data(),
                        needed, nullptr, nullptr);
    return out;
}

// ---------------------------------------------------------------------------
// 钩子
// ---------------------------------------------------------------------------

using GetAsyncKeyStateFn = SHORT(WINAPI*)(int);
using GetKeyStateFn = SHORT(WINAPI*)(int);
using GetKeyboardStateFn = BOOL(WINAPI*)(PBYTE);
using GetRawInputDataFn = UINT(WINAPI*)(HRAWINPUT, UINT, LPVOID, PUINT, UINT);
using GetRawInputBufferFn = UINT(WINAPI*)(PRAWINPUT, PUINT, UINT);
using XInputGetStateFn = DWORD(WINAPI*)(DWORD, void*);
using XInputGetKeystrokeFn = DWORD(WINAPI*)(DWORD, UINT, void*);
using XInputGetCapabilitiesFn = DWORD(WINAPI*)(DWORD, DWORD, void*);

GetAsyncKeyStateFn g_real_get_async_key = nullptr;
GetKeyStateFn g_real_get_key_state = nullptr;
GetKeyboardStateFn g_real_get_keyboard_state = nullptr;
GetRawInputDataFn g_real_get_raw_input_data = nullptr;
GetRawInputBufferFn g_real_get_raw_input_buffer = nullptr;
XInputGetStateFn g_real_xinput_get_state = nullptr;
XInputGetStateFn g_real_xinput_get_state_ex = nullptr;
XInputGetKeystrokeFn g_real_xinput_get_keystroke = nullptr;
XInputGetCapabilitiesFn g_real_xinput_get_capabilities = nullptr;

std::atomic<std::uint32_t> g_packet{1};
// 诊断计数：游戏（非白名单调用方）在屏蔽中读手柄的次数，以及真正叠上映射的次数。
std::atomic<unsigned long long> g_xinput_block_calls{0};
std::atomic<unsigned long long> g_xinput_state_ex_calls{0};
std::atomic<unsigned long long> g_xinput_caps_calls{0};
std::atomic<unsigned long long> g_xinput_caps_blocked{0};
std::atomic<unsigned long long> g_keymap_applied{0};
// 屏蔽中游戏侧读键盘 / 读原始输入的次数（按设备类型分开），用来判断它到底走哪条输入路径。
std::atomic<unsigned long long> g_kb_block_calls{0};
std::atomic<unsigned long long> g_raw_kbd_calls{0};
std::atomic<unsigned long long> g_raw_mouse_calls{0};
std::atomic<unsigned long long> g_raw_hid_calls{0};
std::atomic<unsigned long long> g_raw_buffer_calls{0};

// 屏蔽中到底是谁在读手柄：最多记 8 个调用点，第一次见到时解析模块名。
// 只在诊断用；只有新调用点才走一次 GetModuleHandleExW。
struct CallerSlot {
    std::atomic<void*> address{nullptr};
    std::atomic<unsigned long long> count{0};
    char module[64]{};
};

CallerSlot g_callers[8];

void note_blocked_caller(void* address) {
    if (address == nullptr) {
        return;
    }
    for (CallerSlot& slot : g_callers) {
        const void* known = slot.address.load(std::memory_order_relaxed);
        if (known == address) {
            slot.count.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        if (known == nullptr) {
            void* expected = nullptr;
            if (!slot.address.compare_exchange_strong(expected, address,
                                                      std::memory_order_relaxed)) {
                continue;
            }
            char name[64] = "?";
            HMODULE module = nullptr;
            if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                       GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   reinterpret_cast<LPCWSTR>(address), &module) != 0 &&
                module != nullptr) {
                wchar_t path[MAX_PATH]{};
                const DWORD length = GetModuleFileNameW(module, path, MAX_PATH);
                if (length > 0) {
                    const wchar_t* base = path;
                    for (DWORD i = 0; i < length; ++i) {
                        if (path[i] == L'\\' || path[i] == L'/') {
                            base = path + i + 1;
                        }
                    }
                    WideCharToMultiByte(CP_UTF8, 0, base, -1, name, sizeof(name), nullptr,
                                        nullptr);
                }
            }
            std::memcpy(slot.module, name, sizeof(slot.module));
            slot.count.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
}
void* g_hook_targets[24]{};
int g_hook_target_count = 0;
bool g_minhook_owner = false;

bool blocking() {
    return g_rt.block.load(std::memory_order_relaxed);
}

bool is_allowed_caller(void* address) {
    if (address == nullptr) {
        return false;
    }
    HMODULE module = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(address), &module) == 0 ||
        module == nullptr) {
        return false;
    }
    return module == g_rt.menu_module.load(std::memory_order_relaxed) ||
           module == g_rt.core_module.load(std::memory_order_relaxed) ||
           module == g_self_module;
}

SHORT WINAPI detour_get_async_key_state(int vk) {
    void* caller = _ReturnAddress();
    if (blocking() && !is_allowed_caller(caller)) {
        g_kb_block_calls.fetch_add(1, std::memory_order_relaxed);
        return 0;
    }
    return g_real_get_async_key != nullptr ? g_real_get_async_key(vk) : 0;
}

SHORT WINAPI detour_get_key_state(int vk) {
    void* caller = _ReturnAddress();
    if (blocking() && !is_allowed_caller(caller)) {
        g_kb_block_calls.fetch_add(1, std::memory_order_relaxed);
        return 0;
    }
    return g_real_get_key_state != nullptr ? g_real_get_key_state(vk) : 0;
}

BOOL WINAPI detour_get_keyboard_state(PBYTE keys) {
    void* caller = _ReturnAddress();
    const BOOL ok = g_real_get_keyboard_state != nullptr ? g_real_get_keyboard_state(keys)
                                                          : FALSE;
    if (blocking() && !is_allowed_caller(caller) && keys != nullptr) {
        g_kb_block_calls.fetch_add(1, std::memory_order_relaxed);
        std::memset(keys, 0, 256);
    }
    return ok;
}

// 把鼠标原始输入喂给按键映射：滚轮（WheelUp/WheelDown）和位移（[mouse] 右摇杆）。
// 只读，不改游戏数据；屏蔽时也要喂，不然滚轮/视角键会失灵。
void feed_native_mouse(int dx, int dy);  // 原生 1:1 瞄准，定义在后面

void feed_raw_mouse(const RAWINPUT* input) {
    if (input == nullptr || input->header.dwType != RIM_TYPEMOUSE) {
        return;
    }
    const RAWMOUSE& mouse = input->data.mouse;
    if ((mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0 &&
        (mouse.lLastX != 0 || mouse.lLastY != 0)) {
        ac_keymap::feed_mouse(mouse.lLastX, mouse.lLastY);
        feed_native_mouse(mouse.lLastX, mouse.lLastY);
    }
    if ((mouse.usButtonFlags & RI_MOUSE_WHEEL) != 0) {
        ac_keymap::feed_wheel(static_cast<short>(mouse.usButtonData));
    }
}

// GetRawInputBuffer 一次给一串 RAWINPUT，按 header.dwSize 走。
void feed_raw_inputs(const RAWINPUT* data, UINT count) {
    const auto* at = reinterpret_cast<const unsigned char*>(data);
    for (UINT i = 0; i < count; ++i) {
        const auto* input = reinterpret_cast<const RAWINPUT*>(at);
        if (input->header.dwSize < sizeof(RAWINPUTHEADER)) {
            break;
        }
        feed_raw_mouse(input);
        at += input->header.dwSize;
    }
}

UINT WINAPI detour_get_raw_input_data(HRAWINPUT raw, UINT command, LPVOID data, PUINT size,
                                      UINT header) {
    void* caller = _ReturnAddress();
    if (g_real_get_raw_input_data == nullptr) {
        return 0;
    }
    const UINT result = g_real_get_raw_input_data(raw, command, data, size, header);
    // 鼠标输入是物理输入，先喂给按键映射（屏蔽时也要喂，不然轮盘键会失灵）。
    if (result != static_cast<UINT>(-1) && command == RID_INPUT && data != nullptr) {
        feed_raw_mouse(static_cast<const RAWINPUT*>(data));
    }
    if (blocking() && !is_allowed_caller(caller)) {
        if (command == RID_INPUT && data != nullptr) {
            const DWORD type = static_cast<const RAWINPUT*>(data)->header.dwType;
            if (type == RIM_TYPEKEYBOARD) {
                g_raw_kbd_calls.fetch_add(1, std::memory_order_relaxed);
            } else if (type == RIM_TYPEMOUSE) {
                g_raw_mouse_calls.fetch_add(1, std::memory_order_relaxed);
            } else if (type == RIM_TYPEHID) {
                g_raw_hid_calls.fetch_add(1, std::memory_order_relaxed);
            }
        }
        if (size != nullptr) {
            *size = 0;
        }
        return 0;
    }
    return result;
}

UINT WINAPI detour_get_raw_input_buffer(PRAWINPUT data, PUINT size, UINT header) {
    void* caller = _ReturnAddress();
    const bool blocked = blocking() && !is_allowed_caller(caller);
    if (blocked) {
        g_raw_buffer_calls.fetch_add(1, std::memory_order_relaxed);
    }
    if (g_real_get_raw_input_buffer == nullptr) {
        return 0;
    }
    const UINT result = g_real_get_raw_input_buffer(data, size, header);
    if (result != static_cast<UINT>(-1) && size != nullptr && data != nullptr &&
        *size > 0 && *size <= 128) {
        feed_raw_inputs(data, *size);
    }
    if (blocked) {
        if (size != nullptr) {
            *size = 0;
        }
        return 0;
    }
    return result;
}

// 把 keymap 采样到的虚拟按键叠到真实手柄状态上（XINPUT_STATE：包序号 4 字节，
// 之后依次是 buttons(u16)/LT/RT/LX/LY/RX/RY）。
void apply_keymap_state(void* state) {
    const ac_keymap::PadFrame pad = ac_keymap::frame();
    if (pad.empty() || state == nullptr) {
        return;
    }
    g_keymap_applied.fetch_add(1, std::memory_order_relaxed);
    auto* bytes = static_cast<std::uint8_t*>(state);
    auto* buttons = reinterpret_cast<std::uint16_t*>(bytes + 4);
    *buttons = static_cast<std::uint16_t>(*buttons | pad.buttons);
    if (bytes[6] < pad.left_trigger) {
        bytes[6] = pad.left_trigger;
    }
    if (bytes[7] < pad.right_trigger) {
        bytes[7] = pad.right_trigger;
    }
    if (pad.stick_active) {
        auto* axes = reinterpret_cast<std::int16_t*>(bytes + 8);
        axes[0] = pad.left_x;
        axes[1] = pad.left_y;
        axes[2] = pad.right_x;
        axes[3] = pad.right_y;
    }
}

// 虚拟手柄：只在映射表加载后启用，避免完全不用映射的机器也被报成“插了手柄”。
// 游戏只在启动时枚举设备，所以 0 号槽必须从启动第一帧就“已连接”，中途打开高级控制才有效。
bool virtual_pad_active() {
    return g_rt.virtual_pad.load(std::memory_order_relaxed) && ac_keymap::loaded();
}

void fill_virtual_caps(void* caps) {
    if (caps == nullptr) {
        return;
    }
    auto* bytes = static_cast<std::uint8_t*>(caps);
    std::memset(bytes, 0, 20);  // XINPUT_CAPABILITIES
    bytes[0] = 1;               // XINPUT_DEVTYPE_GAMEPAD
    bytes[1] = 1;               // XINPUT_DEVSUBTYPE_GAMEPAD
    *reinterpret_cast<std::uint16_t*>(bytes + 4) = 0xF3FF;  // 所有按钮
    bytes[6] = 255;                                         // 左扳机
    bytes[7] = 255;                                         // 右扳机
}

// 屏蔽时返回“已连接但全中立”的手柄状态，包序号必须递增：启动器靠它判断有没有新状态。
// 高级控制关着时（虚拟手柄模式）也报“已连接但中立”，这样游戏启动时就会绑定手柄，
// 中途再打开高级控制不用重启。
DWORD WINAPI detour_xinput_get_state(DWORD index, void* state) {
    void* caller = _ReturnAddress();
    const bool allowed = is_allowed_caller(caller);
    if (blocking() && !allowed) {
        g_xinput_block_calls.fetch_add(1, std::memory_order_relaxed);
        note_blocked_caller(caller);
        // 真手柄只接在 0 号槽：其它槽回“未连接”，跟真实机器一致。
        if (index != 0) {
            return ERROR_DEVICE_NOT_CONNECTED;
        }
        if (state != nullptr) {
            std::memset(state, 0, 16);  // XINPUT_STATE
            apply_keymap_state(state);
            *static_cast<DWORD*>(state) = g_packet.fetch_add(1, std::memory_order_relaxed) + 1;
        }
        return ERROR_SUCCESS;
    }
    const DWORD result = g_real_xinput_get_state != nullptr
                             ? g_real_xinput_get_state(index, state)
                             : ERROR_DEVICE_NOT_CONNECTED;
    if (result != ERROR_SUCCESS && !allowed && index == 0 && virtual_pad_active()) {
        if (state != nullptr) {
            std::memset(state, 0, 16);
            *static_cast<DWORD*>(state) = g_packet.fetch_add(1, std::memory_order_relaxed) + 1;
        }
        return ERROR_SUCCESS;
    }
    return result;
}

DWORD WINAPI detour_xinput_get_state_ex(DWORD index, void* state) {
    void* caller = _ReturnAddress();
    const bool allowed = is_allowed_caller(caller);
    if (blocking() && !allowed) {
        g_xinput_state_ex_calls.fetch_add(1, std::memory_order_relaxed);
        note_blocked_caller(caller);
        if (index != 0) {
            return ERROR_DEVICE_NOT_CONNECTED;
        }
        if (state != nullptr) {
            std::memset(state, 0, 16);
            apply_keymap_state(state);
            *static_cast<DWORD*>(state) = g_packet.fetch_add(1, std::memory_order_relaxed) + 1;
        }
        return ERROR_SUCCESS;
    }
    const DWORD result = g_real_xinput_get_state_ex != nullptr
                             ? g_real_xinput_get_state_ex(index, state)
                             : ERROR_DEVICE_NOT_CONNECTED;
    if (result != ERROR_SUCCESS && !allowed && index == 0 && virtual_pad_active()) {
        if (state != nullptr) {
            std::memset(state, 0, 16);
            *static_cast<DWORD*>(state) = g_packet.fetch_add(1, std::memory_order_relaxed) + 1;
        }
        return ERROR_SUCCESS;
    }
    return result;
}

DWORD WINAPI detour_xinput_get_keystroke(DWORD index, UINT flags, void* stroke) {
    void* caller = _ReturnAddress();
    if (blocking() && !is_allowed_caller(caller)) {
        if (stroke != nullptr) {
            std::memset(stroke, 0, 8);  // XINPUT_KEYSTROKE
        }
        return ERROR_EMPTY;
    }
    return g_real_xinput_get_keystroke != nullptr
               ? g_real_xinput_get_keystroke(index, flags, stroke)
               : ERROR_DEVICE_NOT_CONNECTED;
}

// 屏蔽时把 XINPUT_CAPABILITIES 报成“已连接的标准手柄”。真实实现找不到手柄会回
// ERROR_DEVICE_NOT_CONNECTED；有些游戏先问能力、拿到“没有”就不再读手柄状态，
// 那样即使 GetState 被喂了合成状态也会被整条忽略。
DWORD WINAPI detour_xinput_get_capabilities(DWORD index, DWORD flags, void* caps) {
    void* caller = _ReturnAddress();
    const bool allowed = is_allowed_caller(caller);
    g_xinput_caps_calls.fetch_add(1, std::memory_order_relaxed);
    if (blocking() && !allowed) {
        g_xinput_caps_blocked.fetch_add(1, std::memory_order_relaxed);
        note_blocked_caller(caller);
        if (index != 0) {
            return ERROR_DEVICE_NOT_CONNECTED;
        }
        fill_virtual_caps(caps);
        return ERROR_SUCCESS;
    }
    const DWORD result = g_real_xinput_get_capabilities != nullptr
                             ? g_real_xinput_get_capabilities(index, flags, caps)
                             : ERROR_DEVICE_NOT_CONNECTED;
    if (result != ERROR_SUCCESS && !allowed && index == 0 && virtual_pad_active()) {
        fill_virtual_caps(caps);
        return ERROR_SUCCESS;
    }
    return result;
}

bool hook_export(HMODULE module, const char* name, void* detour, void** original) {
    if (module == nullptr) {
        return false;
    }
    void* target = reinterpret_cast<void*>(GetProcAddress(module, name));
    if (target == nullptr) {
        log("advance_control: 找不到 %s", name);
        return false;
    }
    const MH_STATUS status = MH_CreateHook(target, detour, original);
    if (status != MH_OK) {
        log("advance_control: 挂钩 %s 失败（MinHook %d）", name, static_cast<int>(status));
        return false;
    }
    if (g_hook_target_count < 24) {
        g_hook_targets[g_hook_target_count++] = target;
    }
    return true;
}

bool ensure_minhook() {
    const MH_STATUS init = MH_Initialize();
    if (init == MH_OK) {
        g_minhook_owner = true;
        return true;
    }
    if (init == MH_ERROR_ALREADY_INITIALIZED) {
        return true;
    }
    log("advance_control: MinHook 初始化失败（%d）", static_cast<int>(init));
    return false;
}

bool install_hooks() {
    if (g_rt.hooks_ok) {
        return true;
    }
    if (g_rt.hooks_failed) {
        return false;
    }

    if (!ensure_minhook()) {
        g_rt.hooks_failed = true;
        return false;
    }

    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    const bool keys_async = hook_export(user32, "GetAsyncKeyState",
                                        reinterpret_cast<void*>(&detour_get_async_key_state),
                                        reinterpret_cast<void**>(&g_real_get_async_key));
    const bool keys_state = hook_export(user32, "GetKeyState",
                                        reinterpret_cast<void*>(&detour_get_key_state),
                                        reinterpret_cast<void**>(&g_real_get_key_state));
    const bool keyboard = hook_export(user32, "GetKeyboardState",
                                      reinterpret_cast<void*>(&detour_get_keyboard_state),
                                      reinterpret_cast<void**>(&g_real_get_keyboard_state));
    const bool raw_data = hook_export(user32, "GetRawInputData",
                                      reinterpret_cast<void*>(&detour_get_raw_input_data),
                                      reinterpret_cast<void**>(&g_real_get_raw_input_data));
    const bool raw_buffer = hook_export(user32, "GetRawInputBuffer",
                                        reinterpret_cast<void*>(&detour_get_raw_input_buffer),
                                        reinterpret_cast<void**>(&g_real_get_raw_input_buffer));

    HMODULE xinput = GetModuleHandleW(L"xinput1_4.dll");
    if (xinput == nullptr) {
        xinput = LoadLibraryW(L"xinput1_4.dll");
    }
    bool pad_state = false;
    bool pad_state_ex = false;
    bool pad_keys = false;
    bool pad_caps = false;
    if (xinput != nullptr) {
        pad_state = hook_export(xinput, "XInputGetState",
                                reinterpret_cast<void*>(&detour_xinput_get_state),
                                reinterpret_cast<void**>(&g_real_xinput_get_state));
        const auto* ordinal = reinterpret_cast<const char*>(MAKEINTRESOURCEA(100));
        void* target = reinterpret_cast<void*>(GetProcAddress(xinput, ordinal));
        if (target != nullptr &&
            MH_CreateHook(target, reinterpret_cast<void*>(&detour_xinput_get_state_ex),
                          reinterpret_cast<void**>(&g_real_xinput_get_state_ex)) == MH_OK) {
            if (g_hook_target_count < 24) {
                g_hook_targets[g_hook_target_count++] = target;
            }
            pad_state_ex = true;
        }
        pad_keys = hook_export(xinput, "XInputGetKeystroke",
                               reinterpret_cast<void*>(&detour_xinput_get_keystroke),
                               reinterpret_cast<void**>(&g_real_xinput_get_keystroke));
        pad_caps = hook_export(xinput, "XInputGetCapabilities",
                               reinterpret_cast<void*>(&detour_xinput_get_capabilities),
                               reinterpret_cast<void**>(&g_real_xinput_get_capabilities));
    }

    // 有些游戏 / 启动器还在用老接口；加载了就顺手挂上。
    HMODULE xinput_old = GetModuleHandleW(L"xinput9_1_0.dll");
    bool pad_old = false;
    if (xinput_old != nullptr) {
        pad_old = hook_export(xinput_old, "XInputGetState",
                              reinterpret_cast<void*>(&detour_xinput_get_state),
                              reinterpret_cast<void**>(&g_real_xinput_get_state));
        hook_export(xinput_old, "XInputGetCapabilities",
                    reinterpret_cast<void*>(&detour_xinput_get_capabilities),
                    reinterpret_cast<void**>(&g_real_xinput_get_capabilities));
    }

    // 少数老游戏直接链 xinput1_3；已经加载了就一起挂（同一张 detour，真实函数语义相同）。
    HMODULE xinput_13 = GetModuleHandleW(L"xinput1_3.dll");
    bool pad_13 = false;
    if (xinput_13 != nullptr) {
        pad_13 = hook_export(xinput_13, "XInputGetState",
                             reinterpret_cast<void*>(&detour_xinput_get_state),
                             reinterpret_cast<void**>(&g_real_xinput_get_state));
        hook_export(xinput_13, "XInputGetCapabilities",
                    reinterpret_cast<void*>(&detour_xinput_get_capabilities),
                    reinterpret_cast<void**>(&g_real_xinput_get_capabilities));
    }

    const bool any_key = keys_async || keys_state || keyboard || raw_data || raw_buffer;
    const bool any_pad = pad_state || pad_state_ex || pad_keys || pad_old || pad_13;
    if (!any_key && !any_pad) {
        g_rt.hooks_failed = true;
        log("advance_control: 输入钩子全部安装失败");
        return false;
    }

    for (int i = 0; i < g_hook_target_count; ++i) {
        MH_EnableHook(g_hook_targets[i]);
    }
    g_rt.hooks_ok = true;
    g_rt.hooks_failed = false;
    ac_keymap::set_key_state_fn(g_real_get_async_key);
    log("advance_control: 输入钩子已安装（键鼠 %d/5，手柄 %d/5，能力钩子=%d）",
        (keys_async ? 1 : 0) + (keys_state ? 1 : 0) + (keyboard ? 1 : 0) + (raw_data ? 1 : 0) +
            (raw_buffer ? 1 : 0),
        (pad_state ? 1 : 0) + (pad_state_ex ? 1 : 0) + (pad_keys ? 1 : 0) + (pad_old ? 1 : 0) +
            (pad_13 ? 1 : 0),
        pad_caps ? 1 : 0);
    // 判断游戏到底走哪条手柄输入路径：GameInput / dinput8 也在，就不是纯 XInput。
    log("advance_control: 手柄相关模块 xinput1_4=%d xinput1_3=%d xinput9_1_0=%d "
        "GameInput=%d dinput8=%d",
        GetModuleHandleW(L"xinput1_4.dll") != nullptr ? 1 : 0,
        GetModuleHandleW(L"xinput1_3.dll") != nullptr ? 1 : 0,
        GetModuleHandleW(L"xinput9_1_0.dll") != nullptr ? 1 : 0,
        GetModuleHandleW(L"GameInput.dll") != nullptr ? 1 : 0,
        GetModuleHandleW(L"dinput8.dll") != nullptr ? 1 : 0);
    return true;
}

void uninstall_hooks() {
    if (!g_rt.hooks_ok) {
        return;
    }
    g_rt.block.store(false, std::memory_order_relaxed);
    g_rt.hooks_ok = false;
    // 只拆卸输入钩子：相机钩子独立存在，MH_DisableHook(MH_ALL_HOOKS) 会把它一起关掉。
    for (int i = 0; i < g_hook_target_count; ++i) {
        MH_DisableHook(g_hook_targets[i]);
        MH_RemoveHook(g_hook_targets[i]);
    }
    g_hook_target_count = 0;
}

// ---------------------------------------------------------------------------
// 相机：关闭自动回正（步行 / 驾驶）
//
// 游戏 1.0.2.1 的 0x00B69900（文档里的 auto_centre_update，签名
// void(void* ac, uint8_t flag)）只有一个调用点 0x007C5EE1，位于玩家相机
// update（0x0420A0E0）→ 0x007C5C40 → 0x007C5DC0 这条链上，紧挨着
// look_pull(0x00E4E3D0)。入口处先把 *[ac+0xD8]、*[ac+0xE0] 写进
// *[ac+0xE8] 和 [ac+0xF0]，再按 flag 分支：
//   flag == 0：跑弹簧阻尼积分（0x00B69A10 / 0x00B69E10）——回正就发生在这里；
//   flag != 0：把四个弹簧（+0x48/+0x64/+0x80/+0x9C）置零并把 +0x178 清 0。
//
// 同一个函数既服务步行相机也服务地面 / 飞机 / 船载具相机，detour 按
// vehicle_kind 选对应的开关：命中开关时，调用原函数后把朝向/俯仰按回调用前的
// 值，并清掉四个弹簧的速度与目标，相机就停在鼠标离开的位置。
// vehicle_kind 由 tick 线程每 0.25 秒从 ECS 内存读一次，detour 只读原子变量。
//
// 注意：+0xE8 是“输出向量”的指针（4 个 float），不是内联数组；回写必须写
// 指针目标，否则会把指针覆盖成两个 float 的位模式，原函数下一帧直接崩
// （0xC0000005 @ +0xB6992E）。这个函数在相机的自旋锁内被调用（每帧），
// detour 里只做原子读写。
// ---------------------------------------------------------------------------

using AutoCentreFn = void(VISE_CALL*)(void* ac, std::uint8_t flag);

constexpr std::uintptr_t kAutoCentreRva = 0x00B69900;
constexpr std::uint8_t kAutoCentrePrologue[7] = {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x20};
constexpr std::uintptr_t kCamHeadingPtrOff = 0xD8;
constexpr std::uintptr_t kCamPitchPtrOff = 0xE0;
constexpr std::uintptr_t kCamOutputOff = 0xE8;
constexpr std::uintptr_t kCamOut4Off = 0xF0;
constexpr std::uintptr_t kCamResetOff = 0x178;
constexpr std::uintptr_t kCamSpringOffsets[4] = {0x48, 0x64, 0x80, 0x9C};
// 每个弹簧 0x1C 字节：+0x00 当前值，+0x04 速度，+0x10 目标值，+0x18 比例。
constexpr std::uintptr_t kCamSpringCurrent = 0x00;
constexpr std::uintptr_t kCamSpringVelocity = 0x04;
constexpr std::uintptr_t kCamSpringTarget = 0x10;
constexpr std::uintptr_t kCamSpringScale = 0x18;

// profiles/natives.1.0.2.1.json
constexpr std::uint64_t kHashPlayerPedId = 0x6471F11FF69D8A77ull;
constexpr std::uint64_t kHashIsPedInAnyVehicle = 0xE2DA35F466854298ull;

AutoCentreFn g_real_auto_centre = nullptr;
void* g_cam_target = nullptr;
bool g_cam_hooked = false;
std::atomic<std::uintptr_t> g_game_base{0};

float read_cam_float(const std::uint8_t* base, std::uintptr_t pointer_off, bool* ok) {
    const auto* pointer = *reinterpret_cast<const float* const*>(base + pointer_off);
    if (pointer == nullptr) {
        *ok = false;
        return 0.0f;
    }
    *ok = true;
    return *pointer;
}

// 把 0x1C 字节的阻尼弹簧整体放回静止：当前值 / 目标值都等于 value，速度 0，
// 比例 1.0。只清速度是不够的——车辆跟随相机每帧都会按“目标值”把弹簧重新
// 积分回自动回正的角度（larp/vodka 的 hold_auto_center 就是四个弹簧全写）。
void reset_spring(std::uint8_t* spring, float value) {
    *reinterpret_cast<float*>(spring + kCamSpringCurrent) = value;
    *reinterpret_cast<float*>(spring + kCamSpringVelocity) = 0.0f;
    *reinterpret_cast<float*>(spring + kCamSpringTarget) = value;
    *reinterpret_cast<float*>(spring + kCamSpringScale) = 1.0f;
}

void VISE_CALL detour_auto_centre(void* ac, std::uint8_t flag) {
    if (g_real_auto_centre == nullptr) {
        return;
    }
    // flag != 0 是“重置”路径（0x140B699A2：四个弹簧清零 + 0x178），游戏自己
    // 已经复位，不需要也不应该再按住；步行 / 驾驶的自动回正都走 flag == 0。
    if (ac == nullptr || (flag & 0xFFu) != 0u) {
        g_real_auto_centre(ac, flag);
        return;
    }

    auto* base = static_cast<std::uint8_t*>(ac);
    bool has_heading = false;
    bool has_pitch = false;
    const float heading = read_cam_float(base, kCamHeadingPtrOff, &has_heading);
    const float pitch = read_cam_float(base, kCamPitchPtrOff, &has_pitch);
    auto* heading_ptr = *reinterpret_cast<float**>(base + kCamHeadingPtrOff);
    auto* pitch_ptr = *reinterpret_cast<float**>(base + kCamPitchPtrOff);
    // +0xE8 是“输出向量”的指针（4 个 float），+0xF0 是同一份数据的内联副本：
    // 原函数入口就是 `mov rax,[rsi+0xE8]; vmovaps [rax],xmm0`。所以回写必须写
    // 指针目标，不能把 +0xE8 本身当内联数组——否则会把指针覆盖成两个 float 的
    // 位模式，原函数随后 `vmovaps [rax]` 直接崩掉（0xC0000005）。
    float* output = *reinterpret_cast<float**>(base + kCamOutputOff);

    const int kind = g_rt.vehicle_kind.load(std::memory_order_relaxed);
    const int camera_kind = (kind >= 0 && kind < kKindCount) ? kind : kKindWalking;
    const bool disable = camera_flag(camera_kind)->load(std::memory_order_relaxed);

    g_real_auto_centre(ac, flag);

    if (!disable || !has_heading || !has_pitch || output == nullptr) {
        return;
    }

    // 步行相机靠 +0xD8/+0xE0 指回的角度驱动，所以这两个也按住（这是 0.2.3
    // 之前验证过能关掉步行回正的写法）；驾驶相机则靠下面四个弹簧，弹簧要连
    // 当前值 / 目标值一起复位，否则跟随相机会每帧把角度积分回自动回正。
    if (heading_ptr != nullptr) {
        *heading_ptr = heading;
    }
    if (pitch_ptr != nullptr) {
        *pitch_ptr = pitch;
    }
    const float out[4] = {heading, pitch, 0.0f, 0.0f};
    std::memcpy(output, out, sizeof(out));
    std::memcpy(base + kCamOut4Off, out, sizeof(out));
    // 前两个弹簧是输出向量的两路（0），后两个是朝向 / 俯仰。顺序和
    // larp/vodka `hold_auto_center` 一致。
    reset_spring(base + kCamSpringOffsets[0], 0.0f);
    reset_spring(base + kCamSpringOffsets[1], 0.0f);
    reset_spring(base + kCamSpringOffsets[2], heading);
    reset_spring(base + kCamSpringOffsets[3], pitch);
    *reinterpret_cast<float*>(base + kCamResetOff) = 0.0f;

    g_rt.camera_holds[camera_kind].fetch_add(1, std::memory_order_relaxed);
}

// 运行器（larp/victory 等）进程里，游戏镜像不一定在模块列表里：VISE core
// 自己也是用 VirtualQuery 扫“映射镜像”（MZ + SizeOfImage + COFF 时间戳）来找
// 游戏基址的（core/src/process_scanner.cpp: find_mapped_pe_for_profile）。
// 这里照做：先枚举已加载模块（快路径），再扫进程地址空间里的映射 PE。
constexpr std::uint32_t kGameImageSize = 184995840u;   // profiles/1.0.2.1.json
constexpr std::uint32_t kGameTimestamp = 0x6AF783D4u;  // profiles/1.0.2.1.json

bool is_readable_protection(DWORD protect) {
    switch (protect & 0xFFu) {
        case PAGE_READONLY:
        case PAGE_READWRITE:
        case PAGE_WRITECOPY:
        case PAGE_EXECUTE_READ:
        case PAGE_EXECUTE_READWRITE:
        case PAGE_EXECUTE_WRITECOPY:
            return true;
        default:
            return false;
    }
}

// SEH 隔离：扫描时别的线程可能刚好改保护/卸载，读失败就当作不匹配。
bool read_guarded(const void* source, void* destination, std::size_t size) noexcept {
    __try {
        std::memcpy(destination, source, size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

template <typename T>
bool read_mem(const void* address, T& out) noexcept {
    return read_guarded(address, &out, sizeof(T));
}

// ---------------------------------------------------------------------------
// 步行 / 载具上下文判定（ECS 内存，照抄 larp / vodka `vehicle.rs` 的 seat()）
//
// 原生 PLAYER_PED_ID + IS_PED_IN_ANY_VEHICLE 在这台机器上一直返回“步行”，
// 所以改成直接读游戏内存：LOCAL_PLAYER 全局拿到本地 CPed 指针（+0x9C 是
// 实体句柄），再从 ECS 组件表里取 CPed 的 0x47 号组件（flags & 0x20 表示在
// 载具里，+0x898 是 CVehicle*），取不到再看 0x46 号组件（+0xDB2 bit0，
// +0xDA0 是 CVehicle*）。偏移全部来自 1.0.2.1。
//
// 拿到 CVehicle* 后再读模型类型，区分地面 / 飞机 / 船（vodka 的
// classify_driver_seat）：CVehicle+0x20 -> CVehicleModelInfo*，+0x99 & 0x07
// 必须等于 5（载具模型），+0x1DC 是模型类型位掩码。
// ---------------------------------------------------------------------------
constexpr std::uintptr_t kLocalPlayerGlobal = 0x0AB56E38;  // u64 CPed*
constexpr std::uintptr_t kPedCompStrideGlobal = 0x0ABBEECC; // u32
constexpr std::uintptr_t kPedCompMapGlobal = 0x0ABBEED8;    // u64
constexpr std::uintptr_t kPedCompPoolsGlobal = 0x0ABBEEE8;  // u64
constexpr std::uint32_t kInvalidHandleIdx = 0x0001FFFFu;
constexpr std::uintptr_t kPedCompVehicleId = 0x47;
constexpr std::uintptr_t kPedCompVehicleAltId = 0x46;
constexpr std::uint32_t kPedInVehicleBit = 0x20u;
constexpr std::uint8_t kEntityTypePed = 3;
constexpr std::uint8_t kEntityTypeVehicle = 2;

constexpr std::uintptr_t kVehicleModelInfoOff = 0x20;
constexpr std::uintptr_t kModelInfoTypeOff = 0x99;
constexpr std::uintptr_t kModelInfoVehicleTypeOff = 0x1DC;
constexpr std::uint8_t kModelInfoVehicleTag = 5;
constexpr std::uint8_t kModelInfoTagMask = 0x07;
constexpr std::uint32_t kVehicleTypeAircraftMask = 0x62u;  // bit 1/5/6：飞机、直升机
constexpr std::uint32_t kVehicleTypeBoatMask = 0x0E00u;    // bit 9/10/11：船、潜艇

bool find_ped_component(const std::uint8_t* base, std::uint32_t ped_handle,
                        std::uintptr_t comp_id, const std::uint8_t*& comp) {
    if ((ped_handle & 0x003E0000u) != 0x00060000u) {
        return false;
    }
    std::uint32_t stride = 0;
    std::uint64_t map = 0;
    std::uint64_t pools = 0;
    if (!read_mem(base + kPedCompStrideGlobal, stride) || stride == 0 || stride > 0x400) {
        return false;
    }
    if (!read_mem(base + kPedCompMapGlobal, map) || !read_mem(base + kPedCompPoolsGlobal, pools)) {
        return false;
    }
    const std::uint32_t index = ped_handle & kInvalidHandleIdx;
    if (index >= 0x10000u) {
        return false;
    }
    std::uint16_t slot = 0;
    const auto slot_address = map + (static_cast<std::uint64_t>(index) * stride + comp_id) * 2u;
    if (!read_mem(reinterpret_cast<const void*>(slot_address), slot) || slot == 0xFFFFu) {
        return false;
    }
    std::uint64_t pool_base = 0;
    std::uint64_t element_size = 0;
    if (!read_mem(reinterpret_cast<const void*>(pools + comp_id * 16u), pool_base) ||
        !read_mem(reinterpret_cast<const void*>(pools + comp_id * 16u + 8u), element_size)) {
        return false;
    }
    if (element_size == 0 || element_size > 0x40000u) {
        return false;
    }
    comp = reinterpret_cast<const std::uint8_t*>(pool_base + static_cast<std::uint64_t>(slot) * element_size);
    return true;
}

bool entity_is_type(const std::uint64_t address, std::uint8_t type) {
    std::uint8_t actual = 0;
    return address != 0 &&
           read_mem(reinterpret_cast<const void*>(address + 0x30), actual) && actual == type;
}

// known=false：读不到 LOCAL_PLAYER / 句柄（游戏还没进场景），调用方保留上一次结果。
struct EcsDiag {
    std::uint64_t player = 0;
    std::uint32_t handle = 0;
    std::uint64_t comp_vehicle = 0;
    std::uint32_t flags = 0;
    std::uint64_t vehicle = 0;
    std::uint32_t model_type = 0;
    bool comp_found = false;
};

// CVehicle* -> 地面 / 飞机 / 船。模型信息读不到时按地面载具处理（最常见），
// 不会因为模型表异常把“正在开车”误判成步行。
int classify_vehicle(std::uint64_t vehicle, std::uint32_t* model_type_out) {
    if (model_type_out != nullptr) {
        *model_type_out = 0;
    }
    if (vehicle == 0) {
        return kKindGround;
    }
    std::uint64_t model_info = 0;
    if (!read_mem(reinterpret_cast<const void*>(vehicle + kVehicleModelInfoOff), model_info) ||
        model_info == 0) {
        return kKindGround;
    }
    const auto* info = reinterpret_cast<const std::uint8_t*>(model_info & ~std::uint64_t{0x0F});
    std::uint8_t tag = 0;
    if (!read_mem(info + kModelInfoTypeOff, tag) ||
        (tag & kModelInfoTagMask) != kModelInfoVehicleTag) {
        return kKindGround;
    }
    std::uint32_t model_type = 0;
    if (!read_mem(info + kModelInfoVehicleTypeOff, model_type)) {
        return kKindGround;
    }
    if (model_type_out != nullptr) {
        *model_type_out = model_type;
    }
    if ((model_type & kVehicleTypeAircraftMask) != 0) {
        return kKindAircraft;
    }
    if ((model_type & kVehicleTypeBoatMask) != 0) {
        return kKindBoat;
    }
    return kKindGround;
}

int ecs_vehicle_kind(const std::uint8_t* base, bool* known, EcsDiag* diag = nullptr) {
    *known = false;
    if (diag != nullptr) {
        *diag = EcsDiag{};
    }
    std::uint64_t player = 0;
    if (base == nullptr || !read_mem(base + kLocalPlayerGlobal, player) || player == 0) {
        return kKindWalking;
    }
    if (diag != nullptr) {
        diag->player = player;
    }
    std::uint8_t type = 0;
    if (!read_mem(reinterpret_cast<const void*>(player + 0x30), type) || type != kEntityTypePed) {
        return kKindWalking;
    }
    std::uint32_t handle = 0;
    if (!read_mem(reinterpret_cast<const void*>(player + 0x9C), handle)) {
        return kKindWalking;
    }
    *known = true;
    if (diag != nullptr) {
        diag->handle = handle;
    }
    const std::uint8_t* comp = nullptr;
    if (find_ped_component(base, handle, kPedCompVehicleId, comp)) {
        std::uint32_t flags = 0;
        std::uint64_t vehicle = 0;
        const bool read_ok = read_mem(comp + 0x10, flags) && read_mem(comp + 0x898, vehicle);
        if (diag != nullptr) {
            diag->comp_found = true;
            diag->comp_vehicle = reinterpret_cast<std::uintptr_t>(comp);
            if (read_ok) {
                diag->flags = flags;
                diag->vehicle = vehicle;
            }
        }
        if (read_ok && (flags & kPedInVehicleBit) != 0 &&
            entity_is_type(vehicle, kEntityTypeVehicle)) {
            return classify_vehicle(vehicle, diag != nullptr ? &diag->model_type : nullptr);
        }
    }
    if (find_ped_component(base, handle, kPedCompVehicleAltId, comp)) {
        std::uint8_t bit = 0;
        std::uint64_t vehicle = 0;
        if (read_mem(comp + 0xDB2, bit) && (bit & 1u) != 0 && read_mem(comp + 0xDA0, vehicle) &&
            entity_is_type(vehicle, kEntityTypeVehicle)) {
            if (diag != nullptr) {
                diag->vehicle = vehicle;
            }
            return classify_vehicle(vehicle, diag != nullptr ? &diag->model_type : nullptr);
        }
    }
    return kKindWalking;
}

struct PeIdentity {
    std::uint32_t image_size = 0;
    std::uint32_t timestamp = 0;
};

bool read_pe_identity(const std::uint8_t* base, PeIdentity* out) {
    std::uint8_t dos[0x40]{};
    if (!read_guarded(base, dos, sizeof(dos)) || dos[0] != 'M' || dos[1] != 'Z') {
        return false;
    }
    const auto lfanew = *reinterpret_cast<const std::uint32_t*>(dos + 0x3C);
    if (lfanew < 0x40u || lfanew > 0x1000u) {
        return false;
    }
    std::uint8_t nt[0x108]{};  // IMAGE_NT_HEADERS64
    if (!read_guarded(base + lfanew, nt, sizeof(nt)) || nt[0] != 'P' || nt[1] != 'E' ||
        nt[2] != 0 || nt[3] != 0) {
        return false;
    }
    out->timestamp = *reinterpret_cast<const std::uint32_t*>(nt + 8);
    const auto magic = *reinterpret_cast<const std::uint16_t*>(nt + 24);
    if (magic != 0x20Bu && magic != 0x10Bu) {
        return false;
    }
    out->image_size = *reinterpret_cast<const std::uint32_t*>(nt + 24 + 56);
    return out->image_size != 0;
}

HMODULE find_auto_centre_module(std::uint8_t** target_out) {
    HANDLE process = GetCurrentProcess();
    HMODULE modules[512]{};
    DWORD needed = 0;
    if (EnumProcessModules(process, modules, sizeof(modules), &needed) == FALSE) {
        log("相机: 枚举已加载模块失败（错误码 %lu）", GetLastError());
        return nullptr;
    }
    const DWORD count = needed / static_cast<DWORD>(sizeof(HMODULE));
    HMODULE best = nullptr;
    std::uint8_t* best_target = nullptr;
    std::size_t best_size = 0;
    for (DWORD i = 0; i < count && i < 512; ++i) {
        MODULEINFO info{};
        if (GetModuleInformation(process, modules[i], &info, sizeof(info)) == FALSE ||
            info.lpBaseOfDll == nullptr ||
            info.SizeOfImage <= kAutoCentreRva + sizeof(kAutoCentrePrologue)) {
            continue;
        }
        auto* target = static_cast<std::uint8_t*>(info.lpBaseOfDll) + kAutoCentreRva;
        MEMORY_BASIC_INFORMATION region{};
        if (VirtualQuery(target, &region, sizeof(region)) == 0 || region.State != MEM_COMMIT ||
            region.AllocationBase != info.lpBaseOfDll ||
            (region.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0 ||
            target + sizeof(kAutoCentrePrologue) >
                static_cast<std::uint8_t*>(region.BaseAddress) + region.RegionSize) {
            continue;
        }
        std::uint8_t bytes[sizeof(kAutoCentrePrologue)]{};
        std::memcpy(bytes, target, sizeof(bytes));
        if (std::memcmp(bytes, kAutoCentrePrologue, sizeof(bytes)) != 0) {
            continue;
        }
        if (best == nullptr || info.SizeOfImage > best_size) {
            best = modules[i];
            best_target = target;
            best_size = info.SizeOfImage;
        }
    }
    *target_out = best_target;
    return best;
}

// 扫进程里所有映射的 PE，在 +0x00B69900 处找匹配的 prologue；优先
// profiles/1.0.2.1.json 里记录的 image_size + COFF 时间戳完全一致的那个。
std::uint8_t* find_mapped_game_image(bool* exact_out, PeIdentity* identity_out) {
    SYSTEM_INFO system_info{};
    GetSystemInfo(&system_info);
    const auto min_address =
        reinterpret_cast<std::uintptr_t>(system_info.lpMinimumApplicationAddress);
    const auto max_address =
        reinterpret_cast<std::uintptr_t>(system_info.lpMaximumApplicationAddress);
    std::uintptr_t address = min_address;
    std::uint8_t* fallback = nullptr;
    PeIdentity fallback_identity{};
    MEMORY_BASIC_INFORMATION mbi{};
    while (address < max_address) {
        if (VirtualQuery(reinterpret_cast<LPCVOID>(address), &mbi, sizeof(mbi)) != sizeof(mbi)) {
            break;
        }
        const auto region_base = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress);
        const auto region_size = static_cast<std::uintptr_t>(mbi.RegionSize);
        if (region_size == 0) {
            break;
        }
        if (mbi.State == MEM_COMMIT && region_size >= 0x1000u &&
            is_readable_protection(mbi.Protect) &&
            (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) == 0) {
            auto* candidate = reinterpret_cast<std::uint8_t*>(region_base);
            PeIdentity identity{};
            if (read_pe_identity(candidate, &identity) &&
                identity.image_size > kAutoCentreRva + 0x2000u) {
                std::uint8_t bytes[sizeof(kAutoCentrePrologue)]{};
                if (read_guarded(candidate + kAutoCentreRva, bytes, sizeof(bytes)) &&
                    std::memcmp(bytes, kAutoCentrePrologue, sizeof(bytes)) == 0) {
                    if (identity.image_size == kGameImageSize &&
                        identity.timestamp == kGameTimestamp) {
                        *exact_out = true;
                        *identity_out = identity;
                        return candidate;
                    }
                    if (fallback == nullptr || identity.image_size > fallback_identity.image_size) {
                        fallback = candidate;
                        fallback_identity = identity;
                    }
                }
            }
        }
        if (region_base > max_address - region_size) {
            break;
        }
        const std::uintptr_t next_address = region_base + region_size;
        if (next_address <= address) {
            break;
        }
        address = next_address;
    }
    if (fallback != nullptr) {
        *exact_out = false;
        *identity_out = fallback_identity;
    }
    return fallback;
}

bool install_camera_hook() {
    if (g_cam_hooked) {
        return true;
    }
    std::uint8_t* target = nullptr;
    std::wstring source;
    HMODULE game_module = find_auto_centre_module(&target);
    if (game_module != nullptr && target != nullptr) {
        wchar_t module_path[MAX_PATH]{};
        const DWORD path_len = GetModuleFileNameW(game_module, module_path, MAX_PATH);
        source = path_len > 0 ? module_path : L"<unknown module>";
        log("相机: 在模块 %s 的 +0x00B69900 找到 auto_centre_update",
            utf8_from_wide(source).c_str());
    } else {
        bool exact = false;
        PeIdentity identity{};
        std::uint8_t* image = find_mapped_game_image(&exact, &identity);
        if (image == nullptr) {
            log("相机: 找不到 1.0.2.1 的游戏镜像（模块列表和映射镜像里都没有匹配的 auto_centre_update prologue；不是 1.0.2.1 或游戏还没加载？），跳过相机钩子");
            return false;
        }
        target = image + kAutoCentreRva;
        source = exact ? L"映射镜像（image_size/时间戳与 1.0.2.1 一致）"
                       : L"映射镜像（image_size/时间戳与 1.0.2.1 不同，按 prologue 匹配）";
        log("相机: 在映射镜像 0x%llX（image_size=0x%X timestamp=0x%08X）的 +0x00B69900 找到 auto_centre_update",
            static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(image)),
            identity.image_size, identity.timestamp);
    }

    if (!ensure_minhook()) {
        return false;
    }
    const MH_STATUS status = MH_CreateHook(target, reinterpret_cast<void*>(&detour_auto_centre),
                                           reinterpret_cast<void**>(&g_real_auto_centre));
    if (status != MH_OK) {
        log("相机: 挂钩 0x00B69900 失败（MinHook %d）", static_cast<int>(status));
        g_real_auto_centre = nullptr;
        return false;
    }
    MH_EnableHook(target);
    g_cam_target = target;
    g_game_base.store(reinterpret_cast<std::uintptr_t>(target) - kAutoCentreRva,
                      std::memory_order_release);
    g_cam_hooked = true;
    log("相机: 已挂钩 auto_centre_update @ 0x%llX（%s + 0x00B69900）",
        static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(target)),
        utf8_from_wide(source).c_str());
    return true;
}

void uninstall_camera_hook() {
    if (!g_cam_hooked) {
        return;
    }
    g_cam_hooked = false;
    if (g_cam_target != nullptr) {
        MH_DisableHook(g_cam_target);
        MH_RemoveHook(g_cam_target);
    }
    g_cam_target = nullptr;
    g_real_auto_centre = nullptr;
    g_game_base.store(0, std::memory_order_release);
}

// ---------------------------------------------------------------------------
// 原生 1:1 鼠标瞄准（look_pull，RVA 0x00E4E3D0）
//
// 游戏每帧调 look_pull，把本帧要转的弧度填进 LookInputBlock：+0x00 朝向、
// +0x04 俯仰、+0x30/+0x34 相机缩放（函数内部先乘 +0x20/+0x30 的缩放）。
// 返回之后按同一个缩放比例补上「鼠标计数 × 灵敏度」，效果就等于原生鼠标：
// 转角只由鼠标位移决定，不经过摇杆的量化（±32767）、死区与加速度曲线。
//
// 挂钩用 MinHook 的普通 detour：入口转给我们 → 调原函数（trampoline）→
// 函数正常跑完 → 再改 block。look_pull 的签名是 (LookInputBlock*, int)，
// 只有两个寄存器参数，不需要 vodka 那套改返回地址的汇编桩。
// 偏移与 prologue 见 docs/architecture/gta6-scarlett-ecs-reference.md:573-574。
// ---------------------------------------------------------------------------

using LookPullFn = void(__fastcall*)(void* block, int mode, void* a3, void* a4);

constexpr std::uintptr_t kLookPullRva = 0x00E4E3D0;
constexpr std::uint8_t kLookPullPrologue[8] = {0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53};
// look_pull 开头 24 字节（prologue + 栈帧 + 两个 vmovups）：RVA 对不上时按它全进程找。
constexpr std::uint8_t kLookPullSignature[24] = {
    0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x58,
    0xC5, 0x78, 0x29, 0x44, 0x24, 0x40, 0xC5, 0xF8, 0x29, 0x7C, 0x24, 0x30};
constexpr std::uintptr_t kLookHeadingOff = 0x00;
constexpr std::uintptr_t kLookPitchOff = 0x04;
constexpr std::uintptr_t kLookZoomXOff = 0x30;
constexpr std::uintptr_t kLookZoomYOff = 0x34;
constexpr std::uintptr_t kLookMagnitudeOff = 0x8C;

LookPullFn g_real_look_pull = nullptr;
void* g_look_target = nullptr;
std::atomic<bool> g_look_hooked{false};
std::atomic<int> g_look_src{0};          // 0=未挂 1=RVA 直挂 2=特征码兜底
std::atomic<int> g_look_mh_status{0};    // 最近一次 MH_CreateHook 的返回值
std::atomic<std::uint64_t> g_look_calls{0};
std::atomic<std::uint64_t> g_look_applied{0};
std::atomic<int> g_aim_dx{0};
std::atomic<int> g_aim_dy{0};

void __fastcall detour_look_pull(void* block, int mode, void* a3, void* a4);

// 通用版：在进程里找 image_size 足够大、且 rva 处 prologue 匹配的 PE 镜像。
std::uint8_t* find_game_image_for(std::uintptr_t rva, const std::uint8_t* prologue,
                                  std::size_t prologue_size, bool* exact_out,
                                  PeIdentity* identity_out) {
    SYSTEM_INFO system_info{};
    GetSystemInfo(&system_info);
    const auto min_address =
        reinterpret_cast<std::uintptr_t>(system_info.lpMinimumApplicationAddress);
    const auto max_address =
        reinterpret_cast<std::uintptr_t>(system_info.lpMaximumApplicationAddress);
    std::uintptr_t address = min_address;
    std::uint8_t* fallback = nullptr;
    PeIdentity fallback_identity{};
    MEMORY_BASIC_INFORMATION mbi{};
    while (address < max_address) {
        if (VirtualQuery(reinterpret_cast<LPCVOID>(address), &mbi, sizeof(mbi)) != sizeof(mbi)) {
            break;
        }
        const auto region_base = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress);
        const auto region_size = static_cast<std::uintptr_t>(mbi.RegionSize);
        if (region_size == 0) {
            break;
        }
        if (mbi.State == MEM_COMMIT && region_size >= 0x1000u &&
            is_readable_protection(mbi.Protect) &&
            (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) == 0) {
            auto* candidate = reinterpret_cast<std::uint8_t*>(region_base);
            PeIdentity identity{};
            if (read_pe_identity(candidate, &identity) && identity.image_size > rva + 0x2000u) {
                std::uint8_t bytes[16]{};
                const std::size_t want = prologue_size < sizeof(bytes) ? prologue_size : sizeof(bytes);
                if (read_guarded(candidate + rva, bytes, want) &&
                    std::memcmp(bytes, prologue, want) == 0) {
                    if (identity.image_size == kGameImageSize &&
                        identity.timestamp == kGameTimestamp) {
                        *exact_out = true;
                        *identity_out = identity;
                        return candidate;
                    }
                    if (fallback == nullptr || identity.image_size > fallback_identity.image_size) {
                        fallback = candidate;
                        fallback_identity = identity;
                    }
                }
            }
        }
        if (region_base > max_address - region_size) {
            break;
        }
        const std::uintptr_t next_address = region_base + region_size;
        if (next_address <= address) {
            break;
        }
        address = next_address;
    }
    if (fallback != nullptr) {
        *exact_out = false;
        *identity_out = fallback_identity;
    }
    return fallback;
}

// 兜底：RVA/prologue 对不上时，直接在进程的 MEM_IMAGE 区里按字节序列找函数开头。
// 只认可读、已提交、非 GUARD 的镜像区（.text/.rdata），找到多处时只记第一处。
std::uint8_t* find_code_pattern(const std::uint8_t* pattern, std::size_t size,
                                std::size_t* hits_out) {
    if (hits_out != nullptr) {
        *hits_out = 0;
    }
    if (pattern == nullptr || size < 8) {
        return nullptr;
    }
    SYSTEM_INFO system_info{};
    GetSystemInfo(&system_info);
    const auto min_address =
        reinterpret_cast<std::uintptr_t>(system_info.lpMinimumApplicationAddress);
    const auto max_address =
        reinterpret_cast<std::uintptr_t>(system_info.lpMaximumApplicationAddress);
    std::uintptr_t address = min_address;
    std::uint8_t* first = nullptr;
    std::size_t hits = 0;
    MEMORY_BASIC_INFORMATION mbi{};
    while (address < max_address) {
        if (VirtualQuery(reinterpret_cast<LPCVOID>(address), &mbi, sizeof(mbi)) != sizeof(mbi)) {
            break;
        }
        const auto region_base = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress);
        const auto region_size = static_cast<std::uintptr_t>(mbi.RegionSize);
        if (region_size == 0) {
            break;
        }
        if (mbi.State == MEM_COMMIT && mbi.Type == MEM_IMAGE && region_size > size &&
            is_readable_protection(mbi.Protect) &&
            (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) == 0) {
            const auto* begin = reinterpret_cast<const std::uint8_t*>(region_base);
            const auto* end = begin + region_size - size;
            for (const std::uint8_t* cursor = begin; cursor <= end; ++cursor) {
                if (cursor[0] != pattern[0]) {
                    continue;
                }
                if (std::memcmp(cursor, pattern, size) == 0) {
                    ++hits;
                    if (first == nullptr) {
                        first = const_cast<std::uint8_t*>(cursor);
                    }
                    if (hits >= 8) {
                        break;
                    }
                }
            }
        }
        if (region_base > max_address - region_size) {
            break;
        }
        const std::uintptr_t next_address = region_base + region_size;
        if (next_address <= address) {
            break;
        }
        address = next_address;
    }
    if (hits_out != nullptr) {
        *hits_out = hits;
    }
    return first;
}

void feed_native_mouse(int dx, int dy) {
    // 没挂上 look_pull 之前不累计，避免长时间游玩把计数堆到溢出。
    if (!g_look_hooked.load(std::memory_order_relaxed)) {
        return;
    }
    if (dx != 0) {
        g_aim_dx.fetch_add(dx, std::memory_order_relaxed);
    }
    if (dy != 0) {
        g_aim_dy.fetch_add(dy, std::memory_order_relaxed);
    }
}

// 函数返回后改 block。只在【高级控制】打开（输入屏蔽）且 [mouse] NativeAim=1 时注入，
// 否则只把计数丢掉，避免关着屏蔽时和游戏自己的鼠标叠加成双倍转向。
void native_aim_apply(void* block) {
    const int dx = g_aim_dx.exchange(0, std::memory_order_relaxed);
    const int dy = g_aim_dy.exchange(0, std::memory_order_relaxed);
    if (!g_look_hooked.load(std::memory_order_acquire) || !blocking() ||
        !ac_keymap::native_aim()) {
        return;
    }
    if (dx == 0 && dy == 0) {
        return;
    }
    const auto address = reinterpret_cast<std::uintptr_t>(block);
    if (address < 0x10000ull || (address & 3u) != 0) {
        return;
    }
    __try {
        auto* bytes = static_cast<std::uint8_t*>(block);
        auto* heading = reinterpret_cast<float*>(bytes + kLookHeadingOff);
        auto* pitch = reinterpret_cast<float*>(bytes + kLookPitchOff);
        float zoom_x = *reinterpret_cast<const float*>(bytes + kLookZoomXOff);
        float zoom_y = *reinterpret_cast<const float*>(bytes + kLookZoomYOff);
        if (!std::isfinite(zoom_x) || zoom_x < 0.02f || zoom_x > 2.0f) {
            zoom_x = 1.0f;
        }
        if (!std::isfinite(zoom_y) || zoom_y < 0.02f || zoom_y > 2.0f) {
            zoom_y = 1.0f;
        }
        const float sensitivity_x = ac_keymap::aim_sensitivity_x();
        const float sensitivity_y = ac_keymap::aim_sensitivity_y();
        const float heading_delta = -static_cast<float>(dx) * sensitivity_x * zoom_x;
        const float pitch_delta =
            (ac_keymap::mouse_invert_y() ? 1.0f : -1.0f) * static_cast<float>(dy) * sensitivity_y * zoom_y;
        const float h = *heading;
        const float p = *pitch;
        *heading = std::isfinite(h) ? h + heading_delta : heading_delta;
        *pitch = std::isfinite(p) ? p + pitch_delta : pitch_delta;
        // +0x8c 是这一帧视线输入的活跃度，相机用它判断要不要读这份输入。
        *reinterpret_cast<float*>(bytes + kLookMagnitudeOff) = 1.0f;
        g_look_applied.fetch_add(1, std::memory_order_relaxed);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        // 指针不像 LookInputBlock：忽略，不要连累游戏。
    }
}

void __fastcall detour_look_pull(void* block, int mode, void* a3, void* a4) {
    if (g_real_look_pull != nullptr) {
        g_real_look_pull(block, mode, a3, a4);
    }
    g_look_calls.fetch_add(1, std::memory_order_relaxed);
    native_aim_apply(block);
}

bool install_look_hook() {
    if (g_look_hooked.load(std::memory_order_acquire)) {
        return true;
    }
    bool exact = false;
    PeIdentity identity{};
    std::uint8_t* image = find_game_image_for(kLookPullRva, kLookPullPrologue,
                                              sizeof(kLookPullPrologue), &exact, &identity);
    void* target = nullptr;
    if (image != nullptr) {
        target = image + kLookPullRva;
    } else {
        // 运行时镜像的 prologue 对不上（保护壳/不同子版本）：按函数开头的字节序列全进程找。
        std::size_t hits = 0;
        std::uint8_t* found =
            find_code_pattern(kLookPullSignature, sizeof(kLookPullSignature), &hits);
        if (found == nullptr) {
            static std::atomic<bool> warned{false};
            if (!warned.exchange(true, std::memory_order_relaxed)) {
                log("瞄准: 找不到 look_pull —— RVA 0x%X 的 prologue 不匹配，全进程也没搜到特征码；"
                    "把诊断文件里的 exe: 行发我（能看出运行时镜像是不是 1.0.2.1）",
                    static_cast<unsigned>(kLookPullRva));
            }
            return false;
        }
        log("瞄准: RVA 0x%llX 的 prologue 对不上（可能被保护壳改过），按 24 字节特征码找到 "
            "look_pull @ 0x%llX（命中 %zu 处），改挂这一处",
            static_cast<unsigned long long>(kLookPullRva),
            static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(found)), hits);
        target = found;
    }
    if (!ensure_minhook()) {
        return false;
    }
    const MH_STATUS status = MH_CreateHook(target, reinterpret_cast<void*>(&detour_look_pull),
                                           reinterpret_cast<void**>(&g_real_look_pull));
    g_look_mh_status.store(static_cast<int>(status), std::memory_order_relaxed);
    if (status != MH_OK) {
        log("瞄准: 挂钩 look_pull 失败（MinHook %d）", static_cast<int>(status));
        g_real_look_pull = nullptr;
        return false;
    }
    MH_EnableHook(target);
    if (image != nullptr) {
        const auto base = reinterpret_cast<std::uintptr_t>(image);
        if (g_game_base.load(std::memory_order_relaxed) == 0) {
            g_game_base.store(base, std::memory_order_release);
        }
    }
    g_look_target = target;
    g_look_src.store(image != nullptr ? 1 : 2, std::memory_order_relaxed);
    g_look_hooked.store(true, std::memory_order_release);
    if (image != nullptr) {
        log("瞄准: 已挂钩 look_pull @ 0x%llX（image_size=0x%X timestamp=0x%08X%s），原生 1:1 可用",
            static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(target)),
            identity.image_size, identity.timestamp,
            exact ? "，与 1.0.2.1 一致" : "，prologue 匹配但镜像版本不同");
    } else {
        log("瞄准: 已挂钩 look_pull @ 0x%llX（特征码定位），原生 1:1 可用",
            static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(target)));
    }
    return true;
}

// ---------------------------------------------------------------------------
// GameInput 鼠标屏蔽 + 输入路径探测
//
// 1.0.2.1 的 game_scarlett_master.exe 静态导入 GameInput.dll（唯一导入项是
// ordinal 1 = GameInputCreate），所以游戏的手柄/鼠标读数大概率走 GameInput，
// 不是 XInput，也不是 user32 的 GetRawInputData（这两个路径都已经拦住，但用户
// 实测鼠标左右键仍能开火/瞄准）。DirectInput8Create 也挂一个计数器，用来确认
// 是不是 dinput8 那条路（诊断里 dinput8=1）。
//
// 做法：自己调一次 GameInputCreate 拿到 IGameInput，取鼠标/键盘/手柄三种读数，
// 每种读数的 vtable 都直接改指针（不用 MinHook 去改代码，vtable 在 .rdata 里，
// 改指针最稳）：GetMouseState（第 16 槽）→ 屏蔽时 buttons 清零，光标位置与滚轮
// 保留；GetKeyState（第 15 槽）→ 剔掉 VK_LBUTTON 一类的条目；GetRawReport（第 7
// 槽）→ 只计数，用来判断游戏是不是自己解析 HID 报文；IGameInput::GetCurrentReading
// （第 4 槽）→ 按 kind 计数，判断游戏到底读不读鼠标读数。
// ---------------------------------------------------------------------------

using GameInputCreateFn = HRESULT(WINAPI*)(IGameInput** game_input);
using GameInputMouseStateFn = bool(STDMETHODCALLTYPE*)(IGameInputReading*, GameInputMouseState*);
using GameInputKeyStateFn = std::uint32_t(STDMETHODCALLTYPE*)(IGameInputReading*, std::uint32_t,
                                                              GameInputKeyState*);
using GameInputRawReportFn = bool(STDMETHODCALLTYPE*)(IGameInputReading*,
                                                      IGameInputRawDeviceReport**);
using GameInputCurrentReadingFn = HRESULT(STDMETHODCALLTYPE*)(IGameInput*, GameInputKind,
                                                              IGameInputDevice*,
                                                              IGameInputReading**);

// IGameInputReading 槽位：IUnknown(3) + GetInputKind/GetSequenceNumber/GetTimestamp/GetDevice(7)/
// GetRawReport(7)/…/GetKeyCount(14) → GetKeyState 15、GetMouseState 16。
constexpr std::size_t kGameInputRawReportSlot = 7;
constexpr std::size_t kGameInputKeyStateSlot = 15;
constexpr std::size_t kGameInputMouseStateSlot = 16;

// 每种 reading 实例（vtable）单独记原函数：鼠标读数与键盘读数可能是不同的 C++ 类。
constexpr int kGameInputVtableCount = 8;
struct GameInputVtableEntry {
    void** vtable = nullptr;
    GameInputMouseStateFn mouse_state = nullptr;
    GameInputKeyStateFn key_state = nullptr;
    GameInputRawReportFn raw_report = nullptr;
};
GameInputVtableEntry g_gi_vtables[kGameInputVtableCount];
std::atomic<int> g_gi_vtable_count{0};
GameInputCurrentReadingFn g_real_gi_current_reading = nullptr;

std::atomic<bool> g_gi_hooked{false};
std::atomic<unsigned long long> g_gi_mouse_calls{0};
std::atomic<unsigned long long> g_gi_mouse_zeroed{0};
std::atomic<unsigned long long> g_gi_key_calls{0};
std::atomic<unsigned long long> g_gi_key_trimmed{0};
std::atomic<unsigned long long> g_gi_raw_calls{0};
std::atomic<unsigned long long> g_gi_read_mouse{0};
std::atomic<unsigned long long> g_gi_read_gamepad{0};
std::atomic<unsigned long long> g_gi_read_keyboard{0};
std::atomic<unsigned long long> g_dinput8_calls{0};
std::once_flag g_dinput_log_once;

GameInputVtableEntry* gi_entry_for(const void* self) {
    if (self == nullptr) {
        return nullptr;
    }
    void** vtable = *reinterpret_cast<void***>(const_cast<void*>(self));
    const int count = g_gi_vtable_count.load(std::memory_order_acquire);
    for (int i = 0; i < count && i < kGameInputVtableCount; ++i) {
        if (g_gi_vtables[i].vtable == vtable) {
            return &g_gi_vtables[i];
        }
    }
    return nullptr;
}

bool STDMETHODCALLTYPE detour_gi_mouse_state(IGameInputReading* self, GameInputMouseState* state) {
    GameInputVtableEntry* entry = gi_entry_for(self);
    if (entry == nullptr || entry->mouse_state == nullptr) {
        return false;
    }
    const bool ok = entry->mouse_state(self, state);
    g_gi_mouse_calls.fetch_add(1, std::memory_order_relaxed);
    if (ok && state != nullptr && blocking()) {
        state->buttons = GameInputMouseNone;
        g_gi_mouse_zeroed.fetch_add(1, std::memory_order_relaxed);
    }
    return ok;
}

std::uint32_t STDMETHODCALLTYPE detour_gi_key_state(IGameInputReading* self, std::uint32_t count,
                                                    GameInputKeyState* states) {
    GameInputVtableEntry* entry = gi_entry_for(self);
    if (entry == nullptr || entry->key_state == nullptr) {
        return 0;
    }
    const std::uint32_t written = entry->key_state(self, count, states);
    g_gi_key_calls.fetch_add(1, std::memory_order_relaxed);
    if (states == nullptr || written == 0 || !blocking()) {
        return written;
    }
    // 部分游戏把鼠标键也塞进键盘读数里（VK_LBUTTON/RBUTTON/MBUTTON/XBUTTON1/2）。
    const std::uint32_t limit = written < count ? written : count;
    std::uint32_t kept = 0;
    for (std::uint32_t i = 0; i < limit; ++i) {
        const std::uint8_t vk = states[i].virtualKey;
        const bool mouse_button = vk == VK_LBUTTON || vk == VK_RBUTTON || vk == VK_MBUTTON ||
                                  vk == VK_XBUTTON1 || vk == VK_XBUTTON2;
        if (!mouse_button) {
            if (kept != i) {
                states[kept] = states[i];
            }
            ++kept;
        }
    }
    if (kept != written) {
        g_gi_key_trimmed.fetch_add(1, std::memory_order_relaxed);
    }
    return kept;
}

bool STDMETHODCALLTYPE detour_gi_raw_report(IGameInputReading* self,
                                            IGameInputRawDeviceReport** report) {
    GameInputVtableEntry* entry = gi_entry_for(self);
    if (entry == nullptr || entry->raw_report == nullptr) {
        return false;
    }
    g_gi_raw_calls.fetch_add(1, std::memory_order_relaxed);
    return entry->raw_report(self, report);
}

HRESULT STDMETHODCALLTYPE detour_gi_current_reading(IGameInput* self, GameInputKind kind,
                                                    IGameInputDevice* device,
                                                    IGameInputReading** reading) {
    if (g_real_gi_current_reading == nullptr) {
        return E_FAIL;
    }
    if ((kind & GameInputKindMouse) != 0) {
        g_gi_read_mouse.fetch_add(1, std::memory_order_relaxed);
    }
    if ((kind & GameInputKindGamepad) != 0) {
        g_gi_read_gamepad.fetch_add(1, std::memory_order_relaxed);
    }
    if ((kind & GameInputKindKeyboard) != 0) {
        g_gi_read_keyboard.fetch_add(1, std::memory_order_relaxed);
    }
    return g_real_gi_current_reading(self, kind, device, reading);
}

bool patch_vtable_slot(void** slot, void* replacement, void** original) {
    if (slot == nullptr) {
        return false;
    }
    DWORD old = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) {
        return false;
    }
    if (original != nullptr) {
        *original = *slot;
    }
    *slot = replacement;
    VirtualProtect(slot, sizeof(void*), old, &old);
    FlushInstructionCache(GetCurrentProcess(), slot, sizeof(void*));
    return true;
}

bool register_gi_reading(IGameInputReading* reading) {
    if (reading == nullptr) {
        return false;
    }
    void** vtable = *reinterpret_cast<void***>(reading);
    const int count = g_gi_vtable_count.load(std::memory_order_acquire);
    for (int i = 0; i < count && i < kGameInputVtableCount; ++i) {
        if (g_gi_vtables[i].vtable == vtable) {
            return true;
        }
    }
    if (count >= kGameInputVtableCount) {
        return false;
    }
    GameInputVtableEntry& entry = g_gi_vtables[count];
    entry.vtable = vtable;
    entry.mouse_state = reinterpret_cast<GameInputMouseStateFn>(vtable[kGameInputMouseStateSlot]);
    entry.key_state = reinterpret_cast<GameInputKeyStateFn>(vtable[kGameInputKeyStateSlot]);
    entry.raw_report = reinterpret_cast<GameInputRawReportFn>(vtable[kGameInputRawReportSlot]);
    g_gi_vtable_count.store(count + 1, std::memory_order_release);
    patch_vtable_slot(&vtable[kGameInputMouseStateSlot],
                      reinterpret_cast<void*>(&detour_gi_mouse_state), nullptr);
    patch_vtable_slot(&vtable[kGameInputKeyStateSlot],
                      reinterpret_cast<void*>(&detour_gi_key_state), nullptr);
    if (entry.raw_report != nullptr) {
        patch_vtable_slot(&vtable[kGameInputRawReportSlot],
                          reinterpret_cast<void*>(&detour_gi_raw_report), nullptr);
    }
    return true;
}

bool install_gameinput_hook() {
    if (g_gi_hooked.load(std::memory_order_acquire)) {
        return true;
    }
    static std::atomic<bool> no_module_logged{false};
    HMODULE module = GetModuleHandleW(L"GameInput.dll");
    if (module == nullptr) {
        if (!no_module_logged.exchange(true, std::memory_order_relaxed)) {
            log("输入: 进程里没有 GameInput.dll，鼠标屏蔽改走其它路径（诊断看 modules:）");
        }
        return false;
    }
    auto create = reinterpret_cast<GameInputCreateFn>(GetProcAddress(module, "GameInputCreate"));
    if (create == nullptr) {
        log("输入: GameInput.dll 里找不到 GameInputCreate");
        return false;
    }
    IGameInput* input = nullptr;
    const HRESULT create_hr = create(&input);
    if (FAILED(create_hr) || input == nullptr) {
        log("输入: GameInputCreate 失败（0x%08X），鼠标屏蔽不可用", static_cast<unsigned>(create_hr));
        return false;
    }
    int registered = 0;
    const GameInputKind kinds[] = {GameInputKindMouse, GameInputKindKeyboard, GameInputKindGamepad};
    for (GameInputKind kind : kinds) {
        IGameInputReading* reading = nullptr;
        if (SUCCEEDED(input->GetCurrentReading(kind, nullptr, &reading)) && reading != nullptr) {
            if (register_gi_reading(reading)) {
                ++registered;
            }
            reading->Release();
        }
    }
    // IGameInput 自己的 vtable：IUnknown(3) + GetCurrentTimestamp(3) → GetCurrentReading 第 4 槽。
    void** input_vtable = *reinterpret_cast<void***>(input);
    if (input_vtable != nullptr) {
        patch_vtable_slot(&input_vtable[4], reinterpret_cast<void*>(&detour_gi_current_reading),
                          reinterpret_cast<void**>(&g_real_gi_current_reading));
    }
    input->Release();
    if (registered == 0) {
        log("输入: 拿不到任何 GameInput 读数，鼠标屏蔽未装（游戏可能还没初始化输入）");
        return false;
    }
    g_gi_hooked.store(true, std::memory_order_release);
    log("输入: 已接管 GameInput 读数（%d 个 vtable）—— 高级控制打开时鼠标左右键不触发游戏动作",
        registered);
    return true;
}

// DirectInput8Create 计数：只用来确认鼠标是不是走 dinput8（dinput8.dll 在游戏里加载了）。
using DirectInput8CreateFn = HRESULT(WINAPI*)(HINSTANCE, DWORD, const IID&, void**, IUnknown*);
DirectInput8CreateFn g_real_dinput8_create = nullptr;

HRESULT WINAPI detour_dinput8_create(HINSTANCE instance, DWORD version, const IID& iid,
                                     void** out, IUnknown* outer) {
    g_dinput8_calls.fetch_add(1, std::memory_order_relaxed);
    std::call_once(g_dinput_log_once, []() {
        log("输入: 游戏调用了 DirectInput8Create（鼠标/手柄可能走 dinput8）");
    });
    if (g_real_dinput8_create == nullptr) {
        return E_FAIL;
    }
    return g_real_dinput8_create(instance, version, iid, out, outer);
}

bool install_dinput_probe() {
    HMODULE module = GetModuleHandleW(L"dinput8.dll");
    if (module == nullptr) {
        return false;
    }
    auto create = reinterpret_cast<DirectInput8CreateFn>(GetProcAddress(module, "DirectInput8Create"));
    if (create == nullptr || !ensure_minhook()) {
        return false;
    }
    if (g_real_dinput8_create != nullptr) {
        return true;
    }
    if (MH_CreateHook(reinterpret_cast<void*>(create),
                      reinterpret_cast<void*>(&detour_dinput8_create),
                      reinterpret_cast<void**>(&g_real_dinput8_create)) != MH_OK) {
        g_real_dinput8_create = nullptr;
        return false;
    }
    MH_EnableHook(reinterpret_cast<void*>(create));
    log("输入: 已挂 DirectInput8Create 计数器");
    return true;
}

// ---------------------------------------------------------------------------
// 启动器按键图标屏蔽（启动器的 prompts 钩子）
//
// 启动器在游戏镜像里把「影片地址构建函数」的指针槽（1.0.2.1：0x0062F3388）
// 换成自己的 detour。游戏加载按键图标影片（platform_xbsx.input_icons.*）时，
// 启动器把影片换成自己重画的那份，手柄图标因此变成键帽 / PS 图标。
//
// 本插件在游戏镜像出现后接管同一个指针槽：
//   - 【高级控制】打开 → 直接调用游戏镜像里的原函数，启动器收不到请求，
//     游戏加载原版影片，图标回到 Xbox 样式；
//   - 【高级控制】关闭 → 调用接管前的那个函数（启动器 detour），功能照旧。
//
// 不能「链到启动器再改答案」：启动器的 getDefinition 钩子会在它的 serve 里把
// 图标的 EXPORTED 位置位，之后即使把地址换成原影片，图标类仍会被重定向到只
// 存在于它副本里的 live 类 → 图标缺失。直接绕过才干净。
// ---------------------------------------------------------------------------

using MovieAddressFn = void (*)(void* self, void* out, const void* location);

constexpr std::uintptr_t kMovieSlotRva = 0x0062F3388;     // 影片地址构建函数指针槽
constexpr std::uintptr_t kMovieBuilderRva = 0x001A30040;  // 原始构建函数（文件里槽的初值）
constexpr std::uint8_t kMovieBuilderPrologue[12] = {0x41, 0x57, 0x41, 0x56, 0x56, 0x57,
                                                    0x53, 0x48, 0x83, 0xEC, 0x40, 0x48};

std::uint8_t* g_icon_base = nullptr;
void** g_icon_slot = nullptr;
MovieAddressFn g_prev_movie_address = nullptr;
MovieAddressFn g_original_movie_address = nullptr;
bool g_icon_active = false;
bool g_icon_launcher_detected = false;
bool g_icon_install_failed_logged = false;
std::atomic<bool> g_icon_block{false};
std::atomic<std::uint64_t> g_icon_bypass_count{0};
// 请求统计：只有名字里带 input_icons 的影片才算“图标影片”，其余算“其它影片”。
// 这样日志里的次数才能证明游戏到底有没有重新加载图标影片（决定了能否不重启动态切换）。
std::atomic<std::uint64_t> g_icon_request_count{0};
std::atomic<std::uint64_t> g_other_movie_count{0};
constexpr int kIconNameSamples = 8;
struct IconRequestSample {
    std::uint32_t kind = 0;
    std::uint64_t frames[3]{};
    char name[64]{};
};
IconRequestSample g_icon_samples[kIconNameSamples]{};
std::atomic<int> g_icon_name_sample_count{0};
std::atomic<bool> g_icon_names_logged{false};

// location 的布局：+0x00 = kind（u32），+0x08 = UiString 名字。
// UiString：指针低 2 位是标志，块地址 = 指针 & ~3，文本在块 + 0x0C。
bool read_movie_name(const void* location, std::uint32_t& kind, char* out, std::size_t capacity) {
    if (location == nullptr || capacity < 2) {
        return false;
    }
    const auto* bytes = static_cast<const std::uint8_t*>(location);
    if (!read_guarded(bytes, &kind, sizeof(kind))) {
        kind = 0xFFFFFFFFu;
    }
    std::uintptr_t raw = 0;
    if (!read_guarded(bytes + 8, &raw, sizeof(raw))) {
        return false;
    }
    const std::uintptr_t block = raw & ~static_cast<std::uintptr_t>(3);
    if (block == 0) {
        return false;
    }
    char buffer[96]{};
    if (!read_guarded(reinterpret_cast<const void*>(block + 12), buffer, sizeof(buffer))) {
        char tiny[16]{};
        if (!read_guarded(reinterpret_cast<const void*>(block + 12), tiny, sizeof(tiny))) {
            return false;
        }
        std::memcpy(buffer, tiny, sizeof(tiny));
    }
    const std::size_t limit = capacity - 1 < sizeof(buffer) ? capacity - 1 : sizeof(buffer) - 1;
    std::size_t length = 0;
    while (length < limit && buffer[length] != '\0') {
        ++length;
    }
    std::memcpy(out, buffer, length);
    out[length] = '\0';
    return true;
}

// ---------------------------------------------------------------------------
// 按键图标影片改写（【图标替换测试】）
//
// 思路（C 方案）：
//   1. 在影片地址构建函数的答案上做文章——如果请求的是图标影片，就把影片
//      字节拷贝出来，解析 GFX tag 流，把每个图标给的 sprite 换成一个显示
//      “TEST” 的新 sprite，并把新字符以 `vise_test.input_icons.Main_Button_<N>`
//      的名字加进 SymbolClass 表；
//   2. 返回我们这份改写后的副本（文本仍是 memory:$<地址>,<长度>,0:<tag>）；
//   3. 钩住 ApplicationDomain.getDefinition，当【图标替换测试】打开时，把
//      图标类名的查询换成上面的测试类名。这样已经缓存的界面根也能立刻切换，
//      不需要重启——也是以后动态图片要用的同一套机制。
// ---------------------------------------------------------------------------

constexpr std::uintptr_t kStringAssignRva = 0x000EBBA60;   // UiString 赋值函数
constexpr std::uintptr_t kGetDefinitionRva = 0x0058F2B90;  // ApplicationDomain.getDefinition
constexpr std::uint8_t kGetDefinitionEntry[] = {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x60};
constexpr char kIconClassPrefix[] = "platform_xbsx.input_icons.Main_Button_";
constexpr char kTestClassPrefix[] = "vise_test.input_icons.Main_Button_";
constexpr char kOrigClassPrefix[] = "vise_orig.input_icons.Main_Button_";
constexpr std::uint8_t kTestFill[4] = {0x39, 0xFF, 0x14, 0xFF};  // 亮绿色，便于肉眼确认
constexpr std::size_t kMaxMovieBytes = 16u * 1024u * 1024u;

constexpr std::uint16_t kTagEnd = 0;
constexpr std::uint16_t kTagShowFrame = 1;
constexpr std::uint16_t kTagDefineShape3 = 32;
constexpr std::uint16_t kTagDefineBitsLossless2 = 36;
constexpr std::uint16_t kTagDefineSprite = 39;
constexpr std::uint16_t kTagExportAssets = 56;
constexpr std::uint16_t kTagSymbolClass = 76;
constexpr std::uint16_t kTagDoAbc = 82;
constexpr std::uint16_t kTagLong = 0x3F;

// false（默认）= 只追加测试类 + DoABC，原字符定义不动，靠 getDefinition 重定向切换。
//                实测游戏确实按类名查图标（trace 里 alt-hit 命中），所以开关打开/关闭
//                只影响 getDefinition 的返回值：界面不用重新加载影片也能切。
// true = 原地替换原字符定义：TEST 一定能显示，但关掉开关后已经加载的界面仍是 TEST，
//        要等重新加载影片才恢复，只作为兜底模式保留。
std::atomic<bool> g_test_inplace{false};
// 1 = 只追加测试类 + 靠 getDefinition 重定向，绝不动原字符定义。这样开关关掉后任何
// 界面都能恢复原版；代价是设置页这类缓存了原始类实例的界面永远保持原版，不显示图片。
std::atomic<bool> g_icon_keep_original{false};

// 测试图片的呈现方式（ini 键 icon_test_image）：
//   3 = 色块拼图（默认：把图缩成 20x20 色块，用纯色矩形画出来；只用已验证的纯色填充）
//   2 = 位图填充（DefineBitsLossless2 + 0x41 位图填充；这版 Scaleform 会崩，留作对照）
//   1 = 只加 DefineBitsLossless2 标签，形状仍画 TEST 字母（对照用）
//   0 = 完全不碰位图，回到纯字母版本
std::atomic<int> g_test_image_mode{3};

// 图标格子的边长（Twips）。0 = 按原图标的形状边界自动测量；量出来不合理时可以用
// ini 键 icon_test_cell 强制指定（例如 icon_test_cell=1220）。
std::atomic<int> g_test_cell_override{0};

struct GfxTag {
    std::uint16_t code = 0;
    std::size_t start = 0;
    std::size_t body = 0;
    std::size_t end = 0;
};

struct GfxClass {
    std::uint16_t id = 0;
    std::string name;
};

struct GfxPoint {
    std::int32_t x = 0;
    std::int32_t y = 0;
};

struct ShapeBounds {
    std::int32_t left = 0;
    std::int32_t right = 0;
    std::int32_t top = 0;
    std::int32_t bottom = 0;
};

std::uint16_t gfx_u16(const std::vector<std::uint8_t>& bytes, std::size_t at) {
    return static_cast<std::uint16_t>(bytes[at]) |
           static_cast<std::uint16_t>(static_cast<std::uint16_t>(bytes[at + 1]) << 8);
}

void gfx_put_u16(std::vector<std::uint8_t>& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
}

// 按 SWF 的 tag 流遍历 [first, limit) 区间；clips 里遇到 END 就停。
bool gfx_tag_stream(const std::vector<std::uint8_t>& bytes, std::size_t first,
                    std::size_t limit, std::vector<GfxTag>& out) {
    std::size_t at = first;
    while (at + 2 <= limit) {
        const std::uint16_t head = gfx_u16(bytes, at);
        const std::uint16_t code = static_cast<std::uint16_t>(head >> 6);
        std::size_t body = at + 2;
        std::size_t length = static_cast<std::size_t>(head & 0x3Fu);
        if ((head & 0x3Fu) == kTagLong) {
            if (at + 6 > limit) {
                return false;
            }
            length = static_cast<std::size_t>(bytes[at + 2]) |
                     (static_cast<std::size_t>(bytes[at + 3]) << 8) |
                     (static_cast<std::size_t>(bytes[at + 4]) << 16) |
                     (static_cast<std::size_t>(bytes[at + 5]) << 24);
            body = at + 6;
        }
        if (body > limit || length > limit - body) {
            return false;
        }
        out.push_back(GfxTag{code, at, body, body + length});
        at = body + length;
        if (code == kTagEnd) {
            return true;
        }
    }
    return at == limit;
}

// 校验 GFX 头（8 字节 magic+长度），返回第一个 tag 的偏移并解析整个 tag 流。
void trace_stage(const char* stage);

bool gfx_split_movie(const std::vector<std::uint8_t>& bytes, std::size_t& first,
                     std::vector<GfxTag>& tags) {
    if (bytes.size() < 13 || bytes[0] != 'G' || bytes[1] != 'F' || bytes[2] != 'X') {
        return false;
    }
    const std::uint32_t declared = static_cast<std::uint32_t>(bytes[4]) |
                                   (static_cast<std::uint32_t>(bytes[5]) << 8) |
                                   (static_cast<std::uint32_t>(bytes[6]) << 16) |
                                   (static_cast<std::uint32_t>(bytes[7]) << 24);
    if (static_cast<std::size_t>(declared) != bytes.size()) {
        return false;
    }
    const unsigned field_bits = static_cast<unsigned>(bytes[8] >> 3);
    const std::size_t rect_bytes = (5u + 4u * field_bits + 7u) / 8u;
    first = 8 + rect_bytes + 4;
    if (first >= bytes.size()) {
        return false;
    }
    {
        char marker[128]{};
        std::snprintf(marker, sizeof(marker), "aug:hdr bits=%u first=%zu size=%zu",
                      field_bits, first, bytes.size());
        trace_stage(marker);
    }
    if (!gfx_tag_stream(bytes, first, bytes.size(), tags)) {
        return false;
    }
    {
        char marker[96]{};
        std::snprintf(marker, sizeof(marker), "aug:tags %zu", tags.size());
        trace_stage(marker);
    }
    return true;
}

void gfx_append_tag(std::vector<std::uint8_t>& out, std::uint16_t code,
                    const std::vector<std::uint8_t>& body) {
    if (body.size() < 0x3Fu) {
        gfx_put_u16(out, static_cast<std::uint16_t>((code << 6) | body.size()));
    } else {
        gfx_put_u16(out, static_cast<std::uint16_t>((code << 6) | kTagLong));
        const std::uint32_t length = static_cast<std::uint32_t>(body.size());
        out.push_back(static_cast<std::uint8_t>(length & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((length >> 8) & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((length >> 16) & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((length >> 24) & 0xFFu));
    }
    out.insert(out.end(), body.begin(), body.end());
}

// MSB 先写的位流（GFX shape 编码用）。
struct GfxBits {
    std::vector<std::uint8_t> bytes;
    int free = 0;

    void put(std::uint32_t value, int count) {
        for (int bit = count - 1; bit >= 0; --bit) {
            const std::uint32_t one = (value >> bit) & 1u;
            if (free == 0) {
                bytes.push_back(0);
                free = 8;
            }
            bytes.back() = static_cast<std::uint8_t>(bytes.back() |
                                                     static_cast<std::uint8_t>(one << (free - 1)));
            --free;
        }
    }

    void put_signed(std::int32_t value, int count) {
        const std::uint32_t raw = static_cast<std::uint32_t>(value);
        const std::uint32_t mask = (count >= 32) ? 0xFFFFFFFFu : ((1u << count) - 1u);
        put(raw & mask, count);
    }

    static int width(std::uint32_t value) {
        std::uint32_t spread = value ^ (value >> 31);
        int bits = 1;
        while (spread > 1u) {
            spread >>= 1;
            ++bits;
        }
        return bits;
    }

    // SWF 的有符号字段：位宽必须能同时容纳符号位（100 用 7 位会被读成 -28，
    // 所以这里求的是二补数的最小位宽，100 -> 8）。
    static int signed_width(std::int32_t value) {
        for (int bits = 1; bits < 32; ++bits) {
            const std::int64_t min = -(static_cast<std::int64_t>(1) << (bits - 1));
            const std::int64_t max = (static_cast<std::int64_t>(1) << (bits - 1)) - 1;
            if (value >= min && value <= max) {
                return bits;
            }
        }
        return 32;
    }
};

// 读 DefineShape3 的包围盒：body+2 起是 RECT = 5 位字段宽度 + 4 个有符号字段
// （字段紧接着 5 位宽度，整个 RECT 结束后才按字节对齐，中间没有 3 位填充）。
bool gfx_shape_bounds(const std::vector<std::uint8_t>& bytes, const GfxTag& tag, ShapeBounds& bounds) {
    if (tag.end < tag.body + 6) {
        return false;
    }
    std::size_t bit = (tag.body + 2) * 8;
    const std::size_t end_bit = tag.end * 8;
    const auto read = [&](int width, std::uint32_t& value) -> bool {
        if (bit + static_cast<std::size_t>(width) > end_bit) {
            return false;
        }
        std::uint32_t result = 0;
        for (int i = 0; i < width; ++i) {
            const std::size_t index = bit / 8;
            result = (result << 1) | ((bytes[index] >> (7 - bit % 8)) & 1u);
            ++bit;
        }
        value = result;
        return true;
    };
    std::uint32_t width = 0;
    if (!read(5, width) || width == 0 || width > 31) {
        return false;
    }
    std::int32_t values[4]{};
    for (int i = 0; i < 4; ++i) {
        std::uint32_t value = 0;
        if (!read(static_cast<int>(width), value)) {
            return false;
        }
        if ((value & (1u << (width - 1))) != 0) {
            value |= ~((1u << width) - 1u);
        }
        values[i] = static_cast<std::int32_t>(value);
    }
    bounds.left = values[0];
    bounds.right = values[1];
    bounds.top = values[2];
    bounds.bottom = values[3];
    return bounds.right > bounds.left && bounds.bottom > bounds.top;
}

void gfx_add_rect(std::vector<std::vector<GfxPoint>>& contours, std::int32_t x1, std::int32_t y1,
                  std::int32_t x2, std::int32_t y2) {
    contours.push_back({GfxPoint{x1, y1}, GfxPoint{x2, y1}, GfxPoint{x2, y2}, GfxPoint{x1, y2}});
}

// 用纯色填充生成一个 DefineShape3 body（id + 包围盒 + 一条填充样式 + 若干闭合轮廓）。
bool gfx_make_shape(std::uint16_t id, const std::vector<std::vector<GfxPoint>>& contours,
                    std::vector<std::uint8_t>& out, const std::uint8_t* fill = kTestFill) {
    std::int32_t left = 0;
    std::int32_t right = 0;
    std::int32_t top = 0;
    std::int32_t bottom = 0;
    bool first = true;
    for (const auto& contour : contours) {
        if (contour.size() < 2) {
            continue;
        }
        for (const GfxPoint& point : contour) {
            if (first) {
                left = right = point.x;
                top = bottom = point.y;
                first = false;
            } else {
                left = std::min(left, point.x);
                right = std::max(right, point.x);
                top = std::min(top, point.y);
                bottom = std::max(bottom, point.y);
            }
        }
    }
    if (first) {
        return false;
    }
    const int field_bits = std::min(31, std::max({GfxBits::signed_width(left),
                                                  GfxBits::signed_width(right),
                                                  GfxBits::signed_width(top),
                                                  GfxBits::signed_width(bottom)}));
    GfxBits bits;
    bits.bytes.push_back(static_cast<std::uint8_t>(id & 0xFFu));
    bits.bytes.push_back(static_cast<std::uint8_t>((id >> 8) & 0xFFu));
    bits.free = 0;
    bits.put(static_cast<std::uint32_t>(field_bits), 5);
    bits.put_signed(left, field_bits);
    bits.put_signed(right, field_bits);
    bits.put_signed(top, field_bits);
    bits.put_signed(bottom, field_bits);
    bits.free = 0;  // 对齐
    bits.bytes.push_back(1);  // 填充样式数量
    bits.bytes.push_back(0);  // 纯色
    bits.bytes.insert(bits.bytes.end(), fill, fill + 4);
    bits.bytes.push_back(0);   // 线样式数量
    bits.bytes.push_back(0x10);  // NumFillBits = 1, NumLineBits = 0

    bool first_contour = true;
    for (const auto& contour : contours) {
        if (contour.size() < 2) {
            continue;
        }
        bits.put(0, 1);
        bits.put(first_contour ? 0b00011u : 0b00001u, 5);
        bits.put(static_cast<std::uint32_t>(field_bits), 5);  // moveto 的字段宽度
        bits.put_signed(contour[0].x, field_bits);
        bits.put_signed(contour[0].y, field_bits);
        if (first_contour) {
            bits.put(1, 1);
            first_contour = false;
        }
        for (std::size_t i = 0; i < contour.size(); ++i) {
            const GfxPoint& from = contour[i];
            const GfxPoint& to = contour[(i + 1) % contour.size()];
            const int edge_width = std::max(2, GfxBits::signed_width(
                                                   std::max(std::abs(from.x - to.x),
                                                            std::abs(from.y - to.y))));
            if (edge_width > 17) {
                return false;
            }            bits.put(0b11u, 2);
            bits.put(static_cast<std::uint32_t>(edge_width - 2), 4);
            bits.put(1, 1);
            bits.put_signed(to.x - from.x, edge_width);
            bits.put_signed(to.y - from.y, edge_width);
        }
    }
    bits.put(0, 6);  // 结束记录
    out = bits.bytes;
    return true;
}

// ---- 测试图片：把一张图铺到每个图标上 ----------------------------------------
// 只做“一张图铺满所有图标”的验证，所以 zlib 用 stored 块（BTYPE=00）直通，不压缩、
// 也不引入 zlib 依赖；图标影片本来就小，多几十 KB 无所谓。
struct TestImage {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> argb;  // A R G B（已预乘 alpha），自上而下
    std::string source;
    bool ok = false;
};

TestImage g_test_image;

std::uint32_t zlib_adler32(const std::uint8_t* data, std::size_t size) {
    std::uint32_t a = 1;
    std::uint32_t b = 0;
    for (std::size_t i = 0; i < size; ++i) {
        a = (a + data[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16) | a;
}

std::vector<std::uint8_t> zlib_store(const std::uint8_t* data, std::size_t size) {
    std::vector<std::uint8_t> out;
    out.reserve(size + (size / 65535u + 1u) * 5u + 16u);
    out.push_back(0x78);  // CMF：deflate，32K 窗口
    out.push_back(0x01);  // FLG：无预设字典
    std::size_t offset = 0;
    do {
        const std::size_t chunk = std::min<std::size_t>(65535, size - offset);
        const bool last = offset + chunk >= size;
        out.push_back(last ? 1u : 0u);  // BFINAL + BTYPE=00（stored）
        out.push_back(static_cast<std::uint8_t>(chunk & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((chunk >> 8) & 0xFFu));
        const std::uint16_t inverse = static_cast<std::uint16_t>(~static_cast<std::uint16_t>(chunk));
        out.push_back(static_cast<std::uint8_t>(inverse & 0xFFu));
        out.push_back(static_cast<std::uint8_t>((inverse >> 8) & 0xFFu));
        if (chunk != 0) {
            out.insert(out.end(), data + offset, data + offset + chunk);
        }
        offset += chunk;
    } while (offset < size);
    const std::uint32_t check = zlib_adler32(data, size);
    out.push_back(static_cast<std::uint8_t>((check >> 24) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((check >> 16) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((check >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>(check & 0xFFu));
    return out;
}

// DefineBitsLossless2（tag 36）：id + 格式 5（32 位 ARGB）+ 宽高 + zlib 像素。
bool gfx_make_bitmap_tag(std::uint16_t id, const TestImage& image, std::vector<std::uint8_t>& body) {
    if (!image.ok || image.width <= 0 || image.height <= 0) {
        return false;
    }
    const std::size_t expected = static_cast<std::size_t>(image.width) *
                                 static_cast<std::size_t>(image.height) * 4u;
    if (image.argb.size() != expected || image.width > 0xFFFF || image.height > 0xFFFF) {
        return false;
    }
    body.clear();
    gfx_put_u16(body, id);
    body.push_back(5);
    gfx_put_u16(body, static_cast<std::uint16_t>(image.width));
    gfx_put_u16(body, static_cast<std::uint16_t>(image.height));
    const std::vector<std::uint8_t> compressed = zlib_store(image.argb.data(), image.argb.size());
    body.insert(body.end(), compressed.begin(), compressed.end());
    return true;
}

// 用位图填充画一个矩形：填充样式 0x41（裁剪位图）+ 把图片缩放到包围盒的 MATRIX。
bool gfx_make_bitmap_shape(std::uint16_t id, int width, int height, std::uint16_t bitmap_id,
                           int image_width, int image_height, std::vector<std::uint8_t>& out) {
    if (width <= 0 || height <= 0 || image_width <= 0 || image_height <= 0) {
        return false;
    }
    const std::int32_t right = width;
    const std::int32_t bottom = height;
    const int field_bits =
        std::min(31, std::max(GfxBits::signed_width(right), GfxBits::signed_width(bottom)));
    GfxBits bits;
    bits.bytes.push_back(static_cast<std::uint8_t>(id & 0xFFu));
    bits.bytes.push_back(static_cast<std::uint8_t>((id >> 8) & 0xFFu));
    bits.free = 0;
    bits.put(static_cast<std::uint32_t>(field_bits), 5);
    bits.put_signed(0, field_bits);
    bits.put_signed(right, field_bits);
    bits.put_signed(0, field_bits);
    bits.put_signed(bottom, field_bits);
    bits.free = 0;  // 对齐
    bits.bytes.push_back(1);     // 填充样式数量
    bits.bytes.push_back(0x41);  // 裁剪位图填充
    // MATRIX：ScaleX/ScaleY 是 16.16 定点数，位宽 = 能装下 raw 值的位数。
    const std::int32_t scale_x =
        std::max<std::int32_t>(1, static_cast<std::int32_t>((static_cast<std::int64_t>(width) << 16) /
                                                            image_width));
    const std::int32_t scale_y =
        std::max<std::int32_t>(1, static_cast<std::int32_t>((static_cast<std::int64_t>(height) << 16) /
                                                            image_height));
    const int scale_bits =
        std::min(31, std::max(GfxBits::signed_width(scale_x), GfxBits::signed_width(scale_y)));
    bits.put(1, 1);  // HasScale
    bits.put(static_cast<std::uint32_t>(scale_bits), 5);
    bits.put_signed(scale_x, scale_bits);
    bits.put_signed(scale_y, scale_bits);
    bits.put(0, 1);  // HasRotate
    bits.put(1, 5);  // NTranslateBits
    bits.put_signed(0, 1);
    bits.put_signed(0, 1);
    // 形状记录从 RECT 之后就是一整条位流：矩阵后面紧接 BitmapId，再紧接线样式数量
    // 和 NumFillBits/NumLineBits，中间不能对齐，否则解码器会读到错位的填充数据。
    bits.put(bitmap_id, 16);
    bits.put(0, 8);     // 线样式数量
    bits.put(0x10, 8);  // NumFillBits = 1, NumLineBits = 0
    // 一条矩形轮廓，填充样式 1。
    bits.put(0, 1);
    bits.put(0b00011u, 5);  // MoveTo + FillStyle1
    bits.put(static_cast<std::uint32_t>(field_bits), 5);
    bits.put_signed(0, field_bits);
    bits.put_signed(0, field_bits);
    bits.put(1, 1);
    const auto edge = [&](std::int32_t dx, std::int32_t dy) {
        const int edge_bits =
            std::max(2, GfxBits::signed_width(std::max(std::abs(dx), std::abs(dy))));
        bits.put(0b11u, 2);
        bits.put(static_cast<std::uint32_t>(edge_bits - 2), 4);
        bits.put(1, 1);
        bits.put_signed(dx, edge_bits);
        bits.put_signed(dy, edge_bits);
    };
    edge(right, 0);
    edge(0, bottom);
    edge(-right, 0);
    edge(0, -bottom);
    bits.put(0, 6);  // 结束记录
    out = bits.bytes;
    return true;
}

// 用纯色矩形拼图：把图片按 20x20 采样、相邻同色格子合并成矩形，每个矩形一条填充轮廓。
// 不用位图标签 —— DefineBitsLossless2 加位图填充在这版 Scaleform 上会让游戏崩溃，
// 而纯色填充（TEST 字母用的就是它）已验证可用，所以这条路只用纯色矩形。
bool gfx_make_mosaic_shape(std::uint16_t id, int width, int height, const TestImage& image,
                           std::vector<std::uint8_t>& out) {
    if (width <= 0 || height <= 0 || !image.ok || image.width <= 0 || image.height <= 0) {
        return false;
    }
    const int grid = 16;
    std::vector<std::uint32_t> palette;
    std::vector<int> cells(static_cast<std::size_t>(grid) * static_cast<std::size_t>(grid), 0);
    const auto palette_index = [&palette](std::uint32_t color) {
        for (std::size_t i = 0; i < palette.size(); ++i) {
            if (palette[i] == color) {
                return static_cast<int>(i);
            }
        }
        palette.push_back(color);
        return static_cast<int>(palette.size() - 1);
    };
    for (int gy = 0; gy < grid; ++gy) {
        for (int gx = 0; gx < grid; ++gx) {
            const int px =
                std::min(image.width - 1, (2 * gx * image.width + image.width) / (2 * grid));
            const int py =
                std::min(image.height - 1, (2 * gy * image.height + image.height) / (2 * grid));
            const std::size_t at = (static_cast<std::size_t>(py) *
                                        static_cast<std::size_t>(image.width) +
                                    static_cast<std::size_t>(px)) *
                                   4u;
            std::uint32_t a = image.argb[at + 0];
            std::uint32_t r = image.argb[at + 1];
            std::uint32_t g = image.argb[at + 2];
            std::uint32_t b = image.argb[at + 3];
            if (a == 0) {
                r = g = b = 0;
            } else if (a != 255) {
                r = std::min(255u, r * 255u / a);
                g = std::min(255u, g * 255u / a);
                b = std::min(255u, b * 255u / a);
            }
            // 每通道量化到 5 位，限制填充样式数量。
            r &= 0xF8u;
            g &= 0xF8u;
            b &= 0xF8u;
            cells[static_cast<std::size_t>(gy) * static_cast<std::size_t>(grid) +
                  static_cast<std::size_t>(gx)] = palette_index((a << 24) | (r << 16) | (g << 8) | b);
        }
    }
    if (palette.empty() || palette.size() > 0x7FFFu) {
        return false;
    }
    // 填充索引是 1..palette.size()，所以位宽要能表示 palette.size() 本身（之前用 < 会让
    // 两种颜色的拼图只留 1 位，索引 2 被截断成 0，形状就变成没有填充的空记录）。
    int fill_bits = 1;
    while (fill_bits < 15 && (std::size_t{1} << fill_bits) <= palette.size()) {
        ++fill_bits;
    }
    struct MosaicRect {
        int x0 = 0;
        int y0 = 0;
        int x1 = 0;
        int y1 = 0;
        int color = 0;
    };
    std::vector<MosaicRect> rects;
    std::vector<char> used(static_cast<std::size_t>(grid) * static_cast<std::size_t>(grid), 0);
    for (int gy = 0; gy < grid; ++gy) {
        for (int gx = 0; gx < grid; ++gx) {
            const std::size_t at = static_cast<std::size_t>(gy) * static_cast<std::size_t>(grid) +
                                   static_cast<std::size_t>(gx);
            if (used[at] != 0) {
                continue;
            }
            const int color = cells[at];
            int x1 = gx;
            while (x1 + 1 < grid &&
                   used[static_cast<std::size_t>(gy) * static_cast<std::size_t>(grid) +
                        static_cast<std::size_t>(x1 + 1)] == 0 &&
                   cells[static_cast<std::size_t>(gy) * static_cast<std::size_t>(grid) +
                         static_cast<std::size_t>(x1 + 1)] == color) {
                ++x1;
            }
            int y1 = gy;
            bool grow = true;
            while (grow && y1 + 1 < grid) {
                for (int x = gx; x <= x1; ++x) {
                    const std::size_t probe =
                        static_cast<std::size_t>(y1 + 1) * static_cast<std::size_t>(grid) +
                        static_cast<std::size_t>(x);
                    if (used[probe] != 0 || cells[probe] != color) {
                        grow = false;
                        break;
                    }
                }
                if (grow) {
                    ++y1;
                }
            }
            for (int y = gy; y <= y1; ++y) {
                for (int x = gx; x <= x1; ++x) {
                    used[static_cast<std::size_t>(y) * static_cast<std::size_t>(grid) +
                         static_cast<std::size_t>(x)] = 1;
                }
            }
            rects.push_back(MosaicRect{gx, gy, x1 + 1, y1 + 1, color});
        }
    }
    const auto to_x = [width, grid](int cell) {
        return static_cast<std::int32_t>(static_cast<std::int64_t>(cell) * width / grid);
    };
    const auto to_y = [height, grid](int cell) {
        return static_cast<std::int32_t>(static_cast<std::int64_t>(cell) * height / grid);
    };
    const int field_bits =
        std::min(31, std::max(GfxBits::signed_width(width), GfxBits::signed_width(height)));
    GfxBits bits;
    bits.bytes.push_back(static_cast<std::uint8_t>(id & 0xFFu));
    bits.bytes.push_back(static_cast<std::uint8_t>((id >> 8) & 0xFFu));
    bits.free = 0;
    bits.put(static_cast<std::uint32_t>(field_bits), 5);
    bits.put_signed(0, field_bits);
    bits.put_signed(width, field_bits);
    bits.put_signed(0, field_bits);
    bits.put_signed(height, field_bits);
    bits.free = 0;  // 对齐
    if (palette.size() < 255) {
        bits.bytes.push_back(static_cast<std::uint8_t>(palette.size()));
    } else {
        bits.bytes.push_back(0xFF);
        bits.bytes.push_back(static_cast<std::uint8_t>(palette.size() & 0xFFu));
        bits.bytes.push_back(static_cast<std::uint8_t>((palette.size() >> 8) & 0xFFu));
    }
    for (std::uint32_t color : palette) {
        bits.bytes.push_back(0);  // 纯色
        bits.bytes.push_back(static_cast<std::uint8_t>((color >> 16) & 0xFFu));  // R
        bits.bytes.push_back(static_cast<std::uint8_t>((color >> 8) & 0xFFu));   // G
        bits.bytes.push_back(static_cast<std::uint8_t>(color & 0xFFu));          // B
        bits.bytes.push_back(static_cast<std::uint8_t>((color >> 24) & 0xFFu));  // A
    }
    bits.bytes.push_back(0);  // 线样式数量
    bits.bytes.push_back(
        static_cast<std::uint8_t>((static_cast<unsigned>(fill_bits) << 4) & 0xF0u));
    for (const MosaicRect& rect : rects) {
        const std::int32_t x0 = to_x(rect.x0);
        const std::int32_t y0 = to_y(rect.y0);
        const std::int32_t x1 = to_x(rect.x1);
        const std::int32_t y1 = to_y(rect.y1);
        bits.put(0, 1);
        bits.put(0b00011u, 5);  // FillStyle0 + MoveTo
        bits.put(static_cast<std::uint32_t>(rect.color + 1), fill_bits);
        bits.put(static_cast<std::uint32_t>(field_bits), 5);
        bits.put_signed(x0, field_bits);
        bits.put_signed(y0, field_bits);
        bits.put(1, 1);
        const auto edge = [&bits](std::int32_t dx, std::int32_t dy) {
            const int edge_bits =
                std::max(2, GfxBits::signed_width(std::max(std::abs(dx), std::abs(dy))));
            bits.put(0b11u, 2);
            bits.put(static_cast<std::uint32_t>(edge_bits - 2), 4);
            bits.put(1, 1);
            bits.put_signed(dx, edge_bits);
            bits.put_signed(dy, edge_bits);
        };
        edge(x1 - x0, 0);
        edge(0, y1 - y0);
        edge(-(x1 - x0), 0);
        edge(0, -(y1 - y0));
    }
    bits.put(0, 6);  // 结束记录
    out = bits.bytes;
    return true;
}

// 把测试图片量化成若干纯色矩形（图标坐标）。每个矩形之后各自变成一张“单填充、
// 单轮廓”的形状，再用精灵把它们摞起来——这套编码和 TEST 字母完全一样，是实测
// 能显示的；多填充样式 + 每条记录自带填充索引那套这版 Scaleform 画不出来。
struct MosaicQuad {
    std::int32_t x0 = 0;
    std::int32_t y0 = 0;
    std::int32_t x1 = 0;
    std::int32_t y1 = 0;
    std::uint8_t rgba[4] = {0, 0, 0, 0};
};

bool gfx_mosaic_rects(int width, int height, const TestImage& image,
                      std::vector<MosaicQuad>& out, int uniform_box = 0) {
    if (width <= 0 || height <= 0 || !image.ok || image.width <= 0 || image.height <= 0) {
        return false;
    }
    // 图片怎么放进图标的格子里：全影片统一尺寸。所有图标都用同一个边长（uniform_box），
    // 保持图片宽高比、居中，超出格子/边长的部分裁掉 —— 图标格子大小不一时视觉尺寸也一致。
    const int edge = uniform_box > 0 ? uniform_box : std::min(width, height);
    const double sx = static_cast<double>(edge) / static_cast<double>(image.width);
    const double sy = static_cast<double>(edge) / static_cast<double>(image.height);
    const double scale = std::min(sx, sy);
    int box_w = std::max(1, static_cast<int>(image.width * scale));
    int box_h = std::max(1, static_cast<int>(image.height * scale));
    const int offset_x = (width - box_w) / 2;
    const int offset_y = (height - box_h) / 2;
    const int grid = 16;
    std::vector<std::uint32_t> palette;
    std::vector<int> cells(static_cast<std::size_t>(grid) * static_cast<std::size_t>(grid), 0);
    const auto palette_index = [&palette](std::uint32_t color) {
        for (std::size_t i = 0; i < palette.size(); ++i) {
            if (palette[i] == color) {
                return static_cast<int>(i);
            }
        }
        palette.push_back(color);
        return static_cast<int>(palette.size() - 1);
    };
    for (int gy = 0; gy < grid; ++gy) {
        for (int gx = 0; gx < grid; ++gx) {
            const int px =
                std::min(image.width - 1, (2 * gx * image.width + image.width) / (2 * grid));
            const int py =
                std::min(image.height - 1, (2 * gy * image.height + image.height) / (2 * grid));
            const std::size_t at = (static_cast<std::size_t>(py) *
                                        static_cast<std::size_t>(image.width) +
                                    static_cast<std::size_t>(px)) *
                                   4u;
            std::uint32_t a = image.argb[at + 0];
            std::uint32_t r = image.argb[at + 1];
            std::uint32_t g = image.argb[at + 2];
            std::uint32_t b = image.argb[at + 3];
            if (a == 0) {
                r = g = b = 0;
            } else if (a != 255) {
                r = std::min(255u, r * 255u / a);
                g = std::min(255u, g * 255u / a);
                b = std::min(255u, b * 255u / a);
            }
            // 每通道量化到 5 位：相近的格子能合并成更大的矩形，形状数量少很多。
            r &= 0xF8u;
            g &= 0xF8u;
            b &= 0xF8u;
            cells[static_cast<std::size_t>(gy) * static_cast<std::size_t>(grid) +
                  static_cast<std::size_t>(gx)] =
                palette_index((a << 24) | (r << 16) | (g << 8) | b);
        }
    }
    if (palette.empty()) {
        return false;
    }
    std::vector<char> used(static_cast<std::size_t>(grid) * static_cast<std::size_t>(grid), 0);
    const auto to_x = [box_w, grid, offset_x](int cell) {
        return static_cast<std::int32_t>(offset_x + static_cast<std::int64_t>(cell) * box_w / grid);
    };
    const auto to_y = [box_h, grid, offset_y](int cell) {
        return static_cast<std::int32_t>(offset_y + static_cast<std::int64_t>(cell) * box_h / grid);
    };
    for (int gy = 0; gy < grid; ++gy) {
        for (int gx = 0; gx < grid; ++gx) {
            const std::size_t at = static_cast<std::size_t>(gy) * static_cast<std::size_t>(grid) +
                                   static_cast<std::size_t>(gx);
            if (used[at] != 0) {
                continue;
            }
            const int color = cells[at];
            int x1 = gx;
            while (x1 + 1 < grid &&
                   used[static_cast<std::size_t>(gy) * static_cast<std::size_t>(grid) +
                        static_cast<std::size_t>(x1 + 1)] == 0 &&
                   cells[static_cast<std::size_t>(gy) * static_cast<std::size_t>(grid) +
                         static_cast<std::size_t>(x1 + 1)] == color) {
                ++x1;
            }
            int y1 = gy;
            bool grow = true;
            while (grow && y1 + 1 < grid) {
                for (int x = gx; x <= x1; ++x) {
                    const std::size_t probe =
                        static_cast<std::size_t>(y1 + 1) * static_cast<std::size_t>(grid) +
                        static_cast<std::size_t>(x);
                    if (used[probe] != 0 || cells[probe] != color) {
                        grow = false;
                        break;
                    }
                }
                if (grow) {
                    ++y1;
                }
            }
            for (int y = gy; y <= y1; ++y) {
                for (int x = gx; x <= x1; ++x) {
                    used[static_cast<std::size_t>(y) * static_cast<std::size_t>(grid) +
                         static_cast<std::size_t>(x)] = 1;
                }
            }
            MosaicQuad quad;
            quad.x0 = to_x(gx);
            quad.y0 = to_y(gy);
            quad.x1 = to_x(x1 + 1);
            quad.y1 = to_y(y1 + 1);
            if (quad.x1 <= quad.x0 || quad.y1 <= quad.y0) {
                continue;
            }
            const std::uint32_t packed = palette[static_cast<std::size_t>(color)];
            quad.rgba[0] = static_cast<std::uint8_t>((packed >> 16) & 0xFFu);
            quad.rgba[1] = static_cast<std::uint8_t>((packed >> 8) & 0xFFu);
            quad.rgba[2] = static_cast<std::uint8_t>(packed & 0xFFu);
            quad.rgba[3] = static_cast<std::uint8_t>((packed >> 24) & 0xFFu);
            out.push_back(quad);
        }
    }
    return !out.empty();
}

// 把一串色块拼成“一张形状”：每种颜色一个填充样式，每个矩形一条轮廓。
// 关键是记录内的字段顺序必须是 flags → moveto → 填充索引 → 边：TEST 字母就是这么
// 写的（单填充时 moveto 后面那个 put(1,1) 就是填充索引），顺序反过来这版 Scaleform
// 会解析错位、整条形状画不出来（实测图标位置全空）。
bool gfx_make_quads_shape(std::uint16_t id, const std::vector<MosaicQuad>& quads,
                          std::vector<std::uint8_t>& out) {
    if (quads.empty() || quads.size() > 255) {
        return false;
    }
    std::int32_t left = quads[0].x0;
    std::int32_t top = quads[0].y0;
    std::int32_t right = quads[0].x1;
    std::int32_t bottom = quads[0].y1;
    for (const MosaicQuad& quad : quads) {
        left = std::min(left, quad.x0);
        top = std::min(top, quad.y0);
        right = std::max(right, quad.x1);
        bottom = std::max(bottom, quad.y1);
    }
    if (right <= left || bottom <= top) {
        return false;
    }
    const int field_bits =
        std::min(31, std::max({GfxBits::signed_width(left), GfxBits::signed_width(right),
                               GfxBits::signed_width(top), GfxBits::signed_width(bottom)}));
    int fill_bits = 1;
    while ((1 << fill_bits) < static_cast<int>(quads.size()) + 1 && fill_bits < 15) {
        ++fill_bits;
    }
    GfxBits bits;
    bits.bytes.push_back(static_cast<std::uint8_t>(id & 0xFFu));
    bits.bytes.push_back(static_cast<std::uint8_t>((id >> 8) & 0xFFu));
    bits.free = 0;
    bits.put(static_cast<std::uint32_t>(field_bits), 5);
    bits.put_signed(left, field_bits);
    bits.put_signed(right, field_bits);
    bits.put_signed(top, field_bits);
    bits.put_signed(bottom, field_bits);
    bits.free = 0;
    bits.bytes.push_back(static_cast<std::uint8_t>(quads.size()));
    for (const MosaicQuad& quad : quads) {
        bits.bytes.push_back(0x00);  // 纯色填充
        bits.bytes.insert(bits.bytes.end(), quad.rgba, quad.rgba + 4);
    }
    bits.bytes.push_back(0);  // 线样式数量
    bits.bytes.push_back(static_cast<std::uint8_t>((fill_bits << 4) | 0));  // NumFillBits / NumLineBits
    for (std::size_t i = 0; i < quads.size(); ++i) {
        const MosaicQuad& quad = quads[i];
        bits.put(0, 1);
        bits.put(0b00011u, 5);  // FillStyle0 + MoveTo
        bits.put(static_cast<std::uint32_t>(field_bits), 5);
        bits.put_signed(quad.x0, field_bits);
        bits.put_signed(quad.y0, field_bits);
        bits.put(static_cast<std::uint32_t>(i + 1), fill_bits);  // 填充索引（1 起）
        const auto edge = [&bits](std::int32_t dx, std::int32_t dy) {
            const int edge_bits =
                std::max(2, GfxBits::signed_width(std::max(std::abs(dx), std::abs(dy))));
            bits.put(0b11u, 2);
            bits.put(static_cast<std::uint32_t>(edge_bits - 2), 4);
            bits.put(1, 1);
            bits.put_signed(dx, edge_bits);
            bits.put_signed(dy, edge_bits);
        };
        edge(quad.x1 - quad.x0, 0);
        edge(0, quad.y1 - quad.y0);
        edge(-(quad.x1 - quad.x0), 0);
        edge(0, -(quad.y1 - quad.y0));
    }
    bits.put(0, 6);  // 结束记录
    out = bits.bytes;
    return true;
}

std::wstring plugin_path(const wchar_t* leaf) {
    if (g_self_module == nullptr || leaf == nullptr) {
        return {};
    }
    wchar_t buffer[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(g_self_module, buffer, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        return {};
    }
    std::wstring path(buffer, length);
    const auto slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) {
        return {};
    }
    path.resize(slash + 1);
    path += leaf;
    return path;
}

// 用 WIC 解码任意常见格式（PNG / JPEG / BMP / GIF），统一成预乘 alpha 的 A R G B。
bool decode_test_image(const std::wstring& path, TestImage& out) {
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool uninitialize = SUCCEEDED(initialized);
    IWICImagingFactory* factory = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICBitmapScaler* scaler = nullptr;
    IWICFormatConverter* converter = nullptr;
    IWICBitmapSource* source = nullptr;
    bool ok = false;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&factory));
    if (SUCCEEDED(hr)) {
        hr = factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                                WICDecodeMetadataCacheOnLoad, &decoder);
    }
    if (SUCCEEDED(hr)) {
        hr = decoder->GetFrame(0, &frame);
    }
    UINT width = 0;
    UINT height = 0;
    if (SUCCEEDED(hr)) {
        hr = frame->GetSize(&width, &height);
    }
    if (SUCCEEDED(hr) && width > 0 && height > 0) {
        source = frame;
        // 大图缩到 256 以内，避免把几十 MB 的贴图塞进影片。
        if (width > 256 || height > 256) {
            const double ratio = 256.0 / static_cast<double>(width > height ? width : height);
            hr = factory->CreateBitmapScaler(&scaler);
            if (SUCCEEDED(hr)) {
                hr = scaler->Initialize(frame, static_cast<UINT>(width * ratio),
                                        static_cast<UINT>(height * ratio),
                                        WICBitmapInterpolationModeFant);
            }
            if (SUCCEEDED(hr)) {
                source = scaler;
                width = static_cast<UINT>(width * ratio);
                height = static_cast<UINT>(height * ratio);
            }
        }
        if (SUCCEEDED(hr)) {
            hr = factory->CreateFormatConverter(&converter);
        }
        if (SUCCEEDED(hr)) {
            hr = converter->Initialize(source, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone,
                                       nullptr, 0.0, WICBitmapPaletteTypeCustom);
        }
        if (SUCCEEDED(hr)) {
            UINT actual_width = 0;
            UINT actual_height = 0;
            hr = converter->GetSize(&actual_width, &actual_height);
            if (SUCCEEDED(hr) && actual_width > 0 && actual_height > 0) {
                const std::size_t stride = static_cast<std::size_t>(actual_width) * 4u;
                std::vector<std::uint8_t> bgra(stride * actual_height);
                hr = converter->CopyPixels(nullptr, static_cast<UINT>(stride),
                                           static_cast<UINT>(bgra.size()), bgra.data());
                if (SUCCEEDED(hr)) {
                    out.width = static_cast<int>(actual_width);
                    out.height = static_cast<int>(actual_height);
                    out.argb.resize(bgra.size());
                    for (std::size_t i = 0; i + 3 < bgra.size(); i += 4) {
                        out.argb[i + 0] = bgra[i + 3];  // A（已预乘）
                        out.argb[i + 1] = bgra[i + 2];  // R
                        out.argb[i + 2] = bgra[i + 1];  // G
                        out.argb[i + 3] = bgra[i + 0];  // B
                    }
                    out.ok = true;
                    ok = true;
                }
            }
        }
    }
    if (converter != nullptr) {
        converter->Release();
    }
    if (scaler != nullptr) {
        scaler->Release();
    }
    if (frame != nullptr) {
        frame->Release();
    }
    if (decoder != nullptr) {
        decoder->Release();
    }
    if (factory != nullptr) {
        factory->Release();
    }
    if (uninitialize) {
        CoUninitialize();
    }
    return ok;
}

// 没给图片时的内置测试图案：四色方块 + 白色边 + 中心黑点，一眼能认出来。
void make_builtin_test_image(TestImage& out) {
    const int size = 64;
    out.width = size;
    out.height = size;
    out.argb.assign(static_cast<std::size_t>(size) * size * 4u, 0);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            std::uint8_t r = 0;
            std::uint8_t g = 0;
            std::uint8_t b = 0;
            if (x < size / 2) {
                if (y < size / 2) {
                    r = 0xE5;
                    g = 0x39;
                    b = 0x35;
                } else {
                    r = 0x1E;
                    g = 0x88;
                    b = 0xE5;
                }
            } else if (y < size / 2) {
                r = 0x43;
                g = 0xA0;
                b = 0x47;
            } else {
                r = 0xFD;
                g = 0xD8;
                b = 0x35;
            }
            const int border = std::min({x, y, size - 1 - x, size - 1 - y});
            if (border < 3) {
                r = g = b = 0xFF;
            }
            const int dx = x - size / 2;
            const int dy = y - size / 2;
            if (dx * dx + dy * dy < 36) {
                r = g = b = 0x00;
            }
            const std::size_t at = (static_cast<std::size_t>(y) * size + x) * 4u;
            out.argb[at + 0] = 0xFF;
            out.argb[at + 1] = r;
            out.argb[at + 2] = g;
            out.argb[at + 3] = b;
        }
    }
    out.source = "built-in 64x64";
    out.ok = true;
}

void ensure_test_image() {
    if (g_test_image.ok) {
        return;
    }
    const wchar_t* names[] = {L"advance_control-test-icon.png", L"advance_control-test-icon.jpg",
                              L"advance_control-test-icon.bmp"};
    for (const wchar_t* name : names) {
        const std::wstring path = plugin_path(name);
        if (path.empty() || !std::filesystem::exists(path)) {
            continue;
        }
        TestImage image;
        if (decode_test_image(path, image)) {
            image.source = std::filesystem::path(path).filename().string() + " " +
                           std::to_string(image.width) + "x" + std::to_string(image.height);
            g_test_image = std::move(image);
            log("图标测试: 已载入测试图片 %s", g_test_image.source.c_str());
            return;
        }
        log("图标测试: 测试图片解码失败：%s",
            std::filesystem::path(path).filename().string().c_str());
    }
    make_builtin_test_image(g_test_image);
    log("图标测试: 没找到测试图片，用内置四色图案（64x64）；把图片放到插件目录并命名为 "
        "advance_control-test-icon.png 可替换");
}

// 把精灵外壳（DefineSprite + PlaceObject2 + ShowFrame + End）拼出来。
// 精灵内容也是 tag 流：PlaceObject2 必须带 tag 头（code 26），否则解析器会把
// 标志字节当成 tag 头，后面的 ShowFrame/End 全部错位。
void gfx_make_wrapper_sprite(std::uint16_t sprite_id, std::uint16_t child_id,
                             std::vector<std::uint8_t>& out) {
    std::vector<std::uint8_t> body;
    gfx_put_u16(body, sprite_id);
    gfx_put_u16(body, 1);  // 帧数
    std::vector<std::uint8_t> placement;
    placement.push_back(0x02);  // PlaceObject2：HasCharacter
    gfx_put_u16(placement, 1);  // 深度
    gfx_put_u16(placement, child_id);
    gfx_append_tag(body, 26, placement);
    gfx_append_tag(body, kTagShowFrame, std::vector<std::uint8_t>{});
    gfx_append_tag(body, kTagEnd, std::vector<std::uint8_t>{});
    out = std::move(body);
}

// 一帧里按顺序摆一串子形状（色块拼图用）：每个子对象占一层，坐标由形状自己带，
// 所以矩阵可以省略。
void gfx_make_multi_sprite(std::uint16_t sprite_id, const std::vector<std::uint16_t>& children,
                           std::vector<std::uint8_t>& out) {
    std::vector<std::uint8_t> body;
    gfx_put_u16(body, sprite_id);
    gfx_put_u16(body, 1);  // 帧数
    for (std::size_t i = 0; i < children.size(); ++i) {
        std::vector<std::uint8_t> placement;
        placement.push_back(0x02);  // PlaceObject2：HasCharacter
        gfx_put_u16(placement, static_cast<std::uint16_t>(i + 1));  // 深度
        gfx_put_u16(placement, children[i]);
        gfx_append_tag(body, 26, placement);
    }
    gfx_append_tag(body, kTagShowFrame, std::vector<std::uint8_t>{});
    gfx_append_tag(body, kTagEnd, std::vector<std::uint8_t>{});
    out = std::move(body);
}


// 把 “TEST” 四个字母画成横排矩形轮廓（大写 T/E/S/T 用矩形拼）。
void gfx_test_letters(int width, std::vector<std::vector<GfxPoint>>& contours) {
    const int cell = std::max(1, width / 24);
    const int glyph = std::max(3, width / 5);
    const int gap = std::max(1, cell);
    const int top = cell;
    const int bottom = static_cast<int>(glyph * 0.72f);
    auto bar = [&](int x, int y, int w, int h) {
        if (w <= 0 || h <= 0) {
            return;
        }
        gfx_add_rect(contours, x, y, x + w, y + h);
    };
    int x = gap;
    // T
    {
        const int thick = std::max(1, glyph / 6);
        bar(x, top, glyph, thick);
        bar(x + (glyph - thick) / 2, top, thick, bottom - top);
        x += glyph + gap;
    }
    // E
    {
        const int thick = std::max(1, glyph / 5);
        bar(x, top, glyph, thick);
        bar(x, top, thick, bottom - top);
        bar(x, top + (bottom - top) / 2, glyph * 9 / 10, thick);
        bar(x, bottom - thick, glyph, thick);
        x += glyph + gap;
    }
    // S
    {
        const int thick = std::max(1, glyph / 5);
        const int mid = top + (bottom - top) / 2;
        bar(x, top, glyph, thick);
        bar(x, top, thick, (mid - top) + thick);
        bar(x, mid - thick, glyph, thick);
        bar(x + glyph - thick, mid - thick, thick, (bottom - mid) + thick);
        bar(x, bottom - thick, glyph, thick);
        x += glyph + gap;
    }
    // T
    {
        const int thick = std::max(1, glyph / 6);
        bar(x, top, glyph, thick);
        bar(x + (glyph - thick) / 2, top, thick, bottom - top);
    }
}

// 读 SymbolClass 表（只支持唯一一张表，就是图标影片里的那张）。
bool gfx_symbol_classes(const std::vector<std::uint8_t>& bytes, const std::vector<GfxTag>& tags,
                        std::size_t& class_index, std::vector<GfxClass>& out) {
    // 一个影片可以有多张 SymbolClass 表（vodka 也是另加一张），全部合并解析。
    std::size_t found = 0;
    for (std::size_t i = 0; i < tags.size(); ++i) {
        if (tags[i].code != kTagSymbolClass) {
            continue;
        }
        if (found == 0) {
            class_index = i;
        }
        ++found;
        const GfxTag& tag = tags[i];
        if (tag.end - tag.body < 2) {
            return false;
        }
        const std::uint16_t count = gfx_u16(bytes, tag.body);
        std::size_t at = tag.body + 2;
        for (std::uint16_t entry = 0; entry < count; ++entry) {
            if (at + 2 > tag.end) {
                return false;
            }
            const std::uint16_t id = gfx_u16(bytes, at);
            at += 2;
            const std::size_t start = at;
            while (at < tag.end && bytes[at] != 0) {
                ++at;
            }
            if (at >= tag.end) {
                return false;
            }
            out.push_back(GfxClass{id, std::string(reinterpret_cast<const char*>(bytes.data() + start),
                                                   at - start)});
            ++at;
        }
    }
    return found != 0;
}

// 求某个字符（图标）的横向宽度：先直接找 shape，再找 sprite 里摆放的第一个 shape。
// 影片内容不可信：sprite 可能自引用/成环，递归必须限深，否则会栈溢出。
// 量一个字符（DefineShape3，或 DefineSprite 里摆放的形状）的宽高（twips）。
bool gfx_character_size(const std::vector<std::uint8_t>& bytes, const std::vector<GfxTag>& tags,
                        std::uint16_t id, int& out_width, int& out_height, int depth = 0) {
    if (depth > 6) {
        return false;
    }
    for (const GfxTag& tag : tags) {
        if (tag.code != kTagDefineShape3 || tag.end < tag.body + 2 || gfx_u16(bytes, tag.body) != id) {
            continue;
        }
        ShapeBounds bounds{};
        if (!gfx_shape_bounds(bytes, tag, bounds)) {
            return false;
        }
        out_width = bounds.right - bounds.left;
        out_height = bounds.bottom - bounds.top;
        return out_width > 0 && out_height > 0;
    }
    for (const GfxTag& tag : tags) {
        if (tag.code != kTagDefineSprite || tag.end < tag.body + 4 || gfx_u16(bytes, tag.body) != id) {
            continue;
        }
        std::vector<GfxTag> inner;
        if (!gfx_tag_stream(bytes, tag.body + 4, tag.end, inner)) {
            return false;
        }
        for (const GfxTag& placement : inner) {
            if (placement.code != 26 || placement.end < placement.body + 5) {
                continue;
            }
            if ((bytes[placement.body] & 0x02u) == 0) {
                continue;
            }
            const std::uint16_t child = gfx_u16(bytes, placement.body + 3);
            int width = 0;
            int height = 0;
            if (gfx_character_size(bytes, tags, child, width, height, depth + 1)) {
                out_width = width;
                out_height = height;
                return true;
            }
        }
        return false;
    }
    return false;
}

int gfx_character_width(const std::vector<std::uint8_t>& bytes, const std::vector<GfxTag>& tags,
                        std::uint16_t id, int depth = 0) {
    int width = 0;
    int height = 0;
    return gfx_character_size(bytes, tags, id, width, height, depth) ? width : 0;
}

// 取角色自身的坐标范围。精灵只往下找第一个带角色的放置记录，返回的是子形状自己的
// 范围——放置矩阵会被原样保留（见 gfx_make_sprite_like），所以这里不需要换算。
bool gfx_character_bounds(const std::vector<std::uint8_t>& bytes, const std::vector<GfxTag>& tags,
                          std::uint16_t id, ShapeBounds& out, int depth = 0) {
    if (depth > 6) {
        return false;
    }
    for (const GfxTag& tag : tags) {
        if (tag.code != kTagDefineShape3 || tag.end < tag.body + 2 || gfx_u16(bytes, tag.body) != id) {
            continue;
        }
        return gfx_shape_bounds(bytes, tag, out);
    }
    for (const GfxTag& tag : tags) {
        if (tag.code != kTagDefineSprite || tag.end < tag.body + 4 || gfx_u16(bytes, tag.body) != id) {
            continue;
        }
        std::vector<GfxTag> inner;
        if (!gfx_tag_stream(bytes, tag.body + 4, tag.end, inner)) {
            return false;
        }
        for (const GfxTag& placement : inner) {
            if (placement.code != 26 || placement.end < placement.body + 5) {
                continue;
            }
            if ((bytes[placement.body] & 0x02u) == 0) {
                continue;
            }
            return gfx_character_bounds(bytes, tags, gfx_u16(bytes, placement.body + 3), out,
                                        depth + 1);
        }
        return false;
    }
    return false;
}

// 原精灵的放置记录（PlaceObject2）连同矩阵原样复制，只把角色 id 换成新形状。
// 这样新图标在原界面里的位置、缩放和原来完全一致（比如 910 高的图原来是在 1220 的
// 格子里垂直居中的，靠矩阵的平移位）。
bool gfx_make_sprite_like(const std::vector<std::uint8_t>& bytes, const std::vector<GfxTag>& tags,
                          std::uint16_t sprite_id, std::uint16_t child_id,
                          std::vector<std::uint8_t>& out) {
    for (const GfxTag& tag : tags) {
        if (tag.code != kTagDefineSprite || tag.end < tag.body + 4 ||
            gfx_u16(bytes, tag.body) != sprite_id) {
            continue;
        }
        std::vector<GfxTag> inner;
        if (!gfx_tag_stream(bytes, tag.body + 4, tag.end, inner)) {
            return false;
        }
        for (const GfxTag& placement : inner) {
            if (placement.code != 26 || placement.end < placement.body + 5) {
                continue;
            }
            if ((bytes[placement.body] & 0x02u) == 0) {
                continue;
            }
            std::vector<std::uint8_t> body;
            gfx_put_u16(body, sprite_id);
            gfx_put_u16(body, 1);  // 帧数
            std::vector<std::uint8_t> copy(bytes.begin() + static_cast<std::ptrdiff_t>(placement.body),
                                           bytes.begin() + static_cast<std::ptrdiff_t>(placement.end));
            copy[3] = static_cast<std::uint8_t>(child_id & 0xFFu);
            copy[4] = static_cast<std::uint8_t>((child_id >> 8) & 0xFFu);
            gfx_append_tag(body, 26, copy);
            gfx_append_tag(body, kTagShowFrame, std::vector<std::uint8_t>{});
            gfx_append_tag(body, kTagEnd, std::vector<std::uint8_t>{});
            out = std::move(body);
            return true;
        }
        return false;
    }
    return false;
}

struct IconTestMovie {
    std::uintptr_t source = 0;
    std::size_t source_len = 0;
    std::vector<std::uint8_t> bytes;
    // 改写前的原始字节：关掉测试开关后要把原版交回去，否则存储会一直沿用改写过的副本。
    std::vector<std::uint8_t> original;
    std::vector<std::string> class_names;
    std::size_t replaced = 0;
    std::size_t added = 0;
    std::string error;
    bool ok = false;
    // 这份副本是否把原图标字符原地换成了 TEST：开关打开时加载交回的就是这一版，
    // 这样缓存了原始类的界面（设置页）也会显示 TEST。
    bool inplace = false;
};

void trace_stage(const char* stage);
void trace_fmt(const char* format, ...);

// 游戏自己的图标影片：启动器接管时界面上加载的是启动器那份美术，想在“关掉测试 / 只开屏蔽”
// 时还原成游戏原版，只能等游戏自己把 38 个主按键图标读进来（kind 0 里约 28KB 的 GFX）。
// 只要看见一份“含图标类的 GFX 影片”就留下来，并尽量落盘，下次启动也能直接用。
constexpr std::size_t kIconArtMinBytes = 4096;
constexpr std::size_t kIconArtMaxBytes = 512 * 1024;

std::mutex g_icon_art_mutex;
std::vector<std::uint8_t> g_icon_art;
std::vector<GfxTag> g_icon_art_tags;
std::vector<GfxClass> g_icon_art_classes;

std::size_t icon_class_count(const std::vector<GfxClass>& classes) {
    const std::size_t prefix = sizeof(kIconClassPrefix) - 1;
    std::size_t count = 0;
    for (const GfxClass& entry : classes) {
        if (entry.name.size() > prefix && entry.name.compare(0, prefix, kIconClassPrefix) == 0) {
            ++count;
        }
    }
    return count;
}

// 这份字节是不是一份“带图标类”的 GFX 影片。
bool icon_art_is_movie(const std::vector<std::uint8_t>& bytes, std::size_t& icons,
                       std::vector<GfxTag>* tags_out, std::vector<GfxClass>* classes_out) {
    if (bytes.size() < kIconArtMinBytes || bytes.size() > kIconArtMaxBytes) {
        return false;
    }
    std::vector<std::uint8_t> copy = bytes;
    std::size_t first = 0;
    std::vector<GfxTag> tags;
    if (!gfx_split_movie(copy, first, tags)) {
        return false;
    }
    std::size_t class_index = 0;
    std::vector<GfxClass> classes;
    if (!gfx_symbol_classes(copy, tags, class_index, classes)) {
        return false;
    }
    icons = icon_class_count(classes);
    if (icons == 0) {
        return false;
    }
    if (tags_out != nullptr) {
        *tags_out = std::move(tags);
    }
    if (classes_out != nullptr) {
        *classes_out = std::move(classes);
    }
    return true;
}

std::wstring icon_art_path() {
    return plugin_path(L"advance_control-original-icons.gfx");
}

void save_icon_art_file(const std::vector<std::uint8_t>& bytes) {
    const std::wstring path = icon_art_path();
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        trace_stage("aug:art write_failed");
        return;
    }
    DWORD written = 0;
    const BOOL ok = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
    CloseHandle(file);
    if (ok && written == bytes.size()) {
        trace_fmt("aug:art saved %zu", bytes.size());
    } else {
        trace_stage("aug:art write_failed");
    }
}

void capture_icon_art(const std::vector<std::uint8_t>& bytes, const char* stage) {
    std::size_t icons = 0;
    std::vector<GfxTag> tags;
    std::vector<GfxClass> classes;
    if (!icon_art_is_movie(bytes, icons, &tags, &classes)) {
        return;
    }
    bool stored = false;
    {
        std::lock_guard<std::mutex> guard(g_icon_art_mutex);
        if (g_icon_art.empty()) {
            g_icon_art = bytes;
            g_icon_art_tags = std::move(tags);
            g_icon_art_classes = std::move(classes);
            stored = true;
        }
    }
    if (!stored) {
        return;
    }
    trace_fmt("aug:art captured %zu icons=%zu via %s", bytes.size(), icons, stage);
    save_icon_art_file(bytes);
}

void load_icon_art_file() {
    {
        std::lock_guard<std::mutex> guard(g_icon_art_mutex);
        if (!g_icon_art.empty()) {
            return;
        }
    }
    const std::wstring path = icon_art_path();
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 64 || size.QuadPart > 4 * 1024 * 1024) {
        CloseHandle(file);
        return;
    }
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size.QuadPart));
    DWORD read = 0;
    const BOOL ok = ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr);
    CloseHandle(file);
    if (!ok || read != bytes.size()) {
        return;
    }
    std::size_t icons = 0;
    std::vector<GfxTag> tags;
    std::vector<GfxClass> classes;
    if (!icon_art_is_movie(bytes, icons, &tags, &classes)) {
        return;
    }
    {
        std::lock_guard<std::mutex> guard(g_icon_art_mutex);
        if (!g_icon_art.empty()) {
            return;
        }
        g_icon_art = std::move(bytes);
        g_icon_art_tags = std::move(tags);
        g_icon_art_classes = std::move(classes);
    }
    trace_fmt("aug:art loaded icons=%zu from disk", icons);
}

// 按类名在一份影片里找角色 id。
bool icon_art_find(const std::vector<GfxClass>& classes, const std::string& name,
                   std::uint16_t& id) {
    for (const GfxClass& entry : classes) {
        if (entry.name == name) {
            id = entry.id;
            return true;
        }
    }
    return false;
}

bool gfx_augment_icon_movie(std::vector<std::uint8_t> input, IconTestMovie& out, bool inplace) {
    {
        char marker[160]{};
        std::snprintf(marker, sizeof(marker), "aug:enter %zu %02X%02X%02X%02X %02X%02X%02X%02X",
                      input.size(), input.size() > 0 ? input[0] : 0, input.size() > 1 ? input[1] : 0,
                      input.size() > 2 ? input[2] : 0, input.size() > 3 ? input[3] : 0,
                      input.size() > 4 ? input[4] : 0, input.size() > 5 ? input[5] : 0,
                      input.size() > 6 ? input[6] : 0, input.size() > 7 ? input[7] : 0);
        trace_stage(marker);
    }
    out.bytes.clear();
    out.class_names.clear();
    out.error.clear();
    out.ok = false;
    trace_stage("aug:c1");
    // 有的存储会带上对齐填充：按头部声明的长度收一下，头部比实际还大就放弃。
    if (input.size() >= 8) {
        const std::uint32_t declared = static_cast<std::uint32_t>(input[4]) |
                                       (static_cast<std::uint32_t>(input[5]) << 8) |
                                       (static_cast<std::uint32_t>(input[6]) << 16) |
                                       (static_cast<std::uint32_t>(input[7]) << 24);
        if (declared >= 16 && static_cast<std::size_t>(declared) < input.size()) {
            input.resize(declared);
        }
    }
    trace_stage("aug:c2");
    out.original = input;
    std::size_t first = 0;
    std::vector<GfxTag> tags;
    if (!gfx_split_movie(input, first, tags)) {
        trace_stage("aug:splitfail");
        out.error = "影片头或 tag 流不可解析";
        trace_stage("aug:c3");
        return false;
    }
    {
        char marker[96]{};
        std::snprintf(marker, sizeof(marker), "aug:split tags=%zu", tags.size());
        trace_stage(marker);
    }
    std::size_t class_index = 0;
    std::vector<GfxClass> classes;
    if (!gfx_symbol_classes(input, tags, class_index, classes)) {
        out.error = "找不到唯一的 SymbolClass 表";
        return false;
    }
    const std::size_t prefix_len = sizeof(kIconClassPrefix) - 1;
    std::uint32_t max_id = 0;
    for (const GfxClass& entry : classes) {
        max_id = std::max<std::uint32_t>(max_id, entry.id);
    }
    for (const GfxTag& tag : tags) {
        // 扫描所有“带字符 id 的定义”，不只是 shape/sprite：影片里还有字体、文本、位图、
        // 按钮、声音等字符，id 可能比 shape/sprite 更大。只看 shape/sprite 会让我们新分配
        // 的 id 撞上它们，把原定义顶掉（实测撞掉 125 个）。
        bool has_id = false;
        switch (tag.code) {
        case 2:   // DefineShape
        case 10:  // DefineFont
        case 11:  // DefineText
        case 14:  // DefineSound
        case 20:  // DefineBitsLossless
        case 21:  // DefineBitsJPEG2
        case 22:  // DefineShape2
        case 23:  // DefineButton
        case 32:  // DefineShape3
        case 33:  // DefineText2
        case 34:  // DefineButton2
        case 35:  // DefineBitsJPEG3
        case 36:  // DefineBitsLossless2
        case 37:  // DefineEditText
        case 39:  // DefineSprite
        case 46:  // DefineMorphShape
        case 48:  // DefineFont2
        case 60:  // DefineVideoStream
        case 73:  // DefineFontAlignZones
        case 75:  // DefineFont3
        case 76:  // DefineFontInfo2 之类
        case 83:  // DefineShape4
        case 84:  // DefineMorphShape2
        case 90:  // DefineBitsJPEG4
        case 91:  // DefineFont4
            has_id = true;
            break;
        default:
            break;
        }
        if (has_id && tag.end >= tag.body + 2) {
            max_id = std::max<std::uint32_t>(max_id, gfx_u16(input, tag.body));
        }
    }
    trace_fmt("aug:maxid %u", static_cast<unsigned>(max_id));

    std::vector<std::pair<std::uint16_t, std::string>> icons;
    // 诊断：图标名存在、但目标 id 没有 shape/sprite 定义（通常是位图，改不了），
    // 以及影片里其它非图标类——用来解释“还有图标没变”。
    std::vector<std::string> unshapeable;
    std::vector<std::string> other_classes;
    for (std::size_t i = 0; i < classes.size(); ++i) {
        const std::string& name = classes[i].name;
        if (name.size() <= prefix_len || name.compare(0, prefix_len, kIconClassPrefix) != 0) {
            if (other_classes.size() < 8) {
                other_classes.push_back(name);
            }
            continue;
        }
        bool digits = true;
        for (std::size_t at = prefix_len; at < name.size(); ++at) {
            if (name[at] < '0' || name[at] > '9') {
                digits = false;
                break;
            }
        }
        if (!digits) {
            continue;
        }
        std::uint16_t character = classes[i].id;
        // 只要求这个 id 在影片里有 shape/sprite 定义；宽度读不出来时用默认尺寸，
        // 别让“量不到边界”把整类图标漏掉（不同版本的摆放 tag 布局不一样）。
        const auto defines = [&tags, &input](std::uint16_t id) {
            if (id == 0) {
                return false;
            }
            for (const GfxTag& tag : tags) {
                if ((tag.code == kTagDefineShape3 || tag.code == kTagDefineSprite) &&
                    tag.end >= tag.body + 2 && gfx_u16(input, tag.body) == id) {
                    return true;
                }
            }
            return false;
        };
        if (!defines(character)) {
            character = 0;
            for (std::size_t j = 0; j < classes.size(); ++j) {
                if (j != i && classes[j].name == classes[i].name && defines(classes[j].id)) {
                    character = classes[j].id;
                    break;
                }
            }
        }
        if (character == 0) {
            unshapeable.push_back(name);
            continue;
        }
        icons.emplace_back(character, name);
    }
    if (icons.empty()) {
        std::string sample;
        for (std::size_t i = 0; i < classes.size() && i < 3; ++i) {
            if (!sample.empty()) {
                sample += ", ";
            }
            sample += classes[i].name;
        }
        out.error = "影片里没有找到图标类（类 " + std::to_string(classes.size()) + " 个：" +
                    sample + "）";
        return false;
    }
    {
        char marker[96]{};
        std::snprintf(marker, sizeof(marker), "aug:icons %zu", icons.size());
        trace_stage(marker);
    }
    {
        const auto join = [](const std::vector<std::string>& names, std::size_t limit) {
            std::string text;
            for (std::size_t i = 0; i < names.size() && i < limit; ++i) {
                if (!text.empty()) {
                    text += ", ";
                }
                text += names[i];
            }
            if (names.size() > limit) {
                text += " …";
            }
            return text;
        };
        if (!unshapeable.empty()) {
            log("图标测试: %zu 个图标类没有 shape/sprite 定义（可能是位图），无法替换：%s",
                unshapeable.size(), join(unshapeable, 6).c_str());
        }
        if (!other_classes.empty()) {
            log("图标测试: 影片里还有 %zu 个非图标类：%s", other_classes.size(),
                join(other_classes, 6).c_str());
        }
    }

    // 只保留文件头（第一个 tag 之前）；各 tag 在下面的循环里按顺序重新拼一遍。
    std::vector<std::uint8_t> rebuilt(input.begin(),
                                      input.begin() + static_cast<std::ptrdiff_t>(tags[0].start));
    struct AddedTag {
        std::uint16_t code = 0;
        std::uint16_t id = 0;
        std::vector<std::uint8_t> body;
    };
    std::vector<AddedTag> added;
    std::vector<std::pair<std::uint16_t, std::string>> new_classes;
    // ExportAssets（tag 56）才是游戏查类名时的“符号导出表”：实测原影片里
    // 38 个 Main_Button_N 都登记在这里。只加 SymbolClass 不会让新符号可查。
    std::vector<std::pair<std::uint16_t, std::string>> new_exports;
    // 原地替换：getDefinition 被启动器占了也能生效（只影响之后重新加载的界面）。
    struct ReplacedTag {
        std::uint16_t code = 0;
        std::uint16_t id = 0;
        std::vector<std::uint8_t> body;
    };
    std::vector<ReplacedTag> replaced;

    // 有测试图片就用位图填充（整张图缩放到每个图标的包围盒）；没有就退回 TEST 字母。
    const int image_mode = g_test_image_mode.load(std::memory_order_relaxed);
    std::uint16_t bitmap_id = 0;
    bool use_bitmap = false;
    if (g_test_image.ok && image_mode >= 1 && image_mode <= 2 && max_id < 0xFFF0u) {
        std::vector<std::uint8_t> bitmap_body;
        if (gfx_make_bitmap_tag(static_cast<std::uint16_t>(max_id + 1), g_test_image, bitmap_body)) {
            bitmap_id = static_cast<std::uint16_t>(max_id + 1);
            max_id += 1;
            added.push_back(AddedTag{kTagDefineBitsLossless2, bitmap_id, std::move(bitmap_body)});
            use_bitmap = image_mode >= 2;
            trace_fmt("aug:bitmap id=%u %dx%d %s mode=%d", bitmap_id, g_test_image.width,
                      g_test_image.height, g_test_image.source.c_str(), image_mode);
        } else {
            log("图标测试: 生成测试图片标签失败，退回 TEST 字母");
        }
    }

    // 统一尺寸：先扫一遍图标，取所有图标格子边长的最大值当统一边长。
    int uniform_box = 0;
    if (image_mode == 3 && g_test_image.ok) {
        for (const auto& [character, name] : icons) {
            ShapeBounds bounds{0, 64, 0, 64};
            if (!gfx_character_bounds(input, tags, character, bounds)) {
                continue;
            }
            const int width = bounds.right - bounds.left;
            const int height = bounds.bottom - bounds.top;
            uniform_box = std::max(uniform_box, std::max(width, height));
        }
        const int forced = g_test_cell_override.load(std::memory_order_relaxed);
        if (forced > 0 && forced <= 4096) {
            uniform_box = forced;
        }
        trace_fmt("aug:uniform %d", uniform_box);
    }

    // 原版美术副本：优先从“游戏自己那份图标影片”里克隆（启动器影片里只有启动器的
    // 美术），没有就退回当前影片。精灵连同放置矩阵、帧一起复制，子形状也克隆一份并
    // 改 id，所以即使原定义被换成测试图，这份副本仍是原版。
    std::function<bool(const std::vector<std::uint8_t>&, const std::vector<GfxTag>&,
                       std::uint16_t, std::uint16_t&, int)>
        clone_from;
    clone_from = [&](const std::vector<std::uint8_t>& src, const std::vector<GfxTag>& src_tags,
                     std::uint16_t source, std::uint16_t& out_id, int depth) -> bool {
        if (depth > 3 || max_id >= 0xFFF0u) {
            return false;
        }
        for (const GfxTag& tag : src_tags) {
            if ((tag.code != kTagDefineShape3 && tag.code != kTagDefineSprite) ||
                tag.end < tag.body + 2 || gfx_u16(src, tag.body) != source) {
                continue;
            }
            const std::uint16_t clone_id = static_cast<std::uint16_t>(max_id + 1);
            // 先占住这个 id：下面递归克隆子形状时还要从 max_id 取下一个 id，否则
            // 子克隆会拿到同一个号，精灵就指向自己了。
            max_id = clone_id;
            if (tag.code == kTagDefineShape3) {
                std::vector<std::uint8_t> body(
                    src.begin() + static_cast<std::ptrdiff_t>(tag.body),
                    src.begin() + static_cast<std::ptrdiff_t>(tag.end));
                body[0] = static_cast<std::uint8_t>(clone_id & 0xFFu);
                body[1] = static_cast<std::uint8_t>(clone_id >> 8);
                added.push_back(AddedTag{kTagDefineShape3, clone_id, std::move(body)});
                out_id = clone_id;
                return true;
            }
            // 精灵可能由多个子对象叠出来（背景 + 图案），也可能带帧。
            // 整个内部 tag 流原样复制（ShowFrame 等一律保留），只把
            // PlaceObject2 里“放置新角色”的 id 换成克隆件；子角色不是
            // 形状 / 精灵（例如文本、字体）时保持原 id，画面仍是原版。
            std::vector<GfxTag> inner;
            std::vector<std::uint8_t> body;
            bool has_placement = false;
            if (gfx_tag_stream(src, tag.body + 4, tag.end, inner)) {
                gfx_put_u16(body, clone_id);
                gfx_put_u16(body, gfx_u16(src, tag.body + 2));
                for (const GfxTag& placement : inner) {
                    std::vector<std::uint8_t> copy(
                        src.begin() + static_cast<std::ptrdiff_t>(placement.body),
                        src.begin() + static_cast<std::ptrdiff_t>(placement.end));
                    if (placement.code == 26 && placement.end >= placement.body + 5) {
                        if ((src[placement.body] & 0x02u) != 0) {
                            const std::uint16_t child = gfx_u16(src, placement.body + 3);
                            std::uint16_t child_clone = 0;
                            if (clone_from(src, src_tags, child, child_clone, depth + 1)) {
                                copy[3] = static_cast<std::uint8_t>(child_clone & 0xFFu);
                                copy[4] = static_cast<std::uint8_t>(child_clone >> 8);
                            }
                        }
                        has_placement = true;
                    }
                    gfx_append_tag(body, placement.code, copy);
                }
            }
            if (has_placement) {
                trace_fmt("aug:clone %u from %u body=%zu", clone_id, source, body.size());
                gfx_append_tag(body, kTagEnd, std::vector<std::uint8_t>{});
                added.push_back(AddedTag{kTagDefineSprite, clone_id, std::move(body)});
                out_id = clone_id;
                return true;
            }
            std::vector<std::uint8_t> raw(src.begin() + static_cast<std::ptrdiff_t>(tag.body),
                                          src.begin() + static_cast<std::ptrdiff_t>(tag.end));
            raw[0] = static_cast<std::uint8_t>(clone_id & 0xFFu);
            raw[1] = static_cast<std::uint8_t>(clone_id >> 8);

            added.push_back(AddedTag{tag.code, clone_id, std::move(raw)});
            out_id = clone_id;
            return true;
        }
        return false;
    };

    // 克隆原版美术时优先用“游戏自己那份图标影片”；没有就退回当前影片。
    std::vector<std::uint8_t> art_bytes;
    std::vector<GfxTag> art_tags;
    std::vector<GfxClass> art_classes;
    {
        std::lock_guard<std::mutex> guard(g_icon_art_mutex);
        art_bytes = g_icon_art;
        art_tags = g_icon_art_tags;
        art_classes = g_icon_art_classes;
    }
    if (!art_bytes.empty()) {
        trace_fmt("aug:art using %zu bytes", art_bytes.size());
    }

    for (const auto& [character, name] : icons) {
        if (max_id >= 0xFFF0u) {
            out.error = "字符 id 用完了";
            return false;
        }
        const std::uint16_t wrapper = static_cast<std::uint16_t>(max_id + 1);
        max_id = wrapper;
        int measured_width = 0;
        int measured_height = 0;
        ShapeBounds cell_bounds{0, 64, 0, 64};
        if (!gfx_character_bounds(input, tags, character, cell_bounds)) {
            cell_bounds = ShapeBounds{0, 64, 0, 64};
        }
        measured_width = cell_bounds.right - cell_bounds.left;
        measured_height = cell_bounds.bottom - cell_bounds.top;
        if (measured_width <= 0 || measured_height <= 0) {
            cell_bounds = ShapeBounds{0, 64, 0, 64};
            measured_width = 64;
            measured_height = 64;
        }
        const int cell_left = cell_bounds.left;
        const int cell_top = cell_bounds.top;
        const int forced_cell = g_test_cell_override.load(std::memory_order_relaxed);
        const int cell_width =
            (forced_cell > 0 && forced_cell <= 4096) ? forced_cell
                                                     : ((measured_width > 0 && measured_width <= 4096)
                                                            ? measured_width
                                                            : 64);
        const int cell_height =
            (forced_cell > 0 && forced_cell <= 4096)
                ? forced_cell
                : ((measured_height > 0 && measured_height <= 4096) ? measured_height : cell_width);
        trace_fmt("aug:cell %d x %d measured=%d x %d forced=%d", cell_width, cell_height,
                  measured_width, measured_height, forced_cell);
        // 色块坐标从 (cell_left, cell_top) 开始，和原形状自己的坐标范围对齐。
        const auto shift_quads = [&](std::vector<MosaicQuad>& quads) {
            for (MosaicQuad& quad : quads) {
                quad.x0 += cell_left;
                quad.x1 += cell_left;
                quad.y0 += cell_top;
                quad.y1 += cell_top;
            }
        };
        const auto build_shape = [&](std::uint16_t target, std::vector<std::uint8_t>& body) {
            if (use_bitmap) {
                return gfx_make_bitmap_shape(target, cell_width, cell_height, bitmap_id,
                                             g_test_image.width, g_test_image.height, body);
            }
            if (image_mode == 3 && g_test_image.ok &&
                gfx_make_mosaic_shape(target, cell_width, cell_height, g_test_image, body)) {
                return true;
            }
            std::vector<std::vector<GfxPoint>> contours;
            gfx_test_letters(cell_width, contours);
            for (std::vector<GfxPoint>& contour : contours) {
                for (GfxPoint& point : contour) {
                    point.x += cell_left;
                    point.y += cell_top;
                }
            }
            return gfx_make_shape(target, contours, body);
        };

        // 色块模式：整张图变成“一张形状、多种填充”，再用只含一个子对象的精灵包起来
        // （单子对象精灵是实测能显示的；多子对象精灵实测画不出来）。
        std::vector<std::uint16_t> children;
        std::uint16_t mosaic_id = 0;
        std::vector<std::uint8_t> mosaic_body;
        if (image_mode == 3 && g_test_image.ok) {
            std::vector<MosaicQuad> quads;
            gfx_mosaic_rects(cell_width, cell_height, g_test_image, quads, uniform_box);
            if (!quads.empty()) {
                shift_quads(quads);
                const std::uint16_t qid = static_cast<std::uint16_t>(max_id + 1);
                if (gfx_make_quads_shape(qid, quads, mosaic_body)) {
                    max_id = qid;
                    mosaic_id = qid;
                    added.push_back(AddedTag{kTagDefineShape3, qid, mosaic_body});
                    trace_fmt("aug:quads %zu", quads.size());
                }
            }
            if (mosaic_id == 0) {
                trace_fmt("aug:quads_failed %d x %d", cell_width, cell_height);
            }
        } else if (image_mode == 4 || image_mode == 5) {
            std::vector<MosaicQuad> quads;
            if (image_mode == 4) {
                // 单个满格色块：验证“一张形状 + 一个子对象”的精灵能不能显示。
                quads.push_back(MosaicQuad{0, 0, cell_width, cell_height, {255, 0, 255, 255}});
            } else {
                // 四个象限四种颜色：验证多填充样式一张形状。
                const int half_w = cell_width / 2;
                const int half_h = cell_height / 2;
                quads.push_back(MosaicQuad{0, 0, half_w, half_h, {255, 0, 255, 255}});
                quads.push_back(MosaicQuad{half_w, 0, cell_width, half_h, {0, 255, 255, 255}});
                quads.push_back(MosaicQuad{0, half_h, half_w, cell_height, {255, 255, 0, 255}});
                quads.push_back(
                    MosaicQuad{half_w, half_h, cell_width, cell_height, {0, 0, 0, 255}});
            }
            const std::uint16_t qid = static_cast<std::uint16_t>(max_id + 1);
            shift_quads(quads);
            if (gfx_make_quads_shape(qid, quads, mosaic_body)) {
                max_id = qid;
                mosaic_id = qid;
                added.push_back(AddedTag{kTagDefineShape3, qid, mosaic_body});
                trace_fmt("aug:quads %zu mode=%d", quads.size(), image_mode);
            }
        }

        bool original_is_sprite = false;
        for (const GfxTag& tag : tags) {
            if (tag.code == kTagDefineSprite && tag.end >= tag.body + 2 &&
                gfx_u16(input, tag.body) == character) {
                original_is_sprite = true;
                break;
            }
        }

        std::vector<std::uint8_t> sprite_body;
        std::uint16_t single_shape = mosaic_id;
        if (single_shape == 0) {
            if (children.empty()) {
                const std::uint16_t shape = static_cast<std::uint16_t>(max_id + 1);
                max_id = shape;
                single_shape = shape;
                std::vector<std::uint8_t> shape_body;
                if (!build_shape(shape, shape_body)) {
                    out.error = use_bitmap ? "生成位图图标形状失败" : "生成 TEST 形状失败";
                    return false;
                }
                added.push_back(AddedTag{kTagDefineShape3, shape, std::move(shape_body)});
            }
        }
        if (mosaic_id != 0 || children.empty()) {
            // 原角色是精灵时，连它的放置矩阵一起复制：910 高的图在 1220 的格子里是靠
            // 矩阵平移居中的，自己新写一个 (0,0) 的放置会把图标顶到格子左上角。
            if (!(original_is_sprite &&
                  gfx_make_sprite_like(input, tags, wrapper, single_shape, sprite_body))) {
                gfx_make_wrapper_sprite(wrapper, single_shape, sprite_body);
            }
            trace_fmt("aug:sprite %u children=1 body=%zu like=%d", wrapper, sprite_body.size(),
                      original_is_sprite ? 1 : 0);
        } else {
            gfx_make_multi_sprite(wrapper, children, sprite_body);
            trace_fmt("aug:sprite %u children=%zu body=%zu", wrapper, children.size(),
                      sprite_body.size());
        }
        added.push_back(AddedTag{kTagDefineSprite, wrapper, std::move(sprite_body)});
        const std::string test_name =
            std::string(kTestClassPrefix) + name.substr(prefix_len);
        new_classes.emplace_back(wrapper, test_name);
        new_exports.emplace_back(wrapper, test_name);

        // 原版美术副本：优先照“游戏自己那份图标影片”克隆，这样启动器接管过的画面
        // 关掉测试也能回到真正的原版；没有这份数据时才退回克隆当前影片。
        {
            std::uint16_t orig_clone = 0;
            std::uint16_t art_source = 0;
            bool cloned = false;
            if (!art_bytes.empty() && icon_art_find(art_classes, name, art_source)) {
                cloned = clone_from(art_bytes, art_tags, art_source, orig_clone, 0);
                if (cloned) {
                    trace_fmt("aug:orig art %u -> %u", art_source, orig_clone);
                }
            }
            if (!cloned) {
                cloned = clone_from(input, tags, character, orig_clone, 0);
            }
            if (cloned) {
                const std::string orig_name =
                    std::string(kOrigClassPrefix) + name.substr(prefix_len);
                new_classes.emplace_back(orig_clone, orig_name);
                new_exports.emplace_back(orig_clone, orig_name);
            }
        }

        // inplace = true 时把原定义也换成 TEST：有些界面（设置页）在 VM 建好时就把
        // 原始类实例缓存住了，重定向改不到它们，只能改原字符自己的 shape。
        if (inplace) {
            for (const GfxTag& tag : tags) {
                if ((tag.code != kTagDefineShape3 && tag.code != kTagDefineSprite) ||
                    tag.end < tag.body + 2 || gfx_u16(input, tag.body) != character) {
                    continue;
                }
                ReplacedTag replacement;
                replacement.code = tag.code;
                replacement.id = character;
                if (tag.code == kTagDefineShape3) {
                    if (mosaic_id != 0) {
                        replacement.body = mosaic_body;  // 色块形状直接顶替原形状
                    } else if (!build_shape(character, replacement.body)) {
                        break;
                    }
                } else if (children.empty()) {
                    if (!(gfx_make_sprite_like(input, tags, character, single_shape,
                                               replacement.body))) {
                        gfx_make_wrapper_sprite(character, single_shape, replacement.body);
                    }
                } else {
                    gfx_make_multi_sprite(character, children, replacement.body);
                }
                replaced.push_back(std::move(replacement));
                break;
            }
        }
    }

    // 新定义必须放在第一帧之前：放在帧之后的符号在加载期不可见，
    // getDefinition 也就查不到我们的测试类（vodka 的 with_sprite_copies 同样这么做）。
    std::size_t insert_at = tags.size();
    for (std::size_t i = 0; i < tags.size(); ++i) {
        if (tags[i].code == kTagShowFrame) {
            insert_at = i;
            break;
        }
    }
    if (insert_at == tags.size()) {
        for (std::size_t i = 0; i < tags.size(); ++i) {
            if (tags[i].code == kTagEnd) {
                insert_at = i;
                break;
            }
        }
    }

    // 新字符定义要放在“第一个字符定义”之前：原地替换的图标形状在文件里可能很靠前，
    // 形状引用的位图必须更早定义，否则 Scaleform 流式解析会读到未定义的 id 而崩溃。
    // 但绝不能插到 FileAttributes(69) / Metadata(77) / SetBackgroundColor(9) 之前：
    // 这些必须留在影片开头，插到它们前面会让整部影片失效（实测整个界面只剩背景、字全没了）。
    std::size_t defs_at = tags.size();
    for (std::size_t i = 0; i < tags.size(); ++i) {
        if (tags[i].code == kTagDefineShape3 || tags[i].code == kTagDefineSprite) {
            defs_at = i;
            break;
        }
    }
    if (defs_at == tags.size()) {
        defs_at = insert_at;
    }

    std::size_t swap_hits = 0;
    std::size_t swap_bytes = 0;
    std::size_t dup_skips = 0;
    std::size_t swap_shape = 0;
    std::size_t swap_sprite = 0;
    std::size_t tag_shape = 0;
    std::size_t tag_sprite = 0;
    for (const GfxTag& t : tags) {
        if (t.code == kTagDefineShape3) {
            ++tag_shape;
        } else if (t.code == kTagDefineSprite) {
            ++tag_sprite;
        }
    }
    trace_fmt("aug:tagcount %zu shape3=%zu sprite=%zu", tags.size(), tag_shape, tag_sprite);
    for (std::size_t r = 0; r < replaced.size() && r < 3; ++r) {
        trace_fmt("aug:rep[%zu] code=%u id=%u body=%zu", r, replaced[r].code, replaced[r].id,
                  replaced[r].body.size());
    }
    for (std::size_t i = 0; i < tags.size(); ++i) {
        const GfxTag& tag = tags[i];
        if (i == defs_at) {
            for (const AddedTag& extra : added) {
                gfx_append_tag(rebuilt, extra.code, extra.body);
            }
            trace_fmt("aug:defs_at %zu/%zu first=%u", i, tags.size(), tag.code);
        }
        if (i == insert_at) {
            // 只给测试符号建一张新的导出表：原有表不动，避免破坏原影片。
            if (!new_exports.empty()) {
                if (new_exports.size() > 0xFFFFu) {
                    out.error = "ExportAssets 项数过多";
                    return false;
                }
                std::vector<std::uint8_t> table;
                gfx_put_u16(table, static_cast<std::uint16_t>(new_exports.size()));
                for (const auto& [id, name] : new_exports) {
                    gfx_put_u16(table, id);
                    table.insert(table.end(), name.begin(), name.end());
                    table.push_back(0);
                }
                trace_fmt("aug:export %zu", new_exports.size());
                gfx_append_tag(rebuilt, kTagExportAssets, table);
            }
            if (!new_classes.empty()) {
                vise_abc::Writer writer;
                bool defined = true;
                for (const auto& entry : new_classes) {
                    if (!writer.sprite_asset(entry.second)) {
                        defined = false;
                        break;
                    }
                }
                if (defined) {
                    std::vector<std::uint8_t> abc = writer.do_abc();
                    trace_stage("aug:abc");
                    gfx_append_tag(rebuilt, kTagDoAbc, abc);
                } else {
                    out.error = "生成 AS3 类定义失败";
                    return false;
                }
                if (new_classes.size() > 0xFFFFu) {
                    out.error = "SymbolClass 项数过多";
                    return false;
                }
                std::vector<std::uint8_t> table;
                gfx_put_u16(table, static_cast<std::uint16_t>(new_classes.size()));
                for (const auto& [id, name] : new_classes) {
                    gfx_put_u16(table, id);
                    table.insert(table.end(), name.begin(), name.end());
                    table.push_back(0);
                }
                gfx_append_tag(rebuilt, kTagSymbolClass, table);
            }
        }
        if (tag.code == kTagEnd) {
            rebuilt.insert(rebuilt.end(),
                           input.begin() + static_cast<std::ptrdiff_t>(tag.start), input.end());
            break;
        }
        bool swapped = false;
        if (tag.end >= tag.body + 2) {
            const std::uint16_t id = gfx_u16(input, tag.body);
            for (const ReplacedTag& replacement : replaced) {
                if (replacement.id == id && replacement.code == tag.code) {
                    gfx_append_tag(rebuilt, replacement.code, replacement.body);
                    swapped = true;
                    ++swap_hits;
                    if (tag.code == kTagDefineShape3) {
                        ++swap_shape;
                    } else {
                        ++swap_sprite;
                    }
                    swap_bytes += tag.end - tag.start;
                    break;
                }
            }
        }
        if (swapped) {
            continue;
        }
        bool duplicated = false;
        for (const AddedTag& extra : added) {
            if (tag.end >= tag.body + 2 && extra.id != 0 && gfx_u16(input, tag.body) == extra.id) {
                duplicated = true;
                ++dup_skips;
                break;
            }
        }
        if (duplicated) {
            continue;
        }
        rebuilt.insert(rebuilt.end(),
                       input.begin() + static_cast<std::ptrdiff_t>(tag.start),
                       input.begin() + static_cast<std::ptrdiff_t>(tag.end));
    }
    if (rebuilt.size() > 0xFFFFFFFFu) {
        out.error = "改写后的影片过大";
        return false;
    }
    {
        char marker[160]{};
        std::snprintf(marker, sizeof(marker),
                      "aug:rebuilt %zu swaps=%zu replaced_bytes=%zu added=%zu/%zu replaced=%zu/%zu dups=%zu", 
                      rebuilt.size(), swap_hits, swap_bytes, added.size(),
                      [&] { std::size_t n = 0; for (const AddedTag& a : added) n += a.body.size(); return n; }(),
                      replaced.size(),
                      [&] { std::size_t n = 0; for (const ReplacedTag& r : replaced) n += r.body.size(); return n; }(),
                      dup_skips);
        trace_fmt("aug:swapkinds shape3=%zu sprite=%zu", swap_shape, swap_sprite);
        trace_stage(marker);
    }
    const std::uint32_t length = static_cast<std::uint32_t>(rebuilt.size());
    rebuilt[4] = static_cast<std::uint8_t>(length & 0xFFu);
    rebuilt[5] = static_cast<std::uint8_t>((length >> 8) & 0xFFu);
    rebuilt[6] = static_cast<std::uint8_t>((length >> 16) & 0xFFu);
    rebuilt[7] = static_cast<std::uint8_t>((length >> 24) & 0xFFu);

    // 自检：改写后的影片必须还能解析，且新类名都在 SymbolClass 里。
    std::size_t check_first = 0;
    std::vector<GfxTag> check_tags;
    if (!gfx_split_movie(rebuilt, check_first, check_tags)) {
        out.error = "改写后的影片不可解析";
        return false;
    }
    std::size_t check_index = 0;
    std::vector<GfxClass> check_classes;
    if (!gfx_symbol_classes(rebuilt, check_tags, check_index, check_classes)) {
        out.error = "改写后的 SymbolClass 不可解析";
        return false;
    }
    for (const auto& [id, name] : new_classes) {
        bool present = false;
        for (const GfxClass& entry : check_classes) {
            if (entry.name == name) {
                present = true;
                break;
            }
        }
        if (!present) {
            out.error = "改写后的测试类名缺失";
            return false;
        }
    }
    out.class_names.clear();
    for (const auto& [id, name] : new_classes) {
        out.class_names.push_back(name);
    }
    out.replaced = replaced.size();
    {
        std::size_t added_bytes = 0;
        std::size_t replaced_bytes = 0;
        for (const AddedTag& extra : added) {
            added_bytes += extra.body.size() + 6;
        }
        for (const ReplacedTag& replacement : replaced) {
            replaced_bytes += replacement.body.size() + 6;
        }
        trace_fmt("aug:parts added=%zu/%zu replaced=%zu/%zu", added.size(), added_bytes,
                  replaced.size(), replaced_bytes);
    }
    out.added = added.size();
    out.bytes = std::move(rebuilt);
    out.inplace = inplace;
    out.ok = true;
    return true;
}

// 合成一部最小影片跑一遍改写器，确认编码器/解析器自洽（不需要游戏）。
bool gfx_self_test() {
    std::vector<std::uint8_t> movie;
    // GFX 头 = "GFX" + u32 长度 + 帧矩形（字节 8 的高 5 位是坐标位宽）+ 4 字节。
    // 这里位宽写 11，矩形占 7 字节，所以 tag 从 19 开始。
    std::uint8_t header[19] = {'G', 'F', 'X', 0, 0, 0, 0, 0, 11u << 3};
    movie.insert(movie.end(), header, header + sizeof(header));
    std::vector<std::vector<GfxPoint>> rect;
    gfx_add_rect(rect, 0, 0, 100, 100);
    std::vector<std::uint8_t> shape_body;
    if (!gfx_make_shape(10, rect, shape_body)) {
        return false;
    }
    gfx_append_tag(movie, kTagDefineShape3, shape_body);
    std::vector<std::uint8_t> sprite_body;
    gfx_make_wrapper_sprite(20, 10, sprite_body);
    gfx_append_tag(movie, kTagDefineSprite, sprite_body);
    std::vector<std::uint8_t> class_body;
    gfx_put_u16(class_body, 1);
    gfx_put_u16(class_body, 20);
    const char icon_name[] = "platform_xbsx.input_icons.Main_Button_4";
    class_body.insert(class_body.end(), icon_name, icon_name + sizeof(icon_name));
    gfx_append_tag(movie, kTagSymbolClass, class_body);
    gfx_append_tag(movie, kTagEnd, std::vector<std::uint8_t>{});
    const std::uint32_t length = static_cast<std::uint32_t>(movie.size());
    movie[4] = static_cast<std::uint8_t>(length & 0xFFu);
    movie[5] = static_cast<std::uint8_t>((length >> 8) & 0xFFu);
    movie[6] = static_cast<std::uint8_t>((length >> 16) & 0xFFu);
    movie[7] = static_cast<std::uint8_t>((length >> 24) & 0xFFu);
    IconTestMovie result;
    if (!gfx_augment_icon_movie(movie, result, false)) {
        log("图标测试: 改写器自检失败 —— %s", result.error.c_str());
        return false;
    }
    // 位图模式下，改写后的影片里必须真的带上一张位图定义；色块拼图模式只用纯色形状，不查位图。
    if (g_test_image.ok && g_test_image_mode.load(std::memory_order_relaxed) <= 2) {
        std::size_t check_first = 0;
        std::vector<GfxTag> check_tags;
        if (!gfx_split_movie(result.bytes, check_first, check_tags)) {
            log("图标测试: 改写器自检失败 —— 改写后的影片不可解析");
            return false;
        }
        bool has_bitmap = false;
        for (const GfxTag& tag : check_tags) {
            if (tag.code == kTagDefineBitsLossless2) {
                has_bitmap = true;
                break;
            }
        }
        if (!has_bitmap) {
            log("图标测试: 改写器自检失败 —— 改写后的影片里没有位图定义");
            return false;
        }
    }
    log("图标测试: 改写器自检通过（合成影片 %zu -> %zu 字节，测试类 %zu 个，图片 %s %dx%d）",
        movie.size(), result.bytes.size(), result.class_names.size(), g_test_image.ok ? "有" : "无",
        g_test_image.width, g_test_image.height);
    return true;
}

}  // namespace

// 定义在文件末尾的入口区；tick 里“还没加载成功”时会每秒重试候选文件名。
void load_keymap_file();

// 影片改写相关的状态必须放在匿名 namespace 之外也能用（下面的钩子会用）。
namespace {

std::atomic<bool> g_test_enabled{false};
std::atomic<bool> g_test_ready{false};
// 1 = 状态行附带潜行两个原生的原始返回值，用来确认潜行判定（排查完置 0）。
std::atomic<bool> g_state_debug{true};
// 崩溃追踪只在这个开关打开时写文件：debug=1 或【图标替换测试】打开时写。
std::atomic<bool> g_trace_enabled{false};
std::atomic<std::int64_t> g_test_served{0};
std::atomic<std::int64_t> g_test_redirect_hits{0};
std::atomic<std::int64_t> g_test_redirect_misses{0};
std::atomic<std::int64_t> g_getdef_calls{0};
std::atomic<int> g_getdef_name_count{0};
char g_getdef_names[3][96]{};
// 同一个类名在不同 VM/域上时好时坏：按 vm 记命中/未命中，判断是不是“老 VM 里没有我们的类”。
struct VmLookupStat {
    void* vm = nullptr;
    std::uint64_t hits = 0;
    std::uint64_t misses = 0;
};
VmLookupStat g_vm_stats[8]{};
std::atomic<int> g_vm_stat_count{0};
std::mutex g_vm_stat_mutex;
void note_vm_lookup(void* vm, bool hit) {
    if (vm == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> guard(g_vm_stat_mutex);
    const int used = g_vm_stat_count.load(std::memory_order_relaxed);
    for (int i = 0; i < used; ++i) {
        if (g_vm_stats[i].vm == vm) {
            if (hit) {
                ++g_vm_stats[i].hits;
            } else {
                ++g_vm_stats[i].misses;
            }
            return;
        }
    }
    if (used >= static_cast<int>(std::size(g_vm_stats))) {
        return;
    }
    g_vm_stats[used].vm = vm;
    if (hit) {
        ++g_vm_stats[used].hits;
    } else {
        ++g_vm_stats[used].misses;
    }
    g_vm_stat_count.store(used + 1, std::memory_order_relaxed);
}
std::recursive_mutex g_test_mutex;
std::vector<std::unique_ptr<IconTestMovie>> g_test_movies;
// 原始影片字节：kind 3 的答案地址指向的不是 GFX，之后想按当前开关重建另一种变体
// （原地替换 / 纯追加）只能从这里取。每个来源只保存一份。
struct OriginalMovie {
    std::uintptr_t source = 0;
    std::size_t source_len = 0;
    std::vector<std::uint8_t> bytes;
};
std::vector<std::unique_ptr<OriginalMovie>> g_original_movies;
// 最近一次交接（kind 0）看到的图标影片来源：kind 3 按名加载时按这个来源挑变体。
std::uintptr_t g_icon_movie_source = 0;
std::size_t g_icon_movie_source_len = 0;
// kind 0（存储把影片交接进内存）时缓存下来的图标影片改写结果；kind 3 按名加载时直接取用。
IconTestMovie* g_cached_icon_movie = nullptr;
bool g_test_failure_logged = false;
// 影片名 → 失败缓存：字体/贴图这类影片没必要每次加载都重试改写。
std::vector<std::string> g_test_failed_names;
// 见过的影片名。detour 在游戏线程，不能在那里打日志（和 tick 线程抢日志会崩），
// 所以只记下来，由 tick 线程负责输出。
struct MovieNameSeen {
    std::uint32_t kind = 0;
    char name[96]{};
};
MovieNameSeen g_movie_names_seen[32]{};
std::atomic<int> g_movie_name_count{0};
std::atomic<int> g_movie_name_reported{0};

bool test_name_failed(const char* name) {
    if (name == nullptr || name[0] == '\0') {
        return false;
    }
    std::lock_guard<std::recursive_mutex> lock(g_test_mutex);
    for (const auto& entry : g_test_failed_names) {
        if (entry == name) {
            return true;
        }
    }
    return false;
}

void mark_test_name_failed(const char* name) {
    if (name == nullptr || name[0] == '\0') {
        return;
    }
    std::lock_guard<std::recursive_mutex> lock(g_test_mutex);
    for (const auto& entry : g_test_failed_names) {
        if (entry == name) {
            return;
        }
    }
    if (g_test_failed_names.size() < 24) {
        g_test_failed_names.emplace_back(name);
    }
}

// 游戏线程只记录，不打日志（日志由 tick 线程统一输出）。
void note_movie_name(const char* name, std::uint32_t kind) {
    if (name == nullptr || name[0] == '\0') {
        return;
    }
    const int count = g_movie_name_count.load(std::memory_order_acquire);
    for (int i = 0; i < count; ++i) {
        if (std::strcmp(g_movie_names_seen[i].name, name) == 0) {
            return;
        }
    }
    if (count >= 32) {
        return;
    }
    MovieNameSeen& entry = g_movie_names_seen[count];
    entry.kind = kind;
    std::snprintf(entry.name, sizeof(entry.name), "%s", name);
    g_movie_name_count.store(count + 1, std::memory_order_release);
}

// tick 线程：把新见到的影片名打出来。
void flush_movie_names() {
    const int count = g_movie_name_count.load(std::memory_order_acquire);
    int reported = g_movie_name_reported.load(std::memory_order_relaxed);
    while (reported < count) {
        log("图标: 新影片请求 kind=%u name=%s", g_movie_names_seen[reported].kind,
            g_movie_names_seen[reported].name);
        ++reported;
    }
    g_movie_name_reported.store(reported, std::memory_order_release);
}

using StringAssignFn = void (*)(void* out, const char* text);

// 从 UiString 指针里读文本（文本在块 +12，指针低 2 位是标志）。
bool read_ui_text(std::uintptr_t word, char* out, std::size_t capacity) {
    const std::uintptr_t block = word & ~static_cast<std::uintptr_t>(3);
    if (block == 0 || capacity < 16) {
        return false;
    }
    char buffer[128]{};
    if (!read_guarded(reinterpret_cast<const void*>(block + 12), buffer, sizeof(buffer) - 1)) {
        if (!read_guarded(reinterpret_cast<const void*>(block + 12), buffer, 24)) {
            return false;
        }
    }
    buffer[sizeof(buffer) - 1] = '\0';
    std::size_t length = 0;
    while (length + 1 < sizeof(buffer) && buffer[length] != '\0') {
        ++length;
    }
    if (length >= capacity) {
        length = capacity - 1;
    }
    std::memcpy(out, buffer, length);
    out[length] = '\0';
    return length > 0;
}

bool read_answer_text(void* out, char* text, std::size_t capacity) {
    if (out == nullptr || capacity < 32) {
        return false;
    }
    std::uintptr_t word = 0;
    if (!read_guarded(out, &word, sizeof(word))) {
        return false;
    }
    return read_ui_text(word, text, capacity);
}

// 解析 `memory:$<地址,16位hex>,<长度>,<尾串>`。尾串原样保留：本作的原始答案是
// `memory:$A,28148,0:str:00046(1063841)`，启动器写成 `…,0:darner:<name>`，两者
// 逗号数量不同，所以这里只要求前两段，剩下的整段都当尾串。
bool parse_memory_answer(const char* text, std::uintptr_t& address, std::size_t& length,
                         char* tail_text, std::size_t tail_capacity) {
    if (text == nullptr || std::strncmp(text, "memory:$", 8) != 0) {
        return false;
    }
    const char* at = text + 8;
    char* end = nullptr;
    const unsigned long long parsed = std::strtoull(at, &end, 16);
    if (end == nullptr || end == at || *end != ',') {
        return false;
    }
    at = end + 1;
    end = nullptr;
    const unsigned long long parsed_length = std::strtoull(at, &end, 10);
    if (end == nullptr || end == at || *end != ',') {
        return false;
    }
    address = static_cast<std::uintptr_t>(parsed);
    length = static_cast<std::size_t>(parsed_length);
    std::size_t used = 0;
    for (const char* c = end + 1; *c != '\0' && used + 1 < tail_capacity; ++c) {
        tail_text[used++] = *c;
    }
    tail_text[used] = '\0';
    return address != 0 && length > 0;
}

// kind 0 交回的是“游戏刚读进内存的那份影片”。看到带图标类的 GFX 就留一份：启动器接管
// 之后画面上用的是启动器美术，想还原游戏原版只能靠这份。
void capture_icon_answer(void* out) {
    char text[256]{};
    if (!read_answer_text(out, text, sizeof(text))) {
        return;
    }
    std::uintptr_t address = 0;
    std::size_t length = 0;
    char tail[48]{};
    if (!parse_memory_answer(text, address, length, tail, sizeof(tail))) {
        return;
    }
    // 启动器交回的影片尾串是 `0:darner:<名字>`；游戏自己读的那份是 `0:str:...`。
    // 只留后者，免得把启动器美术当成原版。
    if (std::strstr(tail, "darner") != nullptr) {
        return;
    }
    if (length < kIconArtMinBytes || length > kIconArtMaxBytes) {
        return;
    }
    {
        std::lock_guard<std::mutex> guard(g_icon_art_mutex);
        if (!g_icon_art.empty()) {
            return;
        }
    }
    std::vector<std::uint8_t> bytes(length);
    if (!read_guarded(reinterpret_cast<const void*>(address), bytes.data(), bytes.size())) {
        trace_fmt("aug:art read_failed %zu", length);
        return;
    }
    std::size_t icons = 0;
    if (!icon_art_is_movie(bytes, icons, nullptr, nullptr)) {
        trace_fmt("aug:art not_movie %zu tail=%s", length, tail);
        return;
    }
    capture_icon_art(bytes, "kind0");
}

// 把影片字节写到插件旁边，方便离线比对（只在【图标替换测试】打开、第一次改写时写）。
void dump_movie_file(const wchar_t* file_name, const void* data, std::size_t size) {
    if (g_self_module == nullptr || data == nullptr || size == 0) {
        return;
    }
    wchar_t buffer[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(g_self_module, buffer, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        return;
    }
    std::wstring path(buffer, length);
    const auto slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) {
        return;
    }
    path = path.substr(0, slash + 1) + file_name;
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }
    DWORD written = 0;
    WriteFile(file, data, static_cast<DWORD>(size), &written, nullptr);
    CloseHandle(file);
}

// 崩溃定位用：直接追加写文件，不经过宿主日志（宿主日志有缓冲，崩在缓冲未刷时会丢行）。
void trace_stage(const char* stage) {
    if (!g_trace_enabled.load(std::memory_order_relaxed)) {
        return;
    }
    if (g_self_module == nullptr || stage == nullptr) {
        return;
    }
    wchar_t buffer[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(g_self_module, buffer, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        return;
    }
    std::wstring path(buffer, length);
    const auto slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) {
        return;
    }
    path = path.substr(0, slash + 1) + L"advance_control-trace.txt";
    HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }
    DWORD written = 0;
    WriteFile(file, stage, static_cast<DWORD>(std::strlen(stage)), &written, nullptr);
    WriteFile(file, "\r\n", 2, &written, nullptr);
    CloseHandle(file);
}

// 带格式的 trace：getDefinition 的查询名要靠它落到 trace 文件里，
// 宿主日志被缓冲丢掉时也能看到游戏到底查了哪些类名。
void trace_fmt(const char* format, ...) {
    char buffer[320]{};
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    trace_stage(buffer);
}

// 把 getDefinition 返回的 Value 前 32 字节打成 4 个 qword，用于比较
// “命中/未命中”时结构体到底长什么样（不同 Scaleform 版本字段偏移可能不同）。
void trace_value(const char* tag, int index, const void* out) {
    std::uint64_t words[4]{};
    if (!read_guarded(out, words, sizeof(words))) {
        trace_fmt("getdef[%d] %s <unreadable>", index, tag);
        return;
    }
    trace_fmt("getdef[%d] %s %016llX %016llX %016llX %016llX", index, tag,
              static_cast<unsigned long long>(words[0]),
              static_cast<unsigned long long>(words[1]),
              static_cast<unsigned long long>(words[2]),
              static_cast<unsigned long long>(words[3]));
}

// 每次加载都从空文件开始，免得上一轮的行混进来。
void reset_trace_file() {
    if (g_self_module == nullptr) {
        return;
    }
    wchar_t buffer[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(g_self_module, buffer, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        return;
    }
    std::wstring path(buffer, length);
    const auto slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) {
        return;
    }
    path = path.substr(0, slash + 1) + L"advance_control-trace.txt";
    DeleteFileW(path.c_str());
}

// 改写器在游戏线程里跑，输入是游戏内存里的影片字节；用 SEH 兜住访问违例，
// 宁可这次不替换，也不要把整个游戏带走。
volatile unsigned long g_augment_fault_code = 0;
volatile void* g_augment_fault_address = nullptr;

int augment_fault_filter(EXCEPTION_POINTERS* info) {
    if (info != nullptr && info->ExceptionRecord != nullptr) {
        g_augment_fault_code = info->ExceptionRecord->ExceptionCode;
        g_augment_fault_address = info->ExceptionRecord->ExceptionAddress;
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

struct AugmentCall {
    std::vector<std::uint8_t>* input = nullptr;
    IconTestMovie* out = nullptr;
    bool inplace = false;
};

bool augment_thunk(void* raw) {
    auto* call = static_cast<AugmentCall*>(raw);
    return gfx_augment_icon_movie(std::move(*call->input), *call->out, call->inplace);
}

__declspec(noinline) bool augment_guarded(AugmentCall* call) {
    __try {
        return augment_thunk(call);
    } __except (augment_fault_filter(GetExceptionInformation())) {
        return false;
    }
}

// 以下辅助函数都要求调用者持有 g_test_mutex（g_test_mutex 是递归锁，嵌套调用没问题）。
const std::vector<std::uint8_t>* find_original_locked(std::uintptr_t source, std::size_t len) {
    for (const auto& entry : g_original_movies) {
        if (entry->source == source && entry->source_len == len) {
            return &entry->bytes;
        }
    }
    return nullptr;
}

void store_original_locked(std::uintptr_t source, std::size_t len,
                           const std::vector<std::uint8_t>& bytes) {
    if (find_original_locked(source, len) != nullptr) {
        return;
    }
    auto entry = std::make_unique<OriginalMovie>();
    entry->source = source;
    entry->source_len = len;
    entry->bytes = bytes;
    g_original_movies.push_back(std::move(entry));
}

IconTestMovie* find_movie_locked(std::uintptr_t source, std::size_t len, bool inplace) {
    for (auto& entry : g_test_movies) {
        if (entry->source == source && entry->source_len == len && entry->ok &&
            entry->inplace == inplace) {
            return entry.get();
        }
    }
    return nullptr;
}

// 改写出一种变体并缓存。data 会被 augment_thunk 移动掉，所以调用前必须先存原始字节。
IconTestMovie* build_movie_locked(std::vector<std::uint8_t> data, std::uintptr_t source,
                                  std::size_t len, bool inplace, const char* movie_name) {
    auto fresh = std::make_unique<IconTestMovie>();
    fresh->source = source;
    fresh->source_len = len;
    trace_stage("serve:alloc_ok");
    AugmentCall call{&data, fresh.get(), inplace};
    g_augment_fault_code = 0;
    g_augment_fault_address = nullptr;
    const bool augmented = augment_guarded(&call);
    if (!augmented && g_augment_fault_code != 0) {
        const auto fault =
            reinterpret_cast<std::uintptr_t>(const_cast<void*>(g_augment_fault_address));
        const auto self = reinterpret_cast<std::uintptr_t>(g_self_module);
        char marker[160]{};
        std::snprintf(marker, sizeof(marker), "serve:augment_fault code=0x%08lX rva=0x%llX",
                      g_augment_fault_code, static_cast<unsigned long long>(fault - self));
        trace_stage(marker);
        if (!g_test_failure_logged) {
            g_test_failure_logged = true;
            log("图标测试: 改写影片时发生异常 0x%08lX（模块 +0x%llX），已跳过替换",
                g_augment_fault_code, static_cast<unsigned long long>(fault - self));
        }
        return nullptr;
    }
    if (!augmented) {
        trace_stage("serve:augment_false");
        if (!g_test_failure_logged) {
            g_test_failure_logged = true;
            log("图标测试: 改写影片失败（%s）—— %s（继续使用原影片）",
                movie_name != nullptr ? movie_name : "?", fresh->error.c_str());
        }
        trace_stage("serve:fail_augment");
        return nullptr;
    }
    {
        char marker[128]{};
        std::snprintf(marker, sizeof(marker), "serve:augment_ok %zu -> %zu%s", len,
                      fresh->bytes.size(), inplace ? " inplace" : "");
        trace_stage(marker);
    }
    log("图标测试: 已改写图标影片 %zu -> %zu 字节，测试类 %zu 个，原地替换 %zu 个，新增 %zu 个%s",
        len, fresh->bytes.size(), fresh->class_names.size(), fresh->replaced, fresh->added,
        inplace ? "（原地替换，缓存的界面也会变）" : "");
    {
        static bool dumped_original = false;
        if (!dumped_original) {
            dumped_original = true;
            const std::vector<std::uint8_t>* original = find_original_locked(source, len);
            if (original != nullptr) {
                dump_movie_file(L"advance_control-input_icons.gfx", original->data(),
                                original->size());
            }
        }
        // 两个变体各存一份，方便离线对比“原地替换 / 纯追加”的差别。
        dump_movie_file(inplace ? L"advance_control-input_icons-inplace.gfx"
                                : L"advance_control-input_icons-test.gfx",
                        fresh->bytes.data(), fresh->bytes.size());
    }
    g_test_movies.push_back(std::move(fresh));
    IconTestMovie* movie = g_test_movies.back().get();
    g_cached_icon_movie = movie;
    return movie;
}

// 影片请求如果命中图标影片，就把答案换成改写后的副本。
// 副本有两种变体：纯追加（原版类不动，只加测试类）和原地替换（原图标字符本身换成
// 测试图片）。测试关着时用纯追加，视觉仍是原版 / 启动器的图标，但测试类已经在影片里，
// 之后打开测试时已经加载过的影片也能靠 getDefinition 重定向换图标；测试打开时用原地
// 替换，连设置页这类缓存了原始类实例的界面也会变。
void assign_movie_answer(void* out, const std::vector<std::uint8_t>& bytes,
                         const char* movie_name, const char* stage);

void serve_test_movie(void* out, const char* movie_name) {
    // kind 0（movie_name 为空）也必须处理：影片本体只在交接那一刻可读，
    // kind 3 的答案地址指向的不是 GFX 字节；错过交接就没有机会再拿到影片了。
    trace_stage("serve:enter");
    if (!g_test_ready.load(std::memory_order_relaxed) || g_icon_base == nullptr || out == nullptr) {
        trace_stage("serve:not_ready");
        return;
    }
    if (test_name_failed(movie_name)) {
        trace_stage("serve:name_failed");
        return;
    }
    // movie_name 为空表示 kind 0（存储把影片交接进内存）：这时还不知道名字，
    // 只按内容判断（能解析出图标类就缓存改写结果）。
    if (movie_name != nullptr && std::strstr(movie_name, "input_icons") == nullptr) {
        return;
    }
    trace_stage("serve:icon_enter");
    char answer[192]{};
    if (!read_answer_text(out, answer, sizeof(answer))) {
        static bool answer_logged = false;
        if (!answer_logged) {
            answer_logged = true;
            log("图标测试: 读不到影片答案文本（out=%p）", out);
        }
        return;
    }
    {
        static bool sample_logged = false;
        if (!sample_logged) {
            sample_logged = true;
            log("图标测试: 影片答案示例：%.80s", answer);
        }
    }
    trace_stage("serve:answer_ok");
    std::uintptr_t source = 0;
    std::size_t source_len = 0;
    char tail_text[48]{};
    if (!parse_memory_answer(answer, source, source_len, tail_text, sizeof(tail_text))) {
        static bool format_logged = false;
        if (!format_logged) {
            format_logged = true;
            log("图标测试: 影片答案不是 memory:$ 格式：%.120s", answer);
        }
        trace_stage("serve:fail_parse");
        return;
    }
    {
        char marker[160]{};
        std::snprintf(marker, sizeof(marker), "serve:parsed addr=0x%llX len=%zu out=%p",
                      static_cast<unsigned long long>(source), source_len, out);
        trace_stage(marker);
    }
    if (source_len < 16 || source_len > kMaxMovieBytes) {
        static bool length_logged = false;
        if (!length_logged) {
            length_logged = true;
            log("图标测试: 影片长度异常 %zu 字节（地址 0x%llX）", source_len,
                static_cast<unsigned long long>(source));
        }
        return;
    }
    // 只接受真正的 GFX 影片：magic "GFX" + 偏移 4 的 u32 长度等于 source_len。
    // 实测 kind 3 的答案地址经常指向 RBF0 布局或 zlib 缓冲，必须按内容过滤。
    {
        std::uint8_t head[8]{};
        if (!read_guarded(reinterpret_cast<const void*>(source), head, sizeof(head)) ||
            head[0] != 'G' || head[1] != 'F' || head[2] != 'X') {
            trace_stage("serve:not_gfx");
            static bool not_gfx_logged = false;
            if (!not_gfx_logged) {
                not_gfx_logged = true;
                log("图标测试: 影片答案指向的不是 GFX 影片（地址 0x%llX，%zu 字节），已跳过",
                    static_cast<unsigned long long>(source), source_len);
            }
            return;
        }
        const std::uint32_t declared = static_cast<std::uint32_t>(head[4]) |
                                       (static_cast<std::uint32_t>(head[5]) << 8) |
                                       (static_cast<std::uint32_t>(head[6]) << 16) |
                                       (static_cast<std::uint32_t>(head[7]) << 24);
        if (declared != source_len) {
            trace_stage("serve:not_gfx");
            return;
        }
    }
    // 开关打开时交回“原地替换”变体：设置页这类缓存了原始类实例的界面只有改原字符
    // 本身才会变；开关关闭时交回纯追加变体，重载界面的提示才会回原版（已加载的界面
    // 要等重载）。纯追加变体实机加载会崩（0.10.8 实测），所以不能作为默认。
    const bool inplace =
        g_test_inplace.load(std::memory_order_relaxed) ||
        (g_test_enabled.load(std::memory_order_relaxed) &&
         !g_icon_keep_original.load(std::memory_order_relaxed));
    IconTestMovie* movie = nullptr;
    {
        std::lock_guard<std::recursive_mutex> lock(g_test_mutex);
        movie = find_movie_locked(source, source_len, inplace);
        if (movie == nullptr) {
            std::vector<std::uint8_t> data;
            const std::vector<std::uint8_t>* original = find_original_locked(source, source_len);
            if (original != nullptr) {
                data = *original;
            } else {
                data.resize(source_len);
                if (!read_guarded(reinterpret_cast<const void*>(source), data.data(),
                                  data.size())) {
                    static bool read_logged = false;
                    if (!read_logged) {
                        read_logged = true;
                        log("图标测试: 读不到影片字节（地址 0x%llX，%zu 字节）",
                            static_cast<unsigned long long>(source), source_len);
                    }
                    trace_stage("serve:fail_read");
                    return;
                }
                trace_stage("serve:bytes_ok");
                {
                    static bool raw_dumped = false;
                    if (!raw_dumped) {
                        raw_dumped = true;
                        dump_movie_file(L"advance_control-input_icons_raw.gfx", data.data(),
                                        data.size());
                    }
                }
                store_original_locked(source, source_len, data);
            }
            movie = build_movie_locked(std::move(data), source, source_len, inplace, movie_name);
            if (movie == nullptr) {
                mark_test_name_failed(movie_name);
                return;
            }
        }
    }
    if (movie_name == nullptr) {
        // kind 0 交接：只缓存改写结果，不改答案。实测这个版本的游戏之后确实会发
        // kind 3 的 input_icons.gfx 请求（由 serve_cached_movie 交回副本）；直接把
        // kind 0 的答案换掉会让图标渲染成空白（存储仍然用自己那块缓冲加载）。
        // 屏蔽打开时这份就是游戏原版影片，记下来给 kind 3 当“原版”交回。
        if (g_icon_block.load(std::memory_order_relaxed) && g_icon_movie_source == 0 &&
            movie->ok) {
            g_icon_movie_source = source;
            g_icon_movie_source_len = source_len;
        }
        trace_stage(movie->ok ? "serve:handover_cached" : "serve:handover_noicon");
        return;
    }
    char buffer[200]{};
    std::snprintf(buffer, sizeof(buffer), "memory:$%016llX,%zu,%s",
                  static_cast<unsigned long long>(
                      reinterpret_cast<std::uintptr_t>(movie->bytes.data())),
                  movie->bytes.size(), tail_text[0] != '\0' ? tail_text : "0:vise");
    const std::string text = buffer;
    const auto assign = reinterpret_cast<StringAssignFn>(g_icon_base + kStringAssignRva);
    char* kept = new char[text.size() + 1];
    std::memcpy(kept, text.c_str(), text.size() + 1);
    trace_stage("serve:assign");
    assign(out, kept);
    trace_stage("serve:assigned");
    g_test_served.fetch_add(1, std::memory_order_relaxed);
}

// kind 3：影片按名字加载另一个影片。如果 kind 0 交接时已经缓存了改写结果，直接把它
// 交回去（地址是常驻堆内存，长度是改写后的长度，tag 用 darner —— 用存储自己的 tag 会黑屏）。
// bytes 必须指向常驻内存（IconTestMovie::bytes）：加载器拿到答案字符串后还要去读那块
// 字节，指针一旦随着局部 vector 析构，读到的就是已释放的堆内存（实测会闪退）。
void assign_movie_answer(void* out, const std::vector<std::uint8_t>* bytes,
                         const char* movie_name, const char* stage) {
    if (bytes == nullptr || bytes->empty()) {
        return;
    }
    char buffer[320]{};
    std::snprintf(buffer, sizeof(buffer), "memory:$%016llX,%zu,0:darner:%s",
                  static_cast<unsigned long long>(
                      reinterpret_cast<std::uintptr_t>(bytes->data())),
                  bytes->size(),
                  movie_name != nullptr && movie_name[0] != '\0' ? movie_name : "input_icons.gfx");
    const auto assign = reinterpret_cast<StringAssignFn>(g_icon_base + kStringAssignRva);
    char* kept = new char[std::strlen(buffer) + 1];
    std::memcpy(kept, buffer, std::strlen(buffer) + 1);
    trace_stage(stage);
    assign(out, kept);
    trace_stage("serve:assigned");
    g_test_served.fetch_add(1, std::memory_order_relaxed);
}

// 按名加载（kind 3）：按开关挑变体交回去。开关打开 → 原地替换变体（连缓存了原始类
// 实例的界面也会变 TEST）；开关关闭 → 纯追加变体（视觉回到原版，已加载的界面要等
// 重载）。变体没建过就从 kind 0 存下的原始字节现建一份。
void serve_cached_movie(void* out, const char* movie_name) {
    if (!g_test_ready.load(std::memory_order_relaxed) || g_icon_base == nullptr ||
        out == nullptr) {
        return;
    }
    trace_stage("serve:cached_enter");
    const bool inplace =
        g_test_inplace.load(std::memory_order_relaxed) ||
        (g_test_enabled.load(std::memory_order_relaxed) &&
         !g_icon_keep_original.load(std::memory_order_relaxed));
    // 只拿指针：IconTestMovie 由 g_test_movies 里的 unique_ptr 常驻持有，字节在那之后
    // 不再改动，把副本留在局部 vector 里会让加载器读到已释放的内存。
    const std::vector<std::uint8_t>* bytes = nullptr;
    {
        std::lock_guard<std::recursive_mutex> lock(g_test_mutex);
        IconTestMovie* movie = nullptr;
        if (g_icon_movie_source != 0) {
            movie = find_movie_locked(g_icon_movie_source, g_icon_movie_source_len, inplace);
            if (movie == nullptr) {
                const std::vector<std::uint8_t>* original =
                    find_original_locked(g_icon_movie_source, g_icon_movie_source_len);
                if (original != nullptr) {
                    movie = build_movie_locked(*original, g_icon_movie_source,
                                               g_icon_movie_source_len, inplace, movie_name);
                }
            }
        }
        if (movie != nullptr) {
            bytes = &movie->bytes;
        }
    }
    if (bytes == nullptr) {
        return;
    }
    assign_movie_answer(out, bytes, movie_name, "serve:cached_assign");
}

// 说明：关掉开关时交回的是“纯追加变体”——原版类原样保留，视觉上就是原版；
// 打开开关时交回“原地替换变体”，缓存了原始类实例的界面（设置页）也会变 TEST。
// 已经画到屏幕上的提示要等界面重新加载影片才会更新。

// ---------------------------------------------------------------------------
// ApplicationDomain.getDefinition 钩子：按开关把图标类重定向到测试类。
// ---------------------------------------------------------------------------

using GetDefinitionFn = void (*)(void* vm, void* domain, void* out, const char* name,
                                 std::uint32_t len);

GetDefinitionFn g_prev_get_definition = nullptr;
void* g_get_definition_target = nullptr;
std::uint8_t g_getdef_chain_saved[5]{};
bool g_getdef_chained = false;
void* g_getdef_relay = nullptr;

// 5 字节 E9 跳转只能覆盖 ±2 GB；插件模块往往离游戏镜像很远。在目标附近找一页
// 空闲地址写中转代码（mov rax, detour; jmp rax），入口只需要跳到这页中转。
void* allocate_relay_near(const void* target) {
    const auto base = reinterpret_cast<std::uintptr_t>(target);
    for (std::uintptr_t delta = 0x10000u; delta < 0x40000000u; delta += 0x10000u) {
        const std::uintptr_t candidates[2] = {base - delta, base + delta};
        for (const std::uintptr_t candidate : candidates) {
            if (candidate < 0x10000u) {
                continue;
            }
            void* page = VirtualAlloc(reinterpret_cast<void*>(candidate), 0x1000,
                                      MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
            if (page != nullptr) {
                return page;
            }
        }
    }
    return nullptr;
}
bool g_get_definition_active = false;

bool value_is_class(void* out) {
    if (out == nullptr) {
        return false;
    }
    std::uint32_t kind = 0;
    if (!read_guarded(out, &kind, sizeof(kind))) {
        return false;
    }
    if ((kind & 0x1Fu) != 0xCu) {
        return false;
    }
    std::uintptr_t object = 0;
    if (!read_guarded(static_cast<std::uint8_t*>(out) + 16, &object, sizeof(object))) {
        return false;
    }
    return object != 0;
}

std::string alt_class_name(const char* name, std::uint32_t len, const char* prefix) {
    const std::size_t base = sizeof(kIconClassPrefix) - 1;
    if (len <= base || std::memcmp(name, kIconClassPrefix, base) != 0) {
        return {};
    }
    for (std::uint32_t i = static_cast<std::uint32_t>(base); i < len; ++i) {
        if (name[i] < '0' || name[i] > '9') {
            return {};
        }
    }
    std::string alternate = prefix;
    alternate.append(name + base, len - base);
    return alternate;
}

void detour_get_definition(void* vm, void* domain, void* out, const char* name, std::uint32_t len) {
    if (g_prev_get_definition == nullptr) {
        return;
    }
    g_getdef_calls.fetch_add(1, std::memory_order_relaxed);
    int trace_index = -1;
    if (name != nullptr) {
        const int index = g_getdef_name_count.load(std::memory_order_relaxed);
        if (index < 3) {
            int expected = index;
            if (g_getdef_name_count.compare_exchange_strong(
                    expected, index + 1, std::memory_order_acq_rel, std::memory_order_relaxed)) {
                const std::uint32_t copy = len < sizeof(g_getdef_names[0]) - 1
                                               ? len
                                               : static_cast<std::uint32_t>(
                                                     sizeof(g_getdef_names[0]) - 1);
                std::memcpy(g_getdef_names[index], name, copy);
                g_getdef_names[index][copy] = '\0';
            }
        }
        if (g_icon_block.load(std::memory_order_relaxed)) {
            static std::atomic<int> traced{0};
            const int next = traced.fetch_add(1, std::memory_order_relaxed);
            if (next < 40) {
                char text[96]{};
                const std::uint32_t copy = len < sizeof(text) - 1
                                               ? len
                                               : static_cast<std::uint32_t>(sizeof(text) - 1);
                std::memcpy(text, name, copy);
                trace_index = next;
                trace_fmt("getdef[%d] %s", next, text);
                // 同一个类名有时命中、有时落空，先看查询落在哪个 VM / 域上。
                trace_fmt("getdef[%d] vm %p domain %p", next, vm, domain);
                // 记下是谁在查类名：这决定了“已加载的提示”能不能被我们主动重建。
                void* frames[12]{};
                const USHORT depth = RtlCaptureStackBackTrace(
                    0, static_cast<DWORD>(std::size(frames)), frames, nullptr);
                for (USHORT i = 0; i < depth; ++i) {
                    const auto address = reinterpret_cast<std::uintptr_t>(frames[i]);
                    if (g_icon_base != nullptr &&
                        address >= reinterpret_cast<std::uintptr_t>(g_icon_base)) {
                        trace_fmt("getdef[%d] stack[%u] game+0x%llX", next,
                                  static_cast<unsigned>(i),
                                  static_cast<unsigned long long>(
                                      address - reinterpret_cast<std::uintptr_t>(g_icon_base)));
                    } else {
                        trace_fmt("getdef[%d] stack[%u] %p", next,
                                  static_cast<unsigned>(i), frames[i]);
                    }
                }
            }
        }
    }
    // 只有屏蔽打开时才重定向：屏蔽关着 = 启动器接管，界面从头到脚都该是启动器美术。
    // （之前“屏蔽关也重定向到 vise_orig”会让两个开关都关时也显示成原版图标。）
    if (g_icon_block.load(std::memory_order_relaxed) && out != nullptr && name != nullptr &&
        len > 0 && len <= 96) {
        const char* prefix = g_test_enabled.load(std::memory_order_relaxed) ? kTestClassPrefix
                                                                           : kOrigClassPrefix;
        const std::string alternate = alt_class_name(name, len, prefix);
        if (!alternate.empty()) {
            g_prev_get_definition(vm, domain, out, alternate.c_str(),
                                  static_cast<std::uint32_t>(alternate.size()));
            if (value_is_class(out)) {
                g_test_redirect_hits.fetch_add(1, std::memory_order_relaxed);
                note_vm_lookup(vm, true);
                if (trace_index >= 0) {
                    trace_value("alt-hit", trace_index, out);
                }
                return;
            }
            g_test_redirect_misses.fetch_add(1, std::memory_order_relaxed);
            note_vm_lookup(vm, false);
            if (trace_index >= 0) {
                trace_value("alt", trace_index, out);
            }
        }
    }
    g_prev_get_definition(vm, domain, out, name, len);
    if (trace_index >= 0) {
        trace_value("orig", trace_index, out);
    }
}

bool install_get_definition_hook(std::uint8_t* base) {
    if (g_get_definition_active || base == nullptr) {
        return g_get_definition_active;
    }
    std::uint8_t* target = base + kGetDefinitionRva;
    std::uint8_t bytes[sizeof(kGetDefinitionEntry)]{};
    static bool mismatch_logged = false;
    if (!read_guarded(target, bytes, sizeof(bytes)) ||
        std::memcmp(bytes, kGetDefinitionEntry, sizeof(bytes)) != 0) {
        // 启动器可能已经把入口改成一条 5 字节的 E9 跳转。不要覆盖它的功能：
        // 把它那条跳转的目标当作“原函数”接力，我们只换掉 5 字节入口。
        // 5 字节相对跳转只能覆盖 ±2 GB；插件模块通常离游戏镜像很远，所以先在
        // 入口附近分配一段中转代码（mov rax, detour; jmp rax），再跳到中转。
        if (read_guarded(target, bytes, 5) && bytes[0] == 0xE9) {
            std::int32_t rel = 0;
            std::memcpy(&rel, bytes + 1, 4);
            auto* dest = target + 5 + rel;
            if (dest != nullptr &&
                dest != reinterpret_cast<void*>(&detour_get_definition)) {
                void* relay = allocate_relay_near(target);
                if (relay != nullptr) {
                    std::uint8_t code[12] = {0x48, 0xB8};  // mov rax, imm64
                    const auto to =
                        reinterpret_cast<std::uintptr_t>(&detour_get_definition);
                    std::memcpy(code + 2, &to, sizeof(to));
                    code[10] = 0xFF;  // jmp rax
                    code[11] = 0xE0;
                    std::memcpy(relay, code, sizeof(code));
                    FlushInstructionCache(GetCurrentProcess(), relay, sizeof(code));
                    const std::int64_t jump =
                        static_cast<std::int64_t>(reinterpret_cast<std::uintptr_t>(relay)) -
                        static_cast<std::int64_t>(
                            reinterpret_cast<std::uintptr_t>(target) + 5);
                    DWORD old = 0;
                    if (jump >= INT32_MIN && jump <= INT32_MAX &&
                        VirtualProtect(target, 5, PAGE_EXECUTE_READWRITE, &old) != FALSE) {
                        std::uint8_t patch[5] = {0xE9};
                        const std::int32_t rel32 = static_cast<std::int32_t>(jump);
                        std::memcpy(patch + 1, &rel32, 4);
                        std::memcpy(g_getdef_chain_saved, bytes, 5);
                        std::memcpy(target, patch, 5);
                        DWORD ignored = 0;
                        VirtualProtect(target, 5, old, &ignored);
                        FlushInstructionCache(GetCurrentProcess(), target, 5);
                        g_getdef_chained = true;
                        g_getdef_relay = relay;
                        g_prev_get_definition = reinterpret_cast<GetDefinitionFn>(dest);
                        g_get_definition_target = target;
                        g_get_definition_active = true;
                        log("图标测试: 启动器已钩过 getDefinition，改为接力它的跳转"
                            "（目标 +0x%llX，中转页 %p）",
                            static_cast<unsigned long long>(
                                reinterpret_cast<std::uintptr_t>(dest) -
                                reinterpret_cast<std::uintptr_t>(base)),
                            relay);
                        return true;
                    }
                    VirtualFree(relay, 0, MEM_RELEASE);
                }
            }
        }
        if (!mismatch_logged) {
            mismatch_logged = true;
            log("图标测试: getDefinition 的入口字节不匹配（可能已被别的启动器钩过），跳过重定向；"
                "读到 %02X %02X %02X %02X %02X %02X %02X",
                bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5], bytes[6]);
        }
        return false;
    }
    if (!ensure_minhook()) {
        return false;
    }
    void* original = nullptr;
    const MH_STATUS status =
        MH_CreateHook(target, reinterpret_cast<void*>(&detour_get_definition), &original);
    if (status != MH_OK && status != MH_ERROR_ALREADY_CREATED) {
        log("图标测试: getDefinition 挂钩失败（MH_STATUS=%d）", static_cast<int>(status));
        return false;
    }
    if (status == MH_OK && MH_EnableHook(target) != MH_OK) {
        MH_RemoveHook(target);
        log("图标测试: getDefinition 启用失败");
        return false;
    }
    g_prev_get_definition = reinterpret_cast<GetDefinitionFn>(original);
    g_get_definition_target = target;
    g_get_definition_active = true;
    log("图标测试: 已挂钩 getDefinition（+0x%llX），开关打开后把图标类重定向到测试类",
        static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(target) -
                                        reinterpret_cast<std::uintptr_t>(base)));
    return true;
}

void uninstall_get_definition_hook() {
    if (!g_get_definition_active) {
        return;
    }
    g_get_definition_active = false;
    if (g_getdef_chained && g_get_definition_target != nullptr) {
        DWORD old = 0;
        if (VirtualProtect(g_get_definition_target, 5, PAGE_EXECUTE_READWRITE, &old) != FALSE) {
            std::memcpy(g_get_definition_target, g_getdef_chain_saved, 5);
            DWORD ignored = 0;
            VirtualProtect(g_get_definition_target, 5, old, &ignored);
            FlushInstructionCache(GetCurrentProcess(), g_get_definition_target, 5);
        }
        g_getdef_chained = false;
        if (g_getdef_relay != nullptr) {
            VirtualFree(g_getdef_relay, 0, MEM_RELEASE);
            g_getdef_relay = nullptr;
        }
    } else if (g_get_definition_target != nullptr) {
        MH_DisableHook(g_get_definition_target);
        MH_RemoveHook(g_get_definition_target);
    }
    g_get_definition_target = nullptr;
    g_prev_get_definition = nullptr;
}

}  // namespace

// 这个匿名 namespace 结束只是为了把改写器与钩子的声明分开；下面的函数继续。
namespace {

std::uint8_t* resolve_game_base_for_icons() {
    const auto cached = g_game_base.load(std::memory_order_acquire);
    if (cached != 0) {
        return reinterpret_cast<std::uint8_t*>(cached);
    }
    std::uint8_t* target = nullptr;
    if (find_auto_centre_module(&target) != nullptr && target != nullptr) {
        return target - kAutoCentreRva;
    }
    bool exact = false;
    PeIdentity identity{};
    return find_mapped_game_image(&exact, &identity);
}

bool write_icon_slot(void* value) {
    if (g_icon_base == nullptr) {
        return false;
    }
    auto* slot = reinterpret_cast<void**>(g_icon_base + kMovieSlotRva);
    DWORD old_protect = 0;
    if (VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old_protect) == FALSE) {
        log("图标: 无法改写指针槽（VirtualProtect 错误码 %lu）", GetLastError());
        return false;
    }
    std::memcpy(slot, &value, sizeof(value));
    DWORD ignored = 0;
    VirtualProtect(slot, sizeof(void*), old_protect, &ignored);
    return true;
}

void detour_movie_address(void* self, void* out, const void* location) {
    std::uint32_t kind = 0xFFFFFFFFu;
    char name[96]{};
    const bool named = read_movie_name(location, kind, name, sizeof(name));
    {
        char marker[160]{};
        std::snprintf(marker, sizeof(marker), "req kind=%u named=%d name=%.48s", kind,
                      named ? 1 : 0, named ? name : "-");
        trace_stage(marker);
    }
    // kind 0 是“流式存储刚把影片读进内存”的交接请求，location 里的不是影片名，
    // 而且没有安全的改写时机；只处理 kind 3（按名字加载），并且只在名字确实是
    // 图标影片时才改写，避免碰字体 / 贴图这类大资源。
    if (named && kind == 3) {
        note_movie_name(name, kind);
    }
    const bool is_icon = named && kind == 3 && std::strstr(name, "input_icons") != nullptr;
    if (is_icon) {
        g_icon_request_count.fetch_add(1, std::memory_order_relaxed);
        const int index = g_icon_name_sample_count.load(std::memory_order_relaxed);
        if (index < kIconNameSamples) {
            int expected = index;
            if (g_icon_name_sample_count.compare_exchange_strong(
                    expected, index + 1, std::memory_order_acq_rel, std::memory_order_relaxed)) {
                IconRequestSample& sample = g_icon_samples[index];
                sample.kind = kind;
                RtlCaptureStackBackTrace(1, 3, reinterpret_cast<void**>(sample.frames), nullptr);
                std::snprintf(sample.name, sizeof(sample.name), "%s", name);
            }
        }
    } else {
        g_other_movie_count.fetch_add(1, std::memory_order_relaxed);
    }

    // 屏蔽打开、测试关着：直接调用游戏原版构建函数，新加载的图标影片就是游戏原版美术。
    // 屏蔽关着（两个开关都关）：接力启动器，交回启动器自己的影片——界面从头到脚都是
    // 启动器美术，这时不能重定向到 vise_orig（否则“都关着”也会显示成原版图标）。
    const bool bypass = g_icon_block.load(std::memory_order_relaxed) &&
                        !g_test_enabled.load(std::memory_order_relaxed) && (is_icon || !named);
    MovieAddressFn target = bypass ? g_original_movie_address : g_prev_movie_address;
    if (target == nullptr) {
        target = g_original_movie_address;
    }
    if (target == nullptr) {
        return;
    }
    target(self, out, location);
    // kind 0 是游戏自己把图标影片读进内存的时机：先留一份，后面克隆原版美术要用。
    if (kind == 0) {
        capture_icon_answer(out);
    }
    if (bypass) {
        g_icon_bypass_count.fetch_add(1, std::memory_order_relaxed);
        // 交回的就是游戏原版影片，不再做任何改写。
        return;
    }
    // 【图标替换测试】/【图标屏蔽】共用同一份改写：
    //   kind 0 = 存储刚把影片读进内存（答案指向真实影片字节），只缓存、不改答案；
    //   kind 3 = 按名字加载图标影片，交回缓存的变体（没有就现改）。
    if (kind == 0) {
        serve_test_movie(out, nullptr);
        return;
    }
    if (!is_icon) {
        return;
    }
    if (g_icon_movie_source != 0 &&
        (g_cached_icon_movie != nullptr || test_name_failed(name))) {
        serve_cached_movie(out, name);
    } else {
        // 交接时没抓到原片：直接从答案地址改。
        serve_test_movie(out, name);
    }
}

bool install_icon_hook() {
    if (g_icon_active) {
        return true;
    }
    std::uint8_t* base = resolve_game_base_for_icons();
    if (base == nullptr) {
        if (!g_icon_install_failed_logged) {
            g_icon_install_failed_logged = true;
            log("图标: 还没找到游戏镜像，稍后重试接管启动器的图标钩子");
        }
        return false;
    }
    PeIdentity identity{};
    if (!read_pe_identity(base, &identity) ||
        identity.image_size <= kMovieSlotRva + sizeof(void*) ||
        identity.image_size <= kMovieBuilderRva + sizeof(kMovieBuilderPrologue)) {
        if (!g_icon_install_failed_logged) {
            g_icon_install_failed_logged = true;
            log("图标: 游戏镜像的 PE 头异常（image_size=0x%X），跳过图标接管", identity.image_size);
        }
        return false;
    }

    std::uint64_t slot_value = 0;
    if (!read_guarded(base + kMovieSlotRva, &slot_value, sizeof(slot_value))) {
        if (!g_icon_install_failed_logged) {
            g_icon_install_failed_logged = true;
            log("图标: 指针槽 0x%llX 不可读，跳过图标接管",
                static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(base) +
                                                kMovieSlotRva));
        }
        return false;
    }

    const std::uint64_t image_begin = reinterpret_cast<std::uint64_t>(base);
    const std::uint64_t image_end = image_begin + identity.image_size;
    const bool slot_in_image = slot_value >= image_begin && slot_value < image_end;
    std::uint8_t bytes[sizeof(kMovieBuilderPrologue)]{};
    MovieAddressFn original = nullptr;
    if (slot_in_image &&
        read_guarded(reinterpret_cast<const void*>(slot_value), bytes, sizeof(bytes)) &&
        std::memcmp(bytes, kMovieBuilderPrologue, sizeof(bytes)) == 0) {
        original = reinterpret_cast<MovieAddressFn>(slot_value);
    }
    if (original == nullptr) {
        auto* fallback = base + kMovieBuilderRva;
        if (read_guarded(fallback, bytes, sizeof(bytes)) &&
            std::memcmp(bytes, kMovieBuilderPrologue, sizeof(bytes)) == 0) {
            original = reinterpret_cast<MovieAddressFn>(fallback);
        }
    }
    if (original == nullptr) {
        if (!g_icon_install_failed_logged) {
            g_icon_install_failed_logged = true;
            log("图标: 找不到游戏原始的影片地址构建函数（+0x1A30040 的 prologue 不匹配，可能不是 1.0.2.1），跳过图标接管");
        }
        return false;
    }

    g_icon_base = base;
    g_icon_slot = reinterpret_cast<void**>(base + kMovieSlotRva);
    g_original_movie_address = original;
    g_prev_movie_address = reinterpret_cast<MovieAddressFn>(slot_value);
    if (!write_icon_slot(reinterpret_cast<void*>(&detour_movie_address))) {
        g_icon_base = nullptr;
        g_icon_slot = nullptr;
        g_original_movie_address = nullptr;
        g_prev_movie_address = nullptr;
        return false;
    }
    g_icon_active = true;
    g_icon_launcher_detected = !slot_in_image;
    if (slot_in_image) {
        log("图标: 指针槽原值是游戏镜像内的原函数 0x%llX（未检测到启动器的图标钩子），已接管",
            static_cast<unsigned long long>(slot_value));
    } else {
        log("图标: 检测到启动器图标钩子 0x%llX（不在游戏镜像内），已接管指针槽；"
            "打开【屏蔽启动器按键图标】后直通游戏原影片",
            static_cast<unsigned long long>(slot_value));
    }
    // getDefinition 只用于【图标替换测试】的重定向；装不上不影响屏蔽功能。
    install_get_definition_hook(base);
    return true;
}

// 启动器可能在本插件之后才装钩子（覆盖指针槽），每秒检查一次并重新接管。
void refresh_icon_slot() {
    if (!g_icon_active || g_icon_slot == nullptr) {
        return;
    }
    std::uint64_t current = 0;
    if (!read_guarded(g_icon_slot, &current, sizeof(current)) ||
        current == reinterpret_cast<std::uint64_t>(&detour_movie_address)) {
        return;
    }
    if (current != 0) {
        g_prev_movie_address = reinterpret_cast<MovieAddressFn>(current);
    }
    if (write_icon_slot(reinterpret_cast<void*>(&detour_movie_address))) {
        log("图标: 指针槽被重新写入 0x%llX（启动器后装的钩子？），已重新接管",
            static_cast<unsigned long long>(current));
    }
}

void uninstall_icon_hook() {
    g_icon_block.store(false, std::memory_order_relaxed);
    g_test_enabled.store(false, std::memory_order_relaxed);
    uninstall_get_definition_hook();
    if (!g_icon_active) {
        return;
    }
    g_icon_active = false;
    if (g_prev_movie_address != nullptr) {
        write_icon_slot(reinterpret_cast<void*>(g_prev_movie_address));
    }
    g_icon_base = nullptr;
    g_icon_slot = nullptr;
    g_prev_movie_address = nullptr;
    g_original_movie_address = nullptr;
}

// ---------------------------------------------------------------------------
// INI
// ---------------------------------------------------------------------------

void resolve_ini_path() {
    g_ini_path.clear();
    if (g_self_module == nullptr) {
        return;
    }
    wchar_t buffer[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(g_self_module, buffer, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        return;
    }
    std::wstring path(buffer, length);
    const auto slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) {
        return;
    }
    g_ini_path = path.substr(0, slash + 1) + L"advance_control.ini";
}

void load_config() {
    if (g_ini_path.empty()) {
        return;
    }
    std::ifstream in{std::filesystem::path(g_ini_path)};
    if (!in) {
        return;
    }
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#' || line[0] == ';') {
            continue;
        }
        const auto eq = line.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        std::string key = line.substr(0, eq);
        std::string value = line.substr(eq + 1);
        while (!key.empty() && (key.back() == ' ' || key.back() == '\r')) {
            key.pop_back();
        }
        while (!value.empty() && (value.back() == ' ' || value.back() == '\r')) {
            value.pop_back();
        }
        if (key == "enabled") {
            g_rt.block.store(value == "1", std::memory_order_relaxed);
        } else if (key == "debug") {
            g_rt.debug.store(value != "0", std::memory_order_relaxed);
            g_trace_enabled.store(g_rt.debug.load(std::memory_order_relaxed) ||
                                      g_rt.icon_test.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);
        } else if (key == "icon_block") {
            // 独立的图标屏蔽开关（和【高级控制】无关），1 = 启动即为开。
            g_rt.icon_block.store(value == "1", std::memory_order_relaxed);
        } else if (key == "virtual_pad") {
            // 1（默认）= 映射表加载后 0 号槽永远报“已连接”，高级控制可以中途开关；
            // 0 = 只在高级控制打开时伪装已连接（必须启动游戏前就打开高级控制）。
            g_rt.virtual_pad.store(value != "0", std::memory_order_relaxed);
        } else if (key == "icon_test") {
            // 【图标替换测试】：1 = 启动即把所有按键图标换成 TEST。
            g_rt.icon_test.store(value == "1", std::memory_order_relaxed);
            g_trace_enabled.store(g_rt.debug.load(std::memory_order_relaxed) ||
                                      g_rt.icon_test.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);
        } else if (key == "icon_test_inplace") {
            // 1 = 原地替换原定义（兜底：TEST 一定显示，但关掉开关后已加载的界面仍是
            // TEST）；默认 0 = 只追加测试类，靠 getDefinition 重定向切换。
            // 旧版的 icon_test_abc 键故意不再识别：它的 0 会打开原地替换，导致
            // icon_test=0 启动时也显示 TEST。
            g_test_inplace.store(value == "1", std::memory_order_relaxed);
        } else if (key == "icon_test_keep_original") {
            // 1 = 只追加测试类，绝不改原字符定义。开关关掉后任何界面都能恢复原版；
            // 代价是缓存了原始类实例的界面（设置页）不会显示图片。
            g_icon_keep_original.store(value == "1", std::memory_order_relaxed);
        } else if (key == "icon_test_image") {
            // 0 = 纯字母（不碰位图）；1 = 加位图标签但形状画字母；3 = 色块拼图（默认）。
            // 2（位图填充）在这版 Scaleform 上必然崩溃，已经退役：旧 ini 里残留的 2
            // 和旧版本的默认值都直接映射到 3，免得用户升级后照旧踩着崩溃。
            const int mode = std::atoi(value.c_str());
            // 4 / 5 是诊断模式（单色块 / 四分格），保留原值；其它 >1 的旧值一律按 3 走。
            const int chosen = (mode == 4 || mode == 5) ? mode : ((mode <= 1) ? (mode < 0 ? 0 : mode) : 3);
            g_test_image_mode.store(chosen, std::memory_order_relaxed);
        } else if (key == "icon_test_cell") {
            // 0 = 自动测量图标格子尺寸；>0 = 强制用这个 Twips 值（量出来偏小时救急）。
            const int cell = std::atoi(value.c_str());
            g_test_cell_override.store(
                (cell > 0 && cell <= 4096) ? cell : 0, std::memory_order_relaxed);
        } else if (key == "state_debug") {
            // 1 = 状态行显示潜行原生的原始返回值（默认开，排查完关掉）。
            g_state_debug.store(value != "0", std::memory_order_relaxed);
        } else if (key == "camera_walk_disable") {
            g_rt.camera_walk_disable.store(value == "1", std::memory_order_relaxed);
        } else if (key == "camera_ground_disable") {
            g_rt.camera_ground_disable.store(value == "1", std::memory_order_relaxed);
        } else if (key == "camera_air_disable") {
            g_rt.camera_air_disable.store(value == "1", std::memory_order_relaxed);
        } else if (key == "camera_boat_disable") {
            g_rt.camera_boat_disable.store(value == "1", std::memory_order_relaxed);
        } else if (key == "camera_drive_disable") {
            // 旧版“驾驶”开关：迁移成三种载具一起跟随。
            const bool on = value == "1";
            g_rt.camera_ground_disable.store(on, std::memory_order_relaxed);
            g_rt.camera_air_disable.store(on, std::memory_order_relaxed);
            g_rt.camera_boat_disable.store(on, std::memory_order_relaxed);
        } else if (key == "camera_disable") {
            // 更早的单一开关：四个都跟随。
            const bool on = value == "1";
            for (int kind = 0; kind < kKindCount; ++kind) {
                camera_flag(kind)->store(on, std::memory_order_relaxed);
            }
        }
    }
}

void save_config() {
    if (g_ini_path.empty()) {
        return;
    }
    std::ofstream out{std::filesystem::path(g_ini_path), std::ios::trunc};
    if (!out) {
        log("advance_control: 无法写入 advance_control.ini（插件目录）");
        return;
    }
    out << "# advance_control.ini —— 【高级控制】配置\n";
    out << "enabled=" << (g_rt.block.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
    out << "debug=" << (g_rt.debug.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
    out << "icon_block=" << (g_rt.icon_block.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
    out << "virtual_pad=" << (g_rt.virtual_pad.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
    out << "icon_test=" << (g_rt.icon_test.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
    out << "icon_test_inplace=" << (g_test_inplace.load(std::memory_order_relaxed) ? 1 : 0)
        << "\n";
    out << "icon_test_keep_original="
        << (g_icon_keep_original.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
    const int saved_mode = g_test_image_mode.load(std::memory_order_relaxed);
    // 位图模式（2）已经退役，写回 3；诊断模式 4 / 5 原样保留。
    out << "icon_test_image=" << ((saved_mode == 4 || saved_mode == 5 || saved_mode <= 1)
                                      ? saved_mode
                                      : 3)
        << "\n";
    out << "icon_test_cell=" << g_test_cell_override.load(std::memory_order_relaxed) << "\n";
    out << "state_debug=" << (g_state_debug.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
    out << "camera_walk_disable="
        << (g_rt.camera_walk_disable.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
    out << "camera_ground_disable="
        << (g_rt.camera_ground_disable.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
    out << "camera_air_disable="
        << (g_rt.camera_air_disable.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
    out << "camera_boat_disable="
        << (g_rt.camera_boat_disable.load(std::memory_order_relaxed) ? 1 : 0) << "\n";
}

// ---------------------------------------------------------------------------
// 菜单
// ---------------------------------------------------------------------------

HMODULE menu_module_handle() {
    return GetModuleHandleW(L"vise-menu.asi");
}

void refresh_module_cache() {
    g_rt.menu_module.store(GetModuleHandleW(L"vise-menu.asi"), std::memory_order_relaxed);
    g_rt.core_module.store(GetModuleHandleW(L"vise_core.dll"), std::memory_order_relaxed);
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
void apply_icon_block(bool on, bool save) {
    if (on && !g_icon_active) {
        install_icon_hook();  // 游戏镜像可能刚映射，先试一次
    }
    if (on && !g_icon_active) {
        g_rt.icon_block.store(false, std::memory_order_relaxed);
        sync_toggle_state();
        log("图标: 打开失败 —— 还没找到 1.0.2.1 的游戏镜像（或 0x001A30040 的 prologue 不匹配），"
            "无法接管启动器的图标钩子");
        return;
    }
    g_rt.icon_block.store(on, std::memory_order_relaxed);
    g_icon_block.store(on, std::memory_order_relaxed);
    if (!on) {
        // 屏蔽关掉之后测试就没有意义了：测试的“替换”是拿屏蔽后的原版影片做基准的。
        g_rt.icon_test.store(false, std::memory_order_relaxed);
        g_test_enabled.store(false, std::memory_order_relaxed);
        g_trace_enabled.store(g_rt.debug.load(std::memory_order_relaxed),
                              std::memory_order_relaxed);
    }
    sync_toggle_state();
    if (save) {
        save_config();
    }
    if (!g_icon_launcher_detected) {
        log("图标: 没有检测到启动器的图标钩子，无需屏蔽");
    } else {
        log("图标: %s", on ? "已屏蔽启动器的按键图标（已加载的界面要等重新加载图标影片后才变；"
                             "要立刻看到效果请保持 icon_block=1 后重启游戏）"
                           : "已恢复启动器的按键图标（之后加载的影片由启动器自己画；"
                             "已经画好的界面要等它重新加载）");
    }
}

void on_icon_toggle(void* /*user*/, std::int32_t enabled) {
    g_rt.icon_pending.store(enabled != 0 ? 1 : -1, std::memory_order_relaxed);
}

// 【图标替换测试】的开关处理：影片改写是必需的，getDefinition 重定向是加分项。
// 测试不要求图标屏蔽打开：屏蔽关着时我们接力启动器的影片（原样保留它的图标），
// 只在它交回的那份影片上追加测试类；屏蔽打开时则直接用游戏原版影片追加。
void apply_icon_test(bool on, bool save) {
    if (on && !g_icon_active) {
        install_icon_hook();
    }
    if (on && !g_icon_active) {
        g_rt.icon_test.store(false, std::memory_order_relaxed);
        g_test_enabled.store(false, std::memory_order_relaxed);
        sync_toggle_state();
        log("图标测试: 打开失败 —— 还没接管图标影片（需要游戏镜像 1.0.2.1 和 "
            "+0x0062F3388 的指针槽）");
        return;
    }
    if (on && !g_get_definition_active) {
        install_get_definition_hook(g_icon_base);
    }
    if (on && !g_test_ready.load(std::memory_order_relaxed)) {
        g_rt.icon_test.store(false, std::memory_order_relaxed);
        sync_toggle_state();
        log("图标测试: 打开失败 —— 影片改写器自检没通过（见启动日志）");
        return;
    }
    if (on && !g_icon_block.load(std::memory_order_relaxed)) {
        // 测试必须配合“图标屏蔽”：屏蔽关着时影片是启动器画的，替换测试不应该生效。
        g_rt.icon_test.store(false, std::memory_order_relaxed);
        g_test_enabled.store(false, std::memory_order_relaxed);
        sync_toggle_state();
        log("图标测试: 打不开 —— 先打开【图标屏蔽】再开测试（测试要配合屏蔽使用）");
        return;
    }
    g_rt.icon_test.store(on, std::memory_order_relaxed);
    g_test_enabled.store(on, std::memory_order_relaxed);
    g_trace_enabled.store(on || g_rt.debug.load(std::memory_order_relaxed),
                          std::memory_order_relaxed);
    sync_toggle_state();
    if (save) {
        save_config();
    }
    if (on && !g_get_definition_active) {
        log("图标测试: 已打开（降级模式）—— getDefinition 没装上，只有之后重新加载图标影片的"
            "界面会变 TEST");
    } else {
        log("图标测试: %s",
            on ? "已打开 —— 之后加载的图标影片会换成测试图片（包括设置页）；已经在屏幕上画好的"
                 "提示要等界面重新加载图标影片才会变（打开一下设置页等界面即可）"
               : "已关闭 —— 之后加载的图标影片回到原版；已经在屏幕上画好的提示要等界面重新加载"
                 "图标影片才会恢复");
    }
}

void on_icon_test_toggle(void* /*user*/, std::int32_t enabled) {
    g_rt.icon_test_pending.store(enabled != 0 ? 1 : -1, std::memory_order_relaxed);
}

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
                          "模型=0x%X 自行车=%d 摩托=%d 伞=%d flags=0x%X",
                          stealth_raw, stealth_want, ped_mode, combat_mov, combat_stance,
                          st.vehicle_class, static_cast<unsigned>(st.vehicle_model),
                          st.is_bicycle ? 1 : 0, st.is_motorcycle ? 1 : 0,
                          st.parachute_state, static_cast<unsigned>(st.flags));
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
// 按键映射：把玩家状态折算成 8 张键位表里的一张。
// 优先级：跳伞 > 游泳 > 自行车 > 载具（空中 / 地面）> 瞄准 > 近战 > 步行。
// 瞄准 / 近战只在步行时生效：坐在载具里按 LT 仍然是载具那一套。
// ---------------------------------------------------------------------------
ac_keymap::State keymap_state_for(const vise_ps::PlayerState& st) {
    const auto has = [&st](vise_ps::PFlag flag) { return st.has(flag); };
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

void poll_keymap_state() {
    vise_ps::PlayerState st;
    if (!g_rt.state_reader.poll(st)) {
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
        std::fputs("# advance_control 0.13.3 按键映射诊断（UTF-8，记事本可直接打开）\n"
                   "# block=1 表示【高级控制】开着（输入屏蔽生效）；loaded=1 表示 keymap 已加载\n"
                   "# gameinput: read_m=游戏读鼠标次数 mouse=真正读鼠标状态次数 zeroed=被清掉按键的帧数\n"
                   "#            若 read_m 不涨说明游戏根本没请求鼠标读数，要另找输入路径\n"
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
    }
    std::fprintf(file, "  modules: xinput1_4=%d xinput1_3=%d xinput9_1_0=%d GameInput=%d "
                       "dinput8=%d\n",
                 GetModuleHandleW(L"xinput1_4.dll") != nullptr ? 1 : 0,
                 GetModuleHandleW(L"xinput1_3.dll") != nullptr ? 1 : 0,
                 GetModuleHandleW(L"xinput9_1_0.dll") != nullptr ? 1 : 0,
                 GetModuleHandleW(L"GameInput.dll") != nullptr ? 1 : 0,
                 GetModuleHandleW(L"dinput8.dll") != nullptr ? 1 : 0);
    // 游戏有没有读键盘 / 原始输入：全 0 说明它根本不走这些 API（可能直接读 HID 或 DirectInput）。
    std::fprintf(file, "  input: kb=%llu raw_kbd=%llu raw_mouse=%llu raw_hid=%llu raw_buf=%llu\n",
                 g_kb_block_calls.load(std::memory_order_relaxed),
                 g_raw_kbd_calls.load(std::memory_order_relaxed),
                 g_raw_mouse_calls.load(std::memory_order_relaxed),
                 g_raw_hid_calls.load(std::memory_order_relaxed),
                 g_raw_buffer_calls.load(std::memory_order_relaxed));
    std::fprintf(file, "  mods: %s\n", input_module_list().c_str());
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
    // 解析 HID 报文的次数（不为 0 说明它绕过 GetMouseState）。dinput 是 DInput8Create 次数。
    std::fprintf(file,
                 "  gameinput: hooked=%d read_m=%llu read_p=%llu read_k=%llu mouse=%llu "
                 "zeroed=%llu key=%llu trimmed=%llu raw=%llu dinput=%llu dll=%d block=%d\n",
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
    ac_keymap::set_native_aim_active(g_look_hooked.load(std::memory_order_acquire) && blocking());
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

}  // namespace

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
    if (vise::fill_info(info, "advance_control", "0.13.4", "ShaunFong") != VISE_OK) {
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

