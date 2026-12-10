#include "fidevice_hook.hpp"
#include "stream_hook.hpp"
#include "stream_index.hpp"
#include "vfs_config.hpp"
#include "vfs_index.hpp"

#include <vise.hpp>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <Windows.h>
#endif

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>

namespace {

// Optional vise-menu.asi C11 extension ABI v1.0 (matches sdk/examples/custom_menu_plugin.cpp)
constexpr uint16_t kMenuExtAbiMajor = 1u;

using vise_menu_ext_handle_t = uint64_t;
using vise_menu_action_fn = void (VISE_CALL *)(void* user);
using vise_menu_toggle_fn = void (VISE_CALL *)(void* user, int32_t enabled);

struct vise_menu_ext_v1 {
    uint32_t size;
    uint16_t abi_major;
    uint16_t abi_minor;

    vise_status_t (VISE_CALL *register_submenu)(
        const char* page_id,
        const char* title,
        const char* description,
        vise_menu_ext_handle_t* out_handle);

    vise_status_t (VISE_CALL *unregister_submenu)(
        vise_menu_ext_handle_t handle);

    vise_status_t (VISE_CALL *register_action)(
        const char* page_id,
        const char* label,
        const char* description,
        vise_menu_action_fn fn,
        void* user,
        vise_menu_ext_handle_t* out_handle);

    vise_status_t (VISE_CALL *register_toggle)(
        const char* page_id,
        const char* label,
        const char* description,
        int32_t initial_value,
        vise_menu_toggle_fn fn,
        void* user,
        vise_menu_ext_handle_t* out_handle);

    vise_status_t (VISE_CALL *unregister_item)(
        vise_menu_ext_handle_t handle);

    vise_status_t (VISE_CALL *set_toggle_state)(
        vise_menu_ext_handle_t handle,
        int32_t enabled);
};

using vise_menu_get_ext_v1_fn = const vise_menu_ext_v1* (VISE_CALL *)(void);

bool menu_ext_compatible(const vise_menu_ext_v1* ext) noexcept {
    return ext != nullptr &&
           ext->size >= sizeof(vise_menu_ext_v1) &&
           ext->abi_major == kMenuExtAbiMajor;
}

constexpr const char* kMenuPageId = "vise_vfs";

struct VfsRuntime {
    const vise_host_api_v1* host = nullptr;
    vise_handle_t tick_handle{};
    std::filesystem::path plugin_dir;
    std::filesystem::path base_dir;
    std::filesystem::path mods_dir;
    std::filesystem::path stream_dir;
    vise_vfs::VfsConfig config{};
    vise_vfs::VfsIndex index{};
    vise_vfs::FiDeviceHook hook{};
    vise_vfs::StreamIndex stream_index{};
    vise_vfs::StreamHook stream_hook{};

    std::atomic<bool> verbose_log{false};
    std::atomic<bool> log_first_hits{true};
    std::atomic<bool> rescan_requested{false};
    std::atomic<bool> status_dump_requested{false};
    std::atomic<bool> stream_sync_needed{false};
    std::atomic<uint64_t> tick_counter{0u};
    bool hook_permanently_failed = false;
    bool stream_hook_permanently_failed = false;

    std::mutex logged_hits_mutex{};
    std::unordered_set<std::string> logged_first_hits{};

