// 电台状态下的菜单组合键保护：只屏蔽 VISE 菜单读到的左右肩键，游戏仍拿到 RB/LB。
//
// 菜单默认用 RB+DpadLeft 开关（另有 LB+DpadRight）。电台本身要求一直按住 DpadLeft，
// 切换电台的 RB 又常映射成键盘键；如果菜单还能读到肩键，按一次切台就会呼出菜单，
// 状态被切到 [menu]，电台自己的摇杆配置也跟着失效。0.17.22 起在电台状态且菜单尚未
// 打开时，菜单调用方读到的肩键一律按未按下处理；F4 打开菜单后（menu_visible=true）
// 立即恢复，菜单内的肩键导航不受影响。
#pragma once

#include <cstdint>

namespace ac_radio_guard {

constexpr std::uint16_t kXInputShoulderMask = 0x0300;  // XINPUT_GAMEPAD_LEFT/RIGHT_SHOULDER
constexpr int kSdlButtonLeftShoulder = 9;              // SDL_GAMEPAD_BUTTON_LEFT_SHOULDER
constexpr int kSdlButtonRightShoulder = 10;            // SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER

// 电台开启且 VISE 菜单没有打开时，才需要屏蔽菜单的肩键读取。
inline bool active(bool radio_state, bool menu_visible) noexcept {
    return radio_state && !menu_visible;
}

// 菜单的 SDL 按钮读取：只有左右肩键和“电台已开、菜单没开”同时成立才拦截。
inline bool block_sdl_button(int button, bool radio_state, bool menu_visible) noexcept {
    return active(radio_state, menu_visible) &&
           (button == kSdlButtonLeftShoulder || button == kSdlButtonRightShoulder);
}

// XInput 按钮位清掉左右肩键；其余按钮、十字键和摇杆保持原样。
inline std::uint16_t clear_xinput_shoulders(std::uint16_t buttons) noexcept {
    return static_cast<std::uint16_t>(buttons & static_cast<std::uint16_t>(~kXInputShoulderMask));
}

}  // namespace ac_radio_guard
