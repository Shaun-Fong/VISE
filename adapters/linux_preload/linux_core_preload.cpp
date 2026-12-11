#if defined(__linux__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE
#endif

#include "linux_inline_hook.hpp"
#include "linux_pdata_scanner.hpp"
#include "proc_maps_parser.hpp"

#include <vise/core_config.hpp>
#include <vise/core_runtime.h>
#include <vise/fault_guard.hpp>
#include <vise/native_registry.hpp>
#include <vise/offline_core.hpp>
#include <vise/plugin_worker.hpp>
#include <vise/profile.hpp>
#include <vise.hpp>
#include <vise_luau.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#if defined(__linux__)
#  include <cerrno>
#  include <dlfcn.h>
#  include <sys/syscall.h>
#  include <sys/uio.h>
#  include <unistd.h>
#  if defined(__x86_64__)
#    include <asm/prctl.h>
#  endif
#endif

static_assert(offsetof(vise_core_status_info_t, tick_count) == VISE_CORE_STATUS_INFO_V1_SIZE);
static_assert(sizeof(vise_core_status_info_t) == 40u);
static_assert(vise::core::NativeCallContext::max_native_args == VISE_NATIVE_MAX_ARGS);
static_assert(VISE_NATIVE_MAX_ARGS == 32u);

