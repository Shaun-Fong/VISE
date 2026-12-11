#include "luau_config.hpp"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <fstream>
#include <limits>
#include <string>
#include <system_error>
#include <vector>

#if !defined(_WIN32)
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace vise::luau {

namespace {

constexpr std::size_t max_ini_file_bytes = 256u * 1024u;

bool is_ascii_alpha(char ch) noexcept
{
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
}

bool is_ascii_digit(char ch) noexcept
{
    return ch >= '0' && ch <= '9';
}

char to_lower_ascii(char ch) noexcept
{
    if (ch >= 'A' && ch <= 'Z')
        return static_cast<char>(ch - 'A' + 'a');
    return ch;
}

char to_upper_ascii(char ch) noexcept
{
    if (ch >= 'a' && ch <= 'z')
        return static_cast<char>(ch - 'a' + 'A');
    return ch;
}

std::string_view trim_ascii(std::string_view text) noexcept
{
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r'))
        text.remove_prefix(1u);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r'))
        text.remove_suffix(1u);
    return text;
}

std::string_view strip_comment(std::string_view line) noexcept
{
    const std::size_t pos = line.find_first_of("#;");
    if (pos != std::string_view::npos)
        line = line.substr(0u, pos);
    return trim_ascii(line);
}

std::string to_lower_copy(std::string_view text)
{
    std::string out;
    out.reserve(text.size());
    for (char ch : text)
        out.push_back(to_lower_ascii(ch));
    return out;
}

bool parse_unsigned_clamped(std::string_view text, std::size_t min_val, std::size_t max_val,
                            std::size_t& out) noexcept
{
    if (text.empty())
        return false;
    for (char ch : text) {
        if (!is_ascii_digit(ch))
            return false;
    }

    uint64_t val = 0u;
    const char* begin = text.data();
    const char* end = begin + text.size();
    const auto [ptr, ec] = std::from_chars(begin, end, val, 10);
    if (ec == std::errc::result_out_of_range) {
        out = max_val;
        return true;
    }
    if (ec != std::errc{} || ptr != end)
        return false;

    if (val < static_cast<uint64_t>(min_val)) {
        out = min_val;
        return true;
    }
    if (val > static_cast<uint64_t>(max_val)) {
        out = max_val;
        return true;
    }
    out = static_cast<std::size_t>(val);
    return true;
}

bool is_windows_reserved_name(std::string_view segment) noexcept
{
    const std::size_t dot = segment.find('.');
    const std::string_view base = (dot == std::string_view::npos) ? segment : segment.substr(0u, dot);
    if (base.empty() || base.size() > 4u)
        return false;

    char upper[4]{};
    for (std::size_t i = 0; i < base.size(); ++i)
        upper[i] = to_upper_ascii(base[i]);
    const std::string_view upper_view(upper, base.size());

    if (upper_view == "CON" || upper_view == "PRN" || upper_view == "AUX" || upper_view == "NUL")
        return true;
    if (upper_view.size() == 4u &&
        (upper_view.starts_with("COM") || upper_view.starts_with("LPT")) &&
        upper_view[3] >= '1' && upper_view[3] <= '9') {
        return true;
    }
    return false;
}

bool is_valid_module_segment(std::string_view seg) noexcept
{
    if (seg.empty() || seg.size() > max_module_segment_bytes)
        return false;
    if (seg.front() == '.' || seg.back() == '.')
        return false;
    if (seg.find("..") != std::string_view::npos)
        return false;
    for (char ch : seg) {
        if (!(is_ascii_alpha(ch) || is_ascii_digit(ch) || ch == '_' || ch == '-' || ch == '.'))
            return false;
    }
    if (is_windows_reserved_name(seg))
        return false;
    return true;
}

std::filesystem::path normalize_dir_path(const std::filesystem::path& dir)
{
    std::filesystem::path normalized = dir.lexically_normal();
    while (!normalized.has_filename() && normalized.has_relative_path()) {
        std::filesystem::path parent = normalized.parent_path();
        if (parent == normalized)
            break;
        normalized = std::move(parent);
    }
    return normalized;
}

std::optional<std::string> read_bounded_ini_file(const std::filesystem::path& path) noexcept
{
    try {
#if !defined(_WIN32)
        const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0)
            return std::nullopt;
        struct FdGuard {
            int fd;
            ~FdGuard()
            {
                if (fd >= 0)
                    ::close(fd);
            }
        } guard{fd};

        struct stat st{};
        if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode))
            return std::nullopt;
        if (st.st_size < 0 ||
            static_cast<uint64_t>(st.st_size) > static_cast<uint64_t>(max_ini_file_bytes)) {
            return std::nullopt;
        }

        std::string contents;
        contents.reserve(static_cast<std::size_t>(st.st_size));
        char buf[4096];
        while (true) {
            const std::size_t remaining = (max_ini_file_bytes + 1u) - contents.size();
            const std::size_t want = std::min(sizeof(buf), remaining);
            const ssize_t n = ::read(fd, buf, want);
            if (n > 0) {
                contents.append(buf, static_cast<std::size_t>(n));
                if (contents.size() > max_ini_file_bytes)
                    return std::nullopt;
            } else if (n == 0) {
                return contents;
            } else if (errno == EINTR) {
                continue;
            } else {
                return std::nullopt;
            }
        }
#else
        std::error_code ec;
        const auto status = std::filesystem::symlink_status(path, ec);
        if (ec || std::filesystem::is_symlink(status) || !std::filesystem::is_regular_file(status))
            return std::nullopt;

        const auto file_size = std::filesystem::file_size(path, ec);
        if (ec || file_size > max_ini_file_bytes)
            return std::nullopt;

        std::ifstream stream(path, std::ios::binary);
        if (!stream)
            return std::nullopt;
        std::string contents(max_ini_file_bytes + 1u, '\0');
        stream.read(contents.data(), static_cast<std::streamsize>(contents.size()));
        if (stream.bad())
            return std::nullopt;
        const auto got = stream.gcount();
        if (!stream.eof() || got < 0 || static_cast<std::size_t>(got) > max_ini_file_bytes)
            return std::nullopt;
        contents.resize(static_cast<std::size_t>(got));
        return contents;
#endif
    } catch (...) {
        return std::nullopt;
    }
}

} // namespace

