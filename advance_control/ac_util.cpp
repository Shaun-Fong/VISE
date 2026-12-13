// advance_control.asi 的公共工具：日志、路径、INI。
//
// 这里只放和具体功能无关的胶水；hooks / 菜单 / 图标各自一个文件。
#include "ac_common.hpp"

Runtime g_rt;
HMODULE g_self_module = nullptr;
std::wstring g_ini_path;

// 图标 / 状态开关（ini、菜单、图标代码共享）。
std::atomic<bool> g_trace_enabled{false};
std::atomic<bool> g_test_inplace{false};
std::atomic<bool> g_icon_keep_original{false};
std::atomic<int> g_test_image_mode{3};
std::atomic<int> g_test_cell_override{0};
std::atomic<bool> g_state_debug{true};

bool read_guarded(const void* source, void* destination, std::size_t size) noexcept {
    __try {
        std::memcpy(destination, source, size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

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

const char* kind_name(int kind) {    switch (kind) {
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
