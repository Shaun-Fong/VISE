// keymap.cpp —— keymap.ini 的解析与键盘采样。实现说明见 keymap.hpp。

#include "keymap.hpp"

#include <windows.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

namespace ac_keymap {
namespace {

using std::size_t;

constexpr std::uint16_t kButtonBits[kButtonCount] = {
    0x1000,  // A
    0x2000,  // B
    0x4000,  // X
    0x8000,  // Y
    0x0100,  // LB
    0x0200,  // RB
    0x0000,  // LT（走扳机，不用位）
    0x0000,  // RT
    0x0040,  // LS
    0x0080,  // RS
    0x0001,  // DpadUp
    0x0002,  // DpadDown
    0x0004,  // DpadLeft
    0x0008,  // DpadRight
    0x0020,  // View
    0x0010,  // Menu
};

struct Binding {
    std::vector<int> keys;
    // “X = none”：这个状态里显式不映射，不再往回退表找。
    bool disabled = false;

    bool empty() const { return keys.empty(); }
};

constexpr int kStickCount = 8;

struct Table {
    Binding bindings[kButtonCount];
    Binding sticks[kStickCount];
};

// [mouse]：鼠标移动 → 右摇杆（视角）。游戏把摇杆当“转向速度”，
// 每帧按鼠标位移给一个偏转量，累计转角就和鼠标总位移成正比。
struct MouseConfig {
    bool right_stick = false;
    int sensitivity = 100;  // 百分比；100 = 约 20 像素/帧 打满
    bool invert_y = false;
    // NativeAim：不推摇杆，直接把鼠标计数注入游戏视角（弧度/计数），做到真正 1:1。
    // 水平/垂直分开给灵敏度：有人习惯水平快、垂直慢（压枪）。
    bool native_aim = false;
    float aim_sensitivity_x = 0.0015f;  // 弧度/计数，左右（vodka 的默认值）
    float aim_sensitivity_y = 0.0015f;  // 弧度/计数，上下
};

// [analog]：把数字按键的扳机做成“按得越久压得越深”，松开慢慢回位。
struct AnalogConfig {
    bool lt = false;
    bool rt = false;
    int ramp_ms = 250;     // 从 0 压到满的时间
    int release_ms = 120;  // 松开后回到 0 的时间
};

struct Layout {
    Table tables[kStateCount];
    Binding sticks[kStickCount];
    bool present[kStateCount] = {};  // 段是否在文件里出现过（缺省时按回退规则借用别的表）
    MouseConfig mouse;
    AnalogConfig analog;
};

// 键盘侧特殊“键”：滚轮。0x100 起避开 VK 范围。
constexpr int kWheelUp = 0x100;
constexpr int kWheelDown = 0x101;

// 某一状态表缺省时借用的表（和自己的下标相同表示没有回退）。
constexpr int kFallback[kStateCount] = {
    static_cast<int>(State::OnFoot),      // on_foot
    static_cast<int>(State::OnFoot),      // aiming
    static_cast<int>(State::OnFoot),      // melee
    static_cast<int>(State::VehicleLand), // vehicle_land
    static_cast<int>(State::VehicleAir),  // vehicle_air
    static_cast<int>(State::VehicleLand), // bicycle
    static_cast<int>(State::OnFoot),      // swimming
    static_cast<int>(State::OnFoot),      // parachute
    static_cast<int>(State::Menu),        // menu（主菜单/暂停菜单，缺省时自己兜底）
    static_cast<int>(State::OnFoot),      // phone（手机 UI：缺省时沿用步行表，写了的逐键覆盖）
    static_cast<int>(State::OnFoot),      // radio（实际基态由 set_radio_base_state 动态指定）
};

std::mutex g_mutex;
Layout g_layout;
std::atomic<bool> g_loaded{false};
std::wstring g_loaded_path;
FILETIME g_loaded_stamp{};

std::atomic<int> g_state{0};
// 电台状态进入前所在的表。getDefinition/图标查询会在非 tick 线程读，所以用原子量。
std::atomic<int> g_radio_base_state{static_cast<int>(State::OnFoot)};
KeyStateFn g_key_state = nullptr;

// 任一状态的回退目标；电台状态不用静态 kFallback，改用进入时冻结的基态。
int radio_fallback_index(int state) {
    if (state == static_cast<int>(State::Radio)) {
        const int base = g_radio_base_state.load(std::memory_order_relaxed);
        if (base >= 0 && base < kStateCount && base != static_cast<int>(State::Radio)) {
            return base;
        }
        return static_cast<int>(State::OnFoot);
    }
    if (state < 0 || state >= kStateCount) {
        return 0;
    }
    return kFallback[state];
}

std::atomic<std::uint32_t> g_pad_bits{0};
std::atomic<std::uint64_t> g_pad_axes{0};
std::atomic<bool> g_stick_active{false};

// 最近一次采样的时间（steady_clock 纳秒）。frame() 发现缓存太旧就当场重采样：
// 手柄状态是游戏每帧读的（实测 200+ 次/秒），而 tick 只有几十 Hz，光靠 tick
// 采样会把两次 tick 之间的快速点按整段丢掉，表现就是“按很多次才响应一次”。
std::atomic<long long> g_last_refresh_ns{0};

// 每个按钮的上报统计：按下边缘次数 / 按下帧数（只在 g_mutex 里读写）。
// 诊断里能看出按键到底有没有到我们这层：edge 数对上实际按了几次，就说明映射没问题，
// edge 数偏少就是采样丢了，帧数远大于 edge 数是按键被粘住。
unsigned g_button_edges[kButtonCount]{};
unsigned g_button_frames[kButtonCount]{};
bool g_button_last[kButtonCount]{};

// 滚轮累计量（由 raw input 钩子线程写入，update() 每帧取走一次）。正=向上。
std::atomic<long long> g_wheel_accum{0};

// 鼠标位移累计量（raw input 线程写入，update() 每帧取走）。
std::atomic<int> g_mouse_dx{0};
std::atomic<int> g_mouse_dy{0};

// [mouse] NativeAim 的配置与“钩子已生效”标志（load() 成功后写入，任意线程可读）。
std::atomic<bool> g_native_aim_cfg{false};
std::atomic<bool> g_native_aim_active{false};
std::atomic<float> g_aim_sensitivity_x{0.0015f};
std::atomic<float> g_aim_sensitivity_y{0.0015f};
std::atomic<bool> g_mouse_invert_y{false};

// 模拟扳机的当前值（只在 update() 的 tick 线程里读写，和 g_layout 共用 g_mutex）。
double g_trigger_value[2] = {0.0, 0.0};
std::chrono::steady_clock::time_point g_last_update{};

std::mutex g_log_mutex;
std::string g_log;

void set_log(std::string message) {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    g_log = std::move(message);
}

const char kStateNames[kStateCount][16] = {
    "步行", "瞄准", "近战", "地面载具", "空中载具", "自行车", "游泳", "降落伞", "菜单", "手机", "电台",
};

const char kStateKeys[kStateCount][16] = {
    "on_foot", "aiming",   "melee",     "vehicle_land", "vehicle_air",
    "bicycle", "swimming", "parachute", "menu",         "phone",
    "radio",
};

std::string trim(const std::string& text) {
    size_t begin = 0;
    size_t end = text.size();
    while (begin < end) {
        const unsigned char c = static_cast<unsigned char>(text[begin]);
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
            break;
        }
        ++begin;
    }
    while (end > begin) {
        const unsigned char c = static_cast<unsigned char>(text[end - 1]);
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
            break;
        }
        --end;
    }
    return text.substr(begin, end - begin);
}

