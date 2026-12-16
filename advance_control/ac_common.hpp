// advance_control.asi 的共享声明：公共类型、全局运行状态、跨文件函数。
//
// 拆分的约定：所有 .cpp 都包含这个头；全局状态只在 advance_control.cpp 里定义一次，
// 这里只放 extern；辅助函数（log / plugin_path / utf8_from_wide / ini）在 ac_util.cpp。
#pragma once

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
#include <cstdlib>
#include <cstring>
#include <cwctype>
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

const char* kind_name(int kind);

struct Runtime {
    const vise_host_api_v1* host = nullptr;
    vise_handle_t tick_handle{};

    std::atomic<bool> block{false};
    // 0（默认）= 不输出任何日志/诊断/trace/dump；只有 ini 里 debug=1 才全开。
    std::atomic<bool> debug{false};
    std::atomic<int> pending{0};  // 1 = 请求开启，-1 = 请求关闭（菜单回调在渲染线程）
    // 图标屏蔽（菜单开关已移除）：跟随 enabled —— 高级控制一开就生效。变量保留给图标代码用。
    std::atomic<bool> icon_block{false};
    // 虚拟手柄常驻：游戏只在启动时枚举设备，中途打开高级控制它不会再认。开着这一项时，
    // 0 号槽对游戏永远报“已连接”，高级控制关着就喂中立状态，打开就喂映射表。
    std::atomic<bool> virtual_pad{true};
    std::atomic<int> icon_pending{0};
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
    // 世界是否已经起来（ECS 玩家状态至少读到过一次）。
    // 启动器主菜单还没进入游戏时它是 false，这时不能屏蔽，
    // 否则连“进入游戏”都点不了。一旦为 true 就不会再跳回 false。
    std::atomic<bool> world_ready{false};
    // VISE 菜单当前是否显示（来自 vise-menu 的 is_menu_open）。菜单显示时输入全部放行，
    // 否则玩家连菜单都操作不了。
    std::atomic<bool> menu_visible{false};
    const ExtAbi* ext = nullptr;
    ext_handle submenu = 0;
    ext_handle toggle_item = 0;
    ext_handle icon_toggle = 0;
    ext_handle camera_toggle[kKindCount]{};
    ext_handle keymap_reload_item = 0;
    // 最近一次玩家状态的一行描述（含手机），只写进诊断文件，方便确认手机检测。
    std::string ps_text;
    vise_ps::Reader state_reader;

