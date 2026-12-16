// 输入屏蔽：键盘 / 鼠标原始输入 / XInput / GameInput 的钩子。
#include "ac_common.hpp"
#include "ac_radio_guard.hpp"


// ---------------------------------------------------------------------------
// 钩子
// ---------------------------------------------------------------------------

GetAsyncKeyStateFn g_real_get_async_key = nullptr;
GetKeyStateFn g_real_get_key_state = nullptr;
GetKeyboardStateFn g_real_get_keyboard_state = nullptr;
GetRawInputDataFn g_real_get_raw_input_data = nullptr;
GetRawInputBufferFn g_real_get_raw_input_buffer = nullptr;
XInputGetStateFn g_real_xinput_get_state = nullptr;
XInputGetStateFn g_real_xinput_get_state_ex = nullptr;
XInputGetKeystrokeFn g_real_xinput_get_keystroke = nullptr;
XInputGetCapabilitiesFn g_real_xinput_get_capabilities = nullptr;
// 0.17.22 电台菜单保护：vise-menu 的 XInput 直连路径会用这个 VISE 导出拿到真实手柄，
// 它绕过 XInputGetState 的 detour；要拦菜单的组合键就必须把它也挂上。
XInputGetStateFn g_real_xinput_get_raw_state = nullptr;
using SdlGetGamepadButtonFn = bool (*)(void*, int);
SdlGetGamepadButtonFn g_real_sdl_get_gamepad_button = nullptr;
std::atomic<unsigned long long> g_radio_guard_blocks{0};
std::atomic<bool> g_radio_guard_raw_hooked{false};
std::atomic<bool> g_radio_guard_sdl_hooked{false};

std::atomic<std::uint32_t> g_packet{1};
// 诊断计数：游戏（非白名单调用方）在屏蔽中读手柄的次数，以及真正叠上映射的次数。
std::atomic<unsigned long long> g_xinput_block_calls{0};
std::atomic<unsigned long long> g_xinput_state_ex_calls{0};
std::atomic<unsigned long long> g_xinput_caps_calls{0};
std::atomic<unsigned long long> g_xinput_caps_blocked{0};
std::atomic<unsigned long long> g_keymap_applied{0};
// 屏蔽中游戏侧读键盘 / 读原始输入的次数（按设备类型分开），用来判断它到底走哪条输入路径。
std::atomic<unsigned long long> g_kb_calls{0};
std::atomic<unsigned long long> g_kb_block_calls{0};
std::atomic<unsigned long long> g_raw_seen{0};
std::atomic<unsigned long long> g_raw_kbd_calls{0};
std::atomic<unsigned long long> g_raw_mouse_calls{0};
std::atomic<unsigned long long> g_raw_mouse_pass{0};
std::atomic<unsigned long long> g_raw_hid_calls{0};
std::atomic<unsigned long long> g_raw_buffer_calls{0};
// DirectInput 鼠标（左右键的第三条可能的来路）与窗口鼠标按键消息的计数。
std::atomic<unsigned long long> g_dinput_state_calls{0};
std::atomic<unsigned long long> g_dinput_buttons_zeroed{0};
std::atomic<unsigned long long> g_msg_peek_calls{0};
std::atomic<unsigned long long> g_msg_dropped{0};
// 窗口消息过滤器是否真的装上（0.13.8 之前被 || 短路掉过一次，专门留个计数）。
std::atomic<bool> g_msg_filter_installed{false};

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

// 键盘被挡掉的调用点（按模块归类）：用来确认到底是谁的按键被挡了。
CallerSlot g_kb_callers[8];

void note_blocked_key_caller(void* address) {
    if (address == nullptr) {
        return;
    }
    for (CallerSlot& slot : g_kb_callers) {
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

bool blocking() {
    return g_rt.block.load(std::memory_order_relaxed);
}

// 世界还没起来（启动器主菜单 / 载入中）就不屏蔽键盘：那时候没人读手柄，
// 我们合成的 pad 没人接，挡住只会让菜单死掉。键盘要留给菜单导航。
bool block_input() {
    return blocking() && g_rt.world_ready.load(std::memory_order_relaxed);
}

// 鼠标按键不受 world_ready 影响：启动器把鼠标左键当手柄 A 用（点一下直接进游戏），
// 玩家没在 [menu] 里配鼠标键，就不该让左键替它做决定。
bool block_mouse() {
    return blocking();
}

bool is_mouse_button_vk(int vk) {
    return vk >= VK_LBUTTON && vk <= VK_XBUTTON2;
}

HMODULE module_for_address(void* address) {
    if (address == nullptr) {
        return nullptr;
    }
    HMODULE module = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(address), &module) == 0 ||
        module == nullptr) {
        return nullptr;
    }
    return module;
}