std::string upper(std::string text) {
    for (char& c : text) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }
    return text;
}

// 键名 / 选项名比较时去掉空格、下划线和制表符：
// `Left Shift`、`left_shift`、`LEFTSHIFT` 都当成同一个名字。
std::string compact(std::string text) {
    std::string result;
    result.reserve(text.size());
    for (const char c : text) {
        if (c != ' ' && c != '_' && c != '\t') {
            result.push_back(c);
        }
    }
    return result;
}

int parse_number(const std::string& text) {
    int value = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') {
            return -1;
        }
        value = value * 10 + (c - '0');
        if (value > 9999) {
            return -1;
        }
    }
    return value;
}

int key_from_name(const std::string& raw) {
    std::string name = upper(trim(raw));
    if (name.size() > 1) {
        name = compact(std::move(name));
    }
    if (name.empty() || name == "NONE") {
        return 0;
    }
    if (name == "WHEELUP") {
        return kWheelUp;
    }
    if (name == "WHEELDOWN") {
        return kWheelDown;
    }
    if (name.size() == 1) {
        const char c = name[0];
        if (c >= 'A' && c <= 'Z') {
            return c;
        }
        if (c >= '0' && c <= '9') {
            return c;
        }
        switch (c) {
            case ';': return VK_OEM_1;
            case '=': return VK_OEM_PLUS;
            case ',': return VK_OEM_COMMA;
            case '-': return VK_OEM_MINUS;
            case '.': return VK_OEM_PERIOD;
            case '/': return VK_OEM_2;
            case '`': return VK_OEM_3;
            case '[': return VK_OEM_4;
            case '\\': return VK_OEM_5;
            case ']': return VK_OEM_6;
            case '\'': return VK_OEM_7;
            default: return 0;
        }
    }
    if (name.size() >= 2 && name.size() <= 4 && name[0] == 'F') {
        const int number = parse_number(name.substr(1));
        // F1-F20 预留给其它操作，不允许绑定；F21-F24 仍可绑定。
        if (number >= 21 && number <= 24) {
            return VK_F1 + number - 1;
        }
    }
    if (name.rfind("NUMPAD", 0) == 0) {
        const int number = parse_number(name.substr(6));
        if (number >= 0 && number <= 9) {
            return VK_NUMPAD0 + number;
        }
    }
    struct NamedKey {
        const char* name;
        int vk;
    };
    static const NamedKey kNamed[] = {
        {"BACKSPACE", VK_BACK},      {"BKSP", VK_BACK},         {"BACK", VK_BACK},
        {"TAB", VK_TAB},
        {"ENTER", VK_RETURN},        {"RETURN", VK_RETURN},
        {"SHIFT", VK_SHIFT},
        {"LSHIFT", VK_LSHIFT},       {"RSHIFT", VK_RSHIFT},     {"CTRL", VK_CONTROL},
        {"LEFTSHIFT", VK_LSHIFT},    {"RIGHTSHIFT", VK_RSHIFT},
        {"LEFTCONTROL", VK_LCONTROL}, {"RIGHTCONTROL", VK_RCONTROL},
        {"LEFTALT", VK_LMENU},       {"RIGHTALT", VK_RMENU},
        {"CONTROL", VK_CONTROL},     {"LCTRL", VK_LCONTROL},    {"RCTRL", VK_RCONTROL},
        {"ALT", VK_MENU},            {"LALT", VK_LMENU},        {"RALT", VK_RMENU},
        {"PAUSE", VK_PAUSE},         {"CAPSLOCK", VK_CAPITAL},  {"ESC", VK_ESCAPE},
        {"ESCAPE", VK_ESCAPE},       {"SPACE", VK_SPACE},       {"PGUP", VK_PRIOR},
        {"PAGEUP", VK_PRIOR},        {"PGDN", VK_NEXT},         {"PAGEDOWN", VK_NEXT},
        {"END", VK_END},             {"HOME", VK_HOME},         {"LEFT", VK_LEFT},
        {"UP", VK_UP},               {"RIGHT", VK_RIGHT},       {"DOWN", VK_DOWN},
        {"INSERT", VK_INSERT},       {"INS", VK_INSERT},        {"DELETE", VK_DELETE},
        {"DEL", VK_DELETE},          {"LWIN", VK_LWIN},         {"RWIN", VK_RWIN},
        {"APPS", VK_APPS},           {"MULTIPLY", VK_MULTIPLY}, {"ADD", VK_ADD},
        {"SUBTRACT", VK_SUBTRACT},   {"DECIMAL", VK_DECIMAL},   {"DIVIDE", VK_DIVIDE},
        {"SEMICOLON", VK_OEM_1},     {"PLUS", VK_OEM_PLUS},     {"COMMA", VK_OEM_COMMA},
        {"MINUS", VK_OEM_MINUS},     {"PERIOD", VK_OEM_PERIOD}, {"SLASH", VK_OEM_2},
        {"TILDE", VK_OEM_3},         {"GRAVE", VK_OEM_3},       {"LBRACKET", VK_OEM_4},
        {"BACKSLASH", VK_OEM_5},     {"RBRACKET", VK_OEM_6},    {"QUOTE", VK_OEM_7},
        {"APOSTROPHE", VK_OEM_7},    {"MOUSE1", VK_LBUTTON},    {"LMB", VK_LBUTTON},
        {"MOUSE2", VK_RBUTTON},      {"RMB", VK_RBUTTON},       {"MOUSE3", VK_MBUTTON},
        {"MMB", VK_MBUTTON},         {"MOUSE4", VK_XBUTTON1},   {"MOUSE5", VK_XBUTTON2},
    };
    for (const NamedKey& entry : kNamed) {
        if (name == entry.name) {
            return entry.vk;
        }
    }
    return 0;
}

