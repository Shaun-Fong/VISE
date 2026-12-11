#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

namespace vise_mnk {

inline constexpr float kSensitivityMin        = 0.10f;
inline constexpr float kSensitivityMax        = 5.00f;
inline constexpr float kSensitivityDefault    = 1.00f;

inline constexpr float kAimSensMultMin        = 0.15f;
inline constexpr float kAimSensMultMax        = 1.50f;
inline constexpr float kAimSensMultDefault    = 0.60f;

inline constexpr float kDeadzoneCompMin       = 0.00f;
inline constexpr float kDeadzoneCompMax       = 0.35f;
inline constexpr float kDeadzoneCompDefault   = 0.14f;

inline constexpr float kMouseSmoothingMin     = 0.00f;
inline constexpr float kMouseSmoothingMax     = 0.80f;
inline constexpr float kMouseSmoothingDefault = 0.35f;

inline constexpr float kWalkScaleMin          = 0.20f;
inline constexpr float kWalkScaleMax          = 0.80f;
inline constexpr float kWalkScaleDefault      = 0.45f;

inline constexpr std::uintmax_t kMaxConfigFileBytes = 256u * 1024u;

struct MnkConfig {
    bool enabled = true;
    bool mouse_look_on_start = false;
    float sensitivity = kSensitivityDefault;
    float aim_sens_mult = kAimSensMultDefault;
    float deadzone_comp = kDeadzoneCompDefault;
    float mouse_smoothing = kMouseSmoothingDefault;
    bool invert_y = false;
    float walk_scale = kWalkScaleDefault;
    bool mouse_wheel_enabled = false;
};

namespace detail {

inline std::string_view trim_ascii(std::string_view sv) noexcept {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) {
        sv.remove_prefix(1u);
    }
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) {
        sv.remove_suffix(1u);
    }
    return sv;
}

inline std::string to_lower_ascii(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (const unsigned char ch : sv) {
        out.push_back(static_cast<char>(std::tolower(ch)));
    }
    return out;
}

[[nodiscard]] inline bool try_parse_bool(std::string_view raw, bool& out) noexcept {
    const std::string lower = to_lower_ascii(trim_ascii(raw));
    if (lower == "1" || lower == "true" || lower == "yes" || lower == "on") {
        out = true;
        return true;
    }
    if (lower == "0" || lower == "false" || lower == "no" || lower == "off") {
        out = false;
        return true;
    }
    return false;
}

inline bool parse_bool(std::string_view raw, bool fallback) noexcept {
    bool parsed = fallback;
    return try_parse_bool(raw, parsed) ? parsed : fallback;
}

inline float clamp_finite(float val, float fallback, float min_val, float max_val) noexcept {
    if (!std::isfinite(val)) {
        return fallback;
    }
    const float clamped = std::clamp(val, min_val, max_val);
    return (clamped == 0.0f) ? 0.0f : clamped;
}

// Locale-independent decimal float parser (handles optional +/- sign and decimal point).
inline float parse_float(std::string_view raw, float fallback, float min_val, float max_val) noexcept {
    const std::string_view s = trim_ascii(raw);
    if (s.empty()) {
        return fallback;
    }

    std::size_t i = 0u;
    bool negative = false;
    if (s[i] == '+') {
        ++i;
    } else if (s[i] == '-') {
        negative = true;
        ++i;
    }
    if (i >= s.size()) {
        return fallback;
    }

    double value = 0.0;
    bool saw_digit = false;
    bool overflowed = false;
    while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
        saw_digit = true;
        if (!overflowed) {
            value = value * 10.0 + static_cast<double>(s[i] - '0');
            if (value > 1e15) {
                overflowed = true;
            }
        }
        ++i;
    }
    if (i < s.size() && s[i] == '.') {
        ++i;
        double frac = 0.1;
        while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
            saw_digit = true;
            if (!overflowed && frac > 0.0) {
                value += static_cast<double>(s[i] - '0') * frac;
                frac *= 0.1;
            }
            ++i;
        }
    }
    if (!saw_digit || i != s.size()) {
        return fallback;
    }
    if (overflowed) {
        return negative ? min_val : max_val;
    }
    if (negative) {
        value = -value;
    }
    const double clamped = std::clamp(value, static_cast<double>(min_val), static_cast<double>(max_val));
    return clamp_finite(static_cast<float>(clamped), fallback, min_val, max_val);
}

