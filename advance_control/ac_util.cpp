// advance_control.asi 的公共工具：日志、路径、INI。
//
// 这里只放和具体功能无关的胶水；hooks / 菜单 / 图标各自一个文件。
#include "ac_common.hpp"

Runtime g_rt;
HMODULE g_self_module = nullptr;
std::wstring g_ini_path;

// 图标 / 状态开关（ini、菜单、图标代码共享）。
std::atomic<bool> g_trace_enabled{false};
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
    if (!g_rt.debug.load(std::memory_order_relaxed)) {
        return;
    }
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
std::wstring data_dir() {
    const std::wstring base = plugin_path(L"advance_control");
    if (base.empty()) {
        return {};
    }
    CreateDirectoryW(base.c_str(), nullptr);
    return base + L"\\";
}
std::wstring data_path(const wchar_t* leaf) {
    const std::wstring dir = data_dir();
    if (dir.empty() || leaf == nullptr) {
        return {};
    }
    std::wstring path = dir + leaf;
    const auto slash = path.find_last_of(L"\\/");
    if (slash != std::wstring::npos && slash + 1 < dir.size()) {
        // leaf 带了子目录：先把子目录建出来。
        const std::wstring parent = path.substr(0, slash);
        CreateDirectoryW(parent.c_str(), nullptr);
    }
    return path;
}
std::wstring icon_dir() {
    const std::wstring dir = data_dir();
    if (dir.empty()) {
        return {};
    }
    const std::wstring path = dir + L"icon";
    CreateDirectoryW(path.c_str(), nullptr);
    return path + L"\\";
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
            // 只有明确的 debug=1 才开；0、空值或其它写法都算关。
            const bool on = value == "1";
            g_rt.debug.store(on, std::memory_order_relaxed);
            g_trace_enabled.store(on, std::memory_order_relaxed);
        } else if (key == "icon_block") {
            // 独立的图标开关（和【高级控制】无关），1 = 启动即为开。
            g_rt.icon_block.store(value == "1", std::memory_order_relaxed);
        } else if (key == "virtual_pad") {
            // 1（默认）= 映射表加载后 0 号槽永远报“已连接”，高级控制可以中途开关；
            // 0 = 只在高级控制打开时伪装已连接（必须启动游戏前就打开高级控制）。
            g_rt.virtual_pad.store(value != "0", std::memory_order_relaxed);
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
