#include "stream_index.hpp"
#include "vfs_config.hpp"
#include "vfs_device_wrapper.hpp"
#include "vfs_index.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <mutex>
#include <type_traits>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++g_failures;
    }
}

void test_path_normalization() {
    std::string key;

    check(vise_vfs::normalize_vfs_path("common:/data/handling.meta", key) &&
              key == "common:/data/handling.meta",
          "basic common:/ path");

    check(vise_vfs::normalize_vfs_path("COMMON:\\DATA\\Levels\\Americas\\dlclist.xml", key) &&
              key == "common:/data/levels/americas/dlclist.xml",
          "case-insensitive backslash normalization");

    check(vise_vfs::normalize_vfs_path("platform:///data//ui/./loose/map.xml", key) &&
              key == "platform:/data/ui/loose/map.xml",
          "repeated slash and dot segment normalization");

    check(vise_vfs::normalize_vfs_path("g:\\common.rpf", key) &&
              key == "g:/common.rpf",
          "game drive g:/ normalization");

    check(vise_vfs::normalize_vfs_path("dlc_custom_01:/x64/vehicles.rpf", key) &&
              key == "dlc_custom_01:/x64/vehicles.rpf",
          "custom dlc mount normalization");

    // Traversal & malformed rejections
    check(!vise_vfs::normalize_vfs_path("common:/data/../secret.xml", key),
          "reject .. traversal");
    check(!vise_vfs::normalize_vfs_path("common:/..", key),
          "reject root .. traversal");
    check(!vise_vfs::normalize_vfs_path("common:/", key),
          "reject empty subpath");
    check(!vise_vfs::normalize_vfs_path("no_colon/path.xml", key),
          "reject path without mount colon");
    check(!vise_vfs::normalize_vfs_path(":/leading_colon.xml", key),
          "reject empty mount name");
    check(!vise_vfs::normalize_vfs_path("bad mount:/file.xml", key),
          "reject whitespace in mount name");
    check(!vise_vfs::normalize_vfs_path("common:/data/bad:colon.xml", key),
          "reject secondary colon in subpath");
    check(!vise_vfs::normalize_vfs_path(std::string_view("common:/data/a\0b.xml", 19), key),
          "reject embedded NUL byte");
}

void test_config_parser() {
    const vise_vfs::VfsConfig defaults{};
    check(defaults.enabled, "default cfg.enabled == true");
    check(defaults.enable_stream_overrides, "default cfg.enable_stream_overrides == true");
    check(defaults.mods_dir == "mods", "default cfg.mods_dir == mods");
    check(defaults.stream_dir == "mods/stream", "default cfg.stream_dir == mods/stream");

    const char* sample = R"(
# VISE VFS config
[vfs]
enabled = true
enable_stream_overrides = false
mods_dir = "custom_mods"
stream_dir = 'custom_mods/stream_assets'
log_redirects = yes ; verbose
log_first_hits = false
allow_rpf_overrides = 0
max_files = 1024
)";
    const auto cfg = vise_vfs::parse_config_text(sample);
    check(cfg.enabled, "cfg.enabled == true");
    check(!cfg.enable_stream_overrides, "cfg.enable_stream_overrides == false");
    check(cfg.mods_dir == "custom_mods", "cfg.mods_dir parsed with quotes stripped");
    check(cfg.stream_dir == "custom_mods/stream_assets", "cfg.stream_dir parsed with quotes stripped");
    check(cfg.log_redirects, "cfg.log_redirects == true");
    check(!cfg.log_first_hits, "cfg.log_first_hits == false");
    check(!cfg.allow_rpf_overrides, "cfg.allow_rpf_overrides == false");
    check(cfg.max_files == 1024u, "cfg.max_files == 1024");
}

void test_directory_scan_and_hot_rescan() {
    const auto tmp = std::filesystem::temp_directory_path() / "vise_vfs_unit_mods_test";
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);

    std::filesystem::create_directories(tmp / "common" / "data" / "levels" / "americas", ec);
    std::filesystem::create_directories(tmp / "platform" / "data", ec);
    std::filesystem::create_directories(tmp / "g", ec);

    {
        std::ofstream(tmp / "README.txt") << "ignored root file\n";
        std::ofstream(tmp / "common" / "data" / "handling.meta") << "<CHandlingDataMgr/>";
        std::ofstream(tmp / "common" / "data" / "levels" / "americas" / "dlclist.xml") << "<SMandatoryPacksData/>";
        std::ofstream(tmp / "platform" / "data" / "events.ymt") << "ymt";
        std::ofstream(tmp / "g" / "common.rpf") << "rpf9";
    }

    vise_vfs::VfsIndex index;
    auto stats = index.scan(tmp, 1024u, true);
    check(stats.root_exists, "scan found root");
    check(stats.file_count == 4u, "scan indexed 4 loose overrides (ignoring root README.txt)");
    check(stats.mount_count == 3u, "scan discovered 3 mounts (common, g, platform)");

    std::string resolved;
    check(index.has_override("COMMON:\\DATA\\HANDLING.META"), "has_override matches case-insensitively");
    check(index.resolve("common:/data/handling.meta", resolved) &&
              resolved.find("handling.meta") != std::string::npos,
          "resolve returns local disk path");
    check(!index.has_override("common:/data/unmodded_stock.meta"),
          "non-overridden path returns false");
    check(index.has_override("g:/common.rpf"), "g:/ rpf override indexed when enabled");

    // Toggle off -> lookups return false without losing index
    index.set_enabled(false);
    check(!index.has_override("common:/data/handling.meta"), "disabled VFS returns false");
    index.set_enabled(true);
    check(index.has_override("common:/data/handling.meta"), "re-enabled VFS returns true");

    // Disable RPF overrides + hot-rescan
    stats = index.scan(tmp, 1024u, false);
    check(stats.file_count == 3u && stats.skipped_rpf_files == 1u,
          "hot-rescan skips .rpf when allow_rpf_overrides=false");
    check(!index.has_override("g:/common.rpf"), "rpf override removed after rescan");

    // Counters check
    const auto cnt = index.counters();
    check(cnt.lookups_total >= 4u && cnt.redirect_hits >= 3u,
          "lookup and hit counters incremented");

    std::filesystem::remove_all(tmp, ec);
}

// Mock fiDeviceLocal backend for testing all 81 slots + path rewriting
struct MockLocalRecorder {
    std::string last_open_path;
    std::string last_bulk_path;
    std::string last_attr_path;
    std::string last_size_path;
    std::string last_rename_from;
    std::string last_rename_to;
    std::string last_log_vfs;
    std::string last_log_local;
    uint64_t handle_read_calls = 0u;
    uint64_t fix_rel_calls = 0u;
    int redirect_log_calls = 0;
};

MockLocalRecorder g_mock{};

uint64_t mock_open_ex(vise_vfs::FiDeviceObject*, const char* path, uint8_t, uint32_t, uint32_t) {
    g_mock.last_open_path = path ? path : "";
    return 0x1234u;
}

uint64_t mock_open_bulk(vise_vfs::FiDeviceObject*, const char* path, uint64_t* out_ptr) {
    g_mock.last_bulk_path = path ? path : "";
    if (out_ptr != nullptr) {
        *out_ptr = 0u;
    }
    return 0x5678u;
}

int32_t mock_read(vise_vfs::FiDeviceObject*, uint64_t handle, void*, int32_t count) {
    ++g_mock.handle_read_calls;
    return (handle == 0x1234u) ? count : -1;
}

uint8_t mock_rename(vise_vfs::FiDeviceObject*, const char* from, const char* to) {
    g_mock.last_rename_from = from ? from : "";
    g_mock.last_rename_to = to ? to : "";
    return 1u;
}

uint64_t mock_get_file_size(vise_vfs::FiDeviceObject*, const char* path) {
    g_mock.last_size_path = path ? path : "";
    return 4096u;
}

uint32_t mock_get_attributes(vise_vfs::FiDeviceObject*, const char* path) {
    g_mock.last_attr_path = path ? path : "";
    return 0x20u; // FILE_ATTRIBUTE_ARCHIVE
}

const char* mock_fix_relative_name(vise_vfs::FiDeviceObject*, char* dest, int32_t dest_size, const char* src) {
    ++g_mock.fix_rel_calls;
    if (dest != nullptr && dest_size > 0 && src != nullptr) {
        std::snprintf(dest, static_cast<std::size_t>(dest_size), "NATIVE:%s", src);
    }
    return dest;
}

const char* mock_debug_name(vise_vfs::FiDeviceObject*) {
    return "Local";
}

uint64_t mock_stub_slot(vise_vfs::FiDeviceObject*) {
    return 0u;
}

void mock_redirect_log(const char* vfs, const char* local, void*) {
    g_mock.last_log_vfs = vfs ? vfs : "";
    g_mock.last_log_local = local ? local : "";
    ++g_mock.redirect_log_calls;
}

