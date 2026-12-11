#pragma once

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

namespace vise_vfs {

// GTA VI 1.0.2.1 local UTF-8 path cap (matches fiDeviceLocal::FixName 255-char buffer).
inline constexpr std::size_t kStreamMaxPathBytes = 250u;

// Verified RAGE9 1.0.2.1 sentinel constants for RawStreamer / strPackfileManager.
inline constexpr uint16_t kInvalidRawEntryIndex = 0xFFFFu;
inline constexpr uint32_t kInvalidFileTypeId    = 0xFFu;
inline constexpr uint32_t kInvalidLocalSlot     = 0x3FFFFFu;
inline constexpr uint32_t kInvalidStrIndex      = 0xFFFFFFFFu;
inline constexpr uint32_t kRsc8Magic            = 0x38435352u; // "RSC8"

enum class StreamEntryState : uint8_t {
    Pending = 0,
    BoundToRaw = 1,
    InterceptedAtMount = 2,
    RegisteredAddon = 3,
    ReplacedLate = 4,
    SkippedLoaded = 5,
    Failed = 6,
};

[[nodiscard]] inline const char* stream_entry_state_name(StreamEntryState s) noexcept {
    switch (s) {
        case StreamEntryState::Pending:            return "pending";
        case StreamEntryState::BoundToRaw:         return "bound_to_raw";
        case StreamEntryState::InterceptedAtMount: return "intercepted_at_mount";
        case StreamEntryState::RegisteredAddon:    return "registered_addon";
        case StreamEntryState::ReplacedLate:       return "replaced_late";
        case StreamEntryState::SkippedLoaded:      return "skipped_loaded";
        case StreamEntryState::Failed:             return "failed";
        default:                                   return "unknown";
    }
}

enum class StreamEventKind : uint8_t {
    Bound = 0,
    BindFailed = 1,
    InterceptedAtMount = 2,
    RegisteredAddon = 3,
    ReplacedLate = 4,
    SkippedLoaded = 5,
    SyncError = 6,
};

[[nodiscard]] inline const char* stream_event_kind_name(StreamEventKind k) noexcept {
    switch (k) {
        case StreamEventKind::Bound:              return "bound";
        case StreamEventKind::BindFailed:         return "bind_failed";
        case StreamEventKind::InterceptedAtMount: return "intercepted_at_mount";
        case StreamEventKind::RegisteredAddon:    return "registered_addon";
        case StreamEventKind::ReplacedLate:       return "replaced_late";
        case StreamEventKind::SkippedLoaded:      return "skipped_loaded";
        case StreamEventKind::SyncError:          return "sync_error";
        default:                                  return "unknown";
    }
}

// Optional diagnostic callback fired for Layer 2 streaming bind/intercept/sync events.
using StreamLogFn = void (*)(StreamEventKind kind,
                             const char* asset_path,
                             const char* detail,
                             void* user);

// Single streaming asset discovered under `mods/stream/`.
// `stem` and `ext` are stored lowercase ASCII (`ext` without a leading dot, e.g. "zft").
struct StreamEntry {
    std::string local_utf8_path;
    std::string stem;
    std::string ext;
    std::uintmax_t file_size = 0u;

    // Runtime-bound RAGE9 RawStreamer / strPackfileManager metadata:
    uint32_t file_type_id = kInvalidFileTypeId;
    uint32_t hash32 = 0u;
    uint64_t hash64 = 0u;
    uint16_t raw_entry_idx = kInvalidRawEntryIndex;
    uint32_t str_index = kInvalidStrIndex;
    bool is_resource = false;
    StreamEntryState state = StreamEntryState::Pending;
};

struct StreamScanStats {
    std::size_t file_count = 0u;
    std::size_t skipped_ignored = 0u;
    std::size_t skipped_symlinks = 0u;
    std::size_t skipped_long_paths = 0u;
    std::size_t skipped_invalid_paths = 0u;
    std::uintmax_t total_bytes = 0u;
    bool root_exists = false;
    bool hit_file_limit = false;
};

struct StreamCounters {
    uint64_t register_calls_seen = 0u;
    uint64_t mount_intercepts = 0u;
    uint64_t addons_registered = 0u;
    uint64_t late_replacements = 0u;
    uint64_t skipped_loaded = 0u;
    uint64_t bind_failures = 0u;
};

struct StreamStateCounts {
    std::size_t total = 0u;
    std::size_t pending = 0u;
    std::size_t bound_to_raw = 0u;
    std::size_t intercepted_at_mount = 0u;
    std::size_t registered_addon = 0u;
    std::size_t replaced_late = 0u;
    std::size_t skipped_loaded = 0u;
    std::size_t failed = 0u;

    [[nodiscard]] std::size_t active_bound() const noexcept {
        return bound_to_raw + intercepted_at_mount + registered_addon +
               replaced_late + skipped_loaded;
    }
};

// Formats a concise Layer 2 live status label (<= 80 chars) for the vise-menu Extensions submenu.
[[nodiscard]] inline std::string format_layer2_menu_status(const StreamScanStats& st,
                                                           const StreamStateCounts& sc,
                                                           bool hook_active,
                                                           bool hook_failed,
                                                           bool enabled) {
    const char* hook_str = hook_active ? "已挂接" : (hook_failed ? "失败" : "延迟");
    const std::size_t bound = sc.active_bound();
    const std::size_t total = (sc.total > 0u) ? sc.total : st.file_count;
    char buf[256]{};
    if (!enabled) {
        std::snprintf(buf, sizeof(buf),
                      "L2 流式：关（%s）| %zu 绑定, %zu 失败",
                      hook_str, bound, sc.failed);
    } else {
        std::snprintf(buf, sizeof(buf),
                      "L2 流式：%s | %zu 绑定, %zu 失败 (%zu 文件)",
                      hook_str, bound, sc.failed, total);
    }
    return std::string(buf);
}

struct StreamHash32Key {
    uint32_t file_type_id = kInvalidFileTypeId;
    uint32_t hash32 = 0u;