namespace {

#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#  define VISE_MS_ABI __attribute__((ms_abi))
#else
#  define VISE_MS_ABI
#endif

// Exact GTA VI native handler argument block (matches core/src/core_dll.cpp).
struct Gta6NativeCallCtx {
    uint64_t* args;
    uint64_t* result;
    int32_t arg_count;
    int32_t pad;
};

static_assert(sizeof(Gta6NativeCallCtx) == 24u);
static_assert(offsetof(Gta6NativeCallCtx, arg_count) == 16u);

using Gta6NativeHandlerFn = void(VISE_MS_ABI*)(Gta6NativeCallCtx*);
using Gta6ScriptInterpFn = void(VISE_MS_ABI*)(void*);

std::atomic<int32_t> g_state{VISE_CORE_STOPPED};
std::atomic<uint32_t> g_loaded_plugins{0u};
std::atomic<uint32_t> g_failed_plugins{0u};
std::atomic<uint32_t> g_reloadable_plugins{0u};
std::atomic<uint64_t> g_matched_image_base{0u};
std::atomic<uint64_t> g_tick_count{0u};
std::atomic<uint32_t> g_luau_watch_active{0u};
std::atomic<bool> g_skip_tls_check{false};

std::mutex g_core_dispatch_mutex{};

struct LiveScriptBridge {
    std::atomic<bool> active{false};
    std::atomic<uint32_t> in_detour{0u};
    std::atomic_flag dispatch_lock{};
    std::atomic<void*> original_interp{nullptr};
    std::atomic<vise::offline::Core*> core{nullptr};
    std::chrono::steady_clock::duration tick_interval{};
    std::chrono::steady_clock::time_point last_tick{};
    std::chrono::steady_clock::time_point next_tick{};
    std::atomic<uint64_t> total_ticks{0u};
    bool initialized_clock = false;
};

LiveScriptBridge g_script_bridge{};

// -----------------------------------------------------------------------------
// Safe process memory reads & title TEB/TLS probe
// (uses shared vise::core::invoke_guarded POSIX signal guard stack so nested
//  plugin ticks + native trampolines unwind cleanly without clobbering frames)
// -----------------------------------------------------------------------------

bool safe_read_self_memory(uint64_t address, void* out, std::size_t length) noexcept
{
    if (address == 0u || out == nullptr || length == 0u)
        return false;
    if (length > static_cast<std::size_t>(std::numeric_limits<ssize_t>::max()))
        return false;

#if defined(__linux__)
    {
        struct iovec local_iov{};
        local_iov.iov_base = out;
        local_iov.iov_len = length;

        struct iovec remote_iov{};
        remote_iov.iov_base = reinterpret_cast<void*>(static_cast<std::uintptr_t>(address));
        remote_iov.iov_len = length;

        ssize_t read_bytes = -1;
        do {
            errno = 0;
            read_bytes = process_vm_readv(getpid(), &local_iov, 1, &remote_iov, 1, 0);
        } while (read_bytes < 0 && errno == EINTR);
        if (read_bytes == static_cast<ssize_t>(length))
            return true;
        if (read_bytes != -1 || (errno != EPERM && errno != ENOSYS))
            return false;
    }
#endif

    struct CopyCtx {
        uint64_t src;
        void* dst;
        std::size_t len;
    } ctx{address, out, length};

    const auto report = vise::core::invoke_guarded(
        [](void* raw) {
            const auto& c = *static_cast<const CopyCtx*>(raw);
            std::memcpy(c.dst,
                        reinterpret_cast<const void*>(static_cast<std::uintptr_t>(c.src)),
                        c.len);
        },
        &ctx);
    return !report.faulted;
}

bool has_valid_title_thread_tls() noexcept
{
    if (g_skip_tls_check.load(std::memory_order_relaxed))
        return true;

#if defined(__linux__) && defined(__x86_64__) && defined(SYS_arch_prctl) && defined(ARCH_GET_GS)
    unsigned long gs_base = 0u;
    if (syscall(SYS_arch_prctl, ARCH_GET_GS, &gs_base) != 0 || gs_base == 0u)
        return false;

    uint64_t tls_array_addr = 0u;
    if (!safe_read_self_memory(static_cast<uint64_t>(gs_base) + 0x58u,
                               &tls_array_addr,
                               sizeof(tls_array_addr)) ||
        tls_array_addr == 0u) {
        return false;
    }

    uint64_t slot0 = 0u;
    if (!safe_read_self_memory(tls_array_addr, &slot0, sizeof(slot0)) || slot0 == 0u)
        return false;

    uint32_t thread_id = 0xFFFFFFFFu;
    if (!safe_read_self_memory(slot0 + 0x1454u, &thread_id, sizeof(thread_id)))
        return false;

    return thread_id != 0xFFFFFFFFu;
#else
    return false;
#endif
}

// -----------------------------------------------------------------------------
// Fault-tolerant live .pdata scanning & native hash verification
// -----------------------------------------------------------------------------

bool verify_live_gta6_native_handler(uint64_t handler_addr,
                                     uint64_t image_base,
                                     uint32_t image_size,
                                     uint64_t expected_hash) noexcept
{
    if (handler_addr < image_base || image_size == 0u || expected_hash == 0u)
        return false;
    if (image_base > std::numeric_limits<uint64_t>::max() - image_size)
        return false;
    const uint64_t rva = handler_addr - image_base;
    if (rva >= image_size)
        return false;

    struct VerifyCtx {
        const uint8_t* entry;
        const uint8_t* image_begin;
        const uint8_t* image_end;
        uint64_t expected_hash;
        bool matched;
    };

    const auto* image_begin =
        reinterpret_cast<const uint8_t*>(static_cast<std::uintptr_t>(image_base));
    VerifyCtx ctx{
        image_begin + rva,
        image_begin,
        image_begin + image_size,
        expected_hash,
        false,
    };

    const auto report = vise::core::invoke_guarded(
        [](void* raw) {
            auto& c = *static_cast<VerifyCtx*>(raw);
            uint64_t extracted = 0u;
            c.matched = vise::linux_preload::extract_gta6_native_hash_from_stub(
                c.entry, c.image_begin, c.image_end, c.expected_hash, extracted);
        },
        &ctx);
    return !report.faulted && ctx.matched;
}

struct DiscoveredLiveHandler {
    uint64_t hash = 0u;
    void* handler_addr = nullptr;
};

std::vector<DiscoveredLiveHandler> discover_live_pdata_natives(uint64_t image_base,
                                                               uint32_t image_size)
{
    std::vector<DiscoveredLiveHandler> discovered;
    if (image_base == 0u || image_size < 4096u ||
        image_base > std::numeric_limits<uint64_t>::max() - image_size) {
        return discovered;
    }

    std::array<uint8_t, 4096> header_buf{};
    if (!safe_read_self_memory(image_base, header_buf.data(), header_buf.size()))
        return discovered;

    const auto dir = vise::linux_preload::parse_pe64_pdata_directory(header_buf);
    if (!dir.has_value())
        return discovered;
    if (dir->exception_rva >= image_size || dir->exception_size > (image_size - dir->exception_rva))
        return discovered;

    const std::size_t entry_count =
        static_cast<std::size_t>(dir->exception_size) /
        sizeof(vise::linux_preload::PeRuntimeFunction);
    if (entry_count == 0u)
        return discovered;

    std::vector<vise::linux_preload::PeRuntimeFunction> pdata_table(entry_count);
    if (!safe_read_self_memory(image_base + dir->exception_rva,
                               pdata_table.data(),
                               entry_count * sizeof(vise::linux_preload::PeRuntimeFunction))) {
        return discovered;
    }

    const auto* image_begin =
        reinterpret_cast<const uint8_t*>(static_cast<std::uintptr_t>(image_base));
    const uint8_t* image_end = image_begin + image_size;

    struct BatchCtx {
        const uint8_t* image_begin = nullptr;
        const uint8_t* image_end = nullptr;
        uint32_t image_size = 0u;
        const vise::linux_preload::PeRuntimeFunction* table = nullptr;
        std::size_t entry_count = 0u;
        std::atomic<std::size_t> cursor{0u};
        DiscoveredLiveHandler* out_buffer = nullptr;
        std::size_t out_capacity = 0u;
        std::atomic<std::size_t> out_count{0u};
    };

    constexpr std::size_t max_faults = 64u;
    std::size_t faults = 0u;
    std::size_t cursor = 0u;
    std::array<DiscoveredLiveHandler, 256> batch{};

    while (cursor < entry_count && faults < max_faults) {
        BatchCtx scan_ctx{};
        scan_ctx.image_begin = image_begin;
        scan_ctx.image_end = image_end;
        scan_ctx.image_size = image_size;
        scan_ctx.table = pdata_table.data();
        scan_ctx.entry_count = entry_count;
        scan_ctx.cursor.store(cursor, std::memory_order_relaxed);
        scan_ctx.out_buffer = batch.data();
        scan_ctx.out_capacity = batch.size();
        scan_ctx.out_count.store(0u, std::memory_order_relaxed);

        const auto report = vise::core::invoke_guarded(
            [](void* raw) {
                auto& c = *static_cast<BatchCtx*>(raw);
                std::size_t idx_cur = c.cursor.load(std::memory_order_relaxed);
                std::size_t out_cur = c.out_count.load(std::memory_order_relaxed);

                while (idx_cur < c.entry_count && out_cur < c.out_capacity) {
                    const std::size_t idx = idx_cur++;
                    c.cursor.store(idx_cur, std::memory_order_relaxed);

                    const uint32_t begin_rva = c.table[idx].begin_address;
                    const uint32_t end_rva = c.table[idx].end_address;
                    if (begin_rva == 0u || begin_rva >= c.image_size || end_rva <= begin_rva)
                        continue;

                    const uint8_t* entry_ptr = c.image_begin + begin_rva;
                    const uint8_t* function_end =
                        end_rva < c.image_size ? c.image_begin + end_rva : c.image_end;
                    uint64_t hash = 0u;
                    if (vise::linux_preload::extract_gta6_native_hash_from_stub(
                            entry_ptr, c.image_begin, c.image_end, 0u, hash, function_end)) {
                        c.out_buffer[out_cur++] = DiscoveredLiveHandler{
                            hash,
                            const_cast<uint8_t*>(entry_ptr),
                        };
                        c.out_count.store(out_cur, std::memory_order_relaxed);
                    }
                }
            },
            &scan_ctx);

        const std::size_t produced =
            std::min<std::size_t>(scan_ctx.out_count.load(std::memory_order_relaxed),
                                  batch.size());
        for (std::size_t i = 0u; i < produced; ++i)
            discovered.push_back(batch[i]);

        const std::size_t next_cursor = scan_ctx.cursor.load(std::memory_order_relaxed);
        if (report.faulted) {
            ++faults;
            cursor = (next_cursor > cursor) ? next_cursor : (cursor + 1u);
        } else {
            cursor = next_cursor;
            if (produced == 0u && cursor < entry_count)
                break;
        }
    }

    return discovered;
}

// -----------------------------------------------------------------------------
// ABI 1.1 live native trampoline & script-thread inline detour (ms_abi boundary)
// -----------------------------------------------------------------------------

template <typename FnPtr>
void* fn_to_ptr(FnPtr fn) noexcept
{
    void* ptr = nullptr;
    static_assert(sizeof(FnPtr) == sizeof(void*));
    std::memcpy(&ptr, &fn, sizeof(ptr));
    return ptr;
}

// Non-template helpers for ms_abi function pointers so GCC does not strip
// __attribute__((ms_abi)) or emit -Wignored-attributes on template arguments.
Gta6NativeHandlerFn ptr_to_native_handler(void* ptr) noexcept
{
    Gta6NativeHandlerFn fn = nullptr;
    static_assert(sizeof(fn) == sizeof(void*));
    std::memcpy(&fn, &ptr, sizeof(fn));
    return fn;
}

Gta6ScriptInterpFn ptr_to_script_interp(void* ptr) noexcept
{
    Gta6ScriptInterpFn fn = nullptr;
    static_assert(sizeof(fn) == sizeof(void*));
    std::memcpy(&fn, &ptr, sizeof(fn));
    return fn;
}

void* script_interp_to_ptr(Gta6ScriptInterpFn fn) noexcept
{
    void* ptr = nullptr;
    static_assert(sizeof(fn) == sizeof(void*));
    std::memcpy(&ptr, &fn, sizeof(ptr));
    return ptr;
}

struct LiveNativeInvokeCtx {
    Gta6NativeHandlerFn handler = nullptr;
    Gta6NativeCallCtx* call_ctx = nullptr;
};

void invoke_gta6_native_thunk(void* raw)
{
    const auto& ctx = *static_cast<const LiveNativeInvokeCtx*>(raw);
    ctx.handler(ctx.call_ctx);
}

void log_runtime_fault(std::string_view prefix,
                       const void* target,
                       const vise::core::FaultReport& report) noexcept;

vise_status_t live_gta6_native_trampoline(void* user,
                                          vise::core::NativeCallContext& ctx) noexcept
{
    const Gta6NativeHandlerFn handler = ptr_to_native_handler(user);
    if (!handler)
        return VISE_ERR_INTERNAL;
    if (!has_valid_title_thread_tls())
        return VISE_ERR_UNAVAILABLE;

    // Keep 32-byte alignment and 128-byte (16-qword) return scratch capacity to
    // protect against GTA VI AVX2 multi-cell struct-returning handlers (up to 80B).
    alignas(32) uint64_t args_buf[vise::core::NativeCallContext::max_native_args]{};
    alignas(32) uint64_t res_buf[16]{};
    static_assert(sizeof(res_buf) / sizeof(res_buf[0]) >=
                  vise::core::NativeCallContext::max_native_returns);

    const uint32_t count =
        ctx.arg_count <= vise::core::NativeCallContext::max_native_args
            ? ctx.arg_count
            : static_cast<uint32_t>(vise::core::NativeCallContext::max_native_args);
    for (uint32_t i = 0u; i < count; ++i)
        args_buf[i] = ctx.args[i];

    Gta6NativeCallCtx native_ctx{
        args_buf,
        res_buf,
        static_cast<int32_t>(count),
        0,
    };
    LiveNativeInvokeCtx invoke_ctx{handler, &native_ctx};
    const auto report = vise::core::invoke_guarded(&invoke_gta6_native_thunk, &invoke_ctx);
    if (report.faulted) {
        log_runtime_fault("live native trampoline faulted", user, report);
        return VISE_ERR_INTERNAL;
    }

    ctx.return_count = static_cast<uint32_t>(vise::core::NativeCallContext::max_native_returns);
    for (uint32_t i = 0u; i < ctx.return_count; ++i)
        ctx.returns[i] = res_buf[i];
    return VISE_OK;
}

void VISE_MS_ABI script_tick_detour(void* script_thread)
{
    g_script_bridge.in_detour.fetch_add(1u, std::memory_order_acq_rel);
    struct DetourScopeGuard {
        ~DetourScopeGuard() noexcept
        {
            g_script_bridge.in_detour.fetch_sub(1u, std::memory_order_acq_rel);
        }
    } detour_guard{};

    const Gta6ScriptInterpFn orig =
        ptr_to_script_interp(g_script_bridge.original_interp.load(std::memory_order_acquire));
    if (orig)
        orig(script_thread);

    if (!g_script_bridge.active.load(std::memory_order_acquire))
        return;

    thread_local bool in_vise_tick = false;
    if (in_vise_tick)
        return;

    if (g_script_bridge.dispatch_lock.test_and_set(std::memory_order_acquire))
        return;

    struct DispatchScopeGuard {
        bool& reentrancy_flag;
        ~DispatchScopeGuard() noexcept
        {
            reentrancy_flag = false;
            g_script_bridge.dispatch_lock.clear(std::memory_order_release);
        }
    } guard{in_vise_tick};

    if (g_script_bridge.active.load(std::memory_order_acquire) &&
        g_script_bridge.core.load(std::memory_order_acquire) != nullptr) {
        const auto now = std::chrono::steady_clock::now();
        if (!g_script_bridge.initialized_clock) {
            g_script_bridge.last_tick = now;
            g_script_bridge.next_tick = now;
            g_script_bridge.initialized_clock = true;
        }
        if (now >= g_script_bridge.next_tick && has_valid_title_thread_tls()) {
            const double raw_dt =
                std::chrono::duration<double>(now - g_script_bridge.last_tick).count();
            g_script_bridge.last_tick = now;
            const double dt_seconds = std::clamp(raw_dt, 0.001, 0.25);

            in_vise_tick = true;
            try {
                std::lock_guard<std::mutex> core_lock(g_core_dispatch_mutex);
                if (auto* active_core = g_script_bridge.core.load(std::memory_order_acquire);
                    g_script_bridge.active.load(std::memory_order_acquire) &&
                    active_core != nullptr) {
                    (void)active_core->dispatch(dt_seconds);
                }
            } catch (...) {
            }
            in_vise_tick = false;

            const uint64_t ticks =
                g_script_bridge.total_ticks.fetch_add(1u, std::memory_order_relaxed) + 1u;
            g_tick_count.store(ticks, std::memory_order_relaxed);
            g_script_bridge.next_tick = now + g_script_bridge.tick_interval;
        }
    }
}

// -----------------------------------------------------------------------------
// Formatting & filesystem helpers
// -----------------------------------------------------------------------------

std::string path_to_utf8(const std::filesystem::path& path)
{
    const auto utf8 = path.u8string();
    return std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size());
}

