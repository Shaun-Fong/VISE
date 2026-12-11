#include <vise/core_config.hpp>

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace vise::core {

namespace {

constexpr uint32_t min_tick_hz = 1u;
constexpr uint32_t max_tick_hz = 240u;
constexpr uint32_t min_poll_interval_ms = 5u;
constexpr uint32_t max_poll_interval_ms = 1000u;
constexpr std::size_t max_config_file_bytes = 256u * 1024u;

bool is_ascii_whitespace(char ch) noexcept
{
    return ch == ' ' || ch == '\t' || ch == '\r';
}

std::string_view trim_ascii(std::string_view text) noexcept
{
    while (!text.empty() && is_ascii_whitespace(text.front()))
        text.remove_prefix(1u);
    while (!text.empty() && is_ascii_whitespace(text.back()))
        text.remove_suffix(1u);
    return text;
}

std::string_view strip_inline_comment(std::string_view line) noexcept
{
    const std::size_t pos = line.find_first_of("#;");
    if (pos != std::string_view::npos)
        line = line.substr(0u, pos);
    return trim_ascii(line);
}

std::string to_ascii_lower(std::string_view text)
{
    std::string out;
    out.reserve(text.size());
    for (char ch : text) {
        if (ch >= 'A' && ch <= 'Z')
            out.push_back(static_cast<char>(ch - 'A' + 'a'));
        else
            out.push_back(ch);
    }
    return out;
}

std::u8string to_u8string(std::string_view text)
{
    std::u8string out;
    out.reserve(text.size());
    for (char ch : text)
        out.push_back(static_cast<char8_t>(static_cast<unsigned char>(ch)));
    return out;
}

bool parse_u32_in_range(std::string_view text, uint32_t min_value, uint32_t max_value,
                        uint32_t& out_value) noexcept
{
    if (text.empty())
        return false;

    for (char ch : text) {
        if (ch < '0' || ch > '9')
            return false;
    }

    uint32_t value = 0u;
    const char* begin = text.data();
    const char* end = begin + text.size();
    const auto [ptr, ec] = std::from_chars(begin, end, value, 10);
    if (ec != std::errc{} || ptr != end)
        return false;

    if (value < min_value || value > max_value)
        return false;

    out_value = value;
    return true;
}

bool parse_bool(std::string_view text, bool& out_value)
{
    const std::string lower = to_ascii_lower(text);
    if (lower == "true" || lower == "1") {
        out_value = true;
        return true;
    }
    if (lower == "false" || lower == "0") {
        out_value = false;
        return true;
    }
    return false;
}

bool parse_log_level(std::string_view text, vise_log_level_t& out_level)
{
    const std::string lower = to_ascii_lower(text);
    if (lower == "trace") {
        out_level = VISE_LOG_TRACE;
        return true;
    }
    if (lower == "debug") {
        out_level = VISE_LOG_DEBUG;
        return true;
    }
    if (lower == "info") {
        out_level = VISE_LOG_INFO;
        return true;
    }
    if (lower == "warn") {
        out_level = VISE_LOG_WARN;
        return true;
    }
    if (lower == "error") {
        out_level = VISE_LOG_ERROR;
        return true;
    }
    return false;
}

bool is_safe_relative_subdir(std::string_view value)
{
    if (value.empty())
        return false;

    for (char ch : value) {
        const auto byte = static_cast<unsigned char>(ch);
        if (byte < 0x20u || byte == 0x7Fu)
            return false;
        if (ch == ':')
            return false;
    }

    if (value.front() == '/' || value.front() == '\\')
        return false;

    std::size_t start = 0u;
    while (start <= value.size()) {
        std::size_t end = value.find_first_of("/\\", start);
        if (end == std::string_view::npos)
            end = value.size();

        const std::string_view segment = value.substr(start, end - start);
        if (segment == "..")
            return false;

        if (end == value.size())
            break;
        start = end + 1u;
    }

    const std::filesystem::path parsed(to_u8string(value));
    if (parsed.empty() || parsed.is_absolute() || parsed.has_root_name() ||
        parsed.has_root_directory()) {
        return false;
    }

    for (const auto& part : parsed) {
        if (part == "..")
            return false;
    }

    return true;
}

CoreConfigResult make_error(std::size_t line_number, std::string_view message)
{
    CoreConfigResult result{};
    result.ok = false;
    result.file_found = false;
    result.config = CoreConfig{};
    result.error = "line " + std::to_string(line_number) + ": " + std::string(message);
    return result;
}

} // namespace

CoreConfigResult parse_core_config(std::string_view ini_text)
{
    if (ini_text.size() > max_config_file_bytes) {
        CoreConfigResult result{};
        result.ok = false;
        result.file_found = false;
        result.error = "config text exceeds maximum allowed size";
        return result;
    }

    if (ini_text.find('\0') != std::string_view::npos)
        return make_error(1u, "unexpected NUL byte in config");

    // Strip optional UTF-8 BOM.
    if (ini_text.size() >= 3u &&
        static_cast<unsigned char>(ini_text[0]) == 0xEFu &&
        static_cast<unsigned char>(ini_text[1]) == 0xBBu &&
        static_cast<unsigned char>(ini_text[2]) == 0xBFu) {
        ini_text.remove_prefix(3u);
    }

    enum class Section {
        vise,
        luau,
    };

    CoreConfig parsed{};
    Section active_section = Section::vise;
    std::size_t offset = 0u;
    std::size_t line_number = 0u;

    while (offset <= ini_text.size()) {
        ++line_number;

        std::size_t newline = ini_text.find('\n', offset);
        std::string_view raw_line;
        const bool at_end = (newline == std::string_view::npos);
        if (at_end) {
            raw_line = ini_text.substr(offset);
            offset = ini_text.size() + 1u;
        } else {
            raw_line = ini_text.substr(offset, newline - offset);
            offset = newline + 1u;
        }

        const std::string_view line = strip_inline_comment(raw_line);
        if (line.empty())
            continue;

        if (line.front() == '[') {
            if (line.back() != ']' || line.size() < 2u)
                return make_error(line_number, "malformed section header");

            const std::string_view section = trim_ascii(line.substr(1u, line.size() - 2u));
            const std::string section_name = to_ascii_lower(section);
            // `[luau]` is the Luau plugin's section; the plugin parses it and the
            // core ignores its keys.
            if (section_name == "vise")
                active_section = Section::vise;
            else if (section_name == "luau")
                active_section = Section::luau;
            else
                return make_error(line_number, "unsupported section '[" + std::string(section) + "]'");
            continue;
        }

        const std::size_t eq_pos = line.find('=');
        if (eq_pos == std::string_view::npos)
            return make_error(line_number, "expected 'key = value'");

        const std::string_view raw_key = trim_ascii(line.substr(0u, eq_pos));
        const std::string_view value = trim_ascii(line.substr(eq_pos + 1u));
        if (raw_key.empty())
            return make_error(line_number, "empty key name");
        if (value.empty())
            return make_error(line_number, "empty value for key '" + std::string(raw_key) + "'");

        if (active_section == Section::luau)
            continue;

        const std::string key = to_ascii_lower(raw_key);
        if (key == "tick_hz") {
            uint32_t hz = 0u;
            if (!parse_u32_in_range(value, min_tick_hz, max_tick_hz, hz))
                return make_error(line_number, "tick_hz must be an integer in [1, 240]");
            parsed.tick_hz = hz;
        } else if (key == "poll_interval_ms") {
            uint32_t ms = 0u;
            if (!parse_u32_in_range(value, min_poll_interval_ms, max_poll_interval_ms, ms))
                return make_error(line_number, "poll_interval_ms must be an integer in [5, 1000]");
            parsed.poll_interval_ms = ms;
        } else if (key == "log_level") {
            vise_log_level_t level = VISE_LOG_INFO;
            if (!parse_log_level(value, level)) {
                return make_error(
                    line_number,
                    "log_level must be one of trace, debug, info, warn, error");
            }
            parsed.min_log_level = level;
        } else if (key == "enable_luau_watch") {
            bool enabled = true;
            if (!parse_bool(value, enabled))
                return make_error(line_number, "enable_luau_watch must be true, false, 1, or 0");
            parsed.enable_luau_watch = enabled;
        } else if (key == "enable_plugin_watch") {
            if (!parse_bool(value, parsed.enable_plugin_watch))
                return make_error(line_number, "enable_plugin_watch must be true, false, 1, or 0");
        } else if (key == "enable_overlay") {
            bool enabled = false;
            if (!parse_bool(value, enabled))
                return make_error(line_number, "enable_overlay must be true, false, 1, or 0");
            parsed.enable_overlay = enabled;
        } else if (key == "stop_game_watchdog") {
            bool enabled = false;
            if (!parse_bool(value, enabled))
                return make_error(line_number, "stop_game_watchdog must be true, false, 1, or 0");
            parsed.stop_game_watchdog = enabled;
        } else if (key == "profiles_dir") {
            if (!is_safe_relative_subdir(value))
                return make_error(line_number, "profiles_dir must be a safe relative subdirectory");
            parsed.profiles_dir.assign(value.data(), value.size());
        } else if (key == "plugins_dir") {
            if (!is_safe_relative_subdir(value))
                return make_error(line_number, "plugins_dir must be a safe relative subdirectory");
            parsed.plugins_dir.assign(value.data(), value.size());
        } else if (key == "scripts_dir") {
            if (!is_safe_relative_subdir(value))
                return make_error(line_number, "scripts_dir must be a safe relative subdirectory");
            parsed.scripts_dir.assign(value.data(), value.size());
        } else if (key == "max_scripts" || key == "max_source_bytes" || key == "max_storage_bytes") {
            // Luau plugin limits, validated by that plugin's own parser.
            continue;
        } else {
            return make_error(line_number, "unknown key '" + std::string(raw_key) + "'");
        }
    }

    CoreConfigResult result{};
    result.ok = true;
    result.file_found = false;
    result.config = std::move(parsed);
    return result;
}

CoreConfigResult load_core_config_file(const std::filesystem::path& path)
{
    CoreConfigResult result{};

    std::error_code ec;
    const auto status = std::filesystem::status(path, ec);
    if (!ec && status.type() == std::filesystem::file_type::not_found) {
        result.ok = true;
        result.file_found = false;
        return result;
    }
    if (ec) {
        if (ec == std::errc::no_such_file_or_directory) {
            result.ok = true;
            result.file_found = false;
            return result;
        }
        result.ok = false;
        result.file_found = false;
        result.error = "failed to inspect config file: " + ec.message();
        return result;
    }

    if (!std::filesystem::is_regular_file(status)) {
        result.ok = false;
        result.file_found = true;
        result.error = "config path is not a regular file";
        return result;
    }

    std::ifstream input(path, std::ios::binary);
    if (!input) {
        result.ok = false;
        result.file_found = true;
        result.error = "failed to open config file";
        return result;
    }

    std::string contents;
    char buffer[4096];
    while (input) {
        input.read(buffer, sizeof(buffer));
        const std::streamsize got = input.gcount();
        if (got > 0) {
            if (contents.size() + static_cast<std::size_t>(got) > max_config_file_bytes) {
                result.ok = false;
                result.file_found = true;
                result.error = "config file exceeds maximum allowed size";
                return result;
            }
            contents.append(buffer, static_cast<std::size_t>(got));
        }
    }
    if (input.bad()) {
        result.ok = false;
        result.file_found = true;
        result.error = "failed to read config file";
        return result;
    }

    result = parse_core_config(contents);
    result.file_found = true;
    return result;
}

} // namespace vise::core