    [[nodiscard]] bool operator==(const StreamHash32Key&) const noexcept = default;
};

struct StreamHash64Key {
    uint32_t file_type_id = kInvalidFileTypeId;
    uint64_t hash64 = 0u;

    [[nodiscard]] bool operator==(const StreamHash64Key&) const noexcept = default;
};

struct StreamHash32KeyHash {
    [[nodiscard]] std::size_t operator()(const StreamHash32Key& k) const noexcept {
        uint64_t v = (static_cast<uint64_t>(k.file_type_id) << 32u) | static_cast<uint64_t>(k.hash32);
        v ^= v >> 30u;
        v *= 0xBF58476D1CE4E5B9ULL;
        v ^= v >> 27u;
        v *= 0x94D049BB133111EBULL;
        v ^= v >> 31u;
        return static_cast<std::size_t>(v);
    }
};

struct StreamHash64KeyHash {
    [[nodiscard]] std::size_t operator()(const StreamHash64Key& k) const noexcept {
        uint64_t v = k.hash64 ^ (static_cast<uint64_t>(k.file_type_id) * 0x9E3779B97F4A7C15ULL);
        v ^= v >> 30u;
        v *= 0xBF58476D1CE4E5B9ULL;
        v ^= v >> 27u;
        v *= 0x94D049BB133111EBULL;
        v ^= v >> 31u;
        return static_cast<std::size_t>(v);
    }
};

namespace stream_detail {

[[nodiscard]] inline constexpr char to_lower_ascii_char(char ch) noexcept {
    return (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch + ('a' - 'A')) : ch;
}

[[nodiscard]] inline std::string to_lower_ascii(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (const char ch : sv) {
        out.push_back(to_lower_ascii_char(ch));
    }
    return out;
}

[[nodiscard]] inline bool is_path_within_root(const std::filesystem::path& candidate,
                                              const std::filesystem::path& canonical_root) {
    if (canonical_root.empty()) {
        return false;
    }
    std::error_code ec;
    const std::filesystem::path canon_cand = std::filesystem::weakly_canonical(candidate, ec);
    if (ec) {
        return false;
    }
    auto root_it = canonical_root.begin();
    auto root_end = canonical_root.end();
    if (root_it != root_end) {
        auto last = root_end;
        --last;
        if (last != root_it && last->empty()) {
            root_end = last;
        }
    }
    auto cand_it = canon_cand.begin();
    for (; root_it != root_end; ++root_it, ++cand_it) {
        if (cand_it == canon_cand.end() || *cand_it != *root_it) {
            return false;
        }
    }
    return true;
}

inline void add_bytes_saturating(std::uintmax_t& total, std::uintmax_t delta) noexcept {
    constexpr auto kMax = std::numeric_limits<std::uintmax_t>::max();
    total = (delta > kMax - total) ? kMax : (total + delta);
}

[[nodiscard]] inline bool has_control_chars(std::string_view sv) noexcept {
    for (const char ch : sv) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c < 0x20u || c == 0x7Fu) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] inline bool has_parent_traversal_segment(std::string_view sv) noexcept {
    std::size_t pos = 0u;
    while (pos < sv.size()) {
        std::size_t sep = sv.find_first_of("/\\", pos);
        if (sep == std::string_view::npos) {
            sep = sv.size();
        }
        if (sv.substr(pos, sep - pos) == "..") {
            return true;
        }
        pos = (sep < sv.size()) ? (sep + 1u) : sv.size();
    }
    return false;
}

} // namespace stream_detail

// Returns true for non-streaming documentation/config files ignored under `mods/stream/`
// (README.txt, .txt, .md, .ini). Accepts extensions with or without a leading dot.
[[nodiscard]] inline bool is_ignored_stream_file(std::string_view stem,
                                                 std::string_view ext) {
    if (!ext.empty() && ext.front() == '.') {
        ext.remove_prefix(1u);
    }
    const std::string ext_lower = stream_detail::to_lower_ascii(ext);
    if (ext_lower == "txt" || ext_lower == "md" || ext_lower == "ini") {
        return true;
    }
    const std::string stem_lower = stream_detail::to_lower_ascii(stem);
    if (stem_lower == "readme" && ext_lower.empty()) {
        return true;
    }
    return false;
}

// Validates a relative filesystem path inside `mods/stream/` and extracts
// lowercase ASCII `out_stem` and `out_ext` (without leading dot).
// Rejects `..` traversal, control characters, empty stems, and extensionless files.
[[nodiscard]] inline bool parse_stream_relative_path(const std::filesystem::path& rel_path,
                                                     std::string& out_stem,
                                                     std::string& out_ext) {
    out_stem.clear();
    out_ext.clear();

    std::string leaf;
    for (const auto& part : rel_path) {
        const auto u8 = part.u8string();
        std::string s(reinterpret_cast<const char*>(u8.data()), u8.size());
        if (s.empty() || s == "." || s == "/" || s == "\\") {
            continue;
        }
        if (s == ".." || stream_detail::has_control_chars(s)) {
            return false;
        }
        leaf = std::move(s);
    }

    if (leaf.empty()) {
        return false;
    }

    const std::size_t dot = leaf.rfind('.');
    if (dot == std::string::npos || dot == 0u || dot + 1u >= leaf.size()) {
        return false;
    }

    out_stem = stream_detail::to_lower_ascii(std::string_view(leaf).substr(0u, dot));
    out_ext  = stream_detail::to_lower_ascii(std::string_view(leaf).substr(dot + 1u));
    return !out_stem.empty() && !out_ext.empty();
}