std::filesystem::path utf8_to_path(std::string_view utf8)
{
    std::u8string u8;
    u8.reserve(utf8.size());
    for (char ch : utf8)
        u8.push_back(static_cast<char8_t>(static_cast<unsigned char>(ch)));
    return std::filesystem::path(u8);
}

std::string format_hex_u32(uint32_t value)
{
    static constexpr char digits[] = "0123456789ABCDEF";
    std::string out = "0x00000000";
    for (std::size_t i = 0u; i < 8u; ++i) {
        const unsigned shift = static_cast<unsigned>((7u - i) * 4u);
        out[2u + i] = digits[(value >> shift) & 0x0Fu];
    }
    return out;
}

std::string format_hex_u64(uint64_t value)
{
    static constexpr char digits[] = "0123456789ABCDEF";
    std::string out = "0x0000000000000000";
    for (std::size_t i = 0u; i < 16u; ++i) {
        const unsigned shift = static_cast<unsigned>((15u - i) * 4u);
        out[2u + i] = digits[(value >> shift) & 0x0Fu];
    }
    return out;
}

std::string_view log_level_label(vise_log_level_t level) noexcept
{
    switch (level) {
    case VISE_LOG_TRACE: return "TRACE";
    case VISE_LOG_DEBUG: return "DEBUG";
    case VISE_LOG_INFO:  return "INFO";
    case VISE_LOG_WARN:  return "WARN";
    case VISE_LOG_ERROR: return "ERROR";
    default:             return "INFO";
    }
}