int button_from_name(const std::string& raw) {
    const std::string name = upper(trim(raw));
    if (name == "A") return kA;
    if (name == "B") return kB;
    if (name == "X") return kX;
    if (name == "Y") return kY;
    if (name == "LB" || name == "L1") return kLeftShoulder;
    if (name == "RB" || name == "R1") return kRightShoulder;
    if (name == "LT" || name == "L2") return kLeftTrigger;
    if (name == "RT" || name == "R2") return kRightTrigger;
    if (name == "LS" || name == "L3") return kLeftThumb;
    if (name == "RS" || name == "R3") return kRightThumb;
    if (name == "DPADUP" || name == "UP") return kDpadUp;
    if (name == "DPADDOWN" || name == "DOWN") return kDpadDown;
    if (name == "DPADLEFT" || name == "LEFT") return kDpadLeft;
    if (name == "DPADRIGHT" || name == "RIGHT") return kDpadRight;
    if (name == "VIEW" || name == "BACK" || name == "SELECT") return kView;
    if (name == "MENU" || name == "START") return kMenu;
    return -1;
}

int stick_from_name(const std::string& raw) {
    const std::string name = upper(trim(raw));
    if (name == "LSUP") return 0;
    if (name == "LSDOWN") return 1;
    if (name == "LSLEFT") return 2;
    if (name == "LSRIGHT") return 3;
    if (name == "RSUP") return 4;
    if (name == "RSDOWN") return 5;
    if (name == "RSLEFT") return 6;
    if (name == "RSRIGHT") return 7;
    return -1;
}

int state_from_name(const std::string& raw) {
    // 段名允许 on_foot / ONFOOT / on-foot / "on foot" 这些写法：先把分隔符去掉。
    std::string name;
    for (const char c : upper(trim(raw))) {
        if (c != '_' && c != '-' && c != ' ') {
            name.push_back(c);
        }
    }
    for (int i = 0; i < kStateCount; ++i) {
        std::string key;
        for (const char c : std::string(kStateKeys[i])) {
            if (c != '_' && c != '-' && c != ' ') {
                key.push_back(static_cast<char>(c - 'a' + 'A'));
            }
        }
        if (name == key) {
            return i;
        }
    }
    if (name == "FOOT" || name == "ONFOOT") return static_cast<int>(State::OnFoot);
    if (name == "AIM") return static_cast<int>(State::Aiming);
    if (name == "VEHICLE" || name == "GROUND" || name == "VEHICLEWATER" || name == "VEHICLELAND") {
        return static_cast<int>(State::VehicleLand);
    }
    if (name == "AIR" || name == "PLANE" || name == "HELI") return static_cast<int>(State::VehicleAir);
    if (name == "BIKE") return static_cast<int>(State::Bicycle);
    if (name == "SWIM") return static_cast<int>(State::Swimming);
    if (name == "CHUTE" || name == "PARACHUTE") return static_cast<int>(State::Parachute);
    if (name == "MENU" || name == "MAINMENU" || name == "LAUNCHER" || name == "PAUSE" ||
        name == "PAUSEMENU" || name == "FRONTEND") {
        return static_cast<int>(State::Menu);
    }
    if (name == "PHONE" || name == "MOBILE" || name == "CELL" || name == "CELLPHONE" ||
        name == "HANDSET") {
        return static_cast<int>(State::Phone);
    }
    if (name == "RADIO" || name == "RADIOMENU" || name == "RADIOWHEEL" || name == "STATION" ||
        name == "STATIONS") {
        return static_cast<int>(State::Radio);
    }
    return -1;
}

std::string to_utf8(const std::wstring& text) {
    if (text.empty()) {
        return {};
    }
    const int length = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                                           nullptr, 0, nullptr, nullptr);
    if (length <= 0) {
        return {};
    }
    std::string result(static_cast<size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), result.data(), length,
                        nullptr, nullptr);
    return result;
}

bool split_values(const std::string& text, int& vk) {
    vk = key_from_name(text);
    return vk != 0;
}

bool is_reserved_function_key(const std::string& raw) {
    std::string name = upper(trim(raw));
    if (name.size() > 1) {
        name = compact(std::move(name));
    }
    if (name.size() < 2 || name.size() > 4 || name[0] != 'F') {
        return false;
    }
    const int number = parse_number(name.substr(1));
    return number >= 1 && number <= 20;
}