void test_loose_device_vtable_routing() {
    g_mock = {};

    std::array<void*, vise_vfs::kFiDeviceVtableSlotCount> local_vt{};
    local_vt.fill(reinterpret_cast<void*>(&mock_stub_slot));
    local_vt[vise_vfs::fi_slot::kOpenEx]        = reinterpret_cast<void*>(&mock_open_ex);
    local_vt[vise_vfs::fi_slot::kOpenBulk]      = reinterpret_cast<void*>(&mock_open_bulk);
    local_vt[vise_vfs::fi_slot::kRead]          = reinterpret_cast<void*>(&mock_read);
    local_vt[vise_vfs::fi_slot::kRename]        = reinterpret_cast<void*>(&mock_rename);
    local_vt[vise_vfs::fi_slot::kGetFileSize]   = reinterpret_cast<void*>(&mock_get_file_size);
    local_vt[vise_vfs::fi_slot::kFixRelativeName] = reinterpret_cast<void*>(&mock_fix_relative_name);
    local_vt[vise_vfs::fi_slot::kGetAttributes]   = reinterpret_cast<void*>(&mock_get_attributes);
    local_vt[vise_vfs::fi_slot::kGetDebugName]    = reinterpret_cast<void*>(&mock_debug_name);

    vise_vfs::FiDeviceObject mock_local{local_vt.data()};

    vise_vfs::VfsIndex index;
    check(index.insert_override("common:/data/handling.meta", "F:/mods/common/data/handling.meta"),
          "insert synthetic override 1");
    check(index.insert_override("common:/data/handling.bak", "F:/mods/common/data/handling.bak"),
          "insert synthetic override 2");

    vise_vfs::LooseFileDevice loose;
    check(loose.bind(&mock_local, &index, &mock_redirect_log, nullptr),
          "LooseFileDevice::bind succeeded");

    auto* dev = loose.as_device();
    check(dev != nullptr && dev->vtable != nullptr, "wrapped device has valid vtable");

    // Debug name returns "ViseVfs"
    using DebugNameFn = const char* (*)(vise_vfs::FiDeviceObject*);
    auto get_name = reinterpret_cast<DebugNameFn>(dev->vtable[vise_vfs::fi_slot::kGetDebugName]);
    check(std::strcmp(get_name(dev), "ViseVfs") == 0, "GetDebugName returns ViseVfs");

    // GetAttributes rewrites path
    using GetAttrFn = uint32_t (*)(vise_vfs::FiDeviceObject*, const char*);
    auto get_attr = reinterpret_cast<GetAttrFn>(dev->vtable[vise_vfs::fi_slot::kGetAttributes]);
    check(get_attr(dev, "COMMON:\\data\\handling.meta") == 0x20u &&
              g_mock.last_attr_path == "F:/mods/common/data/handling.meta",
          "GetAttributes rewrote VFS path to local override");

    // OpenEx rewrites path + invokes redirect logger
    using OpenExFn = uint64_t (*)(vise_vfs::FiDeviceObject*, const char*, uint8_t, uint32_t, uint32_t);
    auto open_ex = reinterpret_cast<OpenExFn>(dev->vtable[vise_vfs::fi_slot::kOpenEx]);
    const uint64_t handle = open_ex(dev, "common:/data/handling.meta", 1u, 3u, 0x80u);
    check(handle == 0x1234u &&
              g_mock.last_open_path == "F:/mods/common/data/handling.meta" &&
              g_mock.redirect_log_calls == 1 &&
              g_mock.last_log_vfs == "common:/data/handling.meta",
          "OpenEx rewrote path and fired redirect log callback");

    // Handle-based Read inherits mock_read directly!
    using ReadFn = int32_t (*)(vise_vfs::FiDeviceObject*, uint64_t, void*, int32_t);
    auto read_fn = reinterpret_cast<ReadFn>(dev->vtable[vise_vfs::fi_slot::kRead]);
    check(dev->vtable[vise_vfs::fi_slot::kRead] == local_vt[vise_vfs::fi_slot::kRead] &&
              read_fn(dev, handle, nullptr, 512) == 512 &&
              g_mock.handle_read_calls == 1u,
          "Read slot inherited verbatim from fiDeviceLocal");

    // OpenBulk rewrites path
    using OpenBulkFn = uint64_t (*)(vise_vfs::FiDeviceObject*, const char*, uint64_t*);
    auto open_bulk = reinterpret_cast<OpenBulkFn>(dev->vtable[vise_vfs::fi_slot::kOpenBulk]);
    uint64_t ptr = 99u;
    check(open_bulk(dev, "common:/data/handling.meta", &ptr) == 0x5678u &&
              ptr == 0u &&
              g_mock.last_bulk_path == "F:/mods/common/data/handling.meta",
          "OpenBulk rewrote path cleanly");

    // Rename rewrites both source and destination paths
    using RenameFn = uint8_t (*)(vise_vfs::FiDeviceObject*, const char*, const char*);
    auto rename_fn = reinterpret_cast<RenameFn>(dev->vtable[vise_vfs::fi_slot::kRename]);
    check(rename_fn(dev, "common:/data/handling.meta", "common:/data/handling.bak") == 1u &&
              g_mock.last_rename_from == "F:/mods/common/data/handling.meta" &&
              g_mock.last_rename_to == "F:/mods/common/data/handling.bak",
          "Rename rewrote both paths");

    // FixRelativeName copies resolved local path into caller buffer
    using FixRelFn = const char* (*)(vise_vfs::FiDeviceObject*, char*, int32_t, const char*);
    auto fix_rel = reinterpret_cast<FixRelFn>(dev->vtable[vise_vfs::fi_slot::kFixRelativeName]);
    char dest[128]{};
    const char* fixed = fix_rel(dev, dest, static_cast<int32_t>(sizeof(dest)), "common:/data/handling.meta");
    check(fixed == dest && std::strcmp(dest, "F:/mods/common/data/handling.meta") == 0 &&
              g_mock.fix_rel_calls == 0u,
          "FixRelativeName wrote resolved local path directly for overridden file");
    const char* passthrough = fix_rel(dev, dest, static_cast<int32_t>(sizeof(dest)), "common:/data/unmodded.meta");
    check(passthrough == dest && std::strcmp(dest, "NATIVE:common:/data/unmodded.meta") == 0 &&
              g_mock.fix_rel_calls == 1u,
          "FixRelativeName delegates non-overridden path to native fiDeviceLocal");

    // GetFileSize rewrites path and passes through non-overridden path unchanged
    using GetSizeFn = uint64_t (*)(vise_vfs::FiDeviceObject*, const char*);
    auto get_size = reinterpret_cast<GetSizeFn>(dev->vtable[vise_vfs::fi_slot::kGetFileSize]);
    check(get_size(dev, "common:/data/handling.meta") == 4096u &&
              g_mock.last_size_path == "F:/mods/common/data/handling.meta",
          "GetFileSize rewrote overridden path");
    check(get_size(dev, "F:/raw/local.bin") == 4096u &&
              g_mock.last_size_path == "F:/raw/local.bin",
          "GetFileSize passed non-overridden local path through untouched");

    check(index.counters().device_calls_rewritten >= 6u,
          "device rewrite counter tracked all path rewrites");

    loose.unbind();
}

void test_stream_index_scan_and_lookup() {
    // Path parser & ignored file checks
    std::string stem;
    std::string ext;
    check(vise_vfs::parse_stream_relative_path(std::filesystem::path("vehicles") / "Banshee.ZFT", stem, ext) &&
              stem == "banshee" && ext == "zft",
          "parse_stream_relative_path lowercases stem and ext without dot");
    check(vise_vfs::parse_stream_relative_path(std::filesystem::path("props.hi.ZDR"), stem, ext) &&
              stem == "props.hi" && ext == "zdr",
          "parse_stream_relative_path handles multi-dot stems");
    check(!vise_vfs::parse_stream_relative_path(std::filesystem::path("..") / "escape.zft", stem, ext),
          "parse_stream_relative_path rejects .. traversal");
    check(!vise_vfs::parse_stream_relative_path(std::filesystem::path("vehicles") / ".." / "bad.zft", stem, ext),
          "parse_stream_relative_path rejects nested .. traversal");
    check(!vise_vfs::parse_stream_relative_path(std::filesystem::path(".hidden"), stem, ext),
          "parse_stream_relative_path rejects empty stem");
    check(!vise_vfs::parse_stream_relative_path(std::filesystem::path("README"), stem, ext),
          "parse_stream_relative_path rejects extensionless file");
    check(vise_vfs::is_ignored_stream_file("README", "txt"), "ignores README.txt");
    check(vise_vfs::is_ignored_stream_file("notes", ".MD"), "ignores .md");
    check(vise_vfs::is_ignored_stream_file("settings", "ini"), "ignores .ini");
    check(vise_vfs::is_ignored_stream_file("README", ""), "ignores extensionless README");
    check(!vise_vfs::is_ignored_stream_file("banshee", "zft"), "does not ignore .zft");

    // Recursive scan of a temporary mods/stream/ directory
    const auto tmp = std::filesystem::temp_directory_path() / "vise_vfs_unit_stream_test";
    const auto external_target = std::filesystem::temp_directory_path() / "vise_vfs_unit_stream_ext.zft";
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
    std::filesystem::remove(external_target, ec);

    std::filesystem::create_directories(tmp / "vehicles", ec);
    std::filesystem::create_directories(tmp / "weapons" / "rifles", ec);

    {
        std::ofstream(tmp / "README.txt") << "Layer 2 stream folder readme\n";
        std::ofstream(tmp / "README") << "extensionless readme\n";
        std::ofstream(tmp / "vehicles" / "notes.md") << "# ignored markdown\n";
        std::ofstream(tmp / "vehicles" / "overrides.ini") << "[ignored]\n";
        std::ofstream(tmp / "vehicles" / "Banshee.ZFT") << "RSC8_BANSHEE";
        std::ofstream(tmp / "vehicles" / "banshee.ztd") << "RSC8_BANSHEE_TEX";
        std::ofstream(tmp / "weapons" / "rifles" / "w_ar_carbine.zdr") << "RSC8_CARBINE";
        std::ofstream(external_target) << "EXTERNAL_SYMLINK_TARGET";
    }

    // Attempt symlink creation (may be unprivileged on Windows; verify if supported)
    std::error_code sym_ec;
    std::filesystem::create_symlink(external_target, tmp / "vehicles" / "linked_car.zft", sym_ec);
    const bool symlink_created = !sym_ec;

    vise_vfs::StreamIndex index;
    const auto stats = index.scan(tmp, 1024u);
    check(stats.root_exists, "stream scan found root");
    check(stats.file_count == 3u, "stream scan indexed 3 streaming assets (ignoring README/md/ini)");
    check(stats.skipped_ignored == 4u, "stream scan counted 4 ignored files");
    if (symlink_created) {
        check(stats.skipped_symlinks == 1u, "stream scan rejected symlink for safety");
    }

    // Reject traversal, ignored extensions, and overlong paths in add_entry
    check(!index.add_entry("C:/mods/stream/../escape.zft", "escape", "zft"),
          "StreamIndex::add_entry rejects .. traversal");
    check(!index.add_entry("C:/mods/stream/README.txt", "README", "txt"),
          "StreamIndex::add_entry rejects ignored README.txt");
    check(!index.add_entry(std::string(vise_vfs::kStreamMaxPathBytes + 5u, 'a'), "long", "zft"),
          "StreamIndex::add_entry rejects overlong path");

    // Bind entries and verify O(1) lookup by (typeId, hash32) and (typeId, hash64)
    const auto entries = index.snapshot_entries();
    check(entries.size() == 3u, "snapshot_entries returned 3 entries");

    std::size_t idx_zft = entries.size();
    std::size_t idx_ztd = entries.size();
    std::size_t idx_zdr = entries.size();
    for (std::size_t i = 0u; i < entries.size(); ++i) {
        if (entries[i].stem == "banshee" && entries[i].ext == "zft") {
            idx_zft = i;
        } else if (entries[i].stem == "banshee" && entries[i].ext == "ztd") {
            idx_ztd = i;
        } else if (entries[i].stem == "w_ar_carbine" && entries[i].ext == "zdr") {
            idx_zdr = i;
        }
    }
    check(idx_zft < entries.size() && idx_ztd < entries.size() && idx_zdr < entries.size(),
          "parsed lowercase stems and extensions for all 3 scanned stream files");

    check(index.bind_entry(idx_zft, 10u, 7u, 0x11223344u, 0xAAAABBBBCCCCDDDDULL, true),
          "bind_entry succeeded for banshee.zft");
    check(index.bind_entry(idx_ztd, 11u, 8u, 0x55667788u, 0ULL, true),
          "bind_entry succeeded for banshee.ztd (hash32-only)");
    check(index.bind_entry(idx_zdr, 12u, 9u, 0u, 0x123456789ABCDEF0ULL, false),
          "bind_entry succeeded for w_ar_carbine.zdr (hash64-only)");
    check(index.has_bound_entries(), "has_bound_entries is true after binding");

    uint16_t raw_idx = vise_vfs::kInvalidRawEntryIndex;
    std::size_t entry_idx = 999u;
    check(index.lookup_by_hash32(7u, 0x11223344u, &raw_idx, &entry_idx) &&
              raw_idx == 10u && entry_idx == idx_zft,
          "lookup_by_hash32 matches (typeId=7, hash32)");
    check(!index.lookup_by_hash32(8u, 0x11223344u, &raw_idx, &entry_idx),
          "lookup_by_hash32 rejects mismatched typeId");

    check(index.lookup_by_hash64(7u, 0xAAAABBBBCCCCDDDDULL, &raw_idx, &entry_idx) &&
              raw_idx == 10u && entry_idx == idx_zft,
          "lookup_by_hash64 matches (typeId=7, hash64)");
    check(index.lookup_by_hash64(9u, 0x123456789ABCDEF0ULL, &raw_idx, &entry_idx) &&
              raw_idx == 12u && entry_idx == idx_zdr,
          "lookup_by_hash64 matches hash64-only entry");

    // Combined lookup_override: prefers hash64, falls back to hash32
    std::string matched_path;
    check(index.lookup_override(8u, 0x55667788u, 0xDEADBEEFCAFEBABEULL, &raw_idx, &entry_idx, &matched_path) &&
              raw_idx == 11u && entry_idx == idx_ztd && matched_path.find("banshee.ztd") != std::string::npos,
          "lookup_override falls back to hash32 when hash64 misses");

    // Disabled index suppresses all lookups cleanly
    index.set_enabled(false);
    check(!index.lookup_by_hash32(7u, 0x11223344u), "disabled StreamIndex suppresses lookup_by_hash32");
    check(!index.lookup_by_hash64(7u, 0xAAAABBBBCCCCDDDDULL), "disabled StreamIndex suppresses lookup_by_hash64");
    check(!index.lookup_override(7u, 0x11223344u, 0xAAAABBBBCCCCDDDDULL), "disabled StreamIndex suppresses lookup_override");
    index.set_enabled(true);

    std::filesystem::remove_all(tmp, ec);
    std::filesystem::remove(external_target, ec);
}

