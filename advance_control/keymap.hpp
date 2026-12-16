// 按键映射（键盘 → Xbox 手柄）的解析与采样。
//
// keymap.ini 把每个 Xbox 按钮/摇杆方向映射到一组键盘按键（逗号分隔，可写多个）。
// 表格按游戏状态分成 11 张：步行、瞄准、近战、地面载具（含水）、空中载具、自行车、
// 游泳、降落伞、菜单、手机、电台；同一时刻只有一张生效。输入钩子每帧调用 update() 采样键盘，
// 把结果打包成 PadFrame，再把手柄状态叠加进去。
//
// 这个模块不依赖 SDK，也不打日志：调用方用 take_log() 取走待输出的提示。

#pragma once

#include <atomic>
#include <cstdint>
#include <string>

namespace ac_keymap {

enum class State : int {
    OnFoot = 0,
    Aiming,
    Melee,
    VehicleLand,
    VehicleAir,
    Bicycle,
    Swimming,
    Parachute,
    Menu,  // 启动器主菜单 / 游戏内暂停菜单（光标可见时）
    Phone, // 角色把手机拿出来时（手机锁定也复用这张表）
    Radio, // 按住 DpadLeft 打开的电台菜单/电台操作界面
    Count
};

constexpr int kStateCount = static_cast<int>(State::Count);

// 与 XINPUT_GAMEPAD_* 一致的按钮顺序。
enum Button : int {
    kA = 0,
    kB,
    kX,
    kY,
    kLeftShoulder,
    kRightShoulder,
    kLeftTrigger,
    kRightTrigger,
    kLeftThumb,
    kRightThumb,
    kDpadUp,
    kDpadDown,
    kDpadLeft,
    kDpadRight,
    kView,
    kMenu,
    kButtonCount
};

struct PadFrame {
    std::uint16_t buttons = 0;
    std::uint8_t left_trigger = 0;
    std::uint8_t right_trigger = 0;
    std::int16_t left_x = 0;
    std::int16_t left_y = 0;
    std::int16_t right_x = 0;
    std::int16_t right_y = 0;
    bool stick_active = false;

    bool empty() const {
        return buttons == 0 && left_trigger == 0 && right_trigger == 0 && !stick_active;
    }
};

// 真实的 GetAsyncKeyState（绕过我们自己的钩子）。
using KeyStateFn = short(__stdcall*)(int);

void set_key_state_fn(KeyStateFn fn);

// 读取并解析 keymap.ini；失败时保留上一次成功的表格。
bool load(const std::wstring& path);

// 文件修改后自动重载（按修改时间判断，每帧调用开销很小）。
bool reload_if_changed();
void force_reload();

bool loaded();
std::size_t binding_count();
const std::wstring& path();

void set_state(State state);
State state();
const char* state_name(State state);
// 状态在 keymap.ini 里的段名（on_foot/menu/phone/radio…），用于状态 toast 前缀；越界返回 "unknown"。
const char* state_key(State state);

// 电台状态的基态：进入 [radio] 前所处的那张表。电台里没写的按钮（以及 DpadLeft）
// 继续沿用基态；View/Menu 在电台状态里始终不映射。不是 Radio 自身时才会被接受。
void set_radio_base_state(State state);
State radio_base_state();

// 最近一次 update() 采样出的“按下类”按钮是否按着（扳机不在内；不触发重采样）。
// 只在 tick 线程调用；用来判断进入/退出电台时 DpadLeft 是否仍被按住。
bool sampled_button_down(int button);

// 滚轮事件（正=向上），由 raw input 钩子线程调用；update() 每帧取走一次。
void feed_wheel(int delta);

// 鼠标位移（raw input 的 lLastX/lLastY，正=右/下），[mouse] RightStick=1 时转成右摇杆。
void feed_mouse(int dx, int dy);

// [mouse] NativeAim=1：不走摇杆，直接把鼠标计数注入游戏视角（1:1）。
bool native_aim();
float aim_sensitivity_x();  // 弧度/计数，水平
float aim_sensitivity_y();  // 弧度/计数，垂直
bool mouse_invert_y();
// 原生瞄准的钩子是否真的生效（由 advance_control 设置）；生效时 RightStick 让路，
// 免得鼠标同时推摇杆又被注入一次。
void set_native_aim_active(bool on);
bool native_aim_active();

// 采样当前状态表，刷新 PadFrame。
void update();

// 最近一次采样结果（可在任意线程读）。
PadFrame frame();

// 诊断用：当前状态、生效的表、合成结果、每条绑定的按键按下情况（多行）。写入
// advance_control-keymap.txt，方便不猜日志就能确认映射有没有生效。
std::string describe();

// 取走一条待写日志的提示（没有则为空字符串）。
std::string take_log();

// 按钮的显示名（"A".."Menu"；下标越界返回空字符串）。
std::string button_name(int button);

// 按指定状态解析某个手柄按钮的第一个绑定键（沿状态回退链；[menu] 不回退，
// 菜单表里没写的按钮在菜单里就是没有）。电台状态下跳过被当前摇杆方向占用的键
// （0.17.24；DpadLeft 始终保留）。没有绑定或显式禁用返回 false。
bool first_key_for_button_in_state(int state, int button, std::string& label);

// 当前状态（g_state）下某个手柄按钮的第一个绑定键。图标替换用它决定这个按钮
// 该显示哪个键的图标；没有绑定返回 false。
bool first_key_for_button(int button, std::string& label);

// 图标影片 platform_xbsx.input_icons.Main_Button_<N> 的编号 N 对应哪个手柄按钮
// （A=30 B=31 X=32 Y=33 LB=34 LT=35 RB=36 RT=37 Menu=38 View=39 L3=16 R3=25
// 十字 4/5/6/7）。组合图标或不认识的编号返回 -1。
int icon_index_to_button(int index);

}  // namespace ac_keymap