LuauLimits clamp_luau_limits(LuauLimits limits) noexcept
{
    limits.max_scripts = std::clamp(limits.max_scripts, min_max_scripts, upper_max_scripts);
    limits.max_source_bytes =
        std::clamp(limits.max_source_bytes, min_max_source_bytes, upper_max_source_bytes);
    limits.max_storage_bytes =
        std::clamp(limits.max_storage_bytes, min_max_storage_bytes, upper_max_storage_bytes);
    return limits;
}

LuauLimits parse_luau_limits_from_ini(std::string_view ini_text) noexcept
{
    LuauLimits limits{};
    try {
        if (ini_text.size() >= 3u &&
            static_cast<unsigned char>(ini_text[0]) == 0xEFu &&
            static_cast<unsigned char>(ini_text[1]) == 0xBBu &&
            static_cast<unsigned char>(ini_text[2]) == 0xBFu) {
            ini_text.remove_prefix(3u);
        }

        bool active_section = true; // Allow top-level or [vise] / [luau] keys.
        std::size_t offset = 0u;
        while (offset <= ini_text.size()) {
            const std::size_t nl = ini_text.find('\n', offset);
            std::string_view raw_line;
            if (nl == std::string_view::npos) {
                raw_line = ini_text.substr(offset);
                offset = ini_text.size() + 1u;
            } else {
                raw_line = ini_text.substr(offset, nl - offset);
                offset = nl + 1u;
            }

            const std::string_view line = strip_comment(raw_line);
            if (line.empty())
                continue;

            if (line.front() == '[') {
                if (line.back() == ']' && line.size() >= 2u) {
                    const std::string sec = to_lower_copy(trim_ascii(line.substr(1u, line.size() - 2u)));
                    active_section = (sec == "vise" || sec == "luau");
                } else {
                    active_section = false;
                }
                continue;
            }

            if (!active_section)
                continue;

            const std::size_t eq = line.find('=');
            if (eq == std::string_view::npos)
                continue;

            const std::string key = to_lower_copy(trim_ascii(line.substr(0u, eq)));
            const std::string_view val = trim_ascii(line.substr(eq + 1u));
            if (key == "max_scripts") {
                std::size_t parsed = limits.max_scripts;
                if (parse_unsigned_clamped(val, min_max_scripts, upper_max_scripts, parsed))
                    limits.max_scripts = parsed;
            } else if (key == "max_source_bytes") {
                std::size_t parsed = limits.max_source_bytes;
                if (parse_unsigned_clamped(val, min_max_source_bytes, upper_max_source_bytes, parsed))
                    limits.max_source_bytes = parsed;
            } else if (key == "max_storage_bytes") {
                std::size_t parsed = limits.max_storage_bytes;
                if (parse_unsigned_clamped(val, min_max_storage_bytes, upper_max_storage_bytes, parsed))
                    limits.max_storage_bytes = parsed;
            }
        }
    } catch (...) {
        return clamp_luau_limits(limits);
    }

    return clamp_luau_limits(limits);
}