class MockStreamBackend final : public vise_vfs::IStreamBackend {
public:
    struct RawBindSpec {
        uint16_t raw_idx = vise_vfs::kInvalidRawEntryIndex;
        vise_vfs::StreamAssetMeta meta{};
    };

    struct ExistingSlotSpec {
        bool module_ready = true;
        uint32_t local_idx = vise_vfs::kInvalidLocalSlot;
        uint32_t str_index = vise_vfs::kInvalidStrIndex;
        bool loaded = false;
    };

    struct ReplaceCall {
        uint32_t str_index = 0u;
        uint32_t raw_handle = 0u;
        bool is_resource = false;
    };

    std::unordered_map<std::string, RawBindSpec> raw_files{};
    std::unordered_map<uint32_t, vise_vfs::StreamAssetMeta> rpf_assets{};
    std::unordered_map<uint64_t, ExistingSlotSpec> existing_slots{};

    std::vector<uint32_t> registered_handles{};
    std::vector<ReplaceCall> replace_calls{};
    uint32_t next_str_index = 5000u;
    bool fail_next_register = false;

    static uint64_t slot_key(uint32_t type_id, uint32_t hash32) noexcept {
        return (static_cast<uint64_t>(type_id) << 32u) | static_cast<uint64_t>(hash32);
    }

    uint16_t bind_raw_file(const char* local_utf8_path,
                           vise_vfs::StreamAssetMeta& out_meta) override {
        const auto it = raw_files.find(local_utf8_path ? local_utf8_path : "");
        if (it == raw_files.end()) {
            out_meta = {};
            return vise_vfs::kInvalidRawEntryIndex;
        }
        out_meta = it->second.meta;
        return it->second.raw_idx;
    }

    bool query_collection_asset(uint32_t handle,
                                vise_vfs::StreamAssetMeta& out_meta) override {
        const auto it = rpf_assets.find(handle);
        if (it == rpf_assets.end()) {
            out_meta = {};
            return false;
        }
        out_meta = it->second;
        return true;
    }

    bool call_register_streaming_file(uint32_t handle,
                                      uint32_t& out_str_index) override {
        registered_handles.push_back(handle);
        if (fail_next_register) {
            fail_next_register = false;
            out_str_index = vise_vfs::kInvalidStrIndex;
            return false;
        }
        out_str_index = next_str_index++;
        return true;
    }

    bool find_existing_slot(uint32_t file_type_id,
                            uint32_t hash32,
                            uint64_t /*hash64*/,
                            uint32_t& out_local_idx,
                            uint32_t& out_str_index) override {
        const auto it = existing_slots.find(slot_key(file_type_id, hash32));
        if (it == existing_slots.end()) {
            out_local_idx = vise_vfs::kInvalidLocalSlot;
            out_str_index = vise_vfs::kInvalidStrIndex;
            return true; // module ready, slot miss -> brand-new add-on
        }
        if (!it->second.module_ready) {
            return false; // module not initialized yet -> keep BoundToRaw
        }
        out_local_idx = it->second.local_idx;
        out_str_index = it->second.str_index;
        return true;
    }

    bool is_loaded(uint32_t str_index) override {
        for (const auto& [k, spec] : existing_slots) {
            (void)k;
            if (spec.str_index == str_index) {
                return spec.loaded;
            }
        }
        return false;
    }

    void replace_object_handle(uint32_t str_index,
                               uint32_t raw_handle,
                               bool is_resource) override {
        replace_calls.push_back(ReplaceCall{str_index, raw_handle, is_resource});
    }
};

void mock_stream_log_collector(vise_vfs::StreamEventKind kind,
                               const char* /*asset_path*/,
                               const char* /*detail*/,
                               void* user) {
    auto* events = static_cast<std::vector<vise_vfs::StreamEventKind>*>(user);
    if (events != nullptr) {
        events->push_back(kind);
    }
}

void test_stream_router_scenarios() {
    vise_vfs::StreamIndex index;
    MockStreamBackend backend;
    std::vector<vise_vfs::StreamEventKind> events;

    // 5 synthetic entries covering every Layer 2 outcome:
    //   0: boot-time RPF mount intercept
    //   1: brand-new add-on registration (FindSlotFromHashKey miss)
    //   2: safe late replacement (existing slot && !IsLoaded)
    //   3: safe SkippedLoaded (existing slot && IsLoaded)
    //   4: unknown file failing RawStreamer::GetEntryIndex
    std::size_t idx_mount = 0u;
    std::size_t idx_addon = 0u;
    std::size_t idx_late = 0u;
    std::size_t idx_loaded = 0u;
    std::size_t idx_bad = 0u;

    check(index.add_entry("F:/mods/stream/mount_car.zft", "mount_car", "zft", 2048u, &idx_mount),
          "add mount_car.zft");
    check(index.add_entry("F:/mods/stream/addon_car.zft", "addon_car", "zft", 4096u, &idx_addon),
          "add addon_car.zft");
    check(index.add_entry("F:/mods/stream/late_tex.ztd", "late_tex", "ztd", 1024u, &idx_late),
          "add late_tex.ztd");
    check(index.add_entry("F:/mods/stream/resident_ped.zdd", "resident_ped", "zdd", 8192u, &idx_loaded),
          "add resident_ped.zdd");
    check(index.add_entry("F:/mods/stream/unknown.foo", "unknown", "foo", 64u, &idx_bad),
          "add unknown.foo");

    backend.raw_files["F:/mods/stream/mount_car.zft"]    = {101u, {7u, 0x1001u, 0xA001ULL, true}};
    backend.raw_files["F:/mods/stream/addon_car.zft"]    = {102u, {7u, 0x2002u, 0xA002ULL, true}};
    backend.raw_files["F:/mods/stream/late_tex.ztd"]     = {103u, {8u, 0x3003u, 0xA003ULL, true}};
    backend.raw_files["F:/mods/stream/resident_ped.zdd"] = {104u, {9u, 0x4004u, 0xA004ULL, false}};
    // unknown.foo intentionally omitted from raw_files -> returns kInvalidRawEntryIndex

    // RPF handles (collectionId != 0)
    constexpr uint32_t kRpfMountCarHandle = (3u << 16u) | 42u;
    constexpr uint32_t kRpfUnmoddedHandle = (3u << 16u) | 99u;
    backend.rpf_assets[kRpfMountCarHandle] = {7u, 0x1001u, 0xA001ULL, true};
    backend.rpf_assets[kRpfUnmoddedHandle] = {7u, 0x9999u, 0xF999ULL, true};

    // Existing slot setup for sync_pending():
    // - addon_car initially module_ready=false to test retry, then flipped to true (miss -> RegisterAddon)
    backend.existing_slots[MockStreamBackend::slot_key(7u, 0x2002u)] = {
        false, vise_vfs::kInvalidLocalSlot, vise_vfs::kInvalidStrIndex, false};
    // - late_tex exists in module 8, str_index=777, NOT loaded -> ReplaceLate
    backend.existing_slots[MockStreamBackend::slot_key(8u, 0x3003u)] = {true, 55u, 777u, false};
    // - resident_ped exists in module 9, str_index=888, ALREADY loaded -> SkipLoaded
    backend.existing_slots[MockStreamBackend::slot_key(9u, 0x4004u)] = {true, 66u, 888u, true};

    vise_vfs::StreamRouter router(&index, &backend, &mock_stream_log_collector, &events);

    // Step 1: bind_pending()
    std::size_t bind_failures = 0u;
    const std::size_t bound = router.bind_pending(&bind_failures);
    check(bound == 4u && bind_failures == 1u,
          "bind_pending bound 4 valid entries and recorded 1 failure");

    vise_vfs::StreamEntry e{};
    check(index.get_entry(idx_bad, e) && e.state == vise_vfs::StreamEntryState::Failed,
          "unknown.foo marked Failed on bind failure");

    // Step 2: (a) Boot-time RPF handle swap to RawStreamer collection 0
    uint32_t mount_str_idx = vise_vfs::kInvalidStrIndex;
    check(router.on_register_streaming_file(kRpfMountCarHandle, mount_str_idx) &&
              mount_str_idx == 5000u &&
              backend.registered_handles.size() == 1u &&
              backend.registered_handles.back() == 101u,
          "(a) boot-time mount intercept swapped RPF handle to RawStreamer collection 0 (rawIdx=101)");
    check(index.get_entry(idx_mount, e) &&
              e.state == vise_vfs::StreamEntryState::InterceptedAtMount &&
              e.str_index == 5000u,
          "mount_car.zft transitioned to InterceptedAtMount with assigned str_index");

    // Non-overridden RPF handle passes through unchanged
    uint32_t unmodded_str_idx = vise_vfs::kInvalidStrIndex;
    check(router.on_register_streaming_file(kRpfUnmoddedHandle, unmodded_str_idx) &&
              backend.registered_handles.back() == kRpfUnmoddedHandle,
          "non-overridden RPF handle passed through untouched");

    // Collection-0 handle passes through untouched
    uint32_t raw_pass_str_idx = vise_vfs::kInvalidStrIndex;
    check(router.on_register_streaming_file(250u, raw_pass_str_idx) &&
              backend.registered_handles.back() == 250u,
          "collection 0 RawStreamer handle passed through untouched");

    // Step 3: First sync_pending() -> late_tex replaced, resident_ped skipped, addon_car deferred (module not ready)
    const auto sync1 = router.sync_pending();
    check(sync1.addons_registered == 0u &&
              sync1.late_replacements == 1u &&
              sync1.skipped_loaded == 1u &&
              sync1.failures == 0u,
          "first sync_pending executed 1 late replacement, 1 SkippedLoaded, deferred not-ready addon");

    // Verify (c) Safe late replacement
    check(backend.replace_calls.size() == 1u &&
              backend.replace_calls[0].str_index == 777u &&
              backend.replace_calls[0].raw_handle == 103u &&
              backend.replace_calls[0].is_resource,
          "(c) late replacement called replace_object_handle with rawIdx=103 and is_resource=true");
    check(index.get_entry(idx_late, e) &&
              e.state == vise_vfs::StreamEntryState::ReplacedLate &&
              e.str_index == 777u,
          "late_tex.ztd marked ReplacedLate");

    // Verify (d) Safe SkippedLoaded (never mutated!)
    check(index.get_entry(idx_loaded, e) &&
              e.state == vise_vfs::StreamEntryState::SkippedLoaded &&
              e.str_index == 888u,
          "(d) resident_ped.zdd marked SkippedLoaded without mutating loaded slot");
    check(backend.replace_calls.size() == 1u,
          "replace_object_handle NOT called for already-loaded asset");

    // addon_car should still be BoundToRaw waiting for module init
    check(index.get_entry(idx_addon, e) && e.state == vise_vfs::StreamEntryState::BoundToRaw,
          "addon_car.zft remained BoundToRaw while module was not ready");

    // Step 4: Module becomes ready -> second sync_pending() registers brand-new add-on
    backend.existing_slots.erase(MockStreamBackend::slot_key(7u, 0x2002u));
    const auto sync2 = router.sync_pending();
    check(sync2.addons_registered == 1u &&
              sync2.late_replacements == 0u &&
              sync2.skipped_loaded == 0u &&
              sync2.failures == 0u,
          "(b) second sync_pending registered brand-new add-on when FindSlotFromHashKey missed");
    check(backend.registered_handles.back() == 102u,
          "add-on registration invoked original RegisterStreamingFile with rawIdx=102");
    check(index.get_entry(idx_addon, e) &&
              e.state == vise_vfs::StreamEntryState::RegisteredAddon &&
              e.str_index != vise_vfs::kInvalidStrIndex,
          "addon_car.zft transitioned to RegisteredAddon with assigned str_index");

    // Verify counters & state counts
    const auto cnt = index.counters();
    check(cnt.register_calls_seen == 3u &&
              cnt.mount_intercepts == 1u &&
              cnt.addons_registered == 1u &&
              cnt.late_replacements == 1u &&
              cnt.skipped_loaded == 1u &&
              cnt.bind_failures == 1u,
          "StreamCounters accurately tracked all Layer 2 events");

    const auto sc = index.state_counts();
    check(sc.total == 5u &&
              sc.pending == 0u &&
              sc.bound_to_raw == 0u &&
              sc.intercepted_at_mount == 1u &&
              sc.registered_addon == 1u &&
              sc.replaced_late == 1u &&
              sc.skipped_loaded == 1u &&
              sc.failed == 1u &&
              sc.active_bound() == 4u,
          "StreamStateCounts reflects final states of all 5 entries");
    check(events.size() >= 8u, "StreamLogFn received lifecycle events");
}