// Locale-independent fixed 2-decimal formatter (always emits '.' decimal separator).
inline std::string format_fixed_2(float value) {
    const double d = std::isfinite(value)
        ? std::clamp(static_cast<double>(value), -1e15, 1e15)
        : 0.0;
    const long long scaled = std::llround(d * 100.0);
    const bool neg = (scaled < 0);
    const unsigned long long abs_scaled = neg
        ? static_cast<unsigned long long>(-(scaled + 1)) + 1ull
        : static_cast<unsigned long long>(scaled);
    const unsigned long long whole = abs_scaled / 100ull;
    const unsigned long long frac = abs_scaled % 100ull;
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%s%llu.%02llu", neg ? "-" : "", whole, frac);
    return std::string(buf);
}

} // namespace detail

inline MnkConfig clamp_mnk_config(MnkConfig cfg) noexcept {
    cfg.sensitivity = detail::clamp_finite(
        cfg.sensitivity, kSensitivityDefault, kSensitivityMin, kSensitivityMax);
    cfg.aim_sens_mult = detail::clamp_finite(
        cfg.aim_sens_mult, kAimSensMultDefault, kAimSensMultMin, kAimSensMultMax);
    cfg.deadzone_comp = detail::clamp_finite(
        cfg.deadzone_comp, kDeadzoneCompDefault, kDeadzoneCompMin, kDeadzoneCompMax);
    cfg.mouse_smoothing = detail::clamp_finite(
        cfg.mouse_smoothing, kMouseSmoothingDefault, kMouseSmoothingMin, kMouseSmoothingMax);
    cfg.walk_scale = detail::clamp_finite(
        cfg.walk_scale, kWalkScaleDefault, kWalkScaleMin, kWalkScaleMax);
    return cfg;
}