bool read_text_file_bounded(const std::filesystem::path& path,
                            std::size_t max_bytes,
                            std::string& out_contents,
                            std::string& out_error)
{
    std::error_code ec;
    if (std::filesystem::is_directory(path, ec)) {
        out_error = "path is a directory";
        return false;
    }

    std::ifstream stream(path, std::ios::in | std::ios::binary);
    if (!stream.is_open()) {
        out_error = "failed to open file";
        return false;
    }

    out_contents.clear();
    std::array<char, 4096> buffer{};
    while (stream) {
        stream.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize count = stream.gcount();
        if (count > 0) {
            const auto chunk_size = static_cast<std::size_t>(count);
            if (chunk_size > max_bytes || out_contents.size() > max_bytes - chunk_size) {
                out_contents.clear();
                out_error = "file exceeds maximum supported size";
                return false;
            }
            out_contents.append(buffer.data(), chunk_size);
        }
    }

    if (stream.bad()) {
        out_contents.clear();
        out_error = "failed to read file";
        return false;
    }
    return true;
}

std::string format_config_summary(const vise::core::CoreConfig& config)
{
    return "tick_hz=" + std::to_string(config.tick_hz) +
           " enable_plugin_watch=" + (config.enable_plugin_watch ? "true" : "false") +
           " poll_interval_ms=" + std::to_string(config.poll_interval_ms) +
           " log_level=" + std::string(log_level_label(config.min_log_level)) +
           " enable_luau_watch=" + std::string(config.enable_luau_watch ? "true" : "false") +
           " profiles_dir='" + config.profiles_dir +
           "' plugins_dir='" + config.plugins_dir +
           "' scripts_dir='" + config.scripts_dir + "'";
}

std::optional<std::filesystem::path> self_shared_object_directory()
{
#if defined(__linux__)
    Dl_info info{};
    if (dladdr(fn_to_ptr(&self_shared_object_directory), &info) != 0 &&
        info.dli_fname != nullptr && info.dli_fname[0] != '\0') {
        std::error_code ec;
        std::filesystem::path so_path(info.dli_fname);
        if (!so_path.is_absolute())
            so_path = std::filesystem::absolute(so_path, ec);
        if (!ec && !so_path.empty())
            return so_path.parent_path();
    }
#endif
    return std::nullopt;
}

// -----------------------------------------------------------------------------
// Linux LD_PRELOAD Core Runtime
// -----------------------------------------------------------------------------

class LinuxCoreRuntime {
public:
    LinuxCoreRuntime() = default;

    ~LinuxCoreRuntime()
    {
        if (worker_.joinable())
            worker_.detach();
    }

    LinuxCoreRuntime(const LinuxCoreRuntime&) = delete;
    LinuxCoreRuntime& operator=(const LinuxCoreRuntime&) = delete;

    int bootstrap(std::string_view root_override)
    {
        std::lock_guard<std::mutex> lock(lifecycle_mutex_);
        if (active_)
            return 1;

        std::filesystem::path root_path;
        if (!root_override.empty()) {
            root_path = utf8_to_path(root_override);
        } else if (const char* env_root = std::getenv("VISE_ROOT_DIR");
                   env_root != nullptr && env_root[0] != '\0') {
            root_path = utf8_to_path(env_root);
        } else if (const auto self_dir = self_shared_object_directory();
                   self_dir.has_value() && !self_dir->empty()) {
            root_path = *self_dir;
        } else {
            std::error_code cwd_ec;
            root_path = std::filesystem::current_path(cwd_ec);
            if (cwd_ec || root_path.empty()) {
                g_state.store(VISE_CORE_FAILED, std::memory_order_release);
                return 0;
            }
        }

        if (!root_path.is_absolute()) {
            std::error_code abs_ec;
            const auto abs_root = std::filesystem::absolute(root_path, abs_ec);
            if (!abs_ec && !abs_root.empty())
                root_path = abs_root;
        }

        std::error_code dir_ec;
        if (!std::filesystem::is_directory(root_path, dir_ec) || dir_ec) {
            g_state.store(VISE_CORE_FAILED, std::memory_order_release);
            return 0;
        }

        if (!open_log(root_path / "vise.log")) {
            g_state.store(VISE_CORE_FAILED, std::memory_order_release);
            return 0;
        }

        const char* skip_tls = std::getenv("VISE_LINUX_SKIP_TLS_CHECK");
        const bool skip_tls_enabled = (skip_tls != nullptr && std::string_view(skip_tls) == "1");
        g_skip_tls_check.store(skip_tls_enabled, std::memory_order_relaxed);
        if (skip_tls_enabled)
            log(VISE_LOG_WARN, "VISE_LINUX_SKIP_TLS_CHECK=1 active; bypassing GS/TEB TLS probe");

        log(VISE_LOG_INFO, "libvise_core.so bootstrap started; root=" + path_to_utf8(root_path));

        const auto config_result = vise::core::load_core_config_file(root_path / "vise.ini");
        vise::core::CoreConfig config{};
        if (config_result.ok) {
            config = config_result.config;
            if (config_result.file_found) {
                log(VISE_LOG_INFO,
                    "loaded config from 'vise.ini': " + format_config_summary(config));
            } else {
                log(VISE_LOG_INFO,
                    "vise.ini not found; using defaults: " + format_config_summary(config));
            }
        } else {
            log(VISE_LOG_WARN,
                "failed to parse 'vise.ini' (" + config_result.error +
                    "); falling back to defaults: " + format_config_summary(config));
        }
        min_log_level_.store(static_cast<int32_t>(config.min_log_level),
                             std::memory_order_relaxed);

        auto loaded = load_profiles_and_maps(root_path / utf8_to_path(config.profiles_dir));

        g_loaded_plugins.store(0u, std::memory_order_relaxed);
        g_failed_plugins.store(0u, std::memory_order_relaxed);
        g_reloadable_plugins.store(0u, std::memory_order_relaxed);
        g_matched_image_base.store(0u, std::memory_order_relaxed);
        g_tick_count.store(0u, std::memory_order_relaxed);
        g_luau_watch_active.store(0u, std::memory_order_relaxed);
        g_state.store(VISE_CORE_WAITING_FOR_IMAGE, std::memory_order_release);

        {
            std::lock_guard<std::mutex> wait_lock(wait_mutex_);
            stop_requested_ = false;
            plugin_reload_requests_.clear();
        }

        try {
            worker_ = std::thread(&LinuxCoreRuntime::worker_main,
                                  this,
                                  root_path,
                                  config,
                                  std::move(loaded.profiles),
                                  std::move(loaded.native_maps));
        } catch (...) {
            log(VISE_LOG_ERROR, "failed to spawn libvise_core.so worker thread");
            g_state.store(VISE_CORE_FAILED, std::memory_order_release);
            close_log();
            return 0;
        }

        active_ = true;
        return 1;
    }