void test_layer1_excludes_stream_and_layer2_rsc8_safety() {
    const auto tmp = std::filesystem::temp_directory_path() / "vise_vfs_layer_isolation_test";
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);

    // Populate both Layer 1 mounts and nested Layer 2 mods/stream/ subfolders
    std::filesystem::create_directories(tmp / "common" / "data", ec);
    std::filesystem::create_directories(tmp / "platform" / "levels", ec);
    std::filesystem::create_directories(tmp / "stream" / "vehicles" / "super", ec);
    std::filesystem::create_directories(tmp / "stream" / "weapons" / "rifles" / "hd", ec);

    auto write_rsc8 = [](const std::filesystem::path& p, const char* tag) {
        std::ofstream out(p, std::ios::binary);
        const std::array<uint8_t, 16u> hdr = {
            0x52u, 0x53u, 0x43u, 0x38u, // "RSC8" (kRsc8Magic)
            0x01u, 0x00u, 0x00u, 0x00u,
            0x00u, 0x10u, 0x00u, 0x00u,
            0x00u, 0x00u, 0x00u, 0x00u,
        };
        out.write(reinterpret_cast<const char*>(hdr.data()), static_cast<std::streamsize>(hdr.size()));
        out << tag;
    };

    {
        std::ofstream(tmp / "common" / "data" / "handling.meta") << "<CHandlingDataMgr/>";
        std::ofstream(tmp / "platform" / "levels" / "zone.ymap") << "<CMapData/>";
        // Valid RSC8 assets inside mods/stream/ (top-level + deeply nested subfolders)
        write_rsc8(tmp / "stream" / "top_prop.zdr", "TOP_PROP");
        write_rsc8(tmp / "stream" / "vehicles" / "super" / "tempesta.zft", "TEMPESTA_FRAG");
        write_rsc8(tmp / "stream" / "weapons" / "rifles" / "hd" / "duke556.ztd", "DUKE_TEX");
        // Ignored documentation & config files inside mods/stream/
        std::ofstream(tmp / "stream" / "README.txt") << "docs\n";
        std::ofstream(tmp / "stream" / "vehicles" / "super" / "install.md") << "# install\n";
        std::ofstream(tmp / "stream" / "weapons" / "rifles" / "hd" / "pack.ini") << "[pack]\n";
    }

    // Layer 1 VfsIndex MUST strictly exclude mods/stream/* (including all nested subfolders!)
    vise_vfs::VfsIndex l1;
    const auto l1_stats = l1.scan(tmp, 1024u, true);
    check(l1_stats.root_exists, "Layer 1 scan found mods root");
    check(l1_stats.file_count == 2u, "Layer 1 indexed only the 2 non-stream loose overrides");
    check(l1_stats.mount_count == 2u, "Layer 1 discovered only common & platform mounts (never stream)");
    for (const auto& m : l1_stats.mounts) {
        check(m != "stream", "Layer 1 mount list never includes stream");
    }
    check(l1.has_override("common:/data/handling.meta"), "Layer 1 indexed common:/data/handling.meta");
    check(l1.has_override("platform:/levels/zone.ymap"), "Layer 1 indexed platform:/levels/zone.ymap");
    check(!l1.has_override("stream:/top_prop.zdr"), "Layer 1 excluded mods/stream/top_prop.zdr");
    check(!l1.has_override("stream:/vehicles/super/tempesta.zft"),
          "Layer 1 excluded nested mods/stream/vehicles/super/tempesta.zft");
    check(!l1.has_override("stream:/weapons/rifles/hd/duke556.ztd"),
          "Layer 1 excluded deeply nested mods/stream/weapons/rifles/hd/duke556.ztd");

    // Also verify case-insensitive STREAM directory exclusion in Layer 1
    const auto tmp_upper = std::filesystem::temp_directory_path() / "vise_vfs_layer1_upper_stream";
    std::filesystem::remove_all(tmp_upper, ec);
    std::filesystem::create_directories(tmp_upper / "STREAM" / "nested", ec);
    write_rsc8(tmp_upper / "STREAM" / "nested" / "upper_car.zft", "UPPER");
    vise_vfs::VfsIndex l1_upper;
    const auto upper_stats = l1_upper.scan(tmp_upper, 1024u, true);
    check(upper_stats.file_count == 0u && upper_stats.mount_count == 0u,
          "Layer 1 excludes uppercase mods/STREAM/* recursively");
    std::filesystem::remove_all(tmp_upper, ec);

    // Layer 2 StreamIndex accepts all 3 valid RSC8 assets and ignores .txt/.md/.ini
    vise_vfs::StreamIndex l2;
    const auto l2_stats = l2.scan(tmp / "stream", 1024u);
    check(l2_stats.root_exists, "Layer 2 scan found mods/stream root");
    check(l2_stats.file_count == 3u, "Layer 2 indexed all 3 valid RSC8 assets");
    check(l2_stats.skipped_ignored == 3u, "Layer 2 ignored .txt, .md, and .ini files");

    const auto entries = l2.snapshot_entries();
    check(entries.size() == 3u, "Layer 2 snapshot holds 3 RSC8 assets");
    for (const auto& e : entries) {
        std::ifstream in(std::filesystem::path(e.local_utf8_path), std::ios::binary);
        uint32_t magic = 0u;
        in.read(reinterpret_cast<char*>(&magic), sizeof(magic));
        check(magic == vise_vfs::kRsc8Magic, "scanned Layer 2 asset has valid RSC8 magic");
    }

    // Layer 2 rejects .. traversal (forward & backslash) and >250B paths cleanly
    std::string stem;
    std::string ext;
    check(!vise_vfs::parse_stream_relative_path(std::filesystem::path("a") / ".." / "b.zft", stem, ext),
          "parse_stream_relative_path rejects nested .. traversal");
    check(!l2.add_entry("F:/mods/stream/sub/../evil.zft", "evil", "zft"),
          "StreamIndex::add_entry rejects forward-slash .. traversal");
    check(!l2.add_entry("F:\\mods\\stream\\sub\\..\\evil.zft", "evil", "zft"),
          "StreamIndex::add_entry rejects backslash .. traversal");
    check(!l2.add_entry("F:/mods/stream/notes.txt", "notes", "txt"),
          "StreamIndex::add_entry rejects .txt");
    check(!l2.add_entry("F:/mods/stream/readme.md", "readme", "md"),
          "StreamIndex::add_entry rejects .md");
    check(!l2.add_entry("F:/mods/stream/config.ini", "config", "ini"),
          "StreamIndex::add_entry rejects .ini");

    const std::string exact_250 = std::string("F:/") + std::string(vise_vfs::kStreamMaxPathBytes - 7u, 'a') + ".zft";
    const std::string over_251  = std::string("F:/") + std::string(vise_vfs::kStreamMaxPathBytes - 6u, 'a') + ".zft";
    check(exact_250.size() == vise_vfs::kStreamMaxPathBytes, "exact_250 path length == 250B");
    check(over_251.size() == vise_vfs::kStreamMaxPathBytes + 1u, "over_251 path length == 251B");
    check(l2.add_entry(exact_250, "exact250", "zft", 64u),
          "StreamIndex::add_entry accepts 250-byte path");
    check(!l2.add_entry(over_251, "over251", "zft", 64u),
          "StreamIndex::add_entry rejects 251-byte path (>250B cap)");

    // Menu live status formatting checks (Layer 1 & Layer 2 crisp <= 80 char labels)
    {
        vise_vfs::VfsCounters cnt{};
        cnt.redirect_hits = 17u;
        const std::string s1_active = vise_vfs::format_layer1_menu_status(l1_stats, cnt, true, false, true);
        check(s1_active.size() <= 80u &&
                  s1_active.find("已挂接") != std::string::npos &&
                  s1_active.find("2 文件") != std::string::npos &&
                  s1_active.find("2 挂载") != std::string::npos &&
                  s1_active.find("17 命中") != std::string::npos,
              "Layer 1 active menu status formats hook, files, mounts, and hits crisply");

        const std::string s1_off = vise_vfs::format_layer1_menu_status(l1_stats, cnt, false, false, false);
        check(s1_off.size() <= 80u &&
                  s1_off.find("关") != std::string::npos &&
                  s1_off.find("延迟") != std::string::npos,
              "Layer 1 disabled/deferred menu status formats crisply");

        vise_vfs::StreamStateCounts sc{};
        sc.total = 3u;
        sc.bound_to_raw = 1u;
        sc.intercepted_at_mount = 1u;
        sc.failed = 1u;
        const std::string s2_active = vise_vfs::format_layer2_menu_status(l2_stats, sc, true, false, true);
        check(s2_active.size() <= 80u &&
                  s2_active.find("已挂接") != std::string::npos &&
                  s2_active.find("2 绑定") != std::string::npos &&
                  s2_active.find("1 失败") != std::string::npos,
              "Layer 2 active menu status formats hook, bound, and failed counts crisply");

        const std::string s2_fail = vise_vfs::format_layer2_menu_status(l2_stats, sc, false, true, true);
        check(s2_fail.size() <= 80u && s2_fail.find("失败") != std::string::npos,
              "Layer 2 failed hook menu status formats crisply");
    }

    std::filesystem::remove_all(tmp, ec);
}