inline MnkConfig parse_config_text(std::string_view text, bool* out_enabled_explicit = nullptr) {
    if (out_enabled_explicit != nullptr) {
        *out_enabled_explicit = false;
    }
    // Strip leading UTF-8 BOM written by Windows editors (Notepad / PowerShell).
    if (text.size() >= 3u &&
        static_cast<unsigned char>(text[0]) == 0xEFu &&
        static_cast<unsigned char>(text[1]) == 0xBBu &&
        static_cast<unsigned char>(text[2]) == 0xBFu) {
        text.remove_prefix(3u);
    }

    MnkConfig cfg{};
    bool in_target_section = true;
    std::size_t pos = 0u;
    while (pos < text.size()) {
        std::size_t eol = text.find('\n', pos);
        if (eol == std::string_view::npos) {
            eol = text.size();
        }
        std::string_view line = text.substr(pos, eol - pos);
        pos = (eol < text.size()) ? (eol + 1u) : text.size();

        const std::size_t hash_pos = line.find('#');
        if (hash_pos != std::string_view::npos) {
            line = line.substr(0u, hash_pos);
        }
        const std::size_t semi_pos = line.find(';');
        if (semi_pos != std::string_view::npos) {
            line = line.substr(0u, semi_pos);
        }
        line = detail::trim_ascii(line);
        if (line.empty()) {
            continue;
        }
        if (line.front() == '[') {
            const std::size_t close = line.find(']');
            if (close != std::string_view::npos && detail::trim_ascii(line.substr(close + 1u)).empty()) {
                const std::string section = detail::to_lower_ascii(
                    detail::trim_ascii(line.substr(1u, close - 1u)));
                in_target_section = (section == "vise-mnk" || section == "vise_mnk");
            } else {
                in_target_section = false;
            }
            continue;
        }
        if (!in_target_section) {
            continue;
        }

        const std::size_t eq = line.find('=');
        if (eq == std::string_view::npos) {
            continue;
        }
        const std::string key = detail::to_lower_ascii(detail::trim_ascii(line.substr(0u, eq)));
        const std::string_view val = detail::trim_ascii(line.substr(eq + 1u));

        if (key == "enabled") {
            bool parsed_enabled = cfg.enabled;
            if (detail::try_parse_bool(val, parsed_enabled)) {
                cfg.enabled = parsed_enabled;
                if (out_enabled_explicit != nullptr) {
                    *out_enabled_explicit = true;
                }
            }
        } else if (key == "mouse_look_on_start") {
            cfg.mouse_look_on_start = detail::parse_bool(val, cfg.mouse_look_on_start);
        } else if (key == "sensitivity") {
            cfg.sensitivity = detail::parse_float(val, cfg.sensitivity, kSensitivityMin, kSensitivityMax);
        } else if (key == "aim_sens_mult" || key == "aim_sensitivity") {
            cfg.aim_sens_mult = detail::parse_float(val, cfg.aim_sens_mult, kAimSensMultMin, kAimSensMultMax);
        } else if (key == "deadzone_comp") {
            cfg.deadzone_comp = detail::parse_float(val, cfg.deadzone_comp, kDeadzoneCompMin, kDeadzoneCompMax);
        } else if (key == "mouse_smoothing") {
            cfg.mouse_smoothing = detail::parse_float(
                val, cfg.mouse_smoothing, kMouseSmoothingMin, kMouseSmoothingMax);
        } else if (key == "invert_y") {
            cfg.invert_y = detail::parse_bool(val, cfg.invert_y);
        } else if (key == "walk_scale") {
            cfg.walk_scale = detail::parse_float(val, cfg.walk_scale, kWalkScaleMin, kWalkScaleMax);
        } else if (key == "mouse_wheel_enabled" || key == "wheel_dpad") {
            cfg.mouse_wheel_enabled = detail::parse_bool(val, cfg.mouse_wheel_enabled);
        }
    }
    return cfg;
}

inline std::string serialize_mnk_config(const MnkConfig& raw_cfg) {
    const MnkConfig cfg = clamp_mnk_config(raw_cfg);
    std::string out;
    out.reserve(320u);
    out += "# VISE Universal PC Mouse & Keyboard Plugin (vise-mnk.asi)\n";
    out += "[vise-mnk]\n";
    out += "enabled = ";
    out += cfg.enabled ? "1\n" : "0\n";
    out += "mouse_look_on_start = ";
    out += cfg.mouse_look_on_start ? "1\n" : "0\n";
    out += "sensitivity = ";
    out += detail::format_fixed_2(cfg.sensitivity);
    out += "\n";
    out += "aim_sens_mult = ";
    out += detail::format_fixed_2(cfg.aim_sens_mult);
    out += "\n";
    out += "deadzone_comp = ";
    out += detail::format_fixed_2(cfg.deadzone_comp);
    out += "\n";
    out += "mouse_smoothing = ";
    out += detail::format_fixed_2(cfg.mouse_smoothing);
    out += "\n";
    out += "invert_y = ";
    out += cfg.invert_y ? "1\n" : "0\n";
    out += "walk_scale = ";
    out += detail::format_fixed_2(cfg.walk_scale);
    out += "\n";
    out += "mouse_wheel_enabled = ";
    out += cfg.mouse_wheel_enabled ? "1\n" : "0\n";
    return out;
}

inline std::string serialize_config_text(const MnkConfig& cfg) {
    return serialize_mnk_config(cfg);
}