bool parse_text(const std::string& text, Layout& layout, size_t& count, std::string& warnings) {
    bool ok = true;
    int section = -1;  // -1 无、-2 sticks、>=0 状态表
    int line_number = 0;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t end = text.find('\n', pos);
        if (end == std::string::npos) {
            end = text.size();
        }
        std::string line = text.substr(pos, end - pos);
        pos = end + 1;
        ++line_number;

        const size_t hash = line.find_first_of("#;");
        if (hash != std::string::npos) {
            line.resize(hash);
        }
        const size_t slash = line.find("//");
        if (slash != std::string::npos) {
            line.resize(slash);
        }
        line = trim(line);
        if (line.empty()) {
            continue;
        }
        if (line.front() == '[') {
            const size_t close = line.find(']');
            if (close == std::string::npos) {
                warnings += "第 " + std::to_string(line_number) + " 行：段名缺少 ]；";
                section = -1;
                continue;
            }
            const std::string name = line.substr(1, close - 1);
            const std::string upper_name = upper(trim(name));
            if (upper_name == "STICKS") {
                section = -2;
            } else if (upper_name == "MOUSE") {
                section = -3;
            } else if (upper_name == "ANALOG") {
                section = -4;
            } else {
                section = state_from_name(name);
                if (section < 0) {
                    warnings += "第 " + std::to_string(line_number) + " 行：未知段 [" + name + "]；";
                } else {
                    layout.present[section] = true;
                }
            }
            continue;
        }
        if (section == -1) {
            continue;
        }
        const size_t equal = line.find('=');
        if (equal == std::string::npos) {
            warnings += "第 " + std::to_string(line_number) + " 行：缺少 =；";
            continue;
        }
        const std::string left = trim(line.substr(0, equal));
        const std::string right = trim(line.substr(equal + 1));

        if (section == -3 || section == -4) {
            // [mouse] / [analog]：键 = 值，不是按键绑定。
            const std::string key_name = compact(upper(left));
            const int number = std::atoi(right.c_str());
            if (section == -3) {
                if (key_name == "RIGHTSTICK" || key_name == "RS") {
                    layout.mouse.right_stick = (right != "0");
                } else if (key_name == "SENSITIVITY" || key_name == "SENS") {
                    layout.mouse.sensitivity = (number >= 1) ? number : 100;
                } else if (key_name == "INVERTY") {
                    layout.mouse.invert_y = (right != "0");
                } else if (key_name == "NATIVE" || key_name == "NATIVE AIM" || key_name == "NATIVEAIM") {
                    layout.mouse.native_aim = (right != "0");
                } else if (key_name == "AIMSENSITIVITY" || key_name == "AIMSENS") {
                    const double value = std::atof(right.c_str());
                    const float parsed =
                        (value >= 0.0001) ? static_cast<float>(value) : 0.0015f;
                    layout.mouse.aim_sensitivity_x = parsed;
                    layout.mouse.aim_sensitivity_y = parsed;
                } else if (key_name == "AIMSENSITIVITYX" || key_name == "AIMSENSX" ||
                           key_name == "AIMSENSITIVITY H" || key_name == "AIMSENSH" ||
                           key_name == "AIMSENSITIVITYH") {
                    const double value = std::atof(right.c_str());
                    layout.mouse.aim_sensitivity_x =
                        (value >= 0.0001) ? static_cast<float>(value) : 0.0015f;
                } else if (key_name == "AIMSENSITIVITYY" || key_name == "AIMSENSY" ||
                           key_name == "AIMSENSITIVITY V" || key_name == "AIMSENSV" ||
                           key_name == "AIMSENSITIVITYV") {
                    const double value = std::atof(right.c_str());
                    layout.mouse.aim_sensitivity_y =
                        (value >= 0.0001) ? static_cast<float>(value) : 0.0015f;
                } else {
                    warnings += "第 " + std::to_string(line_number) + " 行：未知鼠标选项 " + left + "；";
                    ok = false;
                }
            } else {
                if (key_name == "LT") {
                    layout.analog.lt = (right != "0");
                } else if (key_name == "RT") {
                    layout.analog.rt = (right != "0");
                } else if (key_name == "RAMPMS") {
                    layout.analog.ramp_ms = (number >= 1 && number <= 3000) ? number : 250;
                } else if (key_name == "RELEASEMS") {
                    layout.analog.release_ms = (number >= 1 && number <= 3000) ? number : 120;
                } else {
                    warnings += "第 " + std::to_string(line_number) + " 行：未知扳机选项 " + left + "；";
                    ok = false;
                }
            }
            continue;
        }

        Binding* binding = nullptr;
        if (section == -2) {
            const int index = stick_from_name(left);
            if (index < 0) {
                warnings += "第 " + std::to_string(line_number) + " 行：未知摇杆方向 " + left + "；";
                continue;
            }
            binding = &layout.sticks[index];
        } else {
            const int stick = stick_from_name(left);
            if (stick >= 0) {
                binding = &layout.tables[section].sticks[stick];
            } else {
                const int index = button_from_name(left);
                if (index < 0) {
                    warnings += "第 " + std::to_string(line_number) + " 行：未知按钮 " + left + "；";
                    ok = false;
                    continue;
                }
                binding = &layout.tables[section].bindings[index];
            }
        }
        if (right.empty()) {
            continue;  // 留空 = 沿用回退表/全局 [sticks] 里的映射
        }
        {
            const std::string flag = compact(upper(right));
            if (flag == "NONE" || flag == "DISABLED" || flag == "DISABLE") {
                binding->disabled = true;  // 显式不映射，不再往回退表找
                continue;
            }
        }
        size_t at = 0;
        while (at <= right.size()) {
            size_t comma = right.find(',', at);
            if (comma == std::string::npos) {
                comma = right.size();
            }
            const std::string token = trim(right.substr(at, comma - at));
            at = comma + 1;
            if (token.empty()) {
                continue;
            }
            int vk = 0;
            if (!split_values(token, vk)) {
                if (is_reserved_function_key(token)) {
                    warnings += "第 " + std::to_string(line_number) + " 行：按键 " + token +
                                " 是保留键（F1-F20 不能绑定）；";
                } else {
                    warnings += "第 " + std::to_string(line_number) + " 行：未知按键 " + token +
                                "；";
                }
                ok = false;
                continue;
            }
            bool exists = false;
            for (const int have : binding->keys) {
                if (have == vk) {
                    exists = true;
                    break;
                }
            }
            if (!exists) {
                binding->keys.push_back(vk);
                ++count;
            }
        }
    }
    return ok;
}

bool read_file(const std::wstring& path, std::string& out) {
    std::ifstream file(path.c_str(), std::ios::binary);
    if (!file) {
        return false;
    }
    file.seekg(0, std::ios::end);
    const std::streamoff size = file.tellg();
    if (size < 0 || size > 1024 * 1024) {
        return false;
    }
    file.seekg(0, std::ios::beg);
    out.resize(static_cast<size_t>(size));
    if (size > 0) {
        file.read(out.data(), size);
    }
    return true;
}

bool fetch_stamp(const std::wstring& path, FILETIME& stamp) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) {
        return false;
    }
    stamp = data.ftLastWriteTime;
    return true;
}

std::size_t count_layout(const Layout& layout) {
    size_t count = 0;
    for (const Table& table : layout.tables) {
        for (const Binding& binding : table.bindings) {
            count += binding.keys.size();
        }
        for (const Binding& binding : table.sticks) {
            count += binding.keys.size();
        }
    }
    for (const Binding& binding : layout.sticks) {
        count += binding.keys.size();
    }
    return count;
}

}  // namespace

void set_key_state_fn(KeyStateFn fn) {
    g_key_state = fn;
}

bool load(const std::wstring& path) {
    std::string text;
    if (!read_file(path, text)) {
        set_log("按键映射: 读不到 " + to_utf8(path));
        return false;
    }
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF) {
        text.erase(0, 3);
    }
    Layout layout;
    size_t count = 0;
    std::string warnings;
    if (!parse_text(text, layout, count, warnings)) {
        set_log("按键映射: keymap.ini 有错，保留上一份；" + warnings);
        return false;
    }

    FILETIME stamp{};
    fetch_stamp(path, stamp);

    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_native_aim_cfg.store(layout.mouse.native_aim, std::memory_order_relaxed);
        g_aim_sensitivity_x.store(layout.mouse.aim_sensitivity_x, std::memory_order_relaxed);
        g_aim_sensitivity_y.store(layout.mouse.aim_sensitivity_y, std::memory_order_relaxed);
        g_mouse_invert_y.store(layout.mouse.invert_y, std::memory_order_relaxed);
        g_layout = std::move(layout);
        g_loaded.store(true, std::memory_order_relaxed);
        g_loaded_path = path;
        g_loaded_stamp = stamp;
    }
    std::string message = "按键映射: 已加载 keymap.ini，共 " + std::to_string(count) + " 条绑定";
    if (count == 0) {
        message += "（还没有填写任何按键）";
    }
    if (!warnings.empty()) {
        message += "；";
        message += warnings;
    }
    set_log(std::move(message));
    return true;
}