bool is_allowed_caller(void* address) {
    const HMODULE module = module_for_address(address);
    if (module == nullptr) {
        return false;
    }
    return module == g_rt.menu_module.load(std::memory_order_relaxed) ||
           module == g_rt.core_module.load(std::memory_order_relaxed) ||
           module == g_self_module;
}

// 0.17.22：电台状态一直按住 DpadLeft，而切电台的 RB 常被映射成键盘键（用户是 E）。
// VISE 菜单同时把 RB+DpadLeft 当作开关热键、LB+DpadRight 当作备用开关，如果菜单能读
// 到真实手柄，切一次电台就会弹出菜单，状态被切到 [menu]，[radio] 的摇杆配置也随之
// 失效。这里只在“电台状态 + 菜单未打开 + 调用方是菜单模块”时屏蔽肩键，游戏照常拿到
// RB/LB；F4 打开菜单后 menu_visible=true，菜单内的肩键导航不受影响。
bool radio_menu_guard_active() {
    return ac_keymap::state() == ac_keymap::State::Radio &&
           !g_rt.menu_visible.load(std::memory_order_relaxed);
}

bool is_radio_menu_caller(void* caller) {
    if (!radio_menu_guard_active()) {
        return false;
    }
    const HMODULE menu = g_rt.menu_module.load(std::memory_order_relaxed);
    return menu != nullptr && module_for_address(caller) == menu;
}

void clear_radio_guard_xinput_shoulders(void* state, void* caller) {
    if (state == nullptr || !is_radio_menu_caller(caller)) {
        return;
    }
    auto* buttons = reinterpret_cast<std::uint16_t*>(static_cast<std::uint8_t*>(state) + 4);
    const std::uint16_t before = *buttons;
    const std::uint16_t after = ac_radio_guard::clear_xinput_shoulders(before);
    if (after == before) {
        return;
    }
    *buttons = after;
    g_radio_guard_blocks.fetch_add(1, std::memory_order_relaxed);
}

// 菜单开关热键（vise-menu 的 toggle_vk 默认 F4，Insert 作备用）永远放行：
// 屏蔽是为了不让游戏看到按键，不是把玩家锁在菜单外面。菜单模块认错/没认出来时，
// 这几颗键也不受影响。
bool is_menu_toggle_key(int vk) {
    return vk == VK_F4 || vk == VK_INSERT;
}

// F1-F20 预留给其它操作（模组菜单/工具等），既不允许绑定到 keymap，
// 也不能在屏蔽时被清掉：游戏和其它工具必须始终看得到它们。
bool is_reserved_key(int vk) {
    return vk >= VK_F1 && vk <= VK_F20;
}

SHORT WINAPI detour_get_async_key_state(int vk) {
    void* caller = _ReturnAddress();
    g_kb_calls.fetch_add(1, std::memory_order_relaxed);
    const bool block = block_input() || (block_mouse() && is_mouse_button_vk(vk));
    if (block && !is_menu_toggle_key(vk) && !is_reserved_key(vk) &&
        !is_allowed_caller(caller)) {
        g_kb_block_calls.fetch_add(1, std::memory_order_relaxed);
        note_blocked_key_caller(caller);
        return 0;
    }
    return g_real_get_async_key != nullptr ? g_real_get_async_key(vk) : 0;
}