LuauLimits load_luau_limits_for_scripts_dir(const std::filesystem::path& scripts_dir) noexcept
{
    try {
        if (scripts_dir.empty() || !scripts_dir.is_absolute())
            return LuauLimits{};

        const std::filesystem::path normalized_dir = normalize_dir_path(scripts_dir);
        const std::filesystem::path parent_ini = normalized_dir.parent_path() / "vise.ini";
        if (auto text = read_bounded_ini_file(parent_ini))
            return parse_luau_limits_from_ini(*text);

        const std::filesystem::path local_ini = normalized_dir / "vise.ini";
        if (auto text = read_bounded_ini_file(local_ini))
            return parse_luau_limits_from_ini(*text);
    } catch (...) {
        return LuauLimits{};
    }
    return LuauLimits{};
}

std::optional<std::filesystem::path> resolve_module_path(
    const std::filesystem::path& scripts_dir, std::string_view module_name) noexcept
{
    try {
        if (scripts_dir.empty() || !scripts_dir.is_absolute())
            return std::nullopt;
        if (module_name.empty() || module_name.size() > max_module_name_bytes)
            return std::nullopt;
        if (module_name.find('\0') != std::string_view::npos ||
            module_name.find('\\') != std::string_view::npos ||
            module_name.find(':') != std::string_view::npos) {
            return std::nullopt;
        }
        if (module_name.front() == '/' || module_name.back() == '/')
            return std::nullopt;

        std::vector<std::string> segments;
        std::size_t pos = 0u;
        while (pos <= module_name.size()) {
            const std::size_t slash = module_name.find('/', pos);
            const std::string_view seg = (slash == std::string_view::npos)
                                             ? module_name.substr(pos)
                                             : module_name.substr(pos, slash - pos);
            if (!is_valid_module_segment(seg))
                return std::nullopt;
            segments.emplace_back(seg);
            if (segments.size() > max_module_depth)
                return std::nullopt;
            if (slash == std::string_view::npos)
                break;
            pos = slash + 1u;
        }

        if (segments.empty())
            return std::nullopt;

        const std::filesystem::path normalized_dir = normalize_dir_path(scripts_dir);

        std::error_code ec;
        const auto root_status = std::filesystem::symlink_status(normalized_dir, ec);
        if (ec || std::filesystem::is_symlink(root_status) ||
            !std::filesystem::is_directory(root_status)) {
            return std::nullopt;
        }

        const std::filesystem::path lib_dir = normalized_dir / "lib";
        const auto lib_status = std::filesystem::symlink_status(lib_dir, ec);
        if (ec || std::filesystem::is_symlink(lib_status) ||
            !std::filesystem::is_directory(lib_status)) {
            return std::nullopt;
        }

        std::filesystem::path current = lib_dir;
        for (std::size_t i = 0; i + 1u < segments.size(); ++i) {
            current /= segments[i];
            const auto dir_status = std::filesystem::symlink_status(current, ec);
            if (ec || std::filesystem::is_symlink(dir_status) ||
                !std::filesystem::is_directory(dir_status)) {
                return std::nullopt;
            }
        }

        const std::filesystem::path target = current / (segments.back() + ".luau");
        const std::filesystem::path norm_lib = lib_dir.lexically_normal();
        const std::filesystem::path norm_target = target.lexically_normal();

        auto lib_it = norm_lib.begin();
        auto target_it = norm_target.begin();
        for (; lib_it != norm_lib.end(); ++lib_it, ++target_it) {
            if (target_it == norm_target.end() || *lib_it != *target_it)
                return std::nullopt;
        }
        if (target_it == norm_target.end())
            return std::nullopt;

        const auto target_status = std::filesystem::symlink_status(target, ec);
        if (ec || std::filesystem::is_symlink(target_status) ||
            !std::filesystem::is_regular_file(target_status)) {
            return std::nullopt;
        }

        return target;
    } catch (...) {
        return std::nullopt;
    }
}

} // namespace vise::luau