bool reload_if_changed() {
    std::wstring path;
    FILETIME stamp{};
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (!g_loaded.load(std::memory_order_relaxed)) {
            return false;
        }
        path = g_loaded_path;
        stamp = g_loaded_stamp;
    }
    FILETIME current{};
    if (!fetch_stamp(path, current)) {
        return false;
    }
    if (current.dwLowDateTime == stamp.dwLowDateTime && current.dwHighDateTime == stamp.dwHighDateTime) {
        return false;
    }
    return load(path);
}

void force_reload() {
    std::wstring path;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        path = g_loaded_path;
    }
    if (path.empty()) {
        set_log("按键映射: 还没加载过 keymap.ini");
        return;
    }
    load(path);
}

bool loaded() {
    return g_loaded.load(std::memory_order_relaxed);
}

std::size_t binding_count() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return count_layout(g_layout);
}

const std::wstring& path() {
    return g_loaded_path;
}

void set_state(State state) {
    const int next = static_cast<int>(state);
    g_state.store(next, std::memory_order_relaxed);
}

State state() {
    return static_cast<State>(g_state.load());
}

const char* state_name(State state) {
    const int index = static_cast<int>(state);
    if (index < 0 || index >= kStateCount) {
        return "未知";
    }
    return kStateNames[index];
}

const char* state_key(State state) {
    const int index = static_cast<int>(state);
    if (index < 0 || index >= kStateCount) {
        return "unknown";
    }
    return kStateKeys[index];
}

void set_radio_base_state(State state) {
    const int next = static_cast<int>(state);
    if (next < 0 || next >= kStateCount || state == State::Radio) {
        return;
    }
    g_radio_base_state.store(next, std::memory_order_relaxed);
}

State radio_base_state() {
    return static_cast<State>(radio_fallback_index(static_cast<int>(State::Radio)));
}

void feed_wheel(int delta) {
    if (delta != 0) {
        g_wheel_accum.fetch_add(delta, std::memory_order_relaxed);
    }
}

void feed_mouse(int dx, int dy) {
    if (dx != 0) {
        g_mouse_dx.fetch_add(dx, std::memory_order_relaxed);
    }
    if (dy != 0) {
        g_mouse_dy.fetch_add(dy, std::memory_order_relaxed);
    }
}

bool native_aim() {
    return g_native_aim_cfg.load(std::memory_order_relaxed);
}

float aim_sensitivity_x() {
    return g_aim_sensitivity_x.load(std::memory_order_relaxed);
}

float aim_sensitivity_y() {
    return g_aim_sensitivity_y.load(std::memory_order_relaxed);
}

bool mouse_invert_y() {
    return g_mouse_invert_y.load(std::memory_order_relaxed);
}

void set_native_aim_active(bool on) {
    g_native_aim_active.store(on, std::memory_order_relaxed);
}

bool native_aim_active() {
    return g_native_aim_active.load(std::memory_order_relaxed);
}

const char kButtonNames[kButtonCount][10] = {
    "A", "B", "X", "Y", "LB", "RB", "LT", "RT", "LS", "RS", "DpadUp", "DpadDown", "DpadLeft", "DpadRight", "View", "Menu",
};

std::string key_label(int key) {
    if (key == kWheelUp) {
        return "WheelUp";
    }
    if (key == kWheelDown) {
        return "WheelDown";
    }
    if (key >= 'A' && key <= 'Z') {
        return std::string(1, static_cast<char>(key));
    }
    if (key >= '0' && key <= '9') {
        return std::string(1, static_cast<char>(key));
    }
    if (key >= VK_F1 && key <= VK_F24) {
        char buffer[8];
        std::snprintf(buffer, sizeof(buffer), "F%d", key - VK_F1 + 1);
        return buffer;
    }
    switch (key) {
        case VK_SPACE: return "Space";
        case VK_RETURN: return "Enter";
        case VK_TAB: return "Tab";
        case VK_ESCAPE: return "Esc";
        case VK_BACK: return "Backspace";
        case VK_DELETE: return "Delete";
        case VK_INSERT: return "Insert";
        case VK_HOME: return "Home";
        case VK_END: return "End";
        case VK_PRIOR: return "PageUp";
        case VK_NEXT: return "PageDown";
        case VK_UP: return "Up";
        case VK_DOWN: return "Down";
        case VK_LEFT: return "Left";
        case VK_RIGHT: return "Right";
        case VK_SHIFT: return "Shift";
        case VK_LSHIFT: return "LShift";
        case VK_RSHIFT: return "RShift";
        case VK_CONTROL: return "Ctrl";
        case VK_LCONTROL: return "LCtrl";
        case VK_RCONTROL: return "RCtrl";
        case VK_MENU: return "Alt";
        case VK_LMENU: return "LAlt";
        case VK_RMENU: return "RAlt";
        case VK_CAPITAL: return "CapsLock";
        case VK_LBUTTON: return "Mouse1";
        case VK_RBUTTON: return "Mouse2";
        case VK_MBUTTON: return "Mouse3";
        case VK_XBUTTON1: return "Mouse4";
        case VK_XBUTTON2: return "Mouse5";
        default: break;
    }
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "VK%02X", key & 0xFF);
    return buffer;
}

// 每个按钮单独解析“当前状态该用哪张表”：本表写了就用本表；“= none”是显式禁用
// （不再往上找）；留空就沿回退链找上一张写了这个按钮的表。
// 以前是“整张表替换”：用户只要写了 [melee] 段，没写到的按钮就整片失效——
// 按 R 打出近战（X=近战）以后，蹲下、手电、地图全跟着失灵，看起来就是按键时好时坏。
struct ResolvedBinding {
    const Binding* binding = nullptr;
    int source = -1;  // 真正提供这条映射的状态表；-1=没有，-2=全局 [sticks]
};

ResolvedBinding resolve_binding(int table_index, int button) {
    if (table_index < 0 || table_index >= kStateCount || button < 0 || button >= kButtonCount) {
        return {};
    }
    if (table_index == static_cast<int>(State::Radio)) {
        // 电台界面里按着的是 DpadLeft 本身：切换状态时不能把它换掉，始终沿用进入前
        // 的基态绑定。View/Menu 用来关界面/导航，也没必要参与重映射，直接不给键。
        if (button == kDpadLeft) {
            table_index = radio_fallback_index(table_index);
        } else if (button == kView || button == kMenu) {
            return {};
        }
    }
    int walk = table_index;
    for (int guard = 0; guard < kStateCount; ++guard) {
        const Binding& candidate = g_layout.tables[walk].bindings[button];
        if (candidate.disabled) {
            return {};
        }
        if (!candidate.empty()) {
            return {&candidate, walk};
        }
        const int next = radio_fallback_index(walk);
        if (next == walk) {
            break;
        }
        walk = next;
    }
    return {};
}