    int request_plugin_reload(const char* name_or_path)
    {
        auto path = name_or_path ? utf8_to_path(name_or_path) : std::filesystem::path{};
        {
            std::lock_guard lock(wait_mutex_);
            if (stop_requested_ || g_state.load(std::memory_order_acquire) != VISE_CORE_ACTIVE)
                return 0;
            if (std::find(plugin_reload_requests_.begin(), plugin_reload_requests_.end(), path) !=
                plugin_reload_requests_.end()) {
                return 1;
            }
            if (plugin_reload_requests_.size() >= 32u)
                return 0;
            plugin_reload_requests_.push_back(std::move(path));
        }
        wait_cv_.notify_all();
        return 1;
    }

    void shutdown()
    {
        std::lock_guard<std::mutex> lock(lifecycle_mutex_);
        if (!active_) {
            g_state.store(VISE_CORE_STOPPED, std::memory_order_release);
            return;
        }

        {
            std::lock_guard<std::mutex> wait_lock(wait_mutex_);
            stop_requested_ = true;
        }
        wait_cv_.notify_all();

        if (worker_.joinable()) {
            if (worker_.get_id() == std::this_thread::get_id()) {
                worker_.detach();
            } else {
                worker_.join();
            }
        }

        g_loaded_plugins.store(0u, std::memory_order_relaxed);
        g_failed_plugins.store(0u, std::memory_order_relaxed);
        g_reloadable_plugins.store(0u, std::memory_order_relaxed);
        g_matched_image_base.store(0u, std::memory_order_relaxed);
        g_tick_count.store(0u, std::memory_order_relaxed);
        g_luau_watch_active.store(0u, std::memory_order_relaxed);
        g_skip_tls_check.store(false, std::memory_order_relaxed);
        g_state.store(VISE_CORE_STOPPED, std::memory_order_release);
        active_ = false;

        log(VISE_LOG_INFO, "libvise_core.so shutdown complete");
        close_log();
    }

    void log_error(std::string_view message) noexcept
    {
        try {
            log(VISE_LOG_ERROR, message);
        } catch (...) {
        }
    }

private:
    struct ProfileCatalog {
        std::vector<vise::core::Profile> profiles;
        std::vector<vise::core::NativeMapParseResult> native_maps;
    };

    bool open_log(const std::filesystem::path& path)
    {
        std::lock_guard<std::mutex> lock(log_mutex_);
        if (log_stream_.is_open())
            log_stream_.close();
        log_stream_.open(path, std::ios::out | std::ios::trunc | std::ios::binary);
        return log_stream_.is_open();
    }

    void close_log()
    {
        std::lock_guard<std::mutex> lock(log_mutex_);
        if (log_stream_.is_open()) {
            log_stream_.flush();
            log_stream_.close();
        }
    }

    void log(vise_log_level_t level, std::string_view message)
    {
        std::lock_guard<std::mutex> lock(log_mutex_);
        if (!log_stream_.is_open())
            return;

        const std::string_view label = log_level_label(level);
        log_stream_.write("[", 1);
        log_stream_.write(label.data(), static_cast<std::streamsize>(label.size()));
        log_stream_.write("] ", 2);
        if (!message.empty())
            log_stream_.write(message.data(), static_cast<std::streamsize>(message.size()));
        log_stream_.write("\n", 1);
        log_stream_.flush();
    }

    static void plugin_log_sink(void* context,
                                vise_log_level_t level,
                                vise_str_view_t message) noexcept
    {
        if (!context)
            return;
        try {
            auto* self = static_cast<LinuxCoreRuntime*>(context);
            const int32_t threshold = self->min_log_level_.load(std::memory_order_relaxed);
            if (static_cast<int32_t>(level) < threshold)
                return;
            std::string_view view;
            if (message.data != nullptr && message.len > 0u)
                view = std::string_view(message.data, message.len);
            self->log(level, view);
        } catch (...) {
        }
    }