// Thread-safe Layer 2 index of single streaming asset files under `mods/stream/`.
// Provides O(1) lookup by `(file_type_id, hash32)` and `(file_type_id, hash64)`
// under `std::shared_mutex` for lock-free-contended reads during packfile mounting.
class StreamIndex {
public:
    StreamIndex() = default;

    void set_enabled(bool enabled) noexcept {
        enabled_.store(enabled, std::memory_order_release);
    }

    [[nodiscard]] bool enabled() const noexcept {
        return enabled_.load(std::memory_order_acquire);
    }

    // Fast lock-free check used by the 0x0258E220 detour to skip work when no
    // stream overrides are currently bound to RawStreamer.
    [[nodiscard]] bool has_bound_entries() const noexcept {
        return bound_count_.load(std::memory_order_acquire) > 0u;
    }

    [[nodiscard]] uint64_t generation() const noexcept {
        return generation_.load(std::memory_order_acquire);
    }

    // Scans `stream_root` recursively and atomically swaps the active entry table.
    // Newly scanned entries start in `StreamEntryState::Pending` until bound to RawStreamer.
    StreamScanStats scan(const std::filesystem::path& stream_root,
                         std::size_t max_files = 65536u) {
        StreamScanStats stats{};
        std::vector<StreamEntry> next_entries;

        std::error_code ec;
        const std::filesystem::path abs_root = std::filesystem::weakly_canonical(stream_root, ec);
        const std::filesystem::path scan_root = ec ? stream_root : abs_root;

        ec.clear();
        if (!std::filesystem::exists(scan_root, ec) || ec ||
            !std::filesystem::is_directory(scan_root, ec) || ec) {
            std::unique_lock lock(mutex_);
            entries_.clear();
            hash32_map_.clear();
            hash64_map_.clear();
            bound_count_.store(0u, std::memory_order_release);
            generation_.fetch_add(1u, std::memory_order_acq_rel);
            last_stats_ = stats;
            stream_root_ = scan_root;
            return stats;
        }
        stats.root_exists = true;

        std::filesystem::recursive_directory_iterator it(
            scan_root,
            std::filesystem::directory_options::skip_permission_denied,
            ec);
        const std::filesystem::recursive_directory_iterator end{};

        while (!ec && it != end) {
            const auto& dir_entry = *it;
            std::error_code entry_ec;

            if (dir_entry.is_symlink(entry_ec) && !entry_ec) {
                ++stats.skipped_symlinks;
                it.disable_recursion_pending();
                it.increment(ec);
                continue;
            }

            if (dir_entry.is_regular_file(entry_ec) && !entry_ec) {
                if (next_entries.size() >= max_files) {
                    stats.hit_file_limit = true;
                    break;
                }

                const std::filesystem::path full_path = dir_entry.path();
                if (!stream_detail::is_path_within_root(full_path, scan_root)) {
                    ++stats.skipped_symlinks;
                    it.increment(ec);
                    continue;
                }
                std::error_code rel_ec;
                const std::filesystem::path rel = std::filesystem::relative(full_path, scan_root, rel_ec);
                if (rel_ec || rel.empty()) {
                    ++stats.skipped_invalid_paths;
                    it.increment(ec);
                    continue;
                }

                std::string stem;
                std::string ext;
                if (!parse_stream_relative_path(rel, stem, ext)) {
                    // Check if it is an ignored extensionless README vs invalid path
                    const auto u8_name = full_path.filename().u8string();
                    const std::string leaf_name(
                        reinterpret_cast<const char*>(u8_name.data()), u8_name.size());
                    if (is_ignored_stream_file(leaf_name, "")) {
                        ++stats.skipped_ignored;
                    } else {
                        ++stats.skipped_invalid_paths;
                    }
                    it.increment(ec);
                    continue;
                }

                if (is_ignored_stream_file(stem, ext)) {
                    ++stats.skipped_ignored;
                    it.increment(ec);
                    continue;
                }

                const auto u8_full = full_path.u8string();
                std::string utf8_local(
                    reinterpret_cast<const char*>(u8_full.data()), u8_full.size());

                if (utf8_local.empty() ||
                    stream_detail::has_control_chars(utf8_local) ||
                    stream_detail::has_parent_traversal_segment(utf8_local)) {
                    ++stats.skipped_invalid_paths;
                    it.increment(ec);
                    continue;
                }

                if (utf8_local.size() > kStreamMaxPathBytes) {
                    ++stats.skipped_long_paths;
                    it.increment(ec);
                    continue;
                }

                std::error_code size_ec;
                const std::uintmax_t fsize = dir_entry.file_size(size_ec);
                const std::uintmax_t valid_size = size_ec ? 0u : fsize;
                stream_detail::add_bytes_saturating(stats.total_bytes, valid_size);

                StreamEntry item{};
                item.local_utf8_path = std::move(utf8_local);
                item.stem = std::move(stem);
                item.ext = std::move(ext);
                item.file_size = valid_size;
                item.state = StreamEntryState::Pending;
                next_entries.push_back(std::move(item));
            }

            it.increment(ec);
            if (ec) {
                ec.clear();
                break;
            }
        }

        std::sort(next_entries.begin(), next_entries.end(),
                  [](const StreamEntry& a, const StreamEntry& b) {
                      return a.local_utf8_path < b.local_utf8_path;
                  });

        stats.file_count = next_entries.size();

        {
            std::unique_lock lock(mutex_);
            entries_ = std::move(next_entries);
            hash32_map_.clear();
            hash64_map_.clear();
            bound_count_.store(0u, std::memory_order_release);
            generation_.fetch_add(1u, std::memory_order_acq_rel);
            last_stats_ = stats;
            stream_root_ = scan_root;
        }
        return stats;
    }