    // 按键映射：当前生效的状态表、采样节奏、热重载与日志节流。
    ac_keymap::State keymap_state = ac_keymap::State::OnFoot;
    // 上一 tick 采样到的 DpadLeft，用来在按下/松开边缘立即进出电台状态。
    bool radio_dpad_down = false;
    // 上一 tick 的显式游戏菜单信号（HUD 菜单屏幕或 Out-of-Play 暂停标志，已排除 F4 的
    // VISE 菜单）。设置/地图/暂停界面在打开时请求按钮图标，需要在边缘立即切到 [menu]。
    bool game_menu_screen_open = false;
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

extern Runtime g_rt;
extern HMODULE g_self_module;
extern std::wstring g_ini_path;

// 图标 / trace 开关（定义在 ac_util.cpp，ini 与图标代码共用）。
extern std::atomic<bool> g_trace_enabled;

// ---------------------------------------------------------------------------
// 跨文件函数
// ---------------------------------------------------------------------------

std::atomic<bool>* camera_flag(int kind);

// SEH 隔离的内存读取（定义在 ac_util.cpp）：扫描 / 读游戏内存时代码页可能刚好
// 被改保护或卸载，读失败就当作不匹配，不炸进程。
bool read_guarded(const void* source, void* destination, std::size_t size) noexcept;

// 游戏镜像的 PE 头（相机 / 图标 / 原生瞄准的扫描共用）。
struct PeIdentity {
    std::uint32_t image_size = 0;
    std::uint32_t timestamp = 0;
};
bool is_readable_protection(DWORD protect);
bool read_pe_identity(const std::uint8_t* base, PeIdentity* out);
std::uint8_t* find_mapped_game_image(bool* exact_out, PeIdentity* identity_out);

// 1.0.2.1 的相机坐标（auto_centre_update）与镜像指纹。
constexpr std::uintptr_t kAutoCentreRva = 0x00B69900;
inline constexpr std::uint8_t kAutoCentrePrologue[7] = {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x20};
inline constexpr std::uint32_t kGameImageSize = 184995840u;
inline constexpr std::uint32_t kGameTimestamp = 0x6AF783D4u;

// MinHook 初始化（在 ac_input.cpp）：钩子装第一个之前调用一次即可。
bool ensure_minhook();

// SEH 隔离的模板读（失败返回 false，不清目标）。
template <typename T>
bool read_mem(const void* address, T& out) noexcept {
    return read_guarded(address, &out, sizeof(T));
}

void log(const char* fmt, ...);
std::string utf8_from_wide(const std::wstring& text);
std::wstring plugin_path(const wchar_t* leaf);
// 插件自己的数据目录 <插件目录>\advance_control\（需要时自动创建，带结尾反斜杠）。
std::wstring data_dir();
// 数据目录里的一个文件；leaf 可以带子目录（如 L"icon\\W.png"），子目录会自动创建。
std::wstring data_path(const wchar_t* leaf);
// 按键图标目录 <插件目录>\advance_control\icon\（需要时自动创建，带结尾反斜杠）。
std::wstring icon_dir();

void resolve_ini_path();
void load_config();
void save_config();

bool blocking();
bool is_allowed_caller(void* caller);

// ---------------------------------------------------------------------------
// 输入钩子（ac_input.cpp）：键盘 / 原始输入 / XInput / GameInput / dinput8
// ---------------------------------------------------------------------------

using GetAsyncKeyStateFn = SHORT(WINAPI*)(int);
using GetKeyStateFn = SHORT(WINAPI*)(int);
using GetKeyboardStateFn = BOOL(WINAPI*)(PBYTE);
using GetRawInputDataFn = UINT(WINAPI*)(HRAWINPUT, UINT, LPVOID, PUINT, UINT);
using GetRawInputBufferFn = UINT(WINAPI*)(PRAWINPUT, PUINT, UINT);
using XInputGetStateFn = DWORD(WINAPI*)(DWORD, void*);
using XInputGetKeystrokeFn = DWORD(WINAPI*)(DWORD, UINT, void*);
using XInputGetCapabilitiesFn = DWORD(WINAPI*)(DWORD, DWORD, void*);

extern GetAsyncKeyStateFn g_real_get_async_key;
extern GetKeyStateFn g_real_get_key_state;
extern GetKeyboardStateFn g_real_get_keyboard_state;
extern GetRawInputDataFn g_real_get_raw_input_data;
extern GetRawInputBufferFn g_real_get_raw_input_buffer;
extern XInputGetStateFn g_real_xinput_get_state;
extern XInputGetStateFn g_real_xinput_get_state_ex;
extern XInputGetKeystrokeFn g_real_xinput_get_keystroke;
extern XInputGetCapabilitiesFn g_real_xinput_get_capabilities;

extern std::atomic<unsigned long long> g_xinput_block_calls;
extern std::atomic<unsigned long long> g_xinput_state_ex_calls;
extern std::atomic<unsigned long long> g_xinput_caps_calls;
extern std::atomic<unsigned long long> g_xinput_caps_blocked;
extern std::atomic<unsigned long long> g_keymap_applied;
extern std::atomic<unsigned long long> g_kb_calls;
extern std::atomic<unsigned long long> g_kb_block_calls;
extern std::atomic<unsigned long long> g_raw_seen;
extern std::atomic<unsigned long long> g_raw_kbd_calls;
extern std::atomic<unsigned long long> g_raw_mouse_calls;
extern std::atomic<unsigned long long> g_raw_mouse_pass;
extern std::atomic<unsigned long long> g_raw_hid_calls;
extern std::atomic<unsigned long long> g_raw_buffer_calls;
extern std::atomic<unsigned long long> g_gi_mouse_calls;
extern std::atomic<unsigned long long> g_gi_mouse_zeroed;
extern std::atomic<unsigned long long> g_gi_key_calls;
extern std::atomic<unsigned long long> g_gi_key_trimmed;
extern std::atomic<unsigned long long> g_gi_raw_calls;
extern std::atomic<unsigned long long> g_gi_read_mouse;
extern std::atomic<unsigned long long> g_gi_read_gamepad;
extern std::atomic<unsigned long long> g_gi_read_keyboard;
extern std::atomic<unsigned long long> g_dinput8_calls;
extern std::atomic<unsigned long long> g_dinput_state_calls;
extern std::atomic<unsigned long long> g_dinput_buttons_zeroed;
extern std::atomic<unsigned long long> g_msg_peek_calls;
extern std::atomic<unsigned long long> g_msg_dropped;
extern std::atomic<bool> g_msg_filter_installed;
extern std::atomic<bool> g_gi_hooked;
extern bool g_minhook_owner;
// 0.17.22 电台状态下的 VISE 菜单组合键保护（ac_input.cpp）。
extern std::atomic<unsigned long long> g_radio_guard_blocks;
extern std::atomic<bool> g_radio_guard_raw_hooked;
extern std::atomic<bool> g_radio_guard_sdl_hooked;

// 诊断：游戏看到的按钮位变化次数与最近 8 次的时刻（毫秒，steady_clock）。
unsigned pad_change_count();
long long pad_change_at(unsigned newest_index);

// 屏蔽中到底是谁在读手柄：最多记 8 个调用点（诊断用）。
struct CallerSlot {
    std::atomic<void*> address{nullptr};
    std::atomic<unsigned long long> count{0};
    char module[64]{};
};
extern CallerSlot g_callers[8];
extern CallerSlot g_kb_callers[8];

bool install_hooks();
void uninstall_hooks();
void ensure_menu_guard_hooks();
bool install_message_filter();
void feed_wheel_from_raw(const RAWINPUT* input);
void feed_native_mouse(int dx, int dy);

// ---------------------------------------------------------------------------
// 相机（ac_camera.cpp）
// ---------------------------------------------------------------------------

using AutoCentreFn = void(VISE_CALL*)(void* ac, std::uint8_t flag);
extern AutoCentreFn g_real_auto_centre;
extern void* g_cam_target;
extern bool g_cam_hooked;
extern std::atomic<std::uintptr_t> g_game_base;
// 每帧相机更新（auto_centre）的最后调用时间：游戏进菜单/暂停后这个函数就停了，
// 用它判断“游戏是否还在跑”，比系统光标可靠（启动器菜单用的是自绘光标）。
extern std::atomic<unsigned long long> g_camera_last_ms;

// profiles/natives.1.0.2.1.json
inline constexpr std::uint64_t kHashPlayerPedId = 0x6471F11FF69D8A77ull;
inline constexpr std::uint64_t kHashIsPedInAnyVehicle = 0xE2DA35F466854298ull;

// 原生 1:1 鼠标瞄准（look_pull）
constexpr std::uintptr_t kLookPullRva = 0x00E4E3D0;
inline constexpr std::uint8_t kLookPullPrologue[8] = {0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53};
extern std::atomic<bool> g_look_hooked;
extern std::atomic<std::uintptr_t> g_look_jump;
extern std::atomic<int> g_look_src;
extern std::atomic<int> g_look_mh_status;
extern std::atomic<std::uint64_t> g_look_calls;
extern std::atomic<std::uint64_t> g_look_applied;

// 菜单检测（启动器主菜单 / 游戏内暂停菜单：系统光标可见且在游戏窗口内）
extern std::atomic<bool> g_menu_open;

// 手机界面追踪（ac_phone.cpp）：监听 phone home 对象注册/注销，判断手机 UI 是否打开。
bool install_phone_hooks();
void uninstall_phone_hooks();
bool phone_ui_open();
bool phone_hooks_active();
std::string phone_diag_text();

std::uint8_t* find_game_image_base(std::size_t* image_size_out);
HMODULE find_auto_centre_module(std::uint8_t** target_out);
bool install_camera_hook();
void uninstall_camera_hook();
bool install_look_hook();
bool install_gameinput_hook();
bool install_dinput_probe();

// ---------------------------------------------------------------------------
// 玩家状态 / ECS（ac_state.cpp）
// ---------------------------------------------------------------------------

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

int ecs_vehicle_kind(const std::uint8_t* base, bool* known, EcsDiag* diag);

// 一行状态文字（例如“步行 冲刺 瞄准”），用于状态变化 toast。
std::string compact_player_state(const vise_ps::PlayerState& st);

// GameUI 原生桥（ac_gameui.cpp）：从现有 vise_core.dll 定位已初始化的
// vise_gameui_api_v1 表，在 script tick 线程用 notice_show(toast) 播报状态变化。
// mapping_key 是 keymap.ini 的当前状态段名（on_foot/menu/phone…），文本以
// "[<mapping_key>] 状态：…" 开头，让 toast 直接显示当前用的映射表。
bool install_gameui_bridge();
void uninstall_gameui_bridge();
void gameui_note_state_text(const char* mapping_key, const std::string& compact_state);
std::string gameui_diag_text();

// ---------------------------------------------------------------------------
// 图标影片（ac_icon.cpp）：改写 / 缓存 / getDefinition 重定向与菜单开关
// ---------------------------------------------------------------------------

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

struct TestImage {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> argb;  // A R G B（已预乘 alpha），自上而下
    std::string source;
    bool ok = false;
};

struct VmLookupStat {
    void* vm = nullptr;
    std::uint64_t hits = 0;
    std::uint64_t misses = 0;
};

constexpr int kIconNameSamples = 8;
struct IconRequestSample {
    std::uint32_t kind = 0;
    std::uint64_t frames[3]{};
    char name[64]{};
};

extern std::uint8_t* g_icon_base;
extern void** g_icon_slot;
extern bool g_icon_active;
extern bool g_icon_launcher_detected;
extern std::atomic<bool> g_icon_block;
extern std::atomic<std::uint64_t> g_icon_bypass_count;
extern std::atomic<std::uint64_t> g_icon_request_count;
extern std::atomic<std::uint64_t> g_other_movie_count;
extern IconRequestSample g_icon_samples[kIconNameSamples];
extern std::atomic<int> g_icon_name_sample_count;
extern std::atomic<bool> g_icon_names_logged;
extern std::atomic<bool> g_test_enabled;
extern std::atomic<bool> g_test_ready;
extern std::atomic<std::int64_t> g_test_served;
extern std::atomic<std::int64_t> g_test_redirect_hits;
extern std::atomic<std::int64_t> g_test_redirect_misses;
extern std::atomic<std::int64_t> g_getdef_calls;
extern std::atomic<int> g_getdef_name_count;
extern char g_getdef_names[3][96];
extern TestImage g_test_image;
extern VmLookupStat g_vm_stats[8];
extern std::atomic<int> g_vm_stat_count;
extern std::mutex g_vm_stat_mutex;
extern bool g_get_definition_active;

std::uint8_t* resolve_game_base_for_icons();
bool install_get_definition_hook(std::uint8_t* base);
bool install_icon_hook();
void uninstall_icon_hook();
void refresh_icon_slot();
void apply_icon_block(bool on, bool save);
void on_icon_toggle(void* user, std::int32_t enabled);
// 按键图标换图后清掉图片缓存（keymap 热重载时调用）。
void refresh_icon_art();
// 类重定向（vise_test.* + getDefinition）的补装：跟开关和镜像就绪情况走，每秒重试。
void refresh_icon_redirect();
void apply_icon_redirect(bool on);
// 游戏线程只记录“图标类 -> 按钮 -> 键 -> 图片”，由 tick 线程打印：detour 里打日志会和
// tick 线程抢日志。
void flush_icon_probes();
// 写进按键映射诊断文件的 icon: / icon_keys: / icon_map: 三组行（已带缩进和换行）。
std::string icon_diag_text();
bool gfx_self_test();
void load_icon_art_file();
void reset_trace_file();
void flush_movie_names();

// ---------------------------------------------------------------------------
// 游戏内菜单探测（ac_game_menu.cpp）
// ---------------------------------------------------------------------------

// game_menu_screen_mask() 的返回值位：游戏 HUD Screen Table 中对应屏幕当前可见。
constexpr unsigned kGameMenuScreenShop = 1u << 0;
constexpr unsigned kGameMenuScreenPause = 1u << 1;

// 读 HUD Screen Table，返回当前可见的游戏内菜单屏幕掩码；读不到或未显示返回 0。
// 仅作游戏菜单判定的显式证据，不改动现有光标/相机/ECS 判据。
unsigned game_menu_screen_mask();

// game_menu_out_of_play_mask() 的返回值位：游戏 Out-of-Play 暂停/前端标志非零。
// 打开地图/暂停菜单时这些标志会立即非零，用作 [menu] 的显式信号（不等相机停滞）。
constexpr unsigned kGameMenuOutOfPlayFrontEnd = 1u << 0;
constexpr unsigned kGameMenuOutOfPlayUserPause = 1u << 1;
constexpr unsigned kGameMenuOutOfPlayMenuPause = 1u << 2;
constexpr unsigned kGameMenuOutOfPlaySystemPause = 1u << 3;
constexpr unsigned kGameMenuOutOfPlayExtraPause = 1u << 4;
constexpr unsigned kGameMenuOutOfPlayModal = 1u << 5;

// 读游戏的 Out-of-Play 暂停/前端标志，返回当前非零标志的位掩码；读不到或都为零返回 0。
// 全部 read_guarded 只读，不调用游戏函数。
unsigned game_menu_out_of_play_mask();

// ---------------------------------------------------------------------------
// 菜单（ac_menu.cpp）
// ---------------------------------------------------------------------------

bool register_menu();
void drop_registration(bool unregister_items);
void sync_toggle_state();
void apply_blocking(bool on, bool save);
void apply_camera_toggle(int kind, bool on, bool save);
void on_toggle(void* user, std::int32_t enabled);
void on_camera_toggle(void* user, std::int32_t enabled);
void refresh_module_cache();
void refresh_menu_visibility();
void load_keymap_file();
void write_keymap_diag(const char* reason);
HMODULE menu_module_handle();