    ProfileCatalog load_profiles_and_maps(const std::filesystem::path& profiles_dir)
    {
        ProfileCatalog catalog{};

        auto dir_result = vise::core::load_profiles_from_directory(profiles_dir);
        if (!dir_result.directory_available) {
            log(VISE_LOG_WARN,
                "profiles directory unavailable: '" + path_to_utf8(profiles_dir) + "'");
            return catalog;
        }

        if (min_log_level_.load(std::memory_order_relaxed) <= static_cast<int32_t>(VISE_LOG_DEBUG)) {
            for (const auto& schema_path : dir_result.skipped_schema_paths) {
                log(VISE_LOG_DEBUG,
                    "skipped JSON schema file '" + path_to_utf8(schema_path.filename()) + "'");
            }
        }

        std::size_t native_map_files_loaded = 0u;
        std::size_t native_map_entries_loaded = 0u;

        for (const auto& map_path : dir_result.native_map_paths) {
            const std::string filename = path_to_utf8(map_path.filename());
            std::string raw_json;
            std::string io_error;
            if (!read_text_file_bounded(
                    map_path, 16u * 1024u * 1024u, raw_json, io_error)) {
                log(VISE_LOG_WARN,
                    "failed to load native map '" + filename + "': " + io_error);
                continue;
            }

            auto map_result = vise::core::parse_native_map_json(raw_json);
            if (map_result.error == vise::core::NativeMapError::none) {
                ++native_map_files_loaded;
                native_map_entries_loaded += map_result.entries.size();
                std::string details = "loaded native map";
                if (!map_result.build.empty())
                    details += " build='" + map_result.build + "'";
                details += " entries=" + std::to_string(map_result.entries.size()) +
                           " from '" + filename + "'";
                log(VISE_LOG_INFO, details);
                catalog.native_maps.push_back(std::move(map_result));
            } else {
                log(VISE_LOG_WARN,
                    "failed to parse native map '" + filename + "': " + map_result.message);
            }
        }

        for (auto& entry : dir_result.profiles) {
            const std::string filename = path_to_utf8(entry.path.filename());
            log(VISE_LOG_INFO,
                "loaded profile build='" + entry.profile.build +
                    "' executable='" + entry.profile.executable +
                    "' image_size=" + std::to_string(entry.profile.pe_image_size) +
                    " coff_timestamp=" + format_hex_u32(entry.profile.coff_timestamp) +
                    " from '" + filename + "'");
            catalog.profiles.push_back(std::move(entry.profile));
        }

        for (const auto& failure : dir_result.failures) {
            const std::string filename = path_to_utf8(failure.path.filename());
            log(VISE_LOG_WARN,
                "failed to load profile '" + filename + "': " + failure.message);
        }

        if (native_map_files_loaded > 0u) {
            log(VISE_LOG_INFO,
                "native map catalog load complete: files=" +
                    std::to_string(native_map_files_loaded) +
                    ", entries=" + std::to_string(native_map_entries_loaded));
        }

        if (catalog.profiles.empty()) {
            log(VISE_LOG_WARN,
                "no valid profiles loaded from '" + path_to_utf8(profiles_dir) + "'");
        }

        return catalog;
    }