    // Manually adds a pending stream entry (useful for unit tests and tools).
    // Returns the new entry index via `out_entry_idx` if provided.
    bool add_entry(std::string local_utf8_path,
                   std::string_view stem,
                   std::string_view ext,
                   std::uintmax_t file_size = 0u,
                   std::size_t* out_entry_idx = nullptr) {
        if (local_utf8_path.empty() ||
            local_utf8_path.size() > kStreamMaxPathBytes ||
            stream_detail::has_control_chars(local_utf8_path) ||
            stream_detail::has_parent_traversal_segment(local_utf8_path)) {
            return false;
        }
        if (!ext.empty() && ext.front() == '.') {
            ext.remove_prefix(1u);
        }
        if (stem.empty() || ext.empty() ||
            stem.find_first_of("/\\") != std::string_view::npos ||
            ext.find_first_of("/\\.") != std::string_view::npos ||
            stream_detail::has_control_chars(stem) ||
            stream_detail::has_control_chars(ext) ||
            is_ignored_stream_file(stem, ext)) {
            return false;
        }

        StreamEntry item{};
        item.local_utf8_path = std::move(local_utf8_path);
        item.stem = stream_detail::to_lower_ascii(stem);
        item.ext = stream_detail::to_lower_ascii(ext);
        item.file_size = file_size;
        item.state = StreamEntryState::Pending;

        std::unique_lock lock(mutex_);
        const std::size_t idx = entries_.size();
        entries_.push_back(std::move(item));
        last_stats_.file_count = entries_.size();
        stream_detail::add_bytes_saturating(last_stats_.total_bytes, file_size);
        if (out_entry_idx != nullptr) {
            *out_entry_idx = idx;
        }
        return true;
    }

    // Binds an entry to its RawStreamer handle and RAGE9 streaming hashes,
    // indexing it in the O(1) `(file_type_id, hash32)` and `(file_type_id, hash64)` maps.
    bool bind_entry(std::size_t entry_idx,
                    uint16_t raw_entry_idx,
                    uint32_t file_type_id,
                    uint32_t hash32,
                    uint64_t hash64,
                    bool is_resource) {
        if (raw_entry_idx == kInvalidRawEntryIndex || file_type_id >= kInvalidFileTypeId) {
            return false;
        }
        std::unique_lock lock(mutex_);
        return bind_entry_locked(entry_idx, raw_entry_idx, file_type_id, hash32, hash64, is_resource);
    }

    // Generation-checked bind to guard against concurrent hot-rescan.
    bool bind_entry_if_generation(uint64_t expected_generation,
                                  std::size_t entry_idx,
                                  uint16_t raw_entry_idx,
                                  uint32_t file_type_id,
                                  uint32_t hash32,
                                  uint64_t hash64,
                                  bool is_resource) {
        if (raw_entry_idx == kInvalidRawEntryIndex || file_type_id >= kInvalidFileTypeId) {
            return false;
        }
        std::unique_lock lock(mutex_);
        if (generation_.load(std::memory_order_acquire) != expected_generation) {
            return false;
        }
        return bind_entry_locked(entry_idx, raw_entry_idx, file_type_id, hash32, hash64, is_resource);
    }

    void mark_entry_state(std::size_t entry_idx,
                          StreamEntryState state,
                          uint32_t str_index = kInvalidStrIndex) {
        std::unique_lock lock(mutex_);
        if (entry_idx >= entries_.size()) {
            return;
        }
        entries_[entry_idx].state = state;
        if (str_index != kInvalidStrIndex) {
            entries_[entry_idx].str_index = str_index;
        }
    }

    void mark_entry_state_if_generation(uint64_t expected_generation,
                                        std::size_t entry_idx,
                                        StreamEntryState state,
                                        uint32_t str_index = kInvalidStrIndex) {
        std::unique_lock lock(mutex_);
        if (generation_.load(std::memory_order_acquire) != expected_generation ||
            entry_idx >= entries_.size()) {
            return;
        }
        entries_[entry_idx].state = state;
        if (str_index != kInvalidStrIndex) {
            entries_[entry_idx].str_index = str_index;
        }
    }

    // O(1) thread-safe lookup by `(file_type_id, hash32)`.
    [[nodiscard]] bool lookup_by_hash32(uint32_t file_type_id,
                                        uint32_t hash32,
                                        uint16_t* out_raw_entry_idx = nullptr,
                                        std::size_t* out_entry_idx = nullptr) const {
        if (!enabled_.load(std::memory_order_acquire) ||
            file_type_id >= kInvalidFileTypeId || hash32 == 0u) {
            return false;
        }
        std::shared_lock lock(mutex_);
        const auto it = hash32_map_.find(StreamHash32Key{file_type_id, hash32});
        if (it == hash32_map_.end() || it->second >= entries_.size()) {
            return false;
        }
        const auto& entry = entries_[it->second];
        if (entry.raw_entry_idx == kInvalidRawEntryIndex) {
            return false;
        }
        if (out_raw_entry_idx != nullptr) {
            *out_raw_entry_idx = entry.raw_entry_idx;
        }
        if (out_entry_idx != nullptr) {
            *out_entry_idx = it->second;
        }
        return true;
    }