inline MnkConfig load_config_file(const std::filesystem::path& path,
                                  bool* out_found = nullptr,
                                  bool* out_enabled_explicit = nullptr) {
    if (out_found != nullptr) {
        *out_found = false;
    }
    if (out_enabled_explicit != nullptr) {
        *out_enabled_explicit = false;
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) || ec) {
        return MnkConfig{};
    }
    ec.clear();
    const std::uintmax_t file_bytes = std::filesystem::file_size(path, ec);
    if (ec || file_bytes > kMaxConfigFileBytes) {
        return MnkConfig{};
    }
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) {
        return MnkConfig{};
    }
    std::string content(
        (std::istreambuf_iterator<char>(in)),
        std::istreambuf_iterator<char>());
    if (in.bad()) {
        return MnkConfig{};
    }
    if (out_found != nullptr) {
        *out_found = true;
    }
    return parse_config_text(content, out_enabled_explicit);
}

inline MnkConfig load_mnk_config(const std::filesystem::path& path,
                                 bool* out_found = nullptr,
                                 bool* out_enabled_explicit = nullptr) {
    return load_config_file(path, out_found, out_enabled_explicit);
}

inline bool save_mnk_config(const std::filesystem::path& path, const MnkConfig& cfg) {
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {
            return false;
        }
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        return false;
    }
    const std::string text = serialize_mnk_config(cfg);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.flush();
    return out.good();
}

inline bool save_config_file(const std::filesystem::path& path, const MnkConfig& cfg) {
    return save_mnk_config(path, cfg);
}

// UTF-8, not path::string(): that converts through the system code page and
// throws on a name the code page cannot spell.
inline std::string utf8_filename(const std::filesystem::path& path) {
    const auto name = path.filename().u8string();
    return std::string(name.begin(), name.end());
}

inline std::filesystem::path resolve_base_dir(const std::filesystem::path& plugin_dir) {
    std::filesystem::path normalized = plugin_dir;
    while (normalized.filename().empty() &&
           normalized.has_parent_path() &&
           normalized != normalized.parent_path()) {
        normalized = normalized.parent_path();
    }
    const auto leaf = utf8_filename(normalized);
    if (detail::to_lower_ascii(leaf) == "plugins" && normalized.has_parent_path()) {
        return normalized.parent_path();
    }
    return normalized;
}

// Signals that the host runner already provides native 1:1 PC mouse & keyboard
// (e.g. LarpCity, CNF-Larp, LARPSLOP). On such runners, vise-mnk starts in
// standby (disabled, zero Raw Input hook) unless the user explicitly enabled it
// in vise-mnk.ini or toggled it on in vise-menu > Extensions.
struct NativeMnkRunnerProbe {
    std::string_view exe_name{};
    bool has_larp_env = false;
    bool has_controls_ini = false;
};

[[nodiscard]] inline const char* detect_native_mnk_runner_reason(const NativeMnkRunnerProbe& probe) {
    std::string_view exe = detail::trim_ascii(probe.exe_name);
    const std::size_t last_sep = exe.find_last_of("/\\");
    if (last_sep != std::string_view::npos) {
        exe.remove_prefix(last_sep + 1u);
    }
    const std::string lower = detail::to_lower_ascii(exe);
    if (lower.rfind("larp", 0u) == 0u ||
        lower.find("-larp") != std::string::npos ||
        lower.find("_larp") != std::string::npos) {
        return "larp-family host exe";
    }
    if (probe.has_larp_env) {
        return "LARP_* runner environment";
    }
    if (probe.has_controls_ini) {
        return "runner controls.ini";
    }
    return nullptr;
}

[[nodiscard]] inline bool should_auto_standby_for_native_runner(
    bool enabled_explicit_in_config,
    const NativeMnkRunnerProbe& probe,
    const char** out_reason = nullptr) {
    const char* reason = detect_native_mnk_runner_reason(probe);
    if (out_reason != nullptr) {
        *out_reason = reason;
    }
    return !enabled_explicit_in_config && reason != nullptr;
}

} // namespace vise_mnk