constexpr int kGlobalStickSource = -2;

// 按当前状态解析一个摇杆方向：先沿状态回退链找（none 立即关闭），
// 全链都没写才用全局 [sticks] 兜底（全局写 none 也关闭）。
ResolvedBinding resolve_stick(int table_index, int direction) {
    if (table_index < 0 || table_index >= kStateCount || direction < 0 || direction >= kStickCount) {
        return {};
    }
    int walk = table_index;
    for (int guard = 0; guard < kStateCount; ++guard) {
        const Binding& candidate = g_layout.tables[walk].sticks[direction];
        if (candidate.disabled) {
            return {};
        }
        if (!candidate.empty()) {
            return {&candidate, walk};
        }
        const int next = radio_fallback_index(walk);
        if (next == walk) {
            break;
        }
        walk = next;
    }
    const Binding& fallback = g_layout.sticks[direction];
    if (fallback.disabled || fallback.empty()) {
        return {};
    }
    return {&fallback, kGlobalStickSource};
}

// 0.17.24：电台状态里摇杆方向优先。同一键如果既被当前电台的某个摇杆方向使用，又绑定
// 了按钮，按钮侧就不再响应它——例如 [vehicle_land] 的 W/S 继承成 RT/LT，而 [radio]
// 又把 W/S 写成 RSUp/RSDown，之前一次按键会同时压扳机和推摇杆。DpadLeft 是按住打开/
// 保持电台的那个键，始终按基态解析，不参与这个屏蔽。
bool button_key_allowed_in_state(int table_index, int button, int vk) {
    if (table_index != static_cast<int>(State::Radio) || button == kDpadLeft || vk == 0) {
        return true;
    }
    for (int direction = 0; direction < kStickCount; ++direction) {
        const ResolvedBinding resolved = resolve_stick(table_index, direction);
        const Binding* binding = resolved.binding;
        if (binding == nullptr || binding->empty()) {
            continue;
        }
        for (const int stick_key : binding->keys) {
            if (stick_key == vk) {
                return false;
            }
        }
    }
    return true;
}

std::string describe() {
    const PadFrame pad = frame();
    int current = g_state.load();
    if (current < 0 || current >= kStateCount) {
        current = 0;
    }
    std::string out = std::string("state=") + kStateKeys[current] + " (" + kStateNames[current] + ")";
    if (!g_loaded.load(std::memory_order_relaxed) || g_key_state == nullptr) {
        out += " loaded=0";
        return out;
    }

    std::lock_guard<std::mutex> lock(g_mutex);
    std::array<signed char, 256> cache{};
    cache.fill(-1);
    const long long wheel = g_wheel_accum.load(std::memory_order_relaxed);
    const auto down = [&cache, wheel](int vk) -> bool {
        if (vk == kWheelUp) {
            return wheel > 0;
        }
        if (vk == kWheelDown) {
            return wheel < 0;
        }
        if (vk <= 0 || vk > 255) {
            return false;
        }
        signed char& slot = cache[static_cast<size_t>(vk)];
        if (slot < 0) {
            slot = (g_key_state(vk) & 0x8000) != 0 ? 1 : 0;
        }
        return slot != 0;
    };

    int table_index = current;
    while (!g_layout.present[table_index]) {
        const int next = radio_fallback_index(table_index);
        if (next == table_index) {
            break;
        }
        table_index = next;
    }
    out += " table=";
    out += kStateKeys[table_index];
    if (current == static_cast<int>(State::Radio)) {
        out += " radio_base=";
        out += kStateKeys[radio_fallback_index(current)];
    }
    out += "\n  cfg: mouse_rs=";
    out += g_layout.mouse.right_stick ? "1" : "0";
    out += " sens=";
    out += std::to_string(g_layout.mouse.sensitivity);
    out += " invert_y=";
    out += g_layout.mouse.invert_y ? "1" : "0";
    out += " analog_lt=";
    out += g_layout.analog.lt ? "1" : "0";
    out += " analog_rt=";
    out += g_layout.analog.rt ? "1" : "0";
    out += " native_aim=";
    out += g_layout.mouse.native_aim ? "1" : "0";
    out += " aim_sens_x=";
    {
        char buffer[32]{};
        std::snprintf(buffer, sizeof(buffer), "%.5f",
                      static_cast<double>(g_layout.mouse.aim_sensitivity_x));
        out += buffer;
    }
    out += " aim_sens_y=";
    {
        char buffer[32]{};
        std::snprintf(buffer, sizeof(buffer), "%.5f",
                      static_cast<double>(g_layout.mouse.aim_sensitivity_y));
        out += buffer;
    }
    out += " native_active=";
    out += g_native_aim_active.load(std::memory_order_relaxed) ? "1" : "0";

    out += "\n  pad:";
    bool any_button = false;
    for (int i = 0; i < kButtonCount; ++i) {
        if (kButtonBits[i] != 0 && (pad.buttons & kButtonBits[i]) != 0) {
            out += ' ';
            out += kButtonNames[i];
            any_button = true;
        }
    }
    if (pad.left_trigger != 0) out += " LT";
    if (pad.right_trigger != 0) out += " RT";
    if (!any_button && pad.left_trigger == 0 && pad.right_trigger == 0) out += " (无)";
    out += " LS=(";
    out += std::to_string(pad.left_x);
    out += ",";
    out += std::to_string(pad.left_y);
    out += ") RS=(";
    out += std::to_string(pad.right_x);
    out += ",";
    out += std::to_string(pad.right_y);
    out += ")";

    out += "\n  stat:";
    bool any_stat = false;
    for (int i = 0; i < kButtonCount; ++i) {
        if (g_button_edges[i] == 0 && g_button_frames[i] == 0) {
            continue;
        }
        out += ' ';
        out += kButtonNames[i];
        out += "=";
        out += std::to_string(g_button_edges[i]);
        out += "(";
        out += std::to_string(g_button_frames[i]);
        out += ")";
        any_stat = true;
    }
    if (!any_stat) {
        out += " (无)";
    }

    out += "\n  bind:";
    for (int i = 0; i < kButtonCount; ++i) {
        const ResolvedBinding resolved = resolve_binding(current, i);
        const Binding* binding = resolved.binding;
        if (binding == nullptr || binding->empty()) {
            continue;
        }
        out += "\n    ";
        out += kButtonNames[i];
        out += " <- ";
        bool first = true;
        for (const int vk : binding->keys) {
            if (!first) out += ", ";
            first = false;
            out += key_label(vk);
            out += down(vk) ? "(1)" : "(0)";
            if (!button_key_allowed_in_state(current, i, vk)) {
                out += "(摇杆占用)";
            }
        }
        if (resolved.source != current) {
            out += " (继承)";
        }
    }

    static const char* const kStickNames[8] = {"LSUp", "LSDown", "LSLeft", "LSRight",
                                               "RSUp", "RSDown", "RSLeft", "RSRight"};
    out += "\n  sticks:";
    for (int i = 0; i < 8; ++i) {
        const ResolvedBinding resolved = resolve_stick(current, i);
        const Binding* binding = resolved.binding;
        if (binding == nullptr || binding->empty()) {
            continue;
        }
        out += "\n    ";
        out += kStickNames[i];
        out += " <- ";
        bool first = true;
        for (const int vk : binding->keys) {
            if (!first) out += ", ";
            first = false;
            out += key_label(vk);
            out += down(vk) ? "(1)" : "(0)";
        }
        if (resolved.source == kGlobalStickSource) {
            out += " (全局 [sticks])";
        } else if (resolved.source != current) {
            out += " (继承)";
        }
    }
    return out;
}