    // O(1) thread-safe lookup by `(file_type_id, hash64)`.
    [[nodiscard]] bool lookup_by_hash64(uint32_t file_type_id,
                                        uint64_t hash64,
                                        uint16_t* out_raw_entry_idx = nullptr,
                                        std::size_t* out_entry_idx = nullptr) const {
        if (!enabled_.load(std::memory_order_acquire) ||
            file_type_id >= kInvalidFileTypeId || hash64 == 0u) {
            return false;
        }
        std::shared_lock lock(mutex_);
        const auto it = hash64_map_.find(StreamHash64Key{file_type_id, hash64});
        if (it == hash64_map_.end() || it->second >= entries_.size()) {
            return false;
        }
        const auto& entry = entries_[it->second];
        if (entry.raw_entry_idx == kInvalidRawEntryIndex) {
            return false;
        }
        if (out_raw_entry_idx != nullptr) {
            *out_raw_entry_idx = entry.raw_entry_idx;
        }
        if (out_entry_idx != nullptr) {
            *out_entry_idx = it->second;
        }
        return true;
    }

    // Single-lock O(1) lookup used inside the RegisterStreamingFile detour:
    // prefers `(file_type_id, hash64)` and falls back to `(file_type_id, hash32)`.
    [[nodiscard]] bool lookup_override(uint32_t file_type_id,
                                       uint32_t hash32,
                                       uint64_t hash64,
                                       uint16_t* out_raw_entry_idx = nullptr,
                                       std::size_t* out_entry_idx = nullptr,
                                       std::string* out_local_path = nullptr,
                                       uint64_t* out_generation = nullptr) const {
        if (!enabled_.load(std::memory_order_acquire) ||
            file_type_id >= kInvalidFileTypeId ||
            bound_count_.load(std::memory_order_acquire) == 0u) {
            return false;
        }

        std::shared_lock lock(mutex_);
        std::size_t matched_idx = entries_.size();

        if (hash64 != 0u) {
            const auto it64 = hash64_map_.find(StreamHash64Key{file_type_id, hash64});
            if (it64 != hash64_map_.end()) {
                matched_idx = it64->second;
            }
        }
        if (matched_idx >= entries_.size() && hash32 != 0u) {
            const auto it32 = hash32_map_.find(StreamHash32Key{file_type_id, hash32});
            if (it32 != hash32_map_.end()) {
                matched_idx = it32->second;
            }
        }

        if (matched_idx >= entries_.size()) {
            return false;
        }

        const auto& entry = entries_[matched_idx];
        if (entry.raw_entry_idx == kInvalidRawEntryIndex) {
            return false;
        }
        if (out_raw_entry_idx != nullptr) {
            *out_raw_entry_idx = entry.raw_entry_idx;
        }
        if (out_entry_idx != nullptr) {
            *out_entry_idx = matched_idx;
        }
        if (out_local_path != nullptr) {
            *out_local_path = entry.local_utf8_path;
        }
        if (out_generation != nullptr) {
            *out_generation = generation_.load(std::memory_order_acquire);
        }
        return true;
    }

    [[nodiscard]] std::vector<StreamEntry> snapshot_entries(uint64_t* out_generation = nullptr) const {
        std::shared_lock lock(mutex_);
        if (out_generation != nullptr) {
            *out_generation = generation_.load(std::memory_order_acquire);
        }
        return entries_;
    }

    [[nodiscard]] bool get_entry(std::size_t entry_idx, StreamEntry& out_entry) const {
        std::shared_lock lock(mutex_);
        if (entry_idx >= entries_.size()) {
            return false;
        }
        out_entry = entries_[entry_idx];
        return true;
    }

    [[nodiscard]] std::size_t size() const {
        std::shared_lock lock(mutex_);
        return entries_.size();
    }

    [[nodiscard]] StreamScanStats stats() const {
        std::shared_lock lock(mutex_);
        return last_stats_;
    }

    [[nodiscard]] std::filesystem::path stream_root() const {
        std::shared_lock lock(mutex_);
        return stream_root_;
    }

    [[nodiscard]] StreamStateCounts state_counts() const {
        StreamStateCounts out{};
        std::shared_lock lock(mutex_);
        out.total = entries_.size();
        for (const auto& e : entries_) {
            switch (e.state) {
                case StreamEntryState::Pending:            ++out.pending; break;
                case StreamEntryState::BoundToRaw:         ++out.bound_to_raw; break;
                case StreamEntryState::InterceptedAtMount: ++out.intercepted_at_mount; break;
                case StreamEntryState::RegisteredAddon:    ++out.registered_addon; break;
                case StreamEntryState::ReplacedLate:       ++out.replaced_late; break;
                case StreamEntryState::SkippedLoaded:      ++out.skipped_loaded; break;
                case StreamEntryState::Failed:             ++out.failed; break;
                default: break;
            }
        }
        return out;
    }