SHORT WINAPI detour_get_key_state(int vk) {
    void* caller = _ReturnAddress();
    g_kb_calls.fetch_add(1, std::memory_order_relaxed);
    const bool block = block_input() || (block_mouse() && is_mouse_button_vk(vk));
    if (block && !is_menu_toggle_key(vk) && !is_reserved_key(vk) &&
        !is_allowed_caller(caller)) {
        g_kb_block_calls.fetch_add(1, std::memory_order_relaxed);
        note_blocked_key_caller(caller);
        return 0;
    }
    return g_real_get_key_state != nullptr ? g_real_get_key_state(vk) : 0;
}

BOOL WINAPI detour_get_keyboard_state(PBYTE keys) {
    void* caller = _ReturnAddress();
    g_kb_calls.fetch_add(1, std::memory_order_relaxed);
    const BOOL ok = g_real_get_keyboard_state != nullptr ? g_real_get_keyboard_state(keys)
                                                          : FALSE;
    if (keys == nullptr || is_allowed_caller(caller)) {
        return ok;
    }
    if (block_input()) {
        g_kb_block_calls.fetch_add(1, std::memory_order_relaxed);
        note_blocked_key_caller(caller);
        // 整块清掉，但把菜单热键和 F1-F20 的状态留下：overlay/其它工具有时用
        // GetKeyboardState 轮询，F1-F20 预留给它们，屏蔽不能碰。
        BYTE reserved[VK_F20 - VK_F1 + 1]{};
        for (int vk = VK_F1; vk <= VK_F20; ++vk) {
            reserved[vk - VK_F1] = keys[vk];
        }
        const BYTE toggle_f4 = keys[VK_F4];
        const BYTE toggle_insert = keys[VK_INSERT];
        std::memset(keys, 0, 256);
        for (int vk = VK_F1; vk <= VK_F20; ++vk) {
            keys[vk] = reserved[vk - VK_F1];
        }
        keys[VK_F4] = toggle_f4;
        keys[VK_INSERT] = toggle_insert;
    } else if (block_mouse()) {
        // 世界还没起（启动器菜单）：键盘照常，鼠标按键清掉。
        for (int vk = VK_LBUTTON; vk <= VK_XBUTTON2; ++vk) {
            keys[vk] = 0;
        }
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
    if (command == RID_INPUT) {
        g_raw_seen.fetch_add(1, std::memory_order_relaxed);
    }
    // 鼠标输入是物理输入，先喂给按键映射（屏蔽时也要喂，不然轮盘键会失灵）。
    if (result != static_cast<UINT>(-1) && command == RID_INPUT && data != nullptr) {
        feed_raw_mouse(static_cast<const RAWINPUT*>(data));
    }
    const bool key_blocked = block_input() && !is_allowed_caller(caller);
    const bool mouse_blocked = block_mouse() && !is_allowed_caller(caller);
    if (key_blocked || mouse_blocked) {
        if (command == RID_INPUT && data != nullptr) {
            const DWORD type = static_cast<const RAWINPUT*>(data)->header.dwType;
            if (type == RIM_TYPEKEYBOARD) {
                if (!key_blocked) {
                    return result;
                }
                if (is_reserved_key(static_cast<const RAWINPUT*>(data)->data.keyboard.VKey)) {
                    return result;  // F1-F20 原样放行给游戏和其它工具。
                }
                g_raw_kbd_calls.fetch_add(1, std::memory_order_relaxed);
            } else if (type == RIM_TYPEMOUSE) {
                if (!mouse_blocked) {
                    return result;
                }
                g_raw_mouse_calls.fetch_add(1, std::memory_order_relaxed);
                // 原生 1:1 的备用通路：look_pull 挂不上时，把鼠标位移原样放行（只清按键和
                // 滚轮），让游戏自己的视角计算去吃这段位移；按键屏蔽照旧，摇杆不再重复推。
                if (ac_keymap::native_aim() &&
                    !g_look_hooked.load(std::memory_order_acquire)) {
                    auto* mouse_raw = static_cast<RAWINPUT*>(data);
                    mouse_raw->data.mouse.usButtonFlags = 0;
                    mouse_raw->data.mouse.usButtonData = 0;
                    g_raw_mouse_pass.fetch_add(1, std::memory_order_relaxed);
                    return result;
                }
            } else if (type == RIM_TYPEHID) {
                if (!key_blocked) {
                    return result;
                }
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
    const bool key_blocked = block_input() && !is_allowed_caller(caller);
    const bool mouse_blocked = block_mouse() && !is_allowed_caller(caller);
    if (key_blocked || mouse_blocked) {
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
    if ((key_blocked || mouse_blocked) && data != nullptr && size != nullptr &&
        result != static_cast<UINT>(-1) && *size >= sizeof(RAWINPUTHEADER)) {
        // 键盘条目按 VKey 过滤：F1-F20 保留（预留给其它操作），其余键盘键被
        // 屏蔽；鼠标按键/滚轮永远清掉；HID 条目在屏蔽时照旧丢弃。删掉的条目用
        // memmove 压紧，最后把字节数和条目数一起改掉。
        const bool native_aim_pass =
            ac_keymap::native_aim() && !g_look_hooked.load(std::memory_order_acquire);
        auto* base = reinterpret_cast<unsigned char*>(data);
        const UINT total = *size;
        UINT offset = 0;
        UINT out = 0;
        UINT out_count = 0;
        UINT mouse_bytes = 0;
        bool reserved_kept = false;
        while (offset + sizeof(RAWINPUTHEADER) <= total) {
            auto* input = reinterpret_cast<RAWINPUT*>(base + offset);
            const UINT entry_size = input->header.dwSize;
            if (entry_size < sizeof(RAWINPUTHEADER) || entry_size > total - offset) {
                break;
            }
            const DWORD type = input->header.dwType;
            bool keep = true;
            if (type == RIM_TYPEKEYBOARD) {
                if (key_blocked) {
                    if (is_reserved_key(input->data.keyboard.VKey)) {
                        reserved_kept = true;
                    } else {
                        keep = false;
                    }
                }
            } else if (type == RIM_TYPEMOUSE) {
                if (mouse_blocked) {
                    input->data.mouse.usButtonFlags = 0;
                    input->data.mouse.usButtonData = 0;
                }
                if (key_blocked && !native_aim_pass) {
                    keep = false;
                }
            } else if (key_blocked) {
                keep = false;
            }
            if (keep) {
                if (out != offset) {
                    std::memmove(base + out, base + offset, entry_size);
                }
                out += entry_size;
                ++out_count;
                if (type == RIM_TYPEMOUSE) {
                    mouse_bytes += entry_size;
                }
            }
            offset += entry_size;
        }
        if (out_count == 0 || (key_blocked && !reserved_kept && !native_aim_pass)) {
            *size = 0;
            return 0;
        }
        *size = out;
        if (key_blocked && native_aim_pass && mouse_bytes > 0) {
            g_raw_mouse_pass.fetch_add(mouse_bytes, std::memory_order_relaxed);
        }
        return out_count;
    }
    if (key_blocked) {
        // 原生 1:1 备用通路：位移放行、只清按键，让游戏自己的视角计算吃这段位移。
        if (ac_keymap::native_aim() && !g_look_hooked.load(std::memory_order_acquire) &&
            data != nullptr && size != nullptr && *size > 0 && *size <= 128) {
            g_raw_mouse_pass.fetch_add(*size, std::memory_order_relaxed);
            return result;
        }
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

// 诊断：把“游戏实际看到的按钮位”每次变化的时刻记进环形缓冲。按键按住却反复
// 触发时，看这里就能分清是我们的输出在抖，还是游戏自己把一次按下当成了多次。
std::atomic<unsigned> g_pad_change_count{0};
std::atomic<long long> g_pad_change_ring[8] = {};
std::atomic<std::uint16_t> g_pad_last_buttons{0};

void note_pad_buttons(void* state) {
    if (state == nullptr) {
        return;
    }
    const auto value = *reinterpret_cast<std::uint16_t*>(static_cast<std::uint8_t*>(state) + 4);
    if (g_pad_last_buttons.exchange(value, std::memory_order_relaxed) == value) {
        return;
    }
    const unsigned slot = g_pad_change_count.fetch_add(1, std::memory_order_relaxed) & 7u;
    const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now().time_since_epoch())
                             .count();
    g_pad_change_ring[slot].store(ms, std::memory_order_relaxed);
}

unsigned pad_change_count() {
    return g_pad_change_count.load(std::memory_order_relaxed);
}

long long pad_change_at(unsigned newest_index) {
    const unsigned count = g_pad_change_count.load(std::memory_order_relaxed);
    if (newest_index >= count || newest_index >= 8u) {
        return -1;
    }
    const unsigned slot = (count - 1u - newest_index) & 7u;
    return g_pad_change_ring[slot].load(std::memory_order_relaxed);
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
    if (block_input() && !allowed) {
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
            note_pad_buttons(state);
        }
        return ERROR_SUCCESS;
    }
    const DWORD result = g_real_xinput_get_state != nullptr
                             ? g_real_xinput_get_state(index, state)
                             : ERROR_DEVICE_NOT_CONNECTED;
    if (result == ERROR_SUCCESS) {
        clear_radio_guard_xinput_shoulders(state, caller);
    }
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
    if (block_input() && !allowed) {
        g_xinput_state_ex_calls.fetch_add(1, std::memory_order_relaxed);
        note_blocked_caller(caller);
        if (index != 0) {
            return ERROR_DEVICE_NOT_CONNECTED;
        }
        if (state != nullptr) {
            std::memset(state, 0, 16);
            apply_keymap_state(state);
            *static_cast<DWORD*>(state) = g_packet.fetch_add(1, std::memory_order_relaxed) + 1;
            note_pad_buttons(state);
        }
        return ERROR_SUCCESS;
    }
    const DWORD result = g_real_xinput_get_state_ex != nullptr
                             ? g_real_xinput_get_state_ex(index, state)
                             : ERROR_DEVICE_NOT_CONNECTED;
    if (result == ERROR_SUCCESS) {
        clear_radio_guard_xinput_shoulders(state, caller);
    }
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
    if (block_input() && !is_allowed_caller(caller)) {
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
    if (block_input() && !allowed) {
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

// VISE 导出的“原始 XInput 状态”（vise_xinput_get_raw_state）：菜单的 XInput 直连路径
// 优先走它，绕过上面的 XInputGetState detour，所以它也要做一次电台肩键过滤。
DWORD WINAPI detour_xinput_get_raw_state(DWORD index, void* state) {
    void* caller = _ReturnAddress();
    const DWORD result = g_real_xinput_get_raw_state != nullptr
                             ? g_real_xinput_get_raw_state(index, state)
                             : ERROR_DEVICE_NOT_CONNECTED;
    if (result == ERROR_SUCCESS) {
        clear_radio_guard_xinput_shoulders(state, caller);
    }
    return result;
}

// SDL3 手柄读取：函数本体在 SDL3.dll，但菜单路径是 vise-menu.asi 直接调用它，所以
// _ReturnAddress() 落在菜单模块内，is_radio_menu_caller 认得出；这条路径读的是 SDL 按钮枚举。
bool detour_sdl_get_gamepad_button(void* gamepad, int button) {
    void* caller = _ReturnAddress();
    const bool radio = ac_keymap::state() == ac_keymap::State::Radio;
    const bool menu_visible = g_rt.menu_visible.load(std::memory_order_relaxed);
    if (ac_radio_guard::block_sdl_button(button, radio, menu_visible) &&
        is_radio_menu_caller(caller)) {
        g_radio_guard_blocks.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    return g_real_sdl_get_gamepad_button != nullptr
               ? g_real_sdl_get_gamepad_button(gamepad, button)
               : false;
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

// 可选钩子：导出不存在时不报错（例如没有 VISE 输入代理的 xinput1_4 就没有 raw 导出）。
bool hook_export_optional(HMODULE module, const char* name, void* detour, void** original) {
    if (module == nullptr) {
        return false;
    }
    void* target = reinterpret_cast<void*>(GetProcAddress(module, name));
    if (target == nullptr) {
        return false;
    }
    const MH_STATUS status = MH_CreateHook(target, detour, original);
    if (status != MH_OK) {
        log("advance_control: 可选钩子 %s 失败（MinHook %d）", name, static_cast<int>(status));
        return false;
    }
    if (g_hook_target_count >= 24) {
        MH_RemoveHook(target);
        log("advance_control: 钩子目标已满，跳过 %s", name);
        return false;
    }
    g_hook_targets[g_hook_target_count++] = target;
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

// SDL3 可能在插件初始化之后才被菜单加载，所以每次 tick 都检查一次；已挂上就早退。
// MinHook 在 install_hooks() 里已初始化，hooks_ok 为真才尝试。
void ensure_menu_guard_hooks() {
    if (!g_rt.hooks_ok || g_radio_guard_sdl_hooked.load(std::memory_order_relaxed)) {
        return;
    }
    HMODULE sdl = GetModuleHandleW(L"SDL3.dll");
    if (sdl == nullptr) {
        return;
    }
    void* target = reinterpret_cast<void*>(GetProcAddress(sdl, "SDL_GetGamepadButton"));
    if (target == nullptr) {
        return;
    }
    if (g_hook_target_count >= 24) {
        return;
    }
    const MH_STATUS status =
        MH_CreateHook(target, reinterpret_cast<void*>(&detour_sdl_get_gamepad_button),
                      reinterpret_cast<void**>(&g_real_sdl_get_gamepad_button));
    if (status != MH_OK) {
        static std::atomic<bool> failure_logged{false};
        if (!failure_logged.exchange(true, std::memory_order_relaxed)) {
            log("advance_control: 电台菜单保护挂钩 SDL_GetGamepadButton 失败（MinHook %d）",
                static_cast<int>(status));
        }
        return;
    }
    g_hook_targets[g_hook_target_count++] = target;
    MH_EnableHook(target);
    g_radio_guard_sdl_hooked.store(true, std::memory_order_relaxed);
    log("advance_control: 电台菜单保护：已挂钩 SDL_GetGamepadButton");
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
    bool pad_raw = false;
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
        pad_raw = hook_export_optional(xinput, "vise_xinput_get_raw_state",
                                       reinterpret_cast<void*>(&detour_xinput_get_raw_state),
                                       reinterpret_cast<void**>(&g_real_xinput_get_raw_state));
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

    const bool messages = install_message_filter();
    const bool any_key = keys_async || keys_state || keyboard || raw_data || raw_buffer ||
                         messages;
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
    g_radio_guard_raw_hooked.store(pad_raw, std::memory_order_relaxed);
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
    g_radio_guard_raw_hooked.store(false, std::memory_order_relaxed);
    g_radio_guard_sdl_hooked.store(false, std::memory_order_relaxed);
    // 只拆卸输入钩子：相机钩子独立存在，MH_DisableHook(MH_ALL_HOOKS) 会把它一起关掉。
    for (int i = 0; i < g_hook_target_count; ++i) {
        MH_DisableHook(g_hook_targets[i]);
        MH_RemoveHook(g_hook_targets[i]);
    }
    g_hook_target_count = 0;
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
    if (ok && state != nullptr && block_mouse()) {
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
    if (states == nullptr || written == 0 || !block_mouse()) {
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
bool patch_vtable_slot(void** slot, void* replacement, void** original);
using DirectInput8CreateFn = HRESULT(WINAPI*)(HINSTANCE, DWORD, const IID&, void**, IUnknown*);
DirectInput8CreateFn g_real_dinput8_create = nullptr;

// 设备的 GetDeviceState：鼠标缓冲里 lX/lY/lZ 占前 12 字节，按键从偏移 12 开始
// （DIMOUSESTATE 4 个键、DIMOUSESTATE2 8 个键）。只在 16..64 字节的缓冲上动手，
// 键盘的 256 字节状态表不会被误伤。
using DInputGetDeviceStateFn = HRESULT(STDMETHODCALLTYPE*)(void*, DWORD, void*);
DInputGetDeviceStateFn g_real_dinput_get_device_state = nullptr;

HRESULT STDMETHODCALLTYPE detour_dinput_get_device_state(void* self, DWORD size, void* data) {
    void* caller = _ReturnAddress();
    const HRESULT result = g_real_dinput_get_device_state != nullptr
                               ? g_real_dinput_get_device_state(self, size, data)
                               : E_FAIL;
    if (SUCCEEDED(result) && data != nullptr && size >= 16 && size <= 64 && block_mouse() &&
        !is_allowed_caller(caller)) {
        auto* bytes = static_cast<std::uint8_t*>(data);
        DWORD count = size - 12;
        if (count > 8) {
            count = 8;
        }
        std::memset(bytes + 12, 0, count);
        g_dinput_buttons_zeroed.fetch_add(1, std::memory_order_relaxed);
    }
    g_dinput_state_calls.fetch_add(1, std::memory_order_relaxed);
    return result;
}

using DInputCreateDeviceFn = HRESULT(STDMETHODCALLTYPE*)(void*, const GUID&, void**, IUnknown*);
DInputCreateDeviceFn g_real_dinput_create_device = nullptr;
std::atomic<bool> g_dinput_interface_patched{false};
std::atomic<bool> g_dinput_device_patched{false};

HRESULT STDMETHODCALLTYPE detour_dinput_create_device(void* self, const GUID& guid, void** device,
                                                      IUnknown* outer) {
    const HRESULT result = g_real_dinput_create_device != nullptr
                               ? g_real_dinput_create_device(self, guid, device, outer)
                               : E_FAIL;
    if (SUCCEEDED(result) && device != nullptr && *device != nullptr &&
        !g_dinput_device_patched.exchange(true)) {
        void** vtable = *reinterpret_cast<void***>(*device);
        if (vtable != nullptr &&
            patch_vtable_slot(&vtable[9],
                              reinterpret_cast<void*>(&detour_dinput_get_device_state),
                              reinterpret_cast<void**>(&g_real_dinput_get_device_state))) {
            log("输入: 已接管 DirectInput 的 GetDeviceState —— 屏蔽中鼠标按键清零");
        }
    }
    return result;
}

HRESULT WINAPI detour_dinput8_create(HINSTANCE instance, DWORD version, const IID& iid,
                                     void** out, IUnknown* outer) {
    g_dinput8_calls.fetch_add(1, std::memory_order_relaxed);
    std::call_once(g_dinput_log_once, []() {
        log("输入: 游戏调用了 DirectInput8Create（鼠标/手柄可能走 dinput8）");
    });
    if (g_real_dinput8_create == nullptr) {
        return E_FAIL;
    }
    const HRESULT result = g_real_dinput8_create(instance, version, iid, out, outer);
    if (SUCCEEDED(result) && out != nullptr && *out != nullptr &&
        !g_dinput_interface_patched.exchange(true)) {
        void** vtable = *reinterpret_cast<void***>(*out);
        if (vtable != nullptr &&
            patch_vtable_slot(&vtable[3],
                              reinterpret_cast<void*>(&detour_dinput_create_device),
                              reinterpret_cast<void**>(&g_real_dinput_create_device))) {
            log("输入: 已接管 DirectInput 接口的 CreateDevice");
        }
    }
    return result;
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
// 窗口鼠标按键消息（WM_LBUTTONDOWN 一类）
//
// 最后一条可疑来路：如果游戏是从窗口消息里拿“鼠标按下了”，前面的原始输入与
// GetAsyncKeyState 屏蔽都拦不住。这里只丢按下/抬起/双击这几种，鼠标移动、
// 滚轮、键盘消息全部原样放行；白名单调用方（菜单）不受影响。
// ---------------------------------------------------------------------------

using PeekMessageFn = BOOL(WINAPI*)(LPMSG, HWND, UINT, UINT, UINT);
using GetMessageFn = BOOL(WINAPI*)(LPMSG, HWND, UINT, UINT);
PeekMessageFn g_real_peek_message_w = nullptr;
PeekMessageFn g_real_peek_message_a = nullptr;
GetMessageFn g_real_get_message_w = nullptr;
GetMessageFn g_real_get_message_a = nullptr;

bool blocked_mouse_message(UINT message) {
    switch (message) {
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
    case WM_RBUTTONDBLCLK:
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
    case WM_MBUTTONDBLCLK:
    case WM_XBUTTONDOWN:
    case WM_XBUTTONUP:
    case WM_XBUTTONDBLCLK:
        return true;
    default:
        return false;
    }
}

BOOL WINAPI detour_peek_message_w(LPMSG msg, HWND hwnd, UINT filter_min, UINT filter_max,
                                  UINT remove) {
    void* caller = _ReturnAddress();
    g_msg_peek_calls.fetch_add(1, std::memory_order_relaxed);
    for (int guard = 0; guard < 64; ++guard) {
        const BOOL got =
            g_real_peek_message_w != nullptr ? g_real_peek_message_w(msg, hwnd, filter_min,
                                                                     filter_max, remove)
                                             : FALSE;
        if (!got || msg == nullptr || (remove & PM_REMOVE) == 0 || !block_mouse() ||
            is_allowed_caller(caller) || !blocked_mouse_message(msg->message)) {
            return got;
        }
        g_msg_dropped.fetch_add(1, std::memory_order_relaxed);
    }
    return FALSE;
}

BOOL WINAPI detour_peek_message_a(LPMSG msg, HWND hwnd, UINT filter_min, UINT filter_max,
                                  UINT remove) {
    void* caller = _ReturnAddress();
    g_msg_peek_calls.fetch_add(1, std::memory_order_relaxed);
    for (int guard = 0; guard < 64; ++guard) {
        const BOOL got =
            g_real_peek_message_a != nullptr ? g_real_peek_message_a(msg, hwnd, filter_min,
                                                                     filter_max, remove)
                                             : FALSE;
        if (!got || msg == nullptr || (remove & PM_REMOVE) == 0 || !block_mouse() ||
            is_allowed_caller(caller) || !blocked_mouse_message(msg->message)) {
            return got;
        }
        g_msg_dropped.fetch_add(1, std::memory_order_relaxed);
    }
    return FALSE;
}

BOOL WINAPI detour_get_message_w(LPMSG msg, HWND hwnd, UINT filter_min, UINT filter_max) {
    void* caller = _ReturnAddress();
    g_msg_peek_calls.fetch_add(1, std::memory_order_relaxed);
    for (int guard = 0; guard < 64; ++guard) {
        const BOOL got = g_real_get_message_w != nullptr
                             ? g_real_get_message_w(msg, hwnd, filter_min, filter_max)
                             : FALSE;
        if (got == 0 || got == static_cast<BOOL>(-1) || msg == nullptr || !block_mouse() ||
            is_allowed_caller(caller) || msg->message == WM_QUIT ||
            !blocked_mouse_message(msg->message)) {
            return got;
        }
        g_msg_dropped.fetch_add(1, std::memory_order_relaxed);
    }
    return FALSE;
}

BOOL WINAPI detour_get_message_a(LPMSG msg, HWND hwnd, UINT filter_min, UINT filter_max) {
    void* caller = _ReturnAddress();
    g_msg_peek_calls.fetch_add(1, std::memory_order_relaxed);
    for (int guard = 0; guard < 64; ++guard) {
        const BOOL got = g_real_get_message_a != nullptr
                             ? g_real_get_message_a(msg, hwnd, filter_min, filter_max)
                             : FALSE;
        if (got == 0 || got == static_cast<BOOL>(-1) || msg == nullptr || !block_mouse() ||
            is_allowed_caller(caller) || msg->message == WM_QUIT ||
            !blocked_mouse_message(msg->message)) {
            return got;
        }
        g_msg_dropped.fetch_add(1, std::memory_order_relaxed);
    }
    return FALSE;
}

bool install_message_filter() {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32 == nullptr) {
        return false;
    }
    const bool w = hook_export(user32, "PeekMessageW",
                               reinterpret_cast<void*>(&detour_peek_message_w),
                               reinterpret_cast<void**>(&g_real_peek_message_w));
    const bool a = hook_export(user32, "PeekMessageA",
                               reinterpret_cast<void*>(&detour_peek_message_a),
                               reinterpret_cast<void**>(&g_real_peek_message_a));
    const bool gw = hook_export(user32, "GetMessageW",
                                reinterpret_cast<void*>(&detour_get_message_w),
                                reinterpret_cast<void**>(&g_real_get_message_w));
    const bool ga = hook_export(user32, "GetMessageA",
                                reinterpret_cast<void*>(&detour_get_message_a),
                                reinterpret_cast<void**>(&g_real_get_message_a));
    if (w || a || gw || ga) {
        g_msg_filter_installed.store(true, std::memory_order_relaxed);
        log("输入: 已挂窗口鼠标按键过滤器");
        return true;
    }
    return false;
}