    void worker_main(std::filesystem::path root_path,
                     vise::core::CoreConfig config,
                     std::vector<vise::core::Profile> profiles,
                     std::vector<vise::core::NativeMapParseResult> native_maps)
    {
        vise::linux_preload::LinuxInlineHook script_hook{};
        bool using_script_thread_hook = false;
        const auto deactivate_script_hook = [&]() noexcept {
            g_script_bridge.active.store(false, std::memory_order_release);
            const auto drain_deadline =
                std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
            while (g_script_bridge.in_detour.load(std::memory_order_acquire) != 0u &&
                   std::chrono::steady_clock::now() < drain_deadline) {
                std::this_thread::yield();
            }
            if (using_script_thread_hook) {
                (void)script_hook.uninstall();
                using_script_thread_hook = false;
            }
            {
                std::lock_guard<std::mutex> core_lock(g_core_dispatch_mutex);
                g_script_bridge.core.store(nullptr, std::memory_order_release);
            }
            g_script_bridge.original_interp.store(nullptr, std::memory_order_release);
        };

        try {
            std::optional<vise::core::MappedImageMatch> match;
            const vise::core::Profile* matched_profile = nullptr;
            const auto poll_interval = std::chrono::milliseconds(config.poll_interval_ms);

            while (true) {
                for (const auto& profile : profiles) {
                    auto candidate =
                        vise::linux_preload::find_live_mapped_pe_for_profile(profile);
                    if (candidate.has_value()) {
                        match = std::move(candidate);
                        matched_profile = &profile;
                        break;
                    }
                }

                if (match.has_value())
                    break;

                std::unique_lock<std::mutex> lock(wait_mutex_);
                if (wait_cv_.wait_for(lock, poll_interval,
                                      [this]() { return stop_requested_; })) {
                    log(VISE_LOG_INFO, "shutdown requested before target image match");
                    return;
                }
            }

            const auto matched_base = static_cast<uint64_t>(match->base_address);
            log(VISE_LOG_INFO,
                "matched target image via /proc/self/maps: build='" + matched_profile->build +
                    "' executable='" + matched_profile->executable +
                    "' base=" + format_hex_u64(matched_base) +
                    " image_size=" + std::to_string(match->identity.image_size) +
                    " coff_timestamp=" + format_hex_u32(match->identity.coff_timestamp));

            vise::core::NativeRegistry native_registry{};
            std::unordered_map<uint64_t, std::string_view> known_native_names;
            std::size_t named_natives = 0u;
            std::size_t unverified_natives = 0u;

            for (const auto& map : native_maps) {
                if (!map.build.empty() && map.build != matched_profile->build)
                    continue;
                for (const auto& entry : map.entries) {
                    if (entry.hash == 0u)
                        continue;
                    if (!entry.name.empty())
                        known_native_names.emplace(entry.hash, std::string_view(entry.name));
                    if (!entry.rva.has_value())
                        continue;
                    if (*entry.rva >= match->identity.image_size) {
                        ++unverified_natives;
                        continue;
                    }
                    const uint64_t handler_addr = matched_base + *entry.rva;
                    if (!verify_live_gta6_native_handler(handler_addr,
                                                         matched_base,
                                                         match->identity.image_size,
                                                         entry.hash)) {
                        ++unverified_natives;
                        continue;
                    }
                    void* handler_ptr =
                        reinterpret_cast<void*>(static_cast<std::uintptr_t>(handler_addr));
                    if (native_registry.register_native(
                            entry.hash, &live_gta6_native_trampoline, handler_ptr, entry.name) ==
                        VISE_OK) {
                        if (!entry.name.empty())
                            ++named_natives;
                    }
                }
            }
            if (named_natives > 0u || unverified_natives > 0u) {
                log(VISE_LOG_INFO,
                    "live native handler verification: verified=" +
                        std::to_string(named_natives) +
                        ", skipped=" + std::to_string(unverified_natives));
            }

            const auto pdata_discovered =
                discover_live_pdata_natives(matched_base, match->identity.image_size);
            for (const auto& item : pdata_discovered) {
                if (native_registry.contains(item.hash))
                    continue;
                std::string_view canonical_name{};
                if (const auto it = known_native_names.find(item.hash);
                    it != known_native_names.end()) {
                    canonical_name = it->second;
                }
                if (native_registry.register_native(
                        item.hash, &live_gta6_native_trampoline, item.handler_addr,
                        canonical_name) == VISE_OK) {
                    if (!canonical_name.empty())
                        ++named_natives;
                }
            }

            log(VISE_LOG_INFO,
                "live native discovery complete: named=" + std::to_string(named_natives) +
                    ", pdata_total=" + std::to_string(pdata_discovered.size()) +
                    ", total_registered=" + std::to_string(native_registry.count()));

            vise::offline::Core core(&LinuxCoreRuntime::plugin_log_sink, this, false);
            if (native_registry.count() > 0u) {
                core.set_native_registry(&native_registry);
                log(VISE_LOG_INFO,
                    "native registry attached to core (count=" +
                        std::to_string(native_registry.count()) + ")");
            }

            vise::offline::PluginManager manager(core, {
                .watch = config.enable_plugin_watch,
                .extension = u8".so",
                .dispatch_mutex = &g_core_dispatch_mutex,
            });
            const std::filesystem::path plugins_dir =
                root_path / utf8_to_path(config.plugins_dir);
            std::error_code plugins_ec;
            if (!std::filesystem::is_directory(plugins_dir, plugins_ec) || plugins_ec) {
                log(VISE_LOG_WARN,
                    "plugins directory unavailable: '" + path_to_utf8(plugins_dir) + "'");
            }

            const auto report = manager.load_directory(plugins_dir);
            for (const auto& plugin_name : manager.loaded_names())
                log(VISE_LOG_INFO, "loaded plugin '" + plugin_name + "'");
            for (const auto& plain_name : report.plain) {
                log(VISE_LOG_INFO,
                    "loaded plain plugin '" + plain_name +
                        "' (no vise_plugin_init, so VISE keeps it loaded but does not call it)");
            }
            for (const auto& failure : report.failures)
                log(VISE_LOG_ERROR, failure.message);
            log(VISE_LOG_INFO,
                "plugin directory load complete: loaded=" + std::to_string(report.loaded) +
                    ", failed=" + std::to_string(report.failures.size()) +
                    ", plain=" + std::to_string(report.plain.size()));

            if (config.enable_luau_watch) {
                const auto watch_dir =
                    manager.find_loaded_symbol<vise_luau_watch_directory_fn>(
                        "vise_luau_watch_directory", "libvise-luau.so");
                if (watch_dir != nullptr) {
                    std::filesystem::path scripts_dir =
                        root_path / utf8_to_path(config.scripts_dir);
                    if (!scripts_dir.is_absolute()) {
                        std::error_code abs_ec;
                        const auto abs_scripts = std::filesystem::absolute(scripts_dir, abs_ec);
                        if (!abs_ec && !abs_scripts.empty())
                            scripts_dir = abs_scripts;
                    }

                    std::error_code scripts_ec;
                    if (std::filesystem::is_directory(scripts_dir, scripts_ec) && !scripts_ec) {
                        const std::string utf8_scripts_dir = path_to_utf8(scripts_dir);
                        const vise_status_t watch_status = watch_dir(vise::view(utf8_scripts_dir));
                        if (watch_status == VISE_OK) {
                            g_luau_watch_active.store(1u, std::memory_order_relaxed);
                            log(VISE_LOG_INFO,
                                "luau directory watch active: '" + utf8_scripts_dir + "'");
                        } else {
                            log(VISE_LOG_WARN,
                                "vise_luau_watch_directory failed for '" + utf8_scripts_dir +
                                    "' (status=" + std::string(vise_status_name(watch_status)) +
                                    ")");
                        }
                    } else {
                        log(VISE_LOG_INFO,
                            "luau directory watch skipped; directory unavailable: '" +
                                path_to_utf8(scripts_dir) + "'");
                    }
                }
            }

            const auto publish_plugin_counts = [](vise::offline::PluginManager::Counts counts) {
                g_loaded_plugins.store(static_cast<uint32_t>(counts.loaded), std::memory_order_relaxed);
                g_failed_plugins.store(static_cast<uint32_t>(counts.failed), std::memory_order_relaxed);
                g_reloadable_plugins.store(static_cast<uint32_t>(counts.reloadable),
                                           std::memory_order_relaxed);
            };
            publish_plugin_counts(manager.counts());
            g_matched_image_base.store(matched_base, std::memory_order_relaxed);
            g_tick_count.store(0u, std::memory_order_relaxed);
            g_state.store(VISE_CORE_ACTIVE, std::memory_order_release);

            const uint32_t safe_tick_hz = std::max<uint32_t>(config.tick_hz, 1u);
            const auto tick_interval =
                std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                    std::chrono::duration<double>(1.0 / static_cast<double>(safe_tick_hz)));

            if (matched_profile->script_tick.has_value() &&
                matched_profile->script_tick->rva < match->identity.image_size) {
                const auto& hook_cfg = *matched_profile->script_tick;
                void* target_addr = reinterpret_cast<void*>(
                    static_cast<std::uintptr_t>(matched_base + hook_cfg.rva));
                std::string hook_error;

                g_script_bridge.active.store(false, std::memory_order_relaxed);
                g_script_bridge.core.store(&core, std::memory_order_release);
                g_script_bridge.tick_interval = tick_interval;
                g_script_bridge.total_ticks.store(0u, std::memory_order_relaxed);
                g_script_bridge.initialized_clock = false;
                g_script_bridge.original_interp.store(nullptr, std::memory_order_release);

                if (script_hook.install(target_addr,
                                        script_interp_to_ptr(&script_tick_detour),
                                        hook_cfg.prologue,
                                        hook_cfg.patch_len,
                                        &hook_error,
                                        &g_script_bridge.original_interp)) {
                    g_script_bridge.active.store(true, std::memory_order_release);
                    using_script_thread_hook = true;
                    log(VISE_LOG_INFO,
                        "script-thread inline hook installed at " +
                            format_hex_u64(matched_base + hook_cfg.rva) +
                            " (rva=" + format_hex_u32(hook_cfg.rva) +
                            ", patch_len=" + std::to_string(hook_cfg.patch_len) +
                            ", near_relay=" +
                            std::string(script_hook.used_near_relay() ? "true" : "false") + ")");
                } else {
                    g_script_bridge.core.store(nullptr, std::memory_order_release);
                    g_script_bridge.original_interp.store(nullptr, std::memory_order_release);
                    log(VISE_LOG_WARN,
                        "script-thread inline hook skipped (" + hook_error +
                            "); using worker tick loop");
                }
            }

            auto total_ticks = vise::offline::run_plugin_worker(
                manager, {wait_mutex_, wait_cv_, stop_requested_, plugin_reload_requests_},
                config.enable_plugin_watch, !using_script_thread_hook, tick_interval,
                [&core](double dt_seconds, uint64_t ticks) {
                    std::lock_guard<std::mutex> core_lock(g_core_dispatch_mutex);
                    (void)core.dispatch(dt_seconds);
                    g_tick_count.store(ticks, std::memory_order_relaxed);
                },
                publish_plugin_counts);
            if (using_script_thread_hook) {
                deactivate_script_hook();
                total_ticks = g_script_bridge.total_ticks.load(std::memory_order_relaxed);
                log(VISE_LOG_INFO, "script-thread inline hook uninstalled");
            }

            core.set_native_registry(nullptr);
            log(VISE_LOG_INFO, "tick loop stopped; total_ticks=" + std::to_string(total_ticks));
            log(VISE_LOG_INFO, "unloading plugins");
            manager.unload_all();
            g_luau_watch_active.store(0u, std::memory_order_relaxed);
            log(VISE_LOG_INFO, "libvise_core.so worker stopped");
        } catch (...) {
            deactivate_script_hook();
            log(VISE_LOG_ERROR, "unexpected exception in libvise_core.so worker thread");
            g_luau_watch_active.store(0u, std::memory_order_relaxed);
            g_state.store(VISE_CORE_FAILED, std::memory_order_release);
        }
    }

    std::mutex lifecycle_mutex_;
    std::mutex log_mutex_;
    std::ofstream log_stream_;
    std::atomic<int32_t> min_log_level_{static_cast<int32_t>(VISE_LOG_INFO)};
    std::mutex wait_mutex_;
    std::condition_variable wait_cv_;
    bool active_ = false;
    bool stop_requested_ = false;
    std::vector<std::filesystem::path> plugin_reload_requests_;
    std::thread worker_;
};