void update() {
    g_last_refresh_ns.store(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                std::chrono::steady_clock::now().time_since_epoch())
                                .count(),
                            std::memory_order_relaxed);
    PadFrame frame_data;
    int current = g_state.load();
    if (current < 0 || current >= kStateCount) {
        current = 0;
    }
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_loaded.load(std::memory_order_relaxed) && g_key_state != nullptr) {
            std::array<signed char, 256> cache{};
            cache.fill(-1);
            const long long wheel = g_wheel_accum.exchange(0, std::memory_order_relaxed);
            const auto down = [&cache, wheel](int vk) -> bool {
                if (vk == kWheelUp) {
                    return wheel > 0;
                }
                if (vk == kWheelDown) {
                    return wheel < 0;
                }
                if (vk <= 0 || vk > 255) {
                    return false;
                }
                signed char& slot = cache[static_cast<size_t>(vk)];
                if (slot < 0) {
                    slot = (g_key_state(vk) & 0x8000) != 0 ? 1 : 0;
                }
                return slot != 0;
            };
            bool lt_held = false;
            bool rt_held = false;
            for (int button = 0; button < kButtonCount; ++button) {
                const ResolvedBinding resolved = resolve_binding(current, button);
                const Binding* binding = resolved.binding;
                if (binding == nullptr || binding->empty()) {
                    continue;
                }
                bool pressed = false;
                for (const int vk : binding->keys) {
                    if (!button_key_allowed_in_state(current, button, vk)) {
                        continue;
                    }
                    if (down(vk)) {
                        pressed = true;
                        break;
                    }
                }
                if (pressed) {
                    ++g_button_frames[button];
                    if (!g_button_last[button]) {
                        ++g_button_edges[button];
                    }
                }
                g_button_last[button] = pressed;
                if (!pressed) {
                    continue;
                }
                if (button == kLeftTrigger) {
                    lt_held = true;
                } else if (button == kRightTrigger) {
                    rt_held = true;
                } else {
                    frame_data.buttons = static_cast<std::uint16_t>(frame_data.buttons | kButtonBits[button]);
                }
            }
            bool ls_left = false;
            bool ls_right = false;
            bool ls_up = false;
            bool ls_down = false;
            bool rs_left = false;
            bool rs_right = false;
            bool rs_up = false;
            bool rs_down = false;
            const auto stick_down = [&down, current](int direction) {
                const ResolvedBinding resolved = resolve_stick(current, direction);
                const Binding* binding = resolved.binding;
                if (binding == nullptr || binding->empty()) {
                    return false;
                }
                for (const int vk : binding->keys) {
                    if (down(vk)) {
                        return true;
                    }
                }
                return false;
            };
            ls_up = stick_down(0);
            ls_down = stick_down(1);
            ls_left = stick_down(2);
            ls_right = stick_down(3);
            rs_up = stick_down(4);
            rs_down = stick_down(5);
            rs_left = stick_down(6);
            rs_right = stick_down(7);
            // 本作实测的摇杆 Y 方向：**正值 = 上（前进）**、负值 = 下（后退）。
            // 0.12.2 曾按部分 XInput 文档改成“负=上”，结果 W 变成往后走；以实测为准。
            if (ls_left) frame_data.left_x = -32767;
            if (ls_right) frame_data.left_x = 32767;
            if (ls_up) frame_data.left_y = 32767;
            if (ls_down) frame_data.left_y = -32767;
            if (rs_left) frame_data.right_x = -32767;
            if (rs_right) frame_data.right_x = 32767;
            if (rs_up) frame_data.right_y = 32767;
            if (rs_down) frame_data.right_y = -32767;
            frame_data.stick_active =
                ls_left || ls_right || ls_up || ls_down || rs_left || rs_right || rs_up || rs_down;

            // 鼠标 → 右摇杆（[mouse] RightStick=1）：每帧把位移换成偏转，
            // 累计转角就和鼠标总位移成正比；键盘摇杆同时按着时取幅度大的一侧。
            const int mouse_dx = g_mouse_dx.exchange(0, std::memory_order_relaxed);
            const int mouse_dy = g_mouse_dy.exchange(0, std::memory_order_relaxed);
            // 原生瞄准生效时不推摇杆：鼠标已经由 look_pull 钩子直接注入视角，
            // 再推一次右摇杆会变成双倍转向。
            const bool native_taking = g_layout.mouse.native_aim &&
                                       g_native_aim_active.load(std::memory_order_relaxed);
            if (g_layout.mouse.right_stick && !native_taking && (mouse_dx != 0 || mouse_dy != 0)) {
                const long long gain = 1600LL * g_layout.mouse.sensitivity / 100;
                long long rx = static_cast<long long>(mouse_dx) * gain;
                long long ry = static_cast<long long>(-mouse_dy) * gain;
                if (g_layout.mouse.invert_y) {
                    ry = -ry;
                }
                if (rx > 32767) rx = 32767;
                if (rx < -32767) rx = -32767;
                if (ry > 32767) ry = 32767;
                if (ry < -32767) ry = -32767;
                const int abs_rx = static_cast<int>(rx < 0 ? -rx : rx);
                const int abs_ry = static_cast<int>(ry < 0 ? -ry : ry);
                const int abs_x = frame_data.right_x < 0 ? -frame_data.right_x : frame_data.right_x;
                const int abs_y = frame_data.right_y < 0 ? -frame_data.right_y : frame_data.right_y;
                if (abs_rx > abs_x) frame_data.right_x = static_cast<std::int16_t>(rx);
                if (abs_ry > abs_y) frame_data.right_y = static_cast<std::int16_t>(ry);
                frame_data.stick_active = true;
            }

            // 模拟扳机（[analog]）：按住时从 0 压到 255，松开按 ReleaseMs 回位；
            // 没开的扳机仍是“按下=满值”。
            const auto now = std::chrono::steady_clock::now();
            double dt = 0.0;
            if (g_last_update.time_since_epoch().count() != 0) {
                dt = std::chrono::duration<double>(now - g_last_update).count();
                if (dt < 0.0) dt = 0.0;
                if (dt > 0.25) dt = 0.25;
            }
            g_last_update = now;
            const auto ramp = [dt](bool held, bool analog, double& value, int ramp_ms, int release_ms) {
                if (!analog) {
                    value = held ? 255.0 : 0.0;
                    return;
                }
                const int up_ms = ramp_ms > 0 ? ramp_ms : 250;
                const int down_ms = release_ms > 0 ? release_ms : 120;
                const double step = held ? 255.0 * dt * 1000.0 / up_ms : -255.0 * dt * 1000.0 / down_ms;
                value += step;
                if (value < 0.0) value = 0.0;
                if (value > 255.0) value = 255.0;
            };
            ramp(lt_held, g_layout.analog.lt, g_trigger_value[0], g_layout.analog.ramp_ms,
                 g_layout.analog.release_ms);
            ramp(rt_held, g_layout.analog.rt, g_trigger_value[1], g_layout.analog.ramp_ms,
                 g_layout.analog.release_ms);
            frame_data.left_trigger = static_cast<std::uint8_t>(g_trigger_value[0] + 0.5);
            frame_data.right_trigger = static_cast<std::uint8_t>(g_trigger_value[1] + 0.5);
        }
    }
    const std::uint32_t bits = static_cast<std::uint32_t>(frame_data.buttons) |
                               (static_cast<std::uint32_t>(frame_data.left_trigger) << 16) |
                               (static_cast<std::uint32_t>(frame_data.right_trigger) << 24);
    const std::uint64_t axes =
        (static_cast<std::uint64_t>(static_cast<std::uint16_t>(frame_data.left_x))) |
        (static_cast<std::uint64_t>(static_cast<std::uint16_t>(frame_data.left_y)) << 16) |
        (static_cast<std::uint64_t>(static_cast<std::uint16_t>(frame_data.right_x)) << 32) |
        (static_cast<std::uint64_t>(static_cast<std::uint16_t>(frame_data.right_y)) << 48);
    g_pad_bits.store(bits, std::memory_order_relaxed);
    g_pad_axes.store(axes, std::memory_order_relaxed);
    g_stick_active.store(frame_data.stick_active, std::memory_order_relaxed);
}