    [[nodiscard]] StreamCounters counters() const noexcept {
        StreamCounters out{};
        out.register_calls_seen = register_calls_seen_.load(std::memory_order_relaxed);
        out.mount_intercepts    = mount_intercepts_.load(std::memory_order_relaxed);
        out.addons_registered   = addons_registered_.load(std::memory_order_relaxed);
        out.late_replacements   = late_replacements_.load(std::memory_order_relaxed);
        out.skipped_loaded      = skipped_loaded_.load(std::memory_order_relaxed);
        out.bind_failures       = bind_failures_.load(std::memory_order_relaxed);
        return out;
    }

    void record_register_call() noexcept {
        register_calls_seen_.fetch_add(1u, std::memory_order_relaxed);
    }

    void record_mount_intercept() noexcept {
        mount_intercepts_.fetch_add(1u, std::memory_order_relaxed);
    }

    void record_addon_registered() noexcept {
        addons_registered_.fetch_add(1u, std::memory_order_relaxed);
    }

    void record_late_replacement() noexcept {
        late_replacements_.fetch_add(1u, std::memory_order_relaxed);
    }

    void record_skipped_loaded() noexcept {
        skipped_loaded_.fetch_add(1u, std::memory_order_relaxed);
    }

    void record_bind_failure() noexcept {
        bind_failures_.fetch_add(1u, std::memory_order_relaxed);
    }

    void reset_counters() noexcept {
        register_calls_seen_.store(0u, std::memory_order_relaxed);
        mount_intercepts_.store(0u, std::memory_order_relaxed);
        addons_registered_.store(0u, std::memory_order_relaxed);
        late_replacements_.store(0u, std::memory_order_relaxed);
        skipped_loaded_.store(0u, std::memory_order_relaxed);
        bind_failures_.store(0u, std::memory_order_relaxed);
    }

private:
    bool bind_entry_locked(std::size_t entry_idx,
                           uint16_t raw_entry_idx,
                           uint32_t file_type_id,
                           uint32_t hash32,
                           uint64_t hash64,
                           bool is_resource) {
        if (entry_idx >= entries_.size() || (hash32 == 0u && hash64 == 0u)) {
            return false;
        }
        auto& entry = entries_[entry_idx];
        const bool was_bound = (entry.raw_entry_idx != kInvalidRawEntryIndex);
        if (was_bound) {
            if (entry.hash32 != 0u) {
                const auto old32 = hash32_map_.find(StreamHash32Key{entry.file_type_id, entry.hash32});
                if (old32 != hash32_map_.end() && old32->second == entry_idx) {
                    hash32_map_.erase(old32);
                }
            }
            if (entry.hash64 != 0u) {
                const auto old64 = hash64_map_.find(StreamHash64Key{entry.file_type_id, entry.hash64});
                if (old64 != hash64_map_.end() && old64->second == entry_idx) {
                    hash64_map_.erase(old64);
                }
            }
        }

        entry.raw_entry_idx = raw_entry_idx;
        entry.file_type_id = file_type_id;
        entry.hash32 = hash32;
        entry.hash64 = hash64;
        entry.is_resource = is_resource;
        if (entry.state == StreamEntryState::Pending || entry.state == StreamEntryState::Failed) {
            entry.state = StreamEntryState::BoundToRaw;
        }

        if (hash32 != 0u) {
            hash32_map_[StreamHash32Key{file_type_id, hash32}] = entry_idx;
        }
        if (hash64 != 0u) {
            hash64_map_[StreamHash64Key{file_type_id, hash64}] = entry_idx;
        }
        if (!was_bound) {
            bound_count_.fetch_add(1u, std::memory_order_release);
        }
        return true;
    }

    mutable std::shared_mutex mutex_{};
    std::vector<StreamEntry> entries_{};
    std::unordered_map<StreamHash32Key, std::size_t, StreamHash32KeyHash> hash32_map_{};
    std::unordered_map<StreamHash64Key, std::size_t, StreamHash64KeyHash> hash64_map_{};
    StreamScanStats last_stats_{};
    std::filesystem::path stream_root_{};

    std::atomic<bool> enabled_{true};
    std::atomic<uint32_t> bound_count_{0u};
    std::atomic<uint64_t> generation_{0u};

    mutable std::atomic<uint64_t> register_calls_seen_{0u};
    mutable std::atomic<uint64_t> mount_intercepts_{0u};
    mutable std::atomic<uint64_t> addons_registered_{0u};
    mutable std::atomic<uint64_t> late_replacements_{0u};
    mutable std::atomic<uint64_t> skipped_loaded_{0u};
    mutable std::atomic<uint64_t> bind_failures_{0u};
};

// ---------------------------------------------------------------------------
// Portable Layer 2 sync planner & mockable StreamRouter (zero <Windows.h>)
//
// Shared decision logic between live Win64 `StreamHook` and cross-platform
// unit tests in `vfs_tests.cpp`.
// ---------------------------------------------------------------------------

enum class StreamSyncAction : uint8_t {
    None = 0,
    RegisterAddon = 1, // local_idx == 0x3FFFFF -> call original RegisterStreamingFile
    ReplaceLate = 2,   // existing && !IsLoaded -> SetObjectHandle + SetResourceFlag
    SkipLoaded = 3,    // existing && IsLoaded  -> never mutate (avoids 0x0258E3B2 int3!)
};

struct StreamSyncPlan {
    StreamSyncAction action = StreamSyncAction::None;
    uint32_t local_idx = kInvalidLocalSlot;
    uint32_t str_index = kInvalidStrIndex;
};