void test_security_and_reliability_hardening() {
    // 1. Mount traversal rejection ('.' and '..') & UTF-8 multibyte preservation
    std::string key;
    check(!vise_vfs::normalize_vfs_path("..:/secret.xml", key), "reject '..' mount name");
    check(!vise_vfs::normalize_vfs_path(".:/file.xml", key), "reject '.' mount name");
    check(vise_vfs::normalize_vfs_path("COMMON:/Data/caf\xC3\xA9/MOD.xml", key) &&
              key == "common:/data/caf\xC3\xA9/mod.xml",
          "preserve UTF-8 multibyte sequences while ASCII-lowercasing");

    // 2. VfsIndex::insert_override validates local_utf8_path
    vise_vfs::VfsIndex vfs_idx;
    check(!vfs_idx.insert_override("common:/data/a.meta", "F:/mods/../escape.meta"),
          "insert_override rejects '..' traversal in local path");
    check(!vfs_idx.insert_override("common:/data/a.meta", std::string("F:/mods/bad\npath.meta")),
          "insert_override rejects control chars in local path");

    // 3. Config parser: UTF-8 BOM, [vfs] section scoping, quoted #/; preservation, whitespace rejection
    const std::string bom_cfg =
        std::string("\xEF\xBB\xBF") +
        "[other]\n"
        "enabled = false\n"
        "max_files = 16\n"
        "[VFS]\n"
        "enabled = true\n"
        "mods_dir = \"mods #1;v2\" # inline comment\n"
        "stream_dir = '   '\n"
        "max_files = 2048\n";
    const auto cfg = vise_vfs::parse_config_text(bom_cfg);
    check(cfg.enabled, "config respects [VFS] section and ignores [other]");
    check(cfg.mods_dir == "mods #1;v2", "config preserves # and ; inside quoted value");
    check(cfg.stream_dir == "mods/stream", "config rejects whitespace-only quoted stream_dir");
    check(cfg.max_files == 2048u, "config parses max_files inside [VFS] after BOM");

    // 4. StreamIndex: reject zero-hash bind, erase stale keys on rebind, and failed mount intercept
    vise_vfs::StreamIndex sidx;
    std::size_t e0 = 0u;
    check(sidx.add_entry("F:/mods/stream/car.zft", "car", "zft", 512u, &e0), "add car.zft");
    check(!sidx.bind_entry(e0, 1u, 7u, 0u, 0ULL, true), "bind_entry rejects all-zero hashes");
    check(!sidx.has_bound_entries(), "bound_count stays 0 after rejected bind");

    check(sidx.bind_entry(e0, 1u, 7u, 0x1111u, 0xAAAAULL, true), "bind_entry initial hashes");
    check(sidx.bind_entry(e0, 2u, 7u, 0x2222u, 0xBBBBULL, true), "rebind entry to new hashes");
    check(!sidx.lookup_by_hash32(7u, 0x1111u), "rebind erased stale hash32 key");
    check(!sidx.lookup_by_hash64(7u, 0xAAAAULL), "rebind erased stale hash64 key");
    uint16_t raw_out = vise_vfs::kInvalidRawEntryIndex;
    check(sidx.lookup_by_hash32(7u, 0x2222u, &raw_out) && raw_out == 2u, "rebind indexed new hash32");

    MockStreamBackend fail_backend;
    constexpr uint32_t kRpfHandle = (4u << 16u) | 7u;
    fail_backend.rpf_assets[kRpfHandle] = {7u, 0x2222u, 0xBBBBULL, true};
    fail_backend.fail_next_register = true;
    vise_vfs::StreamRouter fail_router(&sidx, &fail_backend);
    uint32_t failed_str_idx = 0u;
    check(!fail_router.on_register_streaming_file(kRpfHandle, failed_str_idx),
          "on_register_streaming_file propagates backend failure");
    vise_vfs::StreamEntry se{};
    check(sidx.get_entry(e0, se) && se.state == vise_vfs::StreamEntryState::Failed,
          "failed mount intercept marks entry Failed instead of InterceptedAtMount");
    check(sidx.counters().mount_intercepts == 0u,
          "failed mount intercept does not increment mount_intercepts");

}

struct StressMockState {
    std::atomic<uint64_t> open_ex_calls{0u};
    std::atomic<uint64_t> open_bulk_calls{0u};
    std::atomic<uint64_t> size_calls{0u};
    std::atomic<uint64_t> attr_calls{0u};
    std::atomic<uint64_t> rename_calls{0u};
    std::atomic<uint64_t> log_calls{0u};
    std::atomic<uint64_t> bad_path_seen{0u};

    std::mutex gate_mutex;
    std::condition_variable gate_cv;
    bool gate_enabled = false;
    bool gate_entered = false;
    bool gate_release = false;

    void reset_gate(bool enabled) {
        std::lock_guard<std::mutex> lock(gate_mutex);
        gate_enabled = enabled;
        gate_entered = false;
        gate_release = false;
    }

    void release_gate() {
        {
            std::lock_guard<std::mutex> lock(gate_mutex);
            gate_release = true;
        }
        gate_cv.notify_all();
    }
};

StressMockState g_stress{};

uint64_t stress_open_ex(vise_vfs::FiDeviceObject*, const char* path, uint8_t, uint32_t, uint32_t) {
    if (path == nullptr || std::strcmp(path, "F:/mods/common/data/handling.meta") != 0) {
        g_stress.bad_path_seen.fetch_add(1u, std::memory_order_relaxed);
    }
    g_stress.open_ex_calls.fetch_add(1u, std::memory_order_relaxed);
    return 0x1234u;
}

uint64_t stress_open_bulk(vise_vfs::FiDeviceObject*, const char* path, uint64_t* out_ptr) {
    if (path == nullptr || std::strcmp(path, "F:/mods/common/data/handling.meta") != 0) {
        g_stress.bad_path_seen.fetch_add(1u, std::memory_order_relaxed);
    }
    if (out_ptr != nullptr) {
        *out_ptr = 0u;
    }
    g_stress.open_bulk_calls.fetch_add(1u, std::memory_order_relaxed);
    return 0x5678u;
}

uint64_t stress_get_file_size(vise_vfs::FiDeviceObject*, const char* path) {
    {
        std::unique_lock<std::mutex> lock(g_stress.gate_mutex);
        if (g_stress.gate_enabled) {
            g_stress.gate_entered = true;
            g_stress.gate_cv.notify_all();
            g_stress.gate_cv.wait(lock, []() { return g_stress.gate_release; });
        }
    }
    if (path == nullptr ||
        (std::strcmp(path, "F:/mods/common/data/handling.meta") != 0 &&
         std::strcmp(path, "F:/raw/local.bin") != 0)) {
        g_stress.bad_path_seen.fetch_add(1u, std::memory_order_relaxed);
    }
    g_stress.size_calls.fetch_add(1u, std::memory_order_relaxed);
    return 4096u;
}

uint64_t stress_get_file_size_alt(vise_vfs::FiDeviceObject*, const char*) {
    return 9999u;
}

uint32_t stress_get_attributes(vise_vfs::FiDeviceObject*, const char* path) {
    if (path == nullptr || std::strcmp(path, "F:/mods/common/data/handling.meta") != 0) {
        g_stress.bad_path_seen.fetch_add(1u, std::memory_order_relaxed);
    }
    g_stress.attr_calls.fetch_add(1u, std::memory_order_relaxed);
    return 0x20u;
}

uint8_t stress_rename(vise_vfs::FiDeviceObject*, const char* from, const char* to) {
    if (from == nullptr || to == nullptr ||
        std::strcmp(from, "F:/mods/common/data/handling.meta") != 0 ||
        std::strcmp(to, "F:/mods/common/data/handling.bak") != 0) {
        g_stress.bad_path_seen.fetch_add(1u, std::memory_order_relaxed);
    }
    g_stress.rename_calls.fetch_add(1u, std::memory_order_relaxed);
    return 1u;
}

const char* stress_fix_relative_name(vise_vfs::FiDeviceObject*,
                                     char* dest,
                                     int32_t dest_size,
                                     const char* src) {
    if (dest != nullptr && dest_size > 0) {
        std::snprintf(dest, static_cast<std::size_t>(dest_size), "NATIVE:%s",
                      src ? src : "");
    }
    return dest;
}

void stress_redirect_log(const char* vfs, const char* local, void* user) {
    if (vfs == nullptr || local == nullptr || user != &g_stress) {
        g_stress.bad_path_seen.fetch_add(1u, std::memory_order_relaxed);
    }
    g_stress.log_calls.fetch_add(1u, std::memory_order_relaxed);
}

struct LogPairState {
    int tag_a = 1;
    int tag_b = 2;
    std::atomic<uint64_t> a_hits{0u};
    std::atomic<uint64_t> b_hits{0u};
    std::atomic<uint64_t> mismatches{0u};
};

LogPairState g_log_pair{};

void log_cb_a(const char*, const char*, void* user) {
    if (user != &g_log_pair.tag_a) {
        g_log_pair.mismatches.fetch_add(1u, std::memory_order_relaxed);
    }
    g_log_pair.a_hits.fetch_add(1u, std::memory_order_relaxed);
}

void log_cb_b(const char*, const char*, void* user) {
    if (user != &g_log_pair.tag_b) {
        g_log_pair.mismatches.fetch_add(1u, std::memory_order_relaxed);
    }
    g_log_pair.b_hits.fetch_add(1u, std::memory_order_relaxed);
}

template <typename Pred>
bool wait_until_bounded(Pred&& pred, std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!pred()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::yield();
    }
    return true;
}