    // Optional vise-menu extension handles
    const vise_menu_ext_v1* menu_ext = nullptr;
    vise_menu_ext_handle_t submenu_handle = 0u;
    vise_menu_ext_handle_t enable_toggle_handle = 0u;
    vise_menu_ext_handle_t stream_enable_toggle_handle = 0u;
    vise_menu_ext_handle_t rescan_action_handle = 0u;
    vise_menu_ext_handle_t verbose_toggle_handle = 0u;
    vise_menu_ext_handle_t status_action_handle = 0u;
    vise_menu_ext_handle_t l1_stats_handle = 0u;
    vise_menu_ext_handle_t l2_stats_handle = 0u;
    std::string last_l1_stats_label{};
    std::string last_l2_stats_label{};
    std::atomic<bool> menu_stats_dirty{false};
};

std::unique_ptr<VfsRuntime> g_rt;

void log_msg(const vise_host_api_v1* host, vise_log_level_t level, const std::string& msg) noexcept {
    if (host == nullptr) {
        return;
    }
    try {
        vise::Host(host).log(level, msg);
    } catch (...) {
    }
}

void on_redirect_hit(const char* vfs_path, const char* local_path, void* user) {
    auto* rt = static_cast<VfsRuntime*>(user);
    if (rt == nullptr || rt->host == nullptr || vfs_path == nullptr || local_path == nullptr) {
        return;
    }
    const bool verbose = rt->verbose_log.load(std::memory_order_relaxed);
    const bool first_only = rt->log_first_hits.load(std::memory_order_relaxed);
    if (!verbose && !first_only) {
        return;
    }

    if (!verbose) {
        std::lock_guard lock(rt->logged_hits_mutex);
        if (rt->logged_first_hits.size() >= 512u ||
            !rt->logged_first_hits.emplace(vfs_path).second) {
            return;
        }
    }

    std::string line = "[vise-vfs] redirect ";
    line.append(vfs_path);
    line.append(" -> ");
    line.append(local_path);
    log_msg(rt->host, VISE_LOG_INFO, line);
}

void on_stream_event(vise_vfs::StreamEventKind kind,
                     const char* asset_path,
                     const char* detail,
                     void* user) {
    auto* rt = static_cast<VfsRuntime*>(user);
    if (rt == nullptr || rt->host == nullptr) {
        return;
    }

    const bool verbose = rt->verbose_log.load(std::memory_order_relaxed);
    const bool first_only = rt->log_first_hits.load(std::memory_order_relaxed);
    const bool is_warn = (kind == vise_vfs::StreamEventKind::BindFailed ||
                          kind == vise_vfs::StreamEventKind::SyncError ||
                          kind == vise_vfs::StreamEventKind::SkippedLoaded);

    if (kind == vise_vfs::StreamEventKind::Bound && !verbose) {
        return;
    }
    if (!is_warn && !verbose && !first_only) {
        return;
    }
    if (!is_warn && !verbose && asset_path != nullptr) {
        std::lock_guard lock(rt->logged_hits_mutex);
        std::string key = "stream:";
        key.append(vise_vfs::stream_event_kind_name(kind));
        key.push_back(':');
        key.append(asset_path);
        if (rt->logged_first_hits.size() >= 1024u ||
            !rt->logged_first_hits.emplace(std::move(key)).second) {
            return;
        }
    }

    std::string line = "[vise-vfs] [stream:";
    line.append(vise_vfs::stream_event_kind_name(kind));
    line.append("] ");
    if (asset_path != nullptr) {
        line.append(asset_path);
    }
    if (detail != nullptr && detail[0] != '\0') {
        line.append(" (");
        line.append(detail);
        line.append(")");
    }
    log_msg(rt->host, is_warn ? VISE_LOG_WARN : VISE_LOG_INFO, line);
}

void format_stream_scan_summary(VfsRuntime& rt, const vise_vfs::StreamScanStats& st, const char* reason) {
    const auto u8_root = rt.stream_dir.u8string();
    const std::string root_str(reinterpret_cast<const char*>(u8_root.data()), u8_root.size());

    if (!st.root_exists) {
        log_msg(rt.host, VISE_LOG_INFO,
                "[vise-vfs] " + std::string(reason) + ": stream folder not present at '" +
                root_str + "' (drop single streaming assets into mods/stream/)");
        return;
    }

    char buf[512];
    std::snprintf(buf, sizeof(buf),
                  "[vise-vfs] %s: %zu stream asset(s) (%llu KB, ignored=%zu)",
                  reason,
                  st.file_count,
                  static_cast<unsigned long long>(st.total_bytes / 1024u),
                  st.skipped_ignored);
    log_msg(rt.host, VISE_LOG_INFO, buf);

    if (st.skipped_long_paths > 0u) {
        char warn[256];
        std::snprintf(warn, sizeof(warn),
                      "[vise-vfs] skipped %zu stream file(s) exceeding RAGE local path limit (%zu bytes)",
                      st.skipped_long_paths, vise_vfs::kStreamMaxPathBytes);
        log_msg(rt.host, VISE_LOG_WARN, warn);
    }
    if (st.skipped_symlinks > 0u) {
        char warn[192];
        std::snprintf(warn, sizeof(warn),
                      "[vise-vfs] skipped %zu symlink(s) in mods/stream/ for safety",
                      st.skipped_symlinks);
        log_msg(rt.host, VISE_LOG_WARN, warn);
    }
}

void log_stream_sync_summary(VfsRuntime& rt, const vise_vfs::StreamSyncSummary& s) {
    if (s.bound_now == 0u && s.addons_registered == 0u &&
        s.late_replacements == 0u && s.skipped_loaded == 0u && s.failures == 0u) {
        return;
    }
    char buf[384];
    std::snprintf(buf, sizeof(buf),
                  "[vise-vfs] stream sync: bound=%zu addons=%zu late_replacements=%zu skipped_loaded=%zu failures=%zu",
                  s.bound_now,
                  s.addons_registered,
                  s.late_replacements,
                  s.skipped_loaded,
                  s.failures);
    log_msg(rt.host, (s.failures > 0u || s.skipped_loaded > 0u) ? VISE_LOG_WARN : VISE_LOG_INFO, buf);
}

void format_scan_summary(VfsRuntime& rt, const vise_vfs::ScanStats& st, const char* reason) {
    const auto u8_root = rt.mods_dir.u8string();
    const std::string root_str(reinterpret_cast<const char*>(u8_root.data()), u8_root.size());

    if (!st.root_exists) {
        log_msg(rt.host, VISE_LOG_INFO,
                "[vise-vfs] " + std::string(reason) + ": mods folder not present at '" +
                root_str + "' (create mods/<mount>/<path>, e.g. mods/common/data/...)");
        return;
    }

    std::string mounts_str;
    for (std::size_t i = 0u; i < st.mounts.size(); ++i) {
        if (i > 0u) {
            mounts_str.append(", ");
        }
        mounts_str.append(st.mounts[i]);
        mounts_str.append(":/");
    }
    if (mounts_str.empty()) {
        mounts_str = "none";
    }

    char buf[512];
    std::snprintf(buf, sizeof(buf),
                  "[vise-vfs] %s: %zu loose override(s) across %zu mount(s) [%s] (%llu KB)",
                  reason,
                  st.file_count,
                  st.mount_count,
                  mounts_str.c_str(),
                  static_cast<unsigned long long>(st.total_bytes / 1024u));
    log_msg(rt.host, VISE_LOG_INFO, buf);

    if (st.skipped_long_paths > 0u) {
        char warn[256];
        std::snprintf(warn, sizeof(warn),
                      "[vise-vfs] skipped %zu file(s) exceeding RAGE local path limit (%zu bytes)",
                      st.skipped_long_paths, vise_vfs::kRageLocalMaxPathBytes);
        log_msg(rt.host, VISE_LOG_WARN, warn);
    }
    if (st.skipped_symlinks > 0u) {
        char warn[192];
        std::snprintf(warn, sizeof(warn),
                      "[vise-vfs] skipped %zu symlink(s) in mods/ for safety",
                      st.skipped_symlinks);
        log_msg(rt.host, VISE_LOG_WARN, warn);
    }
}

void log_status_snapshot(VfsRuntime& rt) {
    const auto st = rt.index.stats();
    const auto cnt = rt.index.counters();
    const auto stream_st = rt.stream_index.stats();
    const auto stream_sc = rt.stream_index.state_counts();
    const auto stream_cnt = rt.stream_index.counters();
    char buf[768];
    std::snprintf(buf, sizeof(buf),
                  "[vise-vfs] status: hook=%s enabled=%s files=%zu mounts=%zu lookups=%llu hits=%llu rewrites=%llu | "
                  "stream_hook=%s stream_enabled=%s stream_files=%zu stream_bound=%zu stream_failed=%zu "
                  "mount_intercepts=%llu addons=%llu late_replacements=%llu skipped_loaded=%llu",
                  rt.hook.installed() ? "active" : (rt.hook_permanently_failed ? "failed" : "deferred"),
                  rt.index.enabled() ? "on" : "off",
                  st.file_count,
                  st.mount_count,
                  static_cast<unsigned long long>(cnt.lookups_total),
                  static_cast<unsigned long long>(cnt.redirect_hits),
                  static_cast<unsigned long long>(cnt.device_calls_rewritten),
                  rt.stream_hook.installed() ? "active" : (rt.stream_hook_permanently_failed ? "failed" : "deferred"),
                  rt.stream_index.enabled() ? "on" : "off",
                  stream_st.file_count,
                  stream_sc.active_bound(),
                  stream_sc.failed,
                  static_cast<unsigned long long>(stream_cnt.mount_intercepts),
                  static_cast<unsigned long long>(stream_cnt.addons_registered),
                  static_cast<unsigned long long>(stream_cnt.late_replacements),
                  static_cast<unsigned long long>(stream_cnt.skipped_loaded));
    log_msg(rt.host, VISE_LOG_INFO, buf);
}

#ifdef _WIN32
std::filesystem::path current_module_dir() {
    HMODULE mod = nullptr;
    if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&current_module_dir),
            &mod) || mod == nullptr) {
        return std::filesystem::current_path();
    }
    wchar_t path_buf[MAX_PATH * 4u]{};
    const DWORD len = GetModuleFileNameW(mod, path_buf, static_cast<DWORD>(std::size(path_buf)));
    if (len == 0u || len >= std::size(path_buf)) {
        return std::filesystem::current_path();
    }
    return std::filesystem::path(path_buf).parent_path();
}
#else
std::filesystem::path current_module_dir() {
    return std::filesystem::current_path();
}
#endif