bool sampled_button_down(int button) {
    if (button < 0 || button >= kButtonCount) {
        return false;
    }
    const std::uint32_t bit = kButtonBits[button];
    if (bit == 0) {
        return false;
    }
    return (g_pad_bits.load(std::memory_order_relaxed) & bit) != 0;
}

PadFrame frame() {
    // 手柄状态必须做到“读到的就是最新”：缓存超过 2ms 就当场重采样一次。
    // 只靠 tick 采样时，两次 tick 之间的快速点按会整段丢掉，游戏那边就表现成
    // “按好几次才响应一次”。摇杆是连续量，丢几帧看不出来，按键丢一帧就少一次。
    if (g_loaded.load(std::memory_order_relaxed)) {
        const long long now_ns =
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch())
                .count();
        if (now_ns - g_last_refresh_ns.load(std::memory_order_relaxed) > 2000000LL) {
            update();
        }
    }
    PadFrame result;
    const std::uint32_t bits = g_pad_bits.load(std::memory_order_relaxed);
    const std::uint64_t axes = g_pad_axes.load(std::memory_order_relaxed);
    result.buttons = static_cast<std::uint16_t>(bits);
    result.left_trigger = static_cast<std::uint8_t>(bits >> 16);
    result.right_trigger = static_cast<std::uint8_t>(bits >> 24);
    result.left_x = static_cast<std::int16_t>(axes & 0xFFFFu);
    result.left_y = static_cast<std::int16_t>((axes >> 16) & 0xFFFFu);
    result.right_x = static_cast<std::int16_t>((axes >> 32) & 0xFFFFu);
    result.right_y = static_cast<std::int16_t>((axes >> 48) & 0xFFFFu);
    result.stick_active = g_stick_active.load(std::memory_order_relaxed);
    return result;
}

std::string take_log() {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    std::string result;
    result.swap(g_log);
    return result;
}

std::string button_name(int button) {
    if (button < 0 || button >= kButtonCount) {
        return {};
    }
    return kButtonNames[button];
}

bool first_key_for_button_in_state(int state, int button, std::string& label) {
    if (state < 0 || state >= kStateCount || button < 0 || button >= kButtonCount ||
        !g_loaded.load(std::memory_order_relaxed)) {
        return false;
    }
    std::lock_guard<std::mutex> lock(g_mutex);
    const ResolvedBinding resolved = resolve_binding(state, button);
    if (resolved.binding == nullptr || resolved.binding->keys.empty()) {
        return false;
    }
    for (const int vk : resolved.binding->keys) {
        if (!button_key_allowed_in_state(state, button, vk)) {
            continue;
        }
        label = key_label(vk);
        return true;
    }
    return false;
}

bool first_key_for_button(int button, std::string& label) {
    int state = g_state.load(std::memory_order_relaxed);
    if (state < 0 || state >= kStateCount) {
        state = 0;
    }
    return first_key_for_button_in_state(state, button, label);
}

int icon_index_to_button(int index) {
    // 游戏 input_icons.gfx 的编号（与 core/src/kit_atlas.cpp 的按钮表一致，不是 XInput 顺序）：
    //   4..7  = 十字上/下/左/右
    //   16    = L3，25 = R3
    //   30..37 = A B X Y LB LT RB RT
    //   38    = Menu，39 = View
    // 其余编号是组合方向、双摇杆等图标，不对应单个按钮。
    switch (index) {
        case 30:
            return kA;
        case 31:
            return kB;
        case 32:
            return kX;
        case 33:
            return kY;
        case 34:
            return kLeftShoulder;
        case 35:
            return kLeftTrigger;
        case 36:
            return kRightShoulder;
        case 37:
            return kRightTrigger;
        case 16:
            return kLeftThumb;
        case 25:
            return kRightThumb;
        case 4:
            return kDpadUp;
        case 5:
            return kDpadDown;
        case 6:
            return kDpadLeft;
        case 7:
            return kDpadRight;
        case 39:
            return kView;
        case 38:
            return kMenu;
        default:
            return -1;
    }
}

}  // namespace ac_keymap