void test_loose_device_concurrent_bind_unbind() {
    g_stress.open_ex_calls.store(0u, std::memory_order_relaxed);
    g_stress.open_bulk_calls.store(0u, std::memory_order_relaxed);
    g_stress.size_calls.store(0u, std::memory_order_relaxed);
    g_stress.attr_calls.store(0u, std::memory_order_relaxed);
    g_stress.rename_calls.store(0u, std::memory_order_relaxed);
    g_stress.log_calls.store(0u, std::memory_order_relaxed);
    g_stress.bad_path_seen.store(0u, std::memory_order_relaxed);
    g_stress.reset_gate(false);

    std::array<void*, vise_vfs::kFiDeviceVtableSlotCount> local_vt{};
    local_vt.fill(reinterpret_cast<void*>(&mock_stub_slot));
    local_vt[vise_vfs::fi_slot::kOpenEx]          = reinterpret_cast<void*>(&stress_open_ex);
    local_vt[vise_vfs::fi_slot::kOpenBulk]        = reinterpret_cast<void*>(&stress_open_bulk);
    local_vt[vise_vfs::fi_slot::kGetFileSize]     = reinterpret_cast<void*>(&stress_get_file_size);
    local_vt[vise_vfs::fi_slot::kFixRelativeName] = reinterpret_cast<void*>(&stress_fix_relative_name);
    local_vt[vise_vfs::fi_slot::kGetAttributes]   = reinterpret_cast<void*>(&stress_get_attributes);
    local_vt[vise_vfs::fi_slot::kRename]          = reinterpret_cast<void*>(&stress_rename);

    std::array<void*, vise_vfs::kFiDeviceVtableSlotCount> alt_vt = local_vt;
    alt_vt[vise_vfs::fi_slot::kGetFileSize] = reinterpret_cast<void*>(&stress_get_file_size_alt);

    vise_vfs::FiDeviceObject mock_local{local_vt.data()};
    vise_vfs::FiDeviceObject mock_local_alt{alt_vt.data()};
    vise_vfs::VfsIndex index;
    check(index.insert_override("common:/data/handling.meta", "F:/mods/common/data/handling.meta"),
          "stress: insert override 1");
    check(index.insert_override("common:/data/handling.bak", "F:/mods/common/data/handling.bak"),
          "stress: insert override 2");

    vise_vfs::LooseFileDevice loose;
    check(loose.as_device()->vtable != nullptr,
          "stress: vtable is non-null even before initial bind");
    check(loose.bind(&mock_local, &index, &stress_redirect_log, &g_stress),
          "stress: initial bind succeeded");
    check(loose.is_bound(), "stress: is_bound() true after bind");

    auto* dev = loose.as_device();
    using OpenExFn = uint64_t (*)(vise_vfs::FiDeviceObject*, const char*, uint8_t, uint32_t, uint32_t);
    using OpenBulkFn = uint64_t (*)(vise_vfs::FiDeviceObject*, const char*, uint64_t*);
    using GetSizeFn = uint64_t (*)(vise_vfs::FiDeviceObject*, const char*);
    using GetAttrFn = uint32_t (*)(vise_vfs::FiDeviceObject*, const char*);
    using RenameFn = uint8_t (*)(vise_vfs::FiDeviceObject*, const char*, const char*);
    using FixRelFn = const char* (*)(vise_vfs::FiDeviceObject*, char*, int32_t, const char*);

    auto open_ex = reinterpret_cast<OpenExFn>(dev->vtable[vise_vfs::fi_slot::kOpenEx]);
    auto get_size = reinterpret_cast<GetSizeFn>(dev->vtable[vise_vfs::fi_slot::kGetFileSize]);

    constexpr auto kBoundedTimeout = std::chrono::milliseconds(2000);

    // Part 1: Deterministic unbind() drain checkpoint (zero sleep_for timing)
    {
        g_stress.reset_gate(true);
        std::atomic<uint64_t> gated_result{0u};
        std::atomic<bool> slot_exited{false};
        std::thread t_slot([&]() {
            gated_result.store(get_size(dev, "common:/data/handling.meta"), std::memory_order_release);
            slot_exited.store(true, std::memory_order_release);
            g_stress.gate_cv.notify_all();
        });

        bool entered = false;
        {
            std::unique_lock<std::mutex> lock(g_stress.gate_mutex);
            g_stress.gate_cv.wait_for(lock, kBoundedTimeout, [&]() {
                return g_stress.gate_entered || slot_exited.load(std::memory_order_acquire);
            });
            entered = g_stress.gate_entered;
        }
        if (!entered) {
            g_stress.release_gate();
            t_slot.join();
            check(false, slot_exited.load(std::memory_order_acquire)
                             ? "stress: slot thread exited early before entering mock backend"
                             : "stress: timed out waiting for slot thread to enter mock backend");
            return;
        }

        check(loose.in_flight_count() == 1u, "stress: in_flight_count == 1 while slot is active");

        std::atomic<bool> unbind_done{false};
        std::atomic<bool> unbind_drained{false};
        std::thread t_unbind([&]() {
            unbind_drained.store(loose.unbind(kBoundedTimeout), std::memory_order_release);
            unbind_done.store(true, std::memory_order_release);
        });

        // Deterministic checkpoint: wait until unbind() observes the in-flight call and enters drain.
        const bool reached_checkpoint = wait_until_bounded(
            [&]() {
                return loose.is_draining() || unbind_done.load(std::memory_order_acquire);
            },
            kBoundedTimeout);
        check(reached_checkpoint, "stress: unbind reached drain checkpoint within bounded deadline");
        check(loose.is_draining(), "stress: unbind is actively draining while slot is gated");
        check(!loose.is_bound(), "stress: unbind marks unbound immediately while draining");
        check(!unbind_done.load(std::memory_order_acquire),
              "stress: unbind does not return before in-flight SlotGuard exits");

        // A concurrent unbind(0ms) timing out must not clear is_draining() while t_unbind waits.
        check(!loose.unbind(std::chrono::milliseconds(0)),
              "stress: concurrent unbind(0ms) times out while slot is gated");
        check(loose.is_draining(),
              "stress: is_draining() remains true after concurrent unbind(0ms) timeout");

        g_stress.release_gate();
        t_slot.join();
        t_unbind.join();
        g_stress.reset_gate(false);

        check(gated_result.load(std::memory_order_acquire) == 4096u,
              "stress: in-flight slot completed with valid result during unbind drain");
        check(unbind_done.load(std::memory_order_acquire) &&
                  unbind_drained.load(std::memory_order_acquire),
              "stress: unbind completed with clean drain");
        check(!loose.is_draining(), "stress: is_draining() is false after all waiters exit");
        check(loose.in_flight_count() == 0u, "stress: in_flight_count == 0 after unbind");
        check(dev->vtable != nullptr, "stress: device_.vtable stays non-null after unbind");
        check(get_size(dev, "common:/data/handling.meta") == 0u,
              "stress: slot returns safe fallback after unbind");
    }

    // Part 2: Drain timeout keeps in-flight accounting airtight and prevents orig_vtable overwrite
    {
        check(loose.bind(&mock_local, &index, &stress_redirect_log, &g_stress),
              "timeout: bind succeeded");
        g_stress.reset_gate(true);
        std::atomic<uint64_t> gated_result{0u};
        std::atomic<bool> slot_exited{false};
        std::thread t_slot([&]() {
            gated_result.store(get_size(dev, "common:/data/handling.meta"), std::memory_order_release);
            slot_exited.store(true, std::memory_order_release);
            g_stress.gate_cv.notify_all();
        });

        bool entered = false;
        {
            std::unique_lock<std::mutex> lock(g_stress.gate_mutex);
            g_stress.gate_cv.wait_for(lock, kBoundedTimeout, [&]() {
                return g_stress.gate_entered || slot_exited.load(std::memory_order_acquire);
            });
            entered = g_stress.gate_entered;
        }
        if (!entered) {
            g_stress.release_gate();
            t_slot.join();
            g_stress.reset_gate(false);
            check(false, slot_exited.load(std::memory_order_acquire)
                             ? "timeout: slot thread exited early before entering mock backend"
                             : "timeout: timed out waiting for slot thread to enter mock backend");
            return;
        }

        // Run unbind(15ms) on a worker thread with an independent test deadline so a
        // regression where unbind() blocks indefinitely fails cleanly instead of hanging.
        std::atomic<bool> unbind_finished{false};
        std::atomic<bool> unbind_drained{true};
        std::thread t_unbind([&]() {
            unbind_drained.store(loose.unbind(std::chrono::milliseconds(15)),
                                 std::memory_order_release);
            unbind_finished.store(true, std::memory_order_release);
        });

        const bool unbind_returned_in_time = wait_until_bounded(
            [&]() { return unbind_finished.load(std::memory_order_acquire); },
            kBoundedTimeout);
        check(unbind_returned_in_time,
              "timeout: unbind(15ms) returned within independent test deadline");
        if (!unbind_returned_in_time) {
            g_stress.release_gate();
            t_slot.join();
            t_unbind.join();
            g_stress.reset_gate(false);
            return;
        }
        t_unbind.join();

        check(!unbind_drained.load(std::memory_order_acquire),
              "timeout: unbind reports false when drain times out");
        check(!loose.is_bound(), "timeout: is_bound() is false after timed-out unbind");
        check(loose.in_flight_count() == 1u,
              "timeout: in_flight_count stays 1 after timed-out unbind");
        check(dev->vtable != nullptr,
              "timeout: device_.vtable remains non-null after timed-out unbind");

        // Subsequent bind() MUST fail while the timed-out call is still in flight,
        // preventing orig_vtable overwrite underneath the active call.
        check(!loose.bind(&mock_local_alt, &index, nullptr, nullptr),
              "timeout: bind refuses to replace binding while timed-out call is still in flight");

        g_stress.release_gate();
        t_slot.join();
        g_stress.reset_gate(false);

        check(gated_result.load(std::memory_order_acquire) == 4096u,
              "timeout: active call completed using original vtable");
        check(loose.in_flight_count() == 0u,
              "timeout: in_flight_count returns to 0 after gated call exits");
        check(loose.bind(&mock_local_alt, &index, nullptr, nullptr),
              "timeout: bind succeeds once timed-out call has drained");
        check(get_size(dev, "common:/data/handling.meta") == 9999u,
              "timeout: rebound device dispatches to new vtable");
        check(loose.unbind(kBoundedTimeout), "timeout: clean unbind after rebind");
    }

    // Part 3: Atomic (log_fn, log_user) snapshot under concurrent set_log_callback()
    {
        g_log_pair.a_hits.store(0u, std::memory_order_relaxed);
        g_log_pair.b_hits.store(0u, std::memory_order_relaxed);
        g_log_pair.mismatches.store(0u, std::memory_order_relaxed);

        check(loose.bind(&mock_local, &index, &log_cb_a, &g_log_pair.tag_a),
              "log_pair: bind succeeded");

        std::atomic<bool> stop_log{false};
        std::vector<std::thread> log_workers;
        log_workers.reserve(2u);
        for (int i = 0; i < 2; ++i) {
            log_workers.emplace_back([&]() {
                while (!stop_log.load(std::memory_order_acquire)) {
                    (void)open_ex(dev, "common:/data/handling.meta", 1u, 3u, 0x80u);
                }
            });
        }

        check(wait_until_bounded(
                  [&]() { return g_log_pair.a_hits.load(std::memory_order_acquire) > 0u; },
                  kBoundedTimeout),
              "log_pair: observed callback A before toggling");

        loose.set_log_callback(&log_cb_b, &g_log_pair.tag_b);
        check(wait_until_bounded(
                  [&]() { return g_log_pair.b_hits.load(std::memory_order_acquire) > 0u; },
                  kBoundedTimeout),
              "log_pair: observed callback B after toggling");

        for (int i = 0; i < 200; ++i) {
            if (i % 3 == 0) {
                loose.set_log_callback(&log_cb_a, &g_log_pair.tag_a);
            } else if (i % 3 == 1) {
                loose.set_log_callback(&log_cb_b, &g_log_pair.tag_b);
            } else {
                loose.set_log_callback(nullptr, nullptr);
            }
            std::this_thread::yield();
        }

        stop_log.store(true, std::memory_order_release);
        for (auto& t : log_workers) {
            t.join();
        }
        check(loose.unbind(kBoundedTimeout), "log_pair: clean unbind");
        check(g_log_pair.mismatches.load(std::memory_order_acquire) == 0u,
              "log_pair: zero torn (log_fn, log_user) pairs observed");
    }

    // Part 4: Receiver identity check and UAF-window stress with bounded entry handshake
    {
        // Stale call through device A (or nullptr) must never dispatch against newly bound device B.
        vise_vfs::LooseFileDevice dev_a;
        vise_vfs::LooseFileDevice dev_b;
        check(dev_a.bind(&mock_local, &index, nullptr, nullptr), "receiver: dev_a bind succeeded");
        check(dev_a.unbind(kBoundedTimeout), "receiver: dev_a unbind succeeded");
        check(dev_b.bind(&mock_local_alt, &index, nullptr, nullptr), "receiver: dev_b bind succeeded");
        check(get_size(dev_a.as_device(), "common:/data/handling.meta") == 0u,
              "receiver: stale dev_a receiver rejected when dev_b is bound");
        check(get_size(nullptr, "common:/data/handling.meta") == 0u,
              "receiver: null receiver rejected when dev_b is bound");
        check(get_size(dev_b.as_device(), "common:/data/handling.meta") == 9999u,
              "receiver: active dev_b receiver dispatches normally");
        check(dev_b.unbind(kBoundedTimeout), "receiver: dev_b unbind succeeded");

        std::atomic<bool> stop_uaf{false};
        std::atomic<vise_vfs::FiDeviceObject*> active_target{nullptr};
        std::atomic<uint64_t> bound_entries{0u};
        std::atomic<uint64_t> uaf_bad{0u};
        std::thread uaf_worker([&]() {
            while (!stop_uaf.load(std::memory_order_acquire)) {
                auto* target = active_target.load(std::memory_order_acquire);
                if (target == nullptr) {
                    std::this_thread::yield();
                    continue;
                }
                const uint64_t sz = get_size(target, "common:/data/handling.meta");
                if (sz == 4096u) {
                    bound_entries.fetch_add(1u, std::memory_order_release);
                } else if (sz != 0u) {
                    uaf_bad.fetch_add(1u, std::memory_order_relaxed);
                }
            }
        });

        uint64_t entered_cycles = 0u;
        for (int i = 0; i < 64; ++i) {
            vise_vfs::LooseFileDevice ephemeral;
            check(ephemeral.bind(&mock_local, &index, nullptr, nullptr),
                  "uaf: ephemeral bind succeeded");
            const uint64_t before = bound_entries.load(std::memory_order_acquire);
            active_target.store(ephemeral.as_device(), std::memory_order_release);
            const bool worker_entered = wait_until_bounded(
                [&]() { return bound_entries.load(std::memory_order_acquire) > before; },
                kBoundedTimeout);
            check(worker_entered,
                  "uaf: worker entered bound ephemeral wrapper before unbind/destroy");
            if (worker_entered) {
                ++entered_cycles;
            }
            check(ephemeral.unbind(kBoundedTimeout), "uaf: ephemeral unbind drained cleanly");
        }
        active_target.store(nullptr, std::memory_order_release);

        stop_uaf.store(true, std::memory_order_release);
        uaf_worker.join();
        check(entered_cycles == 64u,
              "uaf: worker deterministically entered every ephemeral wrapper");
        check(uaf_bad.load(std::memory_order_acquire) == 0u,
              "uaf: zero invalid results across wrapper destruction cycles");
    }

    // Part 5: Concurrent multi-threaded slot calls via live vtable with strict per-slot phases
    {
        enum class StressPhase : uint8_t {
            StableBound = 0u,
            Transitioning = 1u,
            StableUnbound = 2u,
            Churn = 3u
        };

        std::atomic<bool> stop{false};
        std::atomic<uint8_t> phase{static_cast<uint8_t>(StressPhase::StableBound)};
        std::atomic<uint64_t> bound_hits{0u};
        std::atomic<uint64_t> unbound_fallbacks{0u};
        std::atomic<uint64_t> bad_returns{0u};
        std::atomic<uint64_t> null_vtable_seen{0u};
        std::atomic<uint64_t> phase_violations{0u};
        std::array<std::atomic<uint64_t>, 6u> slot_bound_hits{};
        std::array<std::atomic<uint64_t>, 6u> slot_unbound_hits{};
        for (std::size_t i = 0u; i < 6u; ++i) {
            slot_bound_hits[i].store(0u, std::memory_order_relaxed);
            slot_unbound_hits[i].store(0u, std::memory_order_relaxed);
        }

        check(loose.bind(&mock_local, &index, &stress_redirect_log, &g_stress),
              "stress: initial bind for phase 1");

        constexpr int kWorkerCount = 4;
        std::vector<std::thread> workers;
        workers.reserve(kWorkerCount);
        for (int w = 0; w < kWorkerCount; ++w) {
            workers.emplace_back([&, w]() {
                uint64_t iter = 0u;
                while (!stop.load(std::memory_order_acquire)) {
                    const auto phase_before = phase.load(std::memory_order_seq_cst);
                    void** vt = vise_vfs::atomic_detail::atomic_load(dev->vtable, std::memory_order_acquire);
                    if (vt == nullptr) {
                        null_vtable_seen.fetch_add(1u, std::memory_order_relaxed);
                        ++iter;
                        continue;
                    }

                    const std::size_t slot_case =
                        static_cast<std::size_t>((iter + static_cast<uint64_t>(w)) % 6u);
                    bool saw_bound = false;
                    bool saw_unbound = false;

                    switch (slot_case) {
                        case 0u: {
                            auto fn = reinterpret_cast<OpenExFn>(vt[vise_vfs::fi_slot::kOpenEx]);
                            if (fn == nullptr) {
                                bad_returns.fetch_add(1u, std::memory_order_relaxed);
                                break;
                            }
                            const uint64_t h = fn(dev, "common:/data/handling.meta", 1u, 3u, 0x80u);
                            if (h == 0x1234u) {
                                saw_bound = true;
                            } else if (h == ~uint64_t{0u}) {
                                saw_unbound = true;
                            } else {
                                bad_returns.fetch_add(1u, std::memory_order_relaxed);
                            }
                            break;
                        }
                        case 1u: {
                            auto fn = reinterpret_cast<OpenBulkFn>(vt[vise_vfs::fi_slot::kOpenBulk]);
                            if (fn == nullptr) {
                                bad_returns.fetch_add(1u, std::memory_order_relaxed);
                                break;
                            }
                            uint64_t out = 77u;
                            const uint64_t h = fn(dev, "common:/data/handling.meta", &out);
                            if (h == 0x5678u && out == 0u) {
                                saw_bound = true;
                            } else if (h == ~uint64_t{0u}) {
                                saw_unbound = true;
                            } else {
                                bad_returns.fetch_add(1u, std::memory_order_relaxed);
                            }
                            break;
                        }
                        case 2u: {
                            auto fn = reinterpret_cast<GetSizeFn>(vt[vise_vfs::fi_slot::kGetFileSize]);
                            if (fn == nullptr) {
                                bad_returns.fetch_add(1u, std::memory_order_relaxed);
                                break;
                            }
                            const uint64_t sz = fn(dev, (iter & 1u) ? "common:/data/handling.meta" : "F:/raw/local.bin");
                            if (sz == 4096u) {
                                saw_bound = true;
                            } else if (sz == 0u) {
                                saw_unbound = true;
                            } else {
                                bad_returns.fetch_add(1u, std::memory_order_relaxed);
                            }
                            break;
                        }
                        case 3u: {
                            auto fn = reinterpret_cast<GetAttrFn>(vt[vise_vfs::fi_slot::kGetAttributes]);
                            if (fn == nullptr) {
                                bad_returns.fetch_add(1u, std::memory_order_relaxed);
                                break;
                            }
                            const uint32_t attr = fn(dev, "COMMON:\\DATA\\handling.meta");
                            if (attr == 0x20u) {
                                saw_bound = true;
                            } else if (attr == 0xFFFFFFFFu) {
                                saw_unbound = true;
                            } else {
                                bad_returns.fetch_add(1u, std::memory_order_relaxed);
                            }
                            break;
                        }
                        case 4u: {
                            auto fn = reinterpret_cast<RenameFn>(vt[vise_vfs::fi_slot::kRename]);
                            if (fn == nullptr) {
                                bad_returns.fetch_add(1u, std::memory_order_relaxed);
                                break;
                            }
                            const uint8_t ok = fn(dev, "common:/data/handling.meta", "common:/data/handling.bak");
                            if (ok == 1u) {
                                saw_bound = true;
                            } else if (ok == 0u) {
                                saw_unbound = true;
                            } else {
                                bad_returns.fetch_add(1u, std::memory_order_relaxed);
                            }
                            break;
                        }
                        default: {
                            auto fn = reinterpret_cast<FixRelFn>(vt[vise_vfs::fi_slot::kFixRelativeName]);
                            if (fn == nullptr) {
                                bad_returns.fetch_add(1u, std::memory_order_relaxed);
                                break;
                            }
                            char buf[128]{};
                            const char* res = fn(dev, buf, static_cast<int32_t>(sizeof(buf)), "common:/data/handling.meta");
                            if (res != buf) {
                                bad_returns.fetch_add(1u, std::memory_order_relaxed);
                            } else if (std::strcmp(buf, "F:/mods/common/data/handling.meta") == 0) {
                                saw_bound = true;
                            } else if (buf[0] == '\0') {
                                saw_unbound = true;
                            } else {
                                bad_returns.fetch_add(1u, std::memory_order_relaxed);
                            }
                            break;
                        }
                    }

                    const auto phase_after = phase.load(std::memory_order_seq_cst);
                    if (saw_bound) {
                        bound_hits.fetch_add(1u, std::memory_order_relaxed);
                        slot_bound_hits[slot_case].fetch_add(1u, std::memory_order_release);
                        if (phase_before == static_cast<uint8_t>(StressPhase::StableUnbound) &&
                            phase_after == static_cast<uint8_t>(StressPhase::StableUnbound)) {
                            phase_violations.fetch_add(1u, std::memory_order_relaxed);
                        }
                    } else if (saw_unbound) {
                        unbound_fallbacks.fetch_add(1u, std::memory_order_relaxed);
                        slot_unbound_hits[slot_case].fetch_add(1u, std::memory_order_release);
                        if (phase_before == static_cast<uint8_t>(StressPhase::StableBound) &&
                            phase_after == static_cast<uint8_t>(StressPhase::StableBound)) {
                            phase_violations.fetch_add(1u, std::memory_order_relaxed);
                        }
                    }
                    ++iter;
                }
            });
        }

        // Deterministic phase 1 (held stable bound): every slot must strictly observe bound execution.
        const bool all_slots_bound = wait_until_bounded(
            [&]() {
                for (std::size_t i = 0u; i < 6u; ++i) {
                    if (slot_bound_hits[i].load(std::memory_order_acquire) == 0u) {
                        return false;
                    }
                }
                return true;
            },
            kBoundedTimeout);
        check(all_slots_bound,
              "stress: all 6 slots observed bound execution deterministically in stable bound phase");

        // Transition to phase 2 (held stable unbound): every slot must strictly observe unbound fallback.
        phase.store(static_cast<uint8_t>(StressPhase::Transitioning), std::memory_order_seq_cst);
        check(loose.unbind(kBoundedTimeout), "stress: phase 2 unbind drained cleanly");
        phase.store(static_cast<uint8_t>(StressPhase::StableUnbound), std::memory_order_seq_cst);

        const bool all_slots_unbound = wait_until_bounded(
            [&]() {
                for (std::size_t i = 0u; i < 6u; ++i) {
                    if (slot_unbound_hits[i].load(std::memory_order_acquire) == 0u) {
                        return false;
                    }
                }
                return true;
            },
            kBoundedTimeout);
        check(all_slots_unbound,
              "stress: all 6 slots observed unbound fallback deterministically in stable unbound phase");

        // Active churn phase: either bound or unbound result is valid while toggling rapidly.
        phase.store(static_cast<uint8_t>(StressPhase::Churn), std::memory_order_seq_cst);
        for (int cycle = 0; cycle < 120; ++cycle) {
            check(loose.bind(&mock_local, &index, (cycle % 2 == 0) ? &stress_redirect_log : nullptr, &g_stress),
                  "stress: bind succeeded in cycle");
            if (cycle % 3 == 0) {
                loose.set_log_callback(&stress_redirect_log, &g_stress);
            }
            if (cycle % 5 == 0) {
                // Exercise direct rebind (while already bound) without nulling device_.vtable.
                check(loose.bind(&mock_local, &index, &stress_redirect_log, &g_stress),
                      "stress: direct rebind succeeded in cycle");
            }
            std::this_thread::yield();
            check(loose.unbind(kBoundedTimeout), "stress: cycle unbind drained cleanly");
            std::this_thread::yield();
        }

        stop.store(true, std::memory_order_release);
        for (auto& t : workers) {
            t.join();
        }
        check(loose.unbind(kBoundedTimeout), "stress: final unbind drained cleanly");

        check(null_vtable_seen.load(std::memory_order_acquire) == 0u,
              "stress: device_.vtable was never null during concurrent bind/rebind/unbind");
        check(phase_violations.load(std::memory_order_acquire) == 0u,
              "stress: zero per-slot phase expectation violations during stable setup phases");
        check(bad_returns.load(std::memory_order_acquire) == 0u,
              "stress: zero invalid slot return values under concurrent bind/unbind");
        check(g_stress.bad_path_seen.load(std::memory_order_acquire) == 0u,
              "stress: zero corrupted paths or callbacks under concurrent bind/unbind");
        check(bound_hits.load(std::memory_order_acquire) > 0u,
              "stress: workers observed bound slot executions");
        check(unbound_fallbacks.load(std::memory_order_acquire) > 0u,
              "stress: workers observed safe unbound fallbacks");
        check(loose.in_flight_count() == 0u && !loose.is_bound(),
              "stress: final state is cleanly unbound with zero in-flight slots");
    }
}
void test_libcxx_atomic_and_edge_hardening() {
    // 1. ABI & trivially-copyable guarantees + atomic_detail load/store/CAS
    static_assert(std::is_trivially_copyable_v<vise_vfs::FiDeviceObject>,
                  "FiDeviceObject must remain trivially copyable for RAGE9 ABI");
    static_assert(sizeof(vise_vfs::FiDeviceObject) == sizeof(void**),
                  "FiDeviceObject layout must match a single vtable pointer");

    void* slot_a = reinterpret_cast<void*>(&mock_stub_slot);
    void* slot_b = reinterpret_cast<void*>(&mock_get_file_size);
    void** ptr_a = &slot_a;
    void** ptr_b = &slot_b;
    void** target = nullptr;

    vise_vfs::atomic_detail::atomic_store(target, ptr_a, std::memory_order_release);
    check(vise_vfs::atomic_detail::atomic_load(target, std::memory_order_acquire) == ptr_a,
          "atomic_detail store/load round-trips pointer");

    void** expected_wrong = nullptr;
    check(!vise_vfs::atomic_detail::atomic_compare_exchange_strong(
              target, expected_wrong, ptr_b,
              std::memory_order_acq_rel, std::memory_order_acquire) &&
              expected_wrong == ptr_a &&
              vise_vfs::atomic_detail::atomic_load(target, std::memory_order_acquire) == ptr_a,
          "atomic_detail CAS failure updates expected without mutating target");

    void** expected_ok = ptr_a;
    check(vise_vfs::atomic_detail::atomic_compare_exchange_strong(
              target, expected_ok, ptr_b,
              std::memory_order_acq_rel, std::memory_order_acquire) &&
              vise_vfs::atomic_detail::atomic_load(target, std::memory_order_acquire) == ptr_b,
          "atomic_detail CAS success swaps target cleanly");

    // 2. LooseFileDevice: reject self-bind, reject second concurrent owner, overflow-safe unbind timeout
    {
        std::array<void*, vise_vfs::kFiDeviceVtableSlotCount> local_vt{};
        local_vt.fill(reinterpret_cast<void*>(&mock_stub_slot));
        local_vt[vise_vfs::fi_slot::kGetFileSize] = reinterpret_cast<void*>(&mock_get_file_size);
        vise_vfs::FiDeviceObject mock_local{local_vt.data()};

        vise_vfs::VfsIndex idx;
        check(idx.insert_override("common:/data/test.meta", "F:/mods/common/data/test.meta"),
              "hardening: insert_override succeeded");
        check(idx.stats().mount_count == 1u &&
                  idx.stats().mounts.size() == 1u &&
                  idx.stats().mounts[0] == "common",
              "hardening: insert_override keeps mount_count and mounts consistent");

        vise_vfs::LooseFileDevice dev1;
        vise_vfs::LooseFileDevice dev2;

        // Self-binding must be rejected to prevent infinite recursion
        check(!dev1.bind(dev1.as_device(), &idx),
              "hardening: LooseFileDevice::bind rejects self-binding");

        check(dev1.bind(&mock_local, &idx), "hardening: dev1 bind succeeded");
        void** dev2_vt_before = vise_vfs::atomic_detail::atomic_load(
            dev2.as_device()->vtable, std::memory_order_acquire);
        check(!dev2.bind(&mock_local, &idx),
              "hardening: dev2 bind rejected while dev1 owns global slot registry");
        check(!dev2.is_bound() &&
                  vise_vfs::atomic_detail::atomic_load(
                      dev2.as_device()->vtable, std::memory_order_acquire) == dev2_vt_before,
              "hardening: failed dev2 bind leaves dev2 unbound and vtable untouched");
        check(dev1.is_bound(), "hardening: dev1 remains bound after rejected dev2 bind");

        // Negative and extreme max timeouts must not overflow steady_clock::time_point
        check(dev1.unbind(std::chrono::milliseconds(-50)),
              "hardening: unbind with negative timeout succeeds cleanly when idle");
        check(dev2.bind(&mock_local, &idx),
              "hardening: dev2 bind succeeds after dev1 unbinds");
        check(dev2.unbind(std::chrono::milliseconds::max()),
              "hardening: unbind with milliseconds::max() does not overflow");
    }

    // 3. vfs_config: malformed numeric suffix rejection, small max_val underflow guard, load_config_file
    {
        check(vise_vfs::detail::parse_size("999999999999abc", 42u, 16u, 524288u) == 42u,
              "hardening: parse_size rejects malformed suffix after overflow digits");
        check(vise_vfs::detail::parse_size("999999999999999999999", 42u, 16u, 524288u) == 524288u,
              "hardening: parse_size saturates pure-digit overflow to max_val");
        check(vise_vfs::detail::parse_size("9", 3u, 1u, 5u) == 5u,
              "hardening: parse_size handles digit > max_val without unsigned underflow");
        check(vise_vfs::detail::parse_size("9x", 3u, 1u, 5u) == 3u,
              "hardening: parse_size returns fallback for '9x' when max_val < 9");

        const auto cfg_tmp = std::filesystem::temp_directory_path() / "vise_vfs_cfg_hardening.ini";
        std::error_code ec;
        std::filesystem::remove(cfg_tmp, ec);
        {
            std::ofstream out(cfg_tmp, std::ios::binary);
            out << "[vfs]\nmax_files = 999999999999invalid\nmods_dir = \"custom_dir\"\n";
        }
        bool found = false;
        const auto loaded = vise_vfs::load_config_file(cfg_tmp, &found);
        check(found && loaded.max_files == 65536u && loaded.mods_dir == "custom_dir",
              "hardening: load_config_file reads valid config and keeps default on malformed max_files");
        std::filesystem::remove(cfg_tmp, ec);
    }

    // 4. vfs_index: is_path_within_root trailing slash & empty root, case-insensitive is_rpf_extension,
    //    empty-index resolve fast path, and deterministic case-collision scan accounting
    {
        const auto tmp = std::filesystem::temp_directory_path() / "vise_vfs_edge_scan_test";
        std::error_code ec;
        std::filesystem::remove_all(tmp, ec);
        std::filesystem::create_directories(tmp / "common" / "data", ec);
        {
            std::ofstream(tmp / "common" / "data" / "Alpha.meta") << "12345";
            std::ofstream(tmp / "common" / "data" / "alpha.meta") << "1234567890";
        }

        const std::filesystem::path canon_tmp = std::filesystem::weakly_canonical(tmp, ec);
        const std::filesystem::path trailing_slash_root = canon_tmp / "";
        check(!vise_vfs::vfs_detail::is_path_within_root(canon_tmp / "common", std::filesystem::path{}),
              "hardening: is_path_within_root rejects empty root");
        check(vise_vfs::vfs_detail::is_path_within_root(canon_tmp / "common", trailing_slash_root),
              "hardening: is_path_within_root accepts canonical root with trailing separator");
        check(!vise_vfs::stream_detail::is_path_within_root(canon_tmp / "common", std::filesystem::path{}),
              "hardening: stream is_path_within_root rejects empty root");
        check(vise_vfs::stream_detail::is_path_within_root(canon_tmp / "common", trailing_slash_root),
              "hardening: stream is_path_within_root accepts canonical root with trailing separator");

        check(vise_vfs::is_rpf_extension("g:/COMMON.RPF") &&
                  vise_vfs::is_rpf_extension("g:/common.rpf") &&
                  !vise_vfs::is_rpf_extension("g:/common.meta"),
              "hardening: is_rpf_extension matches case-insensitively");

        vise_vfs::VfsIndex empty_idx;
        std::string resolved;
        check(!empty_idx.resolve("common:/data/anything.meta", resolved),
              "hardening: resolve returns false cleanly on empty index");

        vise_vfs::VfsIndex scan_idx;
        const auto st = scan_idx.scan(tmp, 1024u, true);
        check(st.file_count == 1u,
              "hardening: case-colliding files deduplicate to 1 canonical VFS key");
        // On case-sensitive FS, "Alpha.meta" (5 bytes) sorts before "alpha.meta" (10 bytes);
        // on case-insensitive FS, the second write overwrote the single file (10 bytes).
        const bool is_case_sensitive =
            std::filesystem::exists(tmp / "common" / "data" / "Alpha.meta", ec) &&
            std::filesystem::exists(tmp / "common" / "data" / "alpha.meta", ec) &&
            !std::filesystem::equivalent(tmp / "common" / "data" / "Alpha.meta",
                                         tmp / "common" / "data" / "alpha.meta", ec);
        if (is_case_sensitive) {
            check(st.total_bytes == 5u &&
                      scan_idx.resolve("common:/data/alpha.meta", resolved) &&
                      resolved.find("Alpha.meta") != std::string::npos,
                  "hardening: case-collision scan picks deterministic winner and exact total_bytes");
        }
        std::filesystem::remove_all(tmp, ec);
    }

    // 5. stream_index: zero-hash bind_pending marks Failed, invalid str_index fail-safe, stem/ext slash rejection
    {
        vise_vfs::StreamIndex sidx;
        check(!sidx.add_entry("F:/mods/stream/a.zft", "dir/car", "zft"),
              "hardening: StreamIndex::add_entry rejects slash in stem");
        check(!sidx.add_entry("F:/mods/stream/a.zft", "car", "zft.bak"),
              "hardening: StreamIndex::add_entry rejects extra dot in ext");

        std::size_t idx_zero = 0u;
        check(sidx.add_entry("F:/mods/stream/zerohash.zft", "zerohash", "zft", 128u, &idx_zero),
              "hardening: add zerohash.zft");
        MockStreamBackend backend;
        backend.raw_files["F:/mods/stream/zerohash.zft"] = {55u, {7u, 0u, 0ULL, true}};

        std::vector<vise_vfs::StreamEventKind> events;
        vise_vfs::StreamRouter router(&sidx, &backend, &mock_stream_log_collector, &events);
        std::size_t failures = 0u;
        const std::size_t bound = router.bind_pending(&failures);
        vise_vfs::StreamEntry e{};
        check(bound == 0u && failures == 1u &&
                  sidx.get_entry(idx_zero, e) &&
                  e.state == vise_vfs::StreamEntryState::Failed &&
                  sidx.counters().bind_failures == 1u,
              "hardening: bind_pending marks zero-hash asset Failed instead of leaving Pending");

        // plan_stream_sync must fail safe (None) if local_idx is valid but str_index is invalid
        const auto invalid_plan = vise_vfs::plan_stream_sync(42u, vise_vfs::kInvalidStrIndex, false);
        check(invalid_plan.action == vise_vfs::StreamSyncAction::None,
              "hardening: plan_stream_sync returns None when str_index is kInvalidStrIndex");
    }
}

} // namespace

int main() {
    test_path_normalization();
    test_config_parser();
    test_directory_scan_and_hot_rescan();
    test_loose_device_vtable_routing();
    test_loose_device_concurrent_bind_unbind();
    test_stream_index_scan_and_lookup();
    test_stream_router_scenarios();
    test_layer1_excludes_stream_and_layer2_rsc8_safety();
    test_security_and_reliability_hardening();
    test_libcxx_atomic_and_edge_hardening();

    if (g_failures != 0) {
        std::fprintf(stderr, "vise_vfs_tests FAILED (%d failure(s))\n", g_failures);
        return 1;
    }
    std::puts("vise_vfs_tests PASS");
    return 0;
}