[[nodiscard]] inline StreamSyncPlan plan_stream_sync(uint32_t local_idx,
                                                     uint32_t str_index,
                                                     bool is_loaded) noexcept {
    StreamSyncPlan plan{};
    plan.local_idx = local_idx;
    plan.str_index = str_index;
    if (local_idx == kInvalidLocalSlot) {
        plan.action = StreamSyncAction::RegisterAddon;
    } else if (str_index == kInvalidStrIndex) {
        plan.action = StreamSyncAction::None;
    } else if (!is_loaded) {
        plan.action = StreamSyncAction::ReplaceLate;
    } else {
        plan.action = StreamSyncAction::SkipLoaded;
    }
    return plan;
}

struct StreamAssetMeta {
    uint32_t file_type_id = kInvalidFileTypeId;
    uint32_t hash32 = 0u;
    uint64_t hash64 = 0u;
    bool is_resource = false;
};

struct StreamSyncSummary {
    std::size_t bound_now = 0u;
    std::size_t addons_registered = 0u;
    std::size_t late_replacements = 0u;
    std::size_t skipped_loaded = 0u;
    std::size_t failures = 0u;
};

// Mockable abstraction over RAGE9 RawStreamer / fiCollection / strPackfileManager.
class IStreamBackend {
public:
    virtual ~IStreamBackend() = default;

    // RawStreamer::GetEntryIndex + metadata queries (returns kInvalidRawEntryIndex on failure).
    virtual uint16_t bind_raw_file(const char* local_utf8_path,
                                   StreamAssetMeta& out_meta) = 0;

    // fiCollection::GetCollection(handle) -> read (file_type_id, hash32, hash64).
    virtual bool query_collection_asset(uint32_t handle,
                                        StreamAssetMeta& out_meta) = 0;

    // Calls original strPackfileManager::RegisterStreamingFile(&out_str_index, handle).
    virtual bool call_register_streaming_file(uint32_t handle,
                                              uint32_t& out_str_index) = 0;

    // GetStreamingModuleByTypeId -> FindSlotFromHashKey -> MakeStrIndex.
    // Returns false if the streaming module for `file_type_id` is not ready yet.
    // Returns true with `out_local_idx == kInvalidLocalSlot` on a miss (new add-on),
    // or with valid `out_local_idx` and `out_str_index` when an existing slot exists.
    virtual bool find_existing_slot(uint32_t file_type_id,
                                    uint32_t hash32,
                                    uint64_t hash64,
                                    uint32_t& out_local_idx,
                                    uint32_t& out_str_index) = 0;

    // strStreamingInfoManager::IsLoaded(str_index).
    virtual bool is_loaded(uint32_t str_index) = 0;

    // SetObjectHandle(&str_index, raw_handle) + SetResourceFlag(str_index, is_resource).
    virtual void replace_object_handle(uint32_t str_index,
                                       uint32_t raw_handle,
                                       bool is_resource) = 0;
};

// Portable Layer 2 router executing the exact boot-interception, add-on registration,
// late-replacement, and IsLoaded safety flow against any `IStreamBackend`.
class StreamRouter {
public:
    StreamRouter(StreamIndex* index,
                 IStreamBackend* backend,
                 StreamLogFn log_fn = nullptr,
                 void* log_user = nullptr) noexcept
        : index_(index), backend_(backend), log_fn_(log_fn), log_user_(log_user) {}

    // Binds all `Pending` entries in `index_` via `backend_->bind_raw_file`.
    std::size_t bind_pending(std::size_t* out_failures = nullptr) {
        if (out_failures != nullptr) {
            *out_failures = 0u;
        }
        if (index_ == nullptr || backend_ == nullptr) {
            return 0u;
        }

        uint64_t gen = 0u;
        const auto snapshot = index_->snapshot_entries(&gen);
        std::size_t bound = 0u;
        std::size_t failed = 0u;

        for (std::size_t i = 0u; i < snapshot.size(); ++i) {
            const auto& entry = snapshot[i];
            if (entry.state != StreamEntryState::Pending) {
                continue;
            }
            StreamAssetMeta meta{};
            const uint16_t raw_idx = backend_->bind_raw_file(entry.local_utf8_path.c_str(), meta);
            if (raw_idx == kInvalidRawEntryIndex ||
                meta.file_type_id >= kInvalidFileTypeId ||
                (meta.hash32 == 0u && meta.hash64 == 0u)) {
                index_->mark_entry_state_if_generation(gen, i, StreamEntryState::Failed);
                index_->record_bind_failure();
                ++failed;
                const char* reason = (raw_idx == kInvalidRawEntryIndex)
                                         ? "RawStreamer::GetEntryIndex failed"
                                         : (meta.file_type_id >= kInvalidFileTypeId
                                                ? "unknown streaming file type ID"
                                                : "asset has zero hash32 and hash64");
                emit_log(StreamEventKind::BindFailed,
                         entry.local_utf8_path.c_str(),
                         reason);
                continue;
            }

            if (index_->bind_entry_if_generation(
                    gen, i, raw_idx, meta.file_type_id, meta.hash32, meta.hash64, meta.is_resource)) {
                ++bound;
                emit_log(StreamEventKind::Bound,
                         entry.local_utf8_path.c_str(),
                         "bound to RawStreamer collection 0");
            }
        }

        if (out_failures != nullptr) {
            *out_failures = failed;
        }
        return bound;
    }