LinuxCoreRuntime& runtime()
{
    static LinuxCoreRuntime* instance = new LinuxCoreRuntime();
    return *instance;
}

void log_runtime_fault(std::string_view prefix,
                       const void* target,
                       const vise::core::FaultReport& report) noexcept
{
    try {
        std::string message(prefix);
        if (target != nullptr) {
            message += " (handler=";
            message += format_hex_u64(static_cast<uint64_t>(reinterpret_cast<std::uintptr_t>(target)));
            message += ")";
        }
        message += ": ";
        message += vise::core::format_fault_report(report);
        runtime().log_error(message);
    } catch (...) {
    }
}

__attribute__((constructor, used)) void vise_linux_preload_init()
{
    if (const char* disabled = std::getenv("VISE_LINUX_DISABLE");
        disabled != nullptr && std::string_view(disabled) == "1") {
        return;
    }
    try {
        (void)runtime().bootstrap({});
    } catch (...) {
    }
}

__attribute__((destructor, used)) void vise_linux_preload_fini()
{
    try {
        runtime().shutdown();
    } catch (...) {
    }
}

} // namespace

extern "C" {

VISE_CORE_API int VISE_CALL vise_core_bootstrap_utf8(const char* root_dir)
{
    try {
        return runtime().bootstrap(root_dir ? std::string_view(root_dir) : std::string_view{});
    } catch (...) {
        return 0;
    }
}

VISE_CORE_API int VISE_CALL vise_core_bootstrap(const wchar_t* root_dir)
{
    try {
        if (!root_dir || root_dir[0] == L'\0')
            return runtime().bootstrap({});
        const std::filesystem::path p(root_dir);
        return runtime().bootstrap(path_to_utf8(p));
    } catch (...) {
        return 0;
    }
}

VISE_CORE_API void VISE_CALL vise_core_shutdown(void)
{
    try {
        runtime().shutdown();
    } catch (...) {
    }
}

VISE_CORE_API int VISE_CALL vise_core_get_status(vise_core_status_info_t* out_status)
{
    if (!out_status || out_status->size < VISE_CORE_STATUS_INFO_V1_SIZE)
        return 0;

    const uint32_t requested_size = out_status->size;
    const uint32_t full_size = static_cast<uint32_t>(sizeof(vise_core_status_info_t));
    const uint32_t copy_size = (requested_size < full_size) ? requested_size : full_size;

    vise_core_status_info_t snapshot{};
    snapshot.size = copy_size;
    snapshot.state = g_state.load(std::memory_order_acquire);
    snapshot.loaded_plugins = g_loaded_plugins.load(std::memory_order_relaxed);
    snapshot.failed_plugins = g_failed_plugins.load(std::memory_order_relaxed);
    snapshot.matched_image_base = g_matched_image_base.load(std::memory_order_relaxed);
    snapshot.tick_count = g_tick_count.load(std::memory_order_relaxed);
    snapshot.luau_watch_active = g_luau_watch_active.load(std::memory_order_relaxed);
    snapshot.reserved = 0u;

    std::memcpy(out_status, &snapshot, copy_size);
    return 1;
}

VISE_CORE_API int VISE_CALL vise_core_reload_plugin(const char* name_or_path)
{
    try {
        return runtime().request_plugin_reload(name_or_path);
    } catch (...) {
        return 0;
    }
}

VISE_CORE_API uint32_t VISE_CALL vise_core_get_reloadable_plugin_count(void)
{
    return g_state.load(std::memory_order_acquire) == VISE_CORE_ACTIVE
        ? g_reloadable_plugins.load(std::memory_order_relaxed) : 0u;
}

} // extern "C"