std::filesystem::path utf8_to_path(std::string_view utf8) {
    return std::filesystem::path(
        std::u8string_view(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

std::filesystem::path resolve_base_dir(const std::filesystem::path& plugin_dir) {
    const auto u8_leaf = plugin_dir.filename().u8string();
    const std::string_view leaf(
        reinterpret_cast<const char*>(u8_leaf.data()), u8_leaf.size());
    const std::string lower = vise_vfs::detail::to_lower_ascii(leaf);
    if (lower == "plugins" && plugin_dir.has_parent_path()) {
        return plugin_dir.parent_path();
    }
    return plugin_dir;
}

void VISE_CALL menu_on_toggle_enabled(void* user, int32_t enabled) {
    auto* rt = static_cast<VfsRuntime*>(user);
    if (rt == nullptr) {
        return;
    }
    const bool on = (enabled != 0);
    rt->index.set_enabled(on);
    rt->menu_stats_dirty.store(true, std::memory_order_release);
    log_msg(rt->host, VISE_LOG_INFO,
            std::string("[vise-vfs] loose-file redirection ") + (on ? "ENABLED" : "DISABLED"));
}

void VISE_CALL menu_on_toggle_stream_enabled(void* user, int32_t enabled) {
    auto* rt = static_cast<VfsRuntime*>(user);
    if (rt == nullptr) {
        return;
    }
    const bool on = (enabled != 0);
    rt->stream_index.set_enabled(on);
    if (on) {
        rt->stream_sync_needed.store(true, std::memory_order_release);
    }
    rt->menu_stats_dirty.store(true, std::memory_order_release);
    log_msg(rt->host, VISE_LOG_INFO,
            std::string("[vise-vfs] stream overrides (mods/stream/) ") + (on ? "ENABLED" : "DISABLED"));
}

void VISE_CALL menu_on_rescan(void* user) {
    auto* rt = static_cast<VfsRuntime*>(user);
    if (rt != nullptr) {
        rt->rescan_requested.store(true, std::memory_order_release);
    }
}

void VISE_CALL menu_on_toggle_verbose(void* user, int32_t enabled) {
    auto* rt = static_cast<VfsRuntime*>(user);
    if (rt == nullptr) {
        return;
    }
    const bool on = (enabled != 0);
    rt->verbose_log.store(on, std::memory_order_release);
    log_msg(rt->host, VISE_LOG_INFO,
            std::string("[vise-vfs] verbose redirect logging ") + (on ? "ON" : "OFF"));
}

void VISE_CALL menu_on_dump_status(void* user) {
    auto* rt = static_cast<VfsRuntime*>(user);
    if (rt != nullptr) {
        rt->status_dump_requested.store(true, std::memory_order_release);
    }
}

void refresh_vise_menu_stats(VfsRuntime& rt, bool force = false) {
    if (rt.menu_ext == nullptr) {
        return;
    }
    const auto st = rt.index.stats();
    const auto cnt = rt.index.counters();
    const auto stream_st = rt.stream_index.stats();
    const auto stream_sc = rt.stream_index.state_counts();
    const auto stream_cnt = rt.stream_index.counters();

    const std::string l1_label = vise_vfs::format_layer1_menu_status(
        st, cnt, rt.hook.installed(), rt.hook_permanently_failed, rt.index.enabled());
    const std::string l2_label = vise_vfs::format_layer2_menu_status(
        stream_st, stream_sc, rt.stream_hook.installed(), rt.stream_hook_permanently_failed,
        rt.stream_index.enabled());

    if (!force &&
        l1_label == rt.last_l1_stats_label &&
        l2_label == rt.last_l2_stats_label) {
        return;
    }

    if (rt.l1_stats_handle != 0u) {
        (void)rt.menu_ext->unregister_item(rt.l1_stats_handle);
        rt.l1_stats_handle = 0u;
    }
    if (rt.l2_stats_handle != 0u) {
        (void)rt.menu_ext->unregister_item(rt.l2_stats_handle);
        rt.l2_stats_handle = 0u;
    }

    char l1_desc[512]{};
    std::snprintf(l1_desc, sizeof(l1_desc),
                  "第一层 fiDevice 虚拟文件系统（mods/）：%zu 个松散挂载，%zu 个覆盖文件，"
                  "%llu 次查询，%llu 次命中。按回车将完整统计写入 vise.log。",
                  st.mount_count,
                  st.file_count,
                  static_cast<unsigned long long>(cnt.lookups_total),
                  static_cast<unsigned long long>(cnt.redirect_hits));

    char l2_desc[512]{};
    std::snprintf(l2_desc, sizeof(l2_desc),
                  "第二层 RawStreamer（mods/stream/）：%zu 个已绑定，%zu 个失败，%llu 次挂载拦截，"
                  "%llu 个附加资源，%llu 次延迟替换。按回车将完整统计写入 vise.log。",
                  stream_sc.active_bound(),
                  stream_sc.failed,
                  static_cast<unsigned long long>(stream_cnt.mount_intercepts),
                  static_cast<unsigned long long>(stream_cnt.addons_registered),
                  static_cast<unsigned long long>(stream_cnt.late_replacements));

    (void)rt.menu_ext->register_action(
        kMenuPageId,
        l1_label.c_str(),
        l1_desc,
        &menu_on_dump_status,
        &rt,
        &rt.l1_stats_handle);

    (void)rt.menu_ext->register_action(
        kMenuPageId,
        l2_label.c_str(),
        l2_desc,
        &menu_on_dump_status,
        &rt,
        &rt.l2_stats_handle);

    rt.last_l1_stats_label = l1_label;
    rt.last_l2_stats_label = l2_label;
}

void try_attach_vise_menu(VfsRuntime& rt) {
    if (rt.menu_ext != nullptr) {
        return;
    }
#ifdef _WIN32
    HMODULE menu_mod = GetModuleHandleW(L"vise-menu.asi");
    if (menu_mod == nullptr) {
        return;
    }
    auto getter = reinterpret_cast<vise_menu_get_ext_v1_fn>(
        GetProcAddress(menu_mod, "vise_menu_get_ext_v1"));
    if (getter == nullptr) {
        return;
    }
    const vise_menu_ext_v1* ext = getter();
    if (!menu_ext_compatible(ext)) {
        return;
    }

    if (ext->register_submenu(
            kMenuPageId,
            "VISE 虚拟文件系统（mods/ 与 stream/）",
            "第一层松散挂载覆盖（mods/）与第二层单文件流式资源（mods/stream/），无需改动任何 RPF。",
            &rt.submenu_handle) != VISE_OK) {
        return;
    }

    (void)ext->register_toggle(
        kMenuPageId,
        "启用松散文件重定向",
        "无需重启即可开启或关闭 mods/ 松散文件覆盖。",
        rt.index.enabled() ? 1 : 0,
        &menu_on_toggle_enabled,
        &rt,
        &rt.enable_toggle_handle);

    (void)ext->register_toggle(
        kMenuPageId,
        "启用流式覆盖（mods/stream/）",
        "开启或关闭第二层 mods/stream/ 单文件流式覆盖与附加资源。",
        rt.stream_index.enabled() ? 1 : 0,
        &menu_on_toggle_stream_enabled,
        &rt,
        &rt.stream_enable_toggle_handle);

    (void)ext->register_action(
        kMenuPageId,
        "重新扫描 mods/ 与 mods/stream/",
        "热重载 mods/ 松散覆盖与 mods/stream/ 流式资源。",
        &menu_on_rescan,
        &rt,
        &rt.rescan_action_handle);

    (void)ext->register_toggle(
        kMenuPageId,
        "详细重定向日志",
        "将每次被重定向的 VFS 文件打开与第二层流事件写入 vise.log。",
        rt.verbose_log.load(std::memory_order_relaxed) ? 1 : 0,
        &menu_on_toggle_verbose,
        &rt,
        &rt.verbose_toggle_handle);

    (void)ext->register_action(
        kMenuPageId,
        "记录 VFS 状态与命中统计",
        "将当前挂载、松散覆盖、流式资源统计与命中计数写入 vise.log。",
        &menu_on_dump_status,
        &rt,
        &rt.status_action_handle);

    rt.menu_ext = ext;
    refresh_vise_menu_stats(rt, true);
    log_msg(rt.host, VISE_LOG_INFO, "[vise-vfs] registered submenu inside vise-menu Extensions");
#else
    (void)rt;
#endif
}

void detach_vise_menu(VfsRuntime& rt) noexcept {
    if (rt.menu_ext == nullptr) {
        return;
    }
    try {
        if (rt.l1_stats_handle != 0u) {
            (void)rt.menu_ext->unregister_item(rt.l1_stats_handle);
        }
        if (rt.l2_stats_handle != 0u) {
            (void)rt.menu_ext->unregister_item(rt.l2_stats_handle);
        }
        if (rt.enable_toggle_handle != 0u) {
            (void)rt.menu_ext->unregister_item(rt.enable_toggle_handle);
        }
        if (rt.stream_enable_toggle_handle != 0u) {
            (void)rt.menu_ext->unregister_item(rt.stream_enable_toggle_handle);
        }
        if (rt.rescan_action_handle != 0u) {
            (void)rt.menu_ext->unregister_item(rt.rescan_action_handle);
        }
        if (rt.verbose_toggle_handle != 0u) {
            (void)rt.menu_ext->unregister_item(rt.verbose_toggle_handle);
        }
        if (rt.status_action_handle != 0u) {
            (void)rt.menu_ext->unregister_item(rt.status_action_handle);
        }
        if (rt.submenu_handle != 0u) {
            (void)rt.menu_ext->unregister_submenu(rt.submenu_handle);
        }
    } catch (...) {
    }
    rt.l1_stats_handle = 0u;
    rt.l2_stats_handle = 0u;
    rt.last_l1_stats_label.clear();
    rt.last_l2_stats_label.clear();
    rt.enable_toggle_handle = 0u;
    rt.stream_enable_toggle_handle = 0u;
    rt.rescan_action_handle = 0u;
    rt.verbose_toggle_handle = 0u;
    rt.status_action_handle = 0u;
    rt.submenu_handle = 0u;
    rt.menu_ext = nullptr;
}

void try_install_hook(VfsRuntime& rt, bool is_init) {
    if (rt.hook.installed() || rt.hook_permanently_failed) {
        return;
    }
    std::string detail;
    const auto res = rt.hook.install(&rt.index, &on_redirect_hit, &rt, &detail);
    if (res == vise_vfs::HookInstallResult::Installed) {
        rt.menu_stats_dirty.store(true, std::memory_order_release);
        log_msg(rt.host, VISE_LOG_INFO, "[vise-vfs] " + detail);
    } else if (res == vise_vfs::HookInstallResult::PrologueMismatch ||
               res == vise_vfs::HookInstallResult::ProtectFailed ||
               res == vise_vfs::HookInstallResult::UnsupportedPlatform) {
        rt.hook_permanently_failed = true;
        rt.menu_stats_dirty.store(true, std::memory_order_release);
        log_msg(rt.host, VISE_LOG_WARN,
                std::string("[vise-vfs] hook inactive (") +
                vise_vfs::hook_result_name(res) + "): " + detail);
    } else if (is_init) {
        log_msg(rt.host, VISE_LOG_INFO,
                std::string("[vise-vfs] deferring fiDevice hook (") +
                vise_vfs::hook_result_name(res) + "); will attach when 1.0.2.1 initializes");
    }
}

void try_install_stream_hook(VfsRuntime& rt, bool is_init) {
    if (rt.stream_hook.installed() || rt.stream_hook_permanently_failed) {
        return;
    }
    std::string detail;
    const auto res = rt.stream_hook.install(&rt.stream_index, &on_stream_event, &rt, &detail);
    if (res == vise_vfs::StreamHookInstallResult::Installed) {
        rt.stream_sync_needed.store(true, std::memory_order_release);
        rt.menu_stats_dirty.store(true, std::memory_order_release);
        log_msg(rt.host, VISE_LOG_INFO, "[vise-vfs] [stream] " + detail);
    } else if (res == vise_vfs::StreamHookInstallResult::PrologueMismatch ||
               res == vise_vfs::StreamHookInstallResult::TrampolineAllocFailed ||
               res == vise_vfs::StreamHookInstallResult::ProtectFailed ||
               res == vise_vfs::StreamHookInstallResult::UnsupportedPlatform) {
        rt.stream_hook_permanently_failed = true;
        rt.menu_stats_dirty.store(true, std::memory_order_release);
        log_msg(rt.host, VISE_LOG_WARN,
                std::string("[vise-vfs] stream hook inactive (") +
                vise_vfs::stream_hook_result_name(res) + "): " + detail);
    } else if (is_init) {
        log_msg(rt.host, VISE_LOG_INFO,
                std::string("[vise-vfs] deferring stream hook (") +
                vise_vfs::stream_hook_result_name(res) + "); will attach when RawStreamer initializes");
    }
}

void VISE_CALL on_tick(void* user, double /*dt_seconds*/) {
    auto* rt = static_cast<VfsRuntime*>(user);
    if (rt == nullptr) {
        return;
    }
    const uint64_t tick = rt->tick_counter.fetch_add(1u, std::memory_order_relaxed) + 1u;

    // Retry deferred Layer 1 hook attachment only when loose overrides exist (zero hook overhead when empty)
    if (!rt->hook.installed() && !rt->hook_permanently_failed &&
        rt->index.size() > 0u &&
        tick <= 600u && (tick % 30u) == 0u) {
        try_install_hook(*rt, false);
    }

    // Retry deferred Layer 2 stream hook attachment only when mods/stream/ assets exist
    if (!rt->stream_hook.installed() && !rt->stream_hook_permanently_failed &&
        rt->stream_index.size() > 0u &&
        tick <= 1800u && (tick % 30u) == 0u) {
        try_install_stream_hook(*rt, false);
    }

    // Retry vise-menu extension registration if vise-vfs loaded before vise-menu
    if (rt->menu_ext == nullptr && tick <= 300u && (tick % 30u) == 0u) {
        try_attach_vise_menu(*rt);
    }

    if (rt->rescan_requested.exchange(false, std::memory_order_acq_rel)) {
        {
            std::lock_guard lock(rt->logged_hits_mutex);
            rt->logged_first_hits.clear();
        }
        const auto st = rt->index.scan(
            rt->mods_dir, rt->config.max_files, rt->config.allow_rpf_overrides);
        format_scan_summary(*rt, st, "hot-rescan");
        if (st.file_count > 0u && !rt->hook.installed() && !rt->hook_permanently_failed) {
            try_install_hook(*rt, false);
        }

        const auto stream_st = rt->stream_index.scan(rt->stream_dir, rt->config.max_files);
        format_stream_scan_summary(*rt, stream_st, "hot-rescan stream");
        if (stream_st.file_count > 0u && !rt->stream_hook.installed() && !rt->stream_hook_permanently_failed) {
            try_install_stream_hook(*rt, false);
        }
        rt->stream_sync_needed.store(true, std::memory_order_release);
        rt->menu_stats_dirty.store(true, std::memory_order_release);
    }

    // Reconcile pending/bound Layer 2 stream overrides & add-ons safely on the title thread
    if (rt->stream_hook.installed() && rt->stream_index.enabled()) {
        const bool forced_sync = rt->stream_sync_needed.exchange(false, std::memory_order_acq_rel);
        const bool periodic_sync = ((tick % 60u) == 0u);
        if (forced_sync || periodic_sync) {
            const auto sc = rt->stream_index.state_counts();
            if (sc.pending > 0u || sc.bound_to_raw > 0u) {
                const auto sync_res = rt->stream_hook.sync_pending_on_main_thread(
                    &rt->stream_index, &on_stream_event, rt);
                log_stream_sync_summary(*rt, sync_res);
                rt->menu_stats_dirty.store(true, std::memory_order_release);
            }
        }
    }

    if (rt->menu_ext != nullptr &&
        (rt->menu_stats_dirty.exchange(false, std::memory_order_acq_rel) || (tick % 60u) == 0u)) {
        refresh_vise_menu_stats(*rt, false);
    }

    if (rt->status_dump_requested.exchange(false, std::memory_order_acq_rel)) {
        log_status_snapshot(*rt);
    }
}

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info) {
    try {
        vise::Host api(host);
        if (const auto st = api.check(); st != VISE_OK) {
            return st;
        }
        if (const auto st = vise::fill_info(info, "vise-vfs", "0.1.0", "VISE"); st != VISE_OK) {
            return st;
        }

        auto rt = std::make_unique<VfsRuntime>();
        rt->host = host;
        rt->plugin_dir = current_module_dir();
        rt->base_dir = resolve_base_dir(rt->plugin_dir);

        // Load optional vise-vfs.ini from base_dir or plugin_dir
        bool found_cfg = false;
        rt->config = vise_vfs::load_config_file(rt->base_dir / "vise-vfs.ini", &found_cfg);
        if (!found_cfg) {
            rt->config = vise_vfs::load_config_file(rt->plugin_dir / "vise-vfs.ini", &found_cfg);
        }

        const std::filesystem::path mods_rel = utf8_to_path(rt->config.mods_dir);
        rt->mods_dir = mods_rel.is_absolute() ? mods_rel : (rt->base_dir / mods_rel);

        const std::filesystem::path stream_rel = utf8_to_path(rt->config.stream_dir);
        rt->stream_dir = stream_rel.is_absolute() ? stream_rel : (rt->base_dir / stream_rel);

        rt->index.set_enabled(rt->config.enabled);
        rt->stream_index.set_enabled(rt->config.enable_stream_overrides);
        rt->verbose_log.store(rt->config.log_redirects, std::memory_order_relaxed);
        rt->log_first_hits.store(rt->config.log_first_hits, std::memory_order_relaxed);

        const auto scan_stats = rt->index.scan(
            rt->mods_dir, rt->config.max_files, rt->config.allow_rpf_overrides);
        format_scan_summary(*rt, scan_stats, "initial scan");

        const auto stream_stats = rt->stream_index.scan(rt->stream_dir, rt->config.max_files);
        format_stream_scan_summary(*rt, stream_stats, "initial stream scan");

        if (scan_stats.file_count > 0u) {
            try_install_hook(*rt, true);
        } else {
            log_msg(rt->host, VISE_LOG_INFO,
                    "[vise-vfs] standby: 0 loose overrides (fiDevice hook stays unpatched for zero I/O overhead until Rescan)");
        }
        if (stream_stats.file_count > 0u) {
            try_install_stream_hook(*rt, true);
        } else {
            log_msg(rt->host, VISE_LOG_INFO,
                    "[vise-vfs] standby: 0 stream assets (RawStreamer hook stays unpatched until Rescan)");
        }
        try_attach_vise_menu(*rt);

        const auto tick_status = api.register_tick(&on_tick, rt.get(), &rt->tick_handle);
        if (tick_status != VISE_OK) {
            detach_vise_menu(*rt);
            rt->stream_hook.uninstall();
            rt->hook.uninstall();
            return tick_status;
        }

        g_rt = std::move(rt);
        return VISE_OK;
    } catch (...) {
        return VISE_ERR_INTERNAL;
    }
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host) {
    try {
        if (!g_rt) {
            return;
        }
        auto rt = std::move(g_rt);

        detach_vise_menu(*rt);

        const vise_host_api_v1* active_host = host != nullptr ? host : rt->host;
        if (active_host != nullptr && vise_handle_valid(rt->tick_handle)) {
            vise::Host(active_host).unregister_tick(rt->tick_handle);
            rt->tick_handle = {};
        }

        if (rt->hook.installed() || rt->stream_hook.installed()) {
            log_status_snapshot(*rt);
        }
        if (rt->stream_hook.installed()) {
            rt->stream_hook.uninstall();
        }
        if (rt->hook.installed()) {
            rt->hook.uninstall();
        }
        log_msg(active_host, VISE_LOG_INFO, "[vise-vfs] unloaded cleanly");
    } catch (...) {
    }
}