    // Portable mirror of the 0x0258E220 RegisterStreamingFile detour.
    bool on_register_streaming_file(uint32_t handle, uint32_t& out_str_index) {
        out_str_index = kInvalidStrIndex;
        if (backend_ == nullptr) {
            return false;
        }

        uint32_t effective_handle = handle;
        bool intercepted = false;
        std::size_t matched_entry_idx = 0u;
        uint64_t matched_gen = 0u;
        std::string matched_path;

        if (index_ != nullptr && index_->enabled()) {
            index_->record_register_call();
            if ((handle >> 16u) != 0u && index_->has_bound_entries()) {
                StreamAssetMeta meta{};
                if (backend_->query_collection_asset(handle, meta) &&
                    meta.file_type_id < kInvalidFileTypeId) {
                    uint16_t raw_idx = kInvalidRawEntryIndex;
                    if (index_->lookup_override(meta.file_type_id, meta.hash32, meta.hash64,
                                                &raw_idx, &matched_entry_idx, &matched_path, &matched_gen) &&
                        raw_idx != kInvalidRawEntryIndex) {
                        effective_handle = static_cast<uint32_t>(raw_idx);
                        intercepted = true;
                    }
                }
            }
        }

        const bool ok = backend_->call_register_streaming_file(effective_handle, out_str_index);
        if (intercepted && index_ != nullptr) {
            if (ok) {
                index_->mark_entry_state_if_generation(
                    matched_gen, matched_entry_idx, StreamEntryState::InterceptedAtMount, out_str_index);
                index_->record_mount_intercept();
                emit_log(StreamEventKind::InterceptedAtMount,
                         matched_path.c_str(),
                         "swapped packfile handle to RawStreamer collection 0 at mount");
            } else {
                index_->mark_entry_state_if_generation(
                    matched_gen, matched_entry_idx, StreamEntryState::Failed);
                emit_log(StreamEventKind::SyncError,
                         matched_path.c_str(),
                         "RegisterStreamingFile failed for mount-intercepted override");
            }
        }
        return ok;
    }

    // Binds any Pending entries and reconciles all BoundToRaw entries on the main thread.
    StreamSyncSummary sync_pending() {
        StreamSyncSummary summary{};
        if (index_ == nullptr || backend_ == nullptr || !index_->enabled()) {
            return summary;
        }

        std::size_t bind_failures = 0u;
        summary.bound_now = bind_pending(&bind_failures);
        summary.failures += bind_failures;

        uint64_t gen = 0u;
        const auto snapshot = index_->snapshot_entries(&gen);
        for (std::size_t i = 0u; i < snapshot.size(); ++i) {
            const auto& entry = snapshot[i];
            if (entry.state != StreamEntryState::BoundToRaw ||
                entry.raw_entry_idx == kInvalidRawEntryIndex ||
                entry.file_type_id >= kInvalidFileTypeId) {
                continue;
            }

            uint32_t local_idx = kInvalidLocalSlot;
            uint32_t str_index = kInvalidStrIndex;
            if (!backend_->find_existing_slot(
                    entry.file_type_id, entry.hash32, entry.hash64, local_idx, str_index)) {
                // Streaming module not initialized yet; keep BoundToRaw for a later tick.
                continue;
            }

            const bool loaded = (local_idx != kInvalidLocalSlot && str_index != kInvalidStrIndex)
                                    ? backend_->is_loaded(str_index)
                                    : false;
            const StreamSyncPlan plan = plan_stream_sync(local_idx, str_index, loaded);

            if (plan.action == StreamSyncAction::RegisterAddon) {
                uint32_t new_str_index = kInvalidStrIndex;
                if (backend_->call_register_streaming_file(
                        static_cast<uint32_t>(entry.raw_entry_idx), new_str_index)) {
                    index_->mark_entry_state_if_generation(
                        gen, i, StreamEntryState::RegisteredAddon, new_str_index);
                    index_->record_addon_registered();
                    ++summary.addons_registered;
                    emit_log(StreamEventKind::RegisteredAddon,
                             entry.local_utf8_path.c_str(),
                             "registered brand-new add-on streaming asset");
                } else {
                    index_->mark_entry_state_if_generation(gen, i, StreamEntryState::Failed);
                    ++summary.failures;
                    emit_log(StreamEventKind::SyncError,
                             entry.local_utf8_path.c_str(),
                             "RegisterStreamingFile failed for add-on asset");
                }
            } else if (plan.action == StreamSyncAction::ReplaceLate) {
                backend_->replace_object_handle(
                    plan.str_index,
                    static_cast<uint32_t>(entry.raw_entry_idx),
                    entry.is_resource);
                index_->mark_entry_state_if_generation(
                    gen, i, StreamEntryState::ReplacedLate, plan.str_index);
                index_->record_late_replacement();
                ++summary.late_replacements;
                emit_log(StreamEventKind::ReplacedLate,
                         entry.local_utf8_path.c_str(),
                         "rebound unloaded streaming slot to RawStreamer handle");
            } else if (plan.action == StreamSyncAction::SkipLoaded) {
                index_->mark_entry_state_if_generation(
                    gen, i, StreamEntryState::SkippedLoaded, plan.str_index);
                index_->record_skipped_loaded();
                ++summary.skipped_loaded;
                emit_log(StreamEventKind::SkippedLoaded,
                         entry.local_utf8_path.c_str(),
                         "asset already loaded in streaming memory; skipped safely");
            }
        }
        return summary;
    }

private:
    void emit_log(StreamEventKind kind, const char* path, const char* detail) const noexcept {
        if (log_fn_ != nullptr) {
            try {
                log_fn_(kind, path, detail, log_user_);
            } catch (...) {
            }
        }
    }

    StreamIndex* index_ = nullptr;
    IStreamBackend* backend_ = nullptr;
    StreamLogFn log_fn_ = nullptr;
    void* log_user_ = nullptr;
};

} // namespace vise_vfs
