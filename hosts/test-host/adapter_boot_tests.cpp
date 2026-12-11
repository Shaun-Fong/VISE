#ifndef _WIN32
#error "adapter_boot_tests.cpp is Windows-only"
#endif

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <vise.h>
#include <vise/core_runtime.h>
#include <vise/process_scanner.hpp>
#include <vise/profile.hpp>

#include "adapter_boot_config.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>

namespace {

constexpr std::size_t synthetic_alloc_size = 0x2000u;
constexpr uint32_t synthetic_pe_offset = 0x80u;
constexpr uint16_t synthetic_machine = 0x8664u;
constexpr uint32_t synthetic_timestamp = 0x5A5A1234u;
constexpr uint16_t synthetic_opt_header_size = 240u;
constexpr uint16_t synthetic_pe32plus_magic = 0x020Bu;
constexpr uint32_t synthetic_image_size = 0x00123000u;

static_assert(synthetic_image_size == 1191936u);
static_assert(VISE_CORE_STATUS_INFO_V1_SIZE == 24u);
static_assert(offsetof(vise_core_status_info_t, tick_count) == VISE_CORE_STATUS_INFO_V1_SIZE);
static_assert(sizeof(vise_core_status_info_t) == 40u);

constexpr std::string_view synthetic_build = "0.0.0-synthetic";
constexpr std::string_view staged_config_ini =
    "[vise]\n"
    "enable_plugin_watch = true\n"
    "tick_hz = 100\n"
    "poll_interval_ms = 10\n"
    "log_level = info\n"
    "enable_luau_watch = true\n"
    "enable_overlay = false\n";
#ifdef VISE_HAS_LUAU_FIXTURE
constexpr std::string_view boot_tick_luau =
    "local ticks = 0\n"
    "vise.on_tick(function()\n"
    "    ticks += 1\n"
    "    vise.log(\"boot luau tick \" .. ticks)\n"
    "end)\n";
#endif
constexpr std::string_view synthetic_profile_json = R"json({
  "schema": "vise.profile.v1",
  "build": "0.0.0-synthetic",
  "executable": "synthetic_runner.exe",
  "sha256": "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
  "pe_image_size": 1191936,
  "coff_timestamp": "0x5A5A1234",
  "validation": {
    "identity": "local_file_verified",
    "integration": "not_verified"
  },
  "host": {
    "adapter": "xinput1_4",
    "approved_runner_builds": []
  },
  "capabilities": []
}
)json";

struct XInputGamepad {
    WORD buttons;
    BYTE left_trigger;
    BYTE right_trigger;
    SHORT thumb_lx;
    SHORT thumb_ly;
    SHORT thumb_rx;
    SHORT thumb_ry;
};

struct XInputState {
    DWORD packet_number;
    XInputGamepad gamepad;
};

static_assert(sizeof(XInputGamepad) == 12u);
static_assert(sizeof(XInputState) == 16u);

using XInputGetStateFn = DWORD(WINAPI*)(DWORD, XInputState*);
using CoreGetStatusFn = int(VISE_CALL*)(vise_core_status_info_t*);
using CoreShutdownFn = void(VISE_CALL*)();

int fail(const char* reason)
{
    std::fprintf(stderr, "VISE adapter boot tests: %s\n", reason);
    return 1;
}

bool contains(std::string_view text, std::string_view needle) noexcept
{
    return text.find(needle) != std::string_view::npos;
}

std::size_t count_occurrences(std::string_view text, std::string_view needle) noexcept
{
    if (needle.empty())
        return 0u;
    std::size_t count = 0u;
    std::size_t pos = 0u;
    while ((pos = text.find(needle, pos)) != std::string_view::npos) {
        ++count;
        pos += needle.size();
    }
    return count;
}

bool verify_xinput_exports(HMODULE proxy_module, DWORD& out_get_state_result)
{
    static constexpr const char* kRequiredExports[] = {
        "XInputGetState",
        "XInputSetState",
        "XInputGetCapabilities",
        "XInputEnable",
        "XInputGetBatteryInformation",
        "XInputGetKeystroke",
        "XInputGetAudioDeviceIds",
    };

    for (const char* name : kRequiredExports) {
        if (GetProcAddress(proxy_module, name) == nullptr) {
            std::fprintf(stderr, "staged xinput1_4.dll missing export: %s\n", name);
            return false;
        }
    }

    auto* xinput_get_state = reinterpret_cast<XInputGetStateFn>(
        reinterpret_cast<void*>(GetProcAddress(proxy_module, "XInputGetState")));
    XInputState xinput_state{};
    out_get_state_result = xinput_get_state(0, &xinput_state);
    if (out_get_state_result != ERROR_SUCCESS &&
        out_get_state_result != ERROR_DEVICE_NOT_CONNECTED) {
        std::fprintf(stderr, "unexpected XInputGetState result: %lu\n",
                     static_cast<unsigned long>(out_get_state_result));
        return false;
    }

    return true;
}

std::wstring get_self_executable_path()
{
    std::wstring path(260, L'\0');
    for (;;) {
        const DWORD len = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (len == 0)
            return {};
        if (len < path.size()) {
            path.resize(len);
            return path;
        }
        if (path.size() >= 32768)
            return {};
        path.resize(path.size() * 2);
    }
}

std::wstring get_env_wide(const wchar_t* name)
{
    const DWORD needed = GetEnvironmentVariableW(name, nullptr, 0);
    if (needed == 0)
        return {};
    std::wstring value(needed, L'\0');
    const DWORD written = GetEnvironmentVariableW(name, value.data(), needed);
    if (written == 0 || written >= needed)
        return {};
    value.resize(written);
    return value;
}

class ScopedEnvVar {
public:
    ScopedEnvVar(const wchar_t* name, const wchar_t* value) : name_(name)
    {
        ok_ = (SetEnvironmentVariableW(name_, value) != 0);
    }

    ~ScopedEnvVar()
    {
        if (ok_) {
            SetEnvironmentVariableW(name_, nullptr);
        }
    }

    ScopedEnvVar(const ScopedEnvVar&) = delete;
    ScopedEnvVar& operator=(const ScopedEnvVar&) = delete;

    bool ok() const noexcept
    {
        return ok_;
    }

private:
    const wchar_t* name_;
    bool ok_ = false;
};

void write_le16(std::byte* buffer, std::size_t offset, uint16_t value) noexcept
{
    buffer[offset] = static_cast<std::byte>(value & 0xFFu);
    buffer[offset + 1u] = static_cast<std::byte>((value >> 8u) & 0xFFu);
}

void write_le32(std::byte* buffer, std::size_t offset, uint32_t value) noexcept
{
    buffer[offset] = static_cast<std::byte>(value & 0xFFu);
    buffer[offset + 1u] = static_cast<std::byte>((value >> 8u) & 0xFFu);
    buffer[offset + 2u] = static_cast<std::byte>((value >> 16u) & 0xFFu);
    buffer[offset + 3u] = static_cast<std::byte>((value >> 24u) & 0xFFu);
}

class ScopedVirtualImage {
public:
    ScopedVirtualImage() = default;

    ~ScopedVirtualImage()
    {
        if (base_ != nullptr) {
            VirtualFree(base_, 0, MEM_RELEASE);
            base_ = nullptr;
        }
    }

    ScopedVirtualImage(const ScopedVirtualImage&) = delete;
    ScopedVirtualImage& operator=(const ScopedVirtualImage&) = delete;

    bool create_synthetic_pe32plus() noexcept
    {
        void* mem = VirtualAlloc(nullptr,
                                 synthetic_alloc_size,
                                 MEM_COMMIT | MEM_RESERVE,
                                 PAGE_READWRITE);
        if (mem == nullptr)
            return false;

        base_ = mem;
        auto* bytes = static_cast<std::byte*>(base_);

        // DOS header: "MZ" magic and e_lfanew at 0x3C.
        bytes[0] = static_cast<std::byte>('M');
        bytes[1] = static_cast<std::byte>('Z');
        write_le32(bytes, 0x3Cu, synthetic_pe_offset);

        // PE signature: "PE\0\0".
        bytes[synthetic_pe_offset + 0u] = static_cast<std::byte>('P');
        bytes[synthetic_pe_offset + 1u] = static_cast<std::byte>('E');
        bytes[synthetic_pe_offset + 2u] = std::byte{0};
        bytes[synthetic_pe_offset + 3u] = std::byte{0};

        // COFF file header.
        const std::size_t coff_offset = static_cast<std::size_t>(synthetic_pe_offset) + 4u;
        write_le16(bytes, coff_offset + 0u, synthetic_machine);
        write_le32(bytes, coff_offset + 4u, synthetic_timestamp);
        write_le16(bytes, coff_offset + 16u, synthetic_opt_header_size);

        // PE32+ optional header.
        const std::size_t opt_offset = coff_offset + 20u;
        write_le16(bytes, opt_offset + 0u, synthetic_pe32plus_magic);
        write_le32(bytes, opt_offset + 56u, synthetic_image_size);

        DWORD old_protect = 0;
        if (!VirtualProtect(base_, synthetic_alloc_size, PAGE_READONLY, &old_protect))
            return false;

        return true;
    }

    std::uintptr_t address() const noexcept
    {
        return reinterpret_cast<std::uintptr_t>(base_);
    }

private:
    void* base_ = nullptr;
};

class ScopedTempDir {
public:
    ScopedTempDir() = default;

    ~ScopedTempDir()
    {
        if (!path_.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(path_, ec);
        }
    }

    ScopedTempDir(const ScopedTempDir&) = delete;
    ScopedTempDir& operator=(const ScopedTempDir&) = delete;

    bool create(std::string_view prefix)
    {
        std::error_code ec;
        const auto base = std::filesystem::temp_directory_path(ec);
        if (ec)
            return false;

        const auto pid = static_cast<unsigned long>(GetCurrentProcessId());
        const auto stamp = static_cast<unsigned long long>(
            std::chrono::steady_clock::now().time_since_epoch().count());
        for (unsigned attempt = 0; attempt < 128u; ++attempt) {
            const auto candidate = base / (std::string(prefix) + "-" +
                                           std::to_string(pid) + "-" +
                                           std::to_string(stamp) + "-" +
                                           std::to_string(attempt));
            if (std::filesystem::create_directory(candidate, ec) && !ec) {
                path_ = candidate;
                return true;
            }
            ec.clear();
        }
        return false;
    }

    const std::filesystem::path& path() const noexcept
    {
        return path_;
    }

private:
    std::filesystem::path path_;
};

class ScopedLibrary {
public:
    ScopedLibrary() = default;
    explicit ScopedLibrary(HMODULE handle) noexcept : handle_(handle) {}

    ~ScopedLibrary()
    {
        (void)reset();
    }

    ScopedLibrary(const ScopedLibrary&) = delete;
    ScopedLibrary& operator=(const ScopedLibrary&) = delete;

    bool reset() noexcept
    {
        if (handle_ == nullptr)
            return true;
        HMODULE handle = handle_;
        handle_ = nullptr;
        return FreeLibrary(handle) != 0;
    }

    HMODULE get() const noexcept
    {
        return handle_;
    }

private:
    HMODULE handle_ = nullptr;
};

class ScopedCoreShutdown {
public:
    ScopedCoreShutdown() = default;

    ~ScopedCoreShutdown()
    {
        shutdown();
    }

    ScopedCoreShutdown(const ScopedCoreShutdown&) = delete;
    ScopedCoreShutdown& operator=(const ScopedCoreShutdown&) = delete;

    void arm(CoreShutdownFn fn) noexcept
    {
        fn_ = fn;
    }

    bool armed() const noexcept
    {
        return fn_ != nullptr;
    }

    void shutdown() noexcept
    {
        if (fn_ != nullptr) {
            CoreShutdownFn fn = fn_;
            fn_ = nullptr;
            fn();
        }
    }

private:
    CoreShutdownFn fn_ = nullptr;
};

bool copy_staged_file(const char8_t* source, const std::filesystem::path& destination)
{
    std::error_code ec;
    return std::filesystem::copy_file(std::filesystem::path(source),
                                      destination,
                                      std::filesystem::copy_options::overwrite_existing,
                                      ec) && !ec;
}

bool write_text_file(const std::filesystem::path& path, std::string_view content)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out)
        return false;
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    return out.good();
}

bool read_text_file(const std::filesystem::path& path, std::string& out_text)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    out_text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return !in.bad();
}

int test_process_scanner(const ScopedVirtualImage& image)
{
    const auto parsed = vise::core::parse_profile_json(synthetic_profile_json);
    if (parsed.error != vise::core::ProfileError::none) {
        std::fprintf(stderr, "synthetic profile parse error: %s\n", parsed.message.c_str());
        return fail("could not parse synthetic profile JSON");
    }

    if (parsed.profile.pe_image_size != synthetic_image_size ||
        parsed.profile.coff_timestamp != synthetic_timestamp) {
        return fail("parsed synthetic profile fields did not match expected values");
    }

    const auto match = vise::core::find_mapped_pe_for_profile(parsed.profile);
    if (!match.has_value())
        return fail("find_mapped_pe_for_profile did not find synthetic mapped PE image");

    if (match->base_address != image.address()) {
        std::fprintf(stderr,
                     "expected base 0x%016llX, got 0x%016llX\n",
                     static_cast<unsigned long long>(image.address()),
                     static_cast<unsigned long long>(match->base_address));
        return fail("find_mapped_pe_for_profile returned wrong base address");
    }

    if (match->identity.machine != synthetic_machine ||
        match->identity.image_size != synthetic_image_size ||
        match->identity.coff_timestamp != synthetic_timestamp) {
        return fail("find_mapped_pe_for_profile returned unexpected PE identity");
    }

    vise::core::Profile mismatched_timestamp = parsed.profile;
    mismatched_timestamp.coff_timestamp = synthetic_timestamp + 1u;
    if (vise::core::find_mapped_pe_for_profile(mismatched_timestamp).has_value())
        return fail("find_mapped_pe_for_profile matched despite mismatched timestamp");

    vise::core::Profile mismatched_size = parsed.profile;
    mismatched_size.pe_image_size = synthetic_image_size + 0x1000u;
    if (vise::core::find_mapped_pe_for_profile(mismatched_size).has_value())
        return fail("find_mapped_pe_for_profile matched despite mismatched image size");

    return 0;
}

int test_proxy_adapter_boot(const ScopedVirtualImage& image)
{
    // Declare temp_dir before proxy_lib so staged DLLs are unloaded and vise.log
    // is closed before Windows deletes the temporary directory on scope exit.
    ScopedTempDir temp_dir;
    if (!temp_dir.create("vise-adapter-boot"))
        return fail("could not create temporary staging directory");

    std::error_code ec;
    const auto profiles_dir = temp_dir.path() / "profiles";
    const auto plugins_dir = temp_dir.path() / "plugins";
    if (!std::filesystem::create_directory(profiles_dir, ec) || ec ||
        !std::filesystem::create_directory(plugins_dir, ec) || ec) {
        return fail("could not create profiles/plugins staging subdirectories");
    }

    const auto staged_adapter = temp_dir.path() / "xinput1_4.dll";
    const auto staged_core = temp_dir.path() / "vise_core.dll";
    const auto staged_config = temp_dir.path() / "vise.ini";
    const auto staged_profile = profiles_dir / "synthetic.json";
    const auto staged_hello = plugins_dir / "01-hello.asi";
    const auto staged_missing = plugins_dir / "02-missing.asi";
    const auto log_path = temp_dir.path() / "vise.log";

    if (!copy_staged_file(adapter_xinput_path, staged_adapter) ||
        !copy_staged_file(core_dll_path, staged_core) ||
        !copy_staged_file(hello_fixture, staged_hello) ||
        !copy_staged_file(missing_export_fixture, staged_missing)) {
        return fail("could not copy staged binaries into temporary directory");
    }

    if (!write_text_file(staged_config, staged_config_ini))
        return fail("could not write staged vise.ini");

    if (!write_text_file(staged_profile, synthetic_profile_json))
        return fail("could not write synthetic profile JSON");

#ifdef VISE_HAS_LUAU_FIXTURE
    const auto scripts_dir = temp_dir.path() / "scripts";
    if (!std::filesystem::create_directory(scripts_dir, ec) || ec)
        return fail("could not create scripts staging subdirectory");

    const auto staged_luau = plugins_dir / "vise-luau.asi";
    const auto staged_script = scripts_dir / "boot_tick.luau";
    if (!copy_staged_file(luau_fixture, staged_luau))
        return fail("could not copy staged vise-luau.asi into temporary directory");
    if (!write_text_file(staged_script, boot_tick_luau))
        return fail("could not write staged boot_tick.luau script");

    constexpr uint32_t expected_loaded_plugins = 2u;
    constexpr uint32_t expected_luau_watch_active = 1u;
    constexpr uint64_t required_ticks = 35u;
    constexpr auto min_active_duration = std::chrono::milliseconds(400);
#else
    constexpr uint32_t expected_loaded_plugins = 1u;
    constexpr uint32_t expected_luau_watch_active = 0u;
    constexpr uint64_t required_ticks = 5u;
    constexpr auto min_active_duration = std::chrono::milliseconds(0);
#endif

    ScopedLibrary proxy_lib(LoadLibraryExW(
        staged_adapter.c_str(),
        nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32));
    if (proxy_lib.get() == nullptr) {
        std::fprintf(stderr, "LoadLibraryExW failed with Win32 error %lu\n",
                     static_cast<unsigned long>(GetLastError()));
        return fail("could not load staged xinput1_4.dll");
    }

    DWORD xinput_result = 0;
    if (!verify_xinput_exports(proxy_lib.get(), xinput_result))
        return fail("staged xinput1_4.dll failed export or XInputGetState forwarding check");

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    HMODULE core_module = nullptr;
    CoreGetStatusFn get_status = nullptr;
    ScopedCoreShutdown core_shutdown;
    vise_core_status_info_t status{};
    bool has_first_tick = false;
    std::chrono::steady_clock::time_point first_tick_at{};
    bool ready = false;

    while (std::chrono::steady_clock::now() < deadline) {
        if (core_module == nullptr)
            core_module = GetModuleHandleW(L"vise_core.dll");

        if (core_module != nullptr && get_status == nullptr) {
            get_status = reinterpret_cast<CoreGetStatusFn>(
                reinterpret_cast<void*>(GetProcAddress(core_module, "vise_core_get_status")));
        }

        if (core_module != nullptr && !core_shutdown.armed()) {
            core_shutdown.arm(reinterpret_cast<CoreShutdownFn>(
                reinterpret_cast<void*>(GetProcAddress(core_module, "vise_core_shutdown"))));
        }

        if (get_status != nullptr) {
            status = vise_core_status_info_t{};
            status.size = static_cast<uint32_t>(sizeof(status));
            if (get_status(&status) == 1) {
                if (status.state == VISE_CORE_FAILED) {
                    return fail("vise_core.dll transitioned to VISE_CORE_FAILED");
                }
                if (status.size != static_cast<uint32_t>(sizeof(status))) {
                    return fail("vise_core_get_status returned unexpected full status size");
                }
                if (status.state == VISE_CORE_ACTIVE) {
                    if (!has_first_tick && status.tick_count >= 1u) {
                        has_first_tick = true;
                        first_tick_at = std::chrono::steady_clock::now();
                    }

                    const bool ticks_ready = (status.tick_count >= required_ticks);
                    const bool watch_ready = (status.luau_watch_active == expected_luau_watch_active);
                    const bool elapsed_ready =
                        has_first_tick &&
                        ((std::chrono::steady_clock::now() - first_tick_at) >= min_active_duration);
                    if (ticks_ready && watch_ready && elapsed_ready) {
                        ready = true;
                        break;
                    }
                }
            }
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }

    if (!ready) {
        std::fprintf(stderr,
                     "timed out waiting for active ticks (core_module=%p, state=%d, ticks=%llu, "
                     "required_ticks=%llu, luau_watch=%u, expected_watch=%u)\n",
                     static_cast<void*>(core_module),
                     static_cast<int>(status.state),
                     static_cast<unsigned long long>(status.tick_count),
                     static_cast<unsigned long long>(required_ticks),
                     static_cast<unsigned>(status.luau_watch_active),
                     static_cast<unsigned>(expected_luau_watch_active));
        return fail("vise_core.dll did not reach expected active tick and watch state within 5 seconds");
    }

    const auto expected_base = static_cast<uint64_t>(image.address());

    // Reject undersized status buffers.
    vise_core_status_info_t too_small{};
    too_small.size = VISE_CORE_STATUS_INFO_V1_SIZE - 4u;
    if (get_status(&too_small) != 0)
        return fail("vise_core_get_status accepted a buffer smaller than VISE_CORE_STATUS_INFO_V1_SIZE");

    // Verify backwards compatibility with the legacy 24-byte status struct size without overrunning
    // bytes beyond VISE_CORE_STATUS_INFO_V1_SIZE.
    constexpr uint64_t tick_sentinel = 0xA5A5A5A5A5A5A5A5ull;
    constexpr uint32_t watch_sentinel = 0x5A5A5A5Au;
    constexpr uint32_t reserved_sentinel = 0xCAFEBABEu;

    vise_core_status_info_t legacy_status{};
    legacy_status.size = VISE_CORE_STATUS_INFO_V1_SIZE;
    legacy_status.tick_count = tick_sentinel;
    legacy_status.luau_watch_active = watch_sentinel;
    legacy_status.reserved = reserved_sentinel;
    if (get_status(&legacy_status) != 1)
        return fail("vise_core_get_status failed for legacy 24-byte status size");

    if (legacy_status.size != VISE_CORE_STATUS_INFO_V1_SIZE ||
        legacy_status.state != VISE_CORE_ACTIVE ||
        legacy_status.loaded_plugins != expected_loaded_plugins ||
        legacy_status.failed_plugins != 0u ||
        legacy_status.matched_image_base != expected_base) {
        std::fprintf(
            stderr,
            "unexpected legacy status: size=%u state=%d loaded=%u (expected %u) failed=%u "
            "base=0x%016llX (expected 0x%016llX)\n",
            static_cast<unsigned>(legacy_status.size),
            static_cast<int>(legacy_status.state),
            static_cast<unsigned>(legacy_status.loaded_plugins),
            static_cast<unsigned>(expected_loaded_plugins),
            static_cast<unsigned>(legacy_status.failed_plugins),
            static_cast<unsigned long long>(legacy_status.matched_image_base),
            static_cast<unsigned long long>(expected_base));
        return fail("legacy 24-byte vise_core_get_status returned unexpected fields");
    }

    if (legacy_status.tick_count != tick_sentinel ||
        legacy_status.luau_watch_active != watch_sentinel ||
        legacy_status.reserved != reserved_sentinel) {
        return fail("legacy 24-byte vise_core_get_status overwrote bytes past V1 size");
    }

    if (status.size != static_cast<uint32_t>(sizeof(status)) ||
        status.loaded_plugins != expected_loaded_plugins ||
        status.failed_plugins != 0u ||
        status.matched_image_base != expected_base ||
        status.tick_count < required_ticks ||
        status.luau_watch_active != expected_luau_watch_active) {
        std::fprintf(
            stderr,
            "unexpected status: size=%u loaded=%u (expected %u) failed=%u base=0x%016llX "
            "(expected 0x%016llX) ticks=%llu (required >=%llu) watch=%u (expected %u)\n",
            static_cast<unsigned>(status.size),
            static_cast<unsigned>(status.loaded_plugins),
            static_cast<unsigned>(expected_loaded_plugins),
            static_cast<unsigned>(status.failed_plugins),
            static_cast<unsigned long long>(status.matched_image_base),
            static_cast<unsigned long long>(expected_base),
            static_cast<unsigned long long>(status.tick_count),
            static_cast<unsigned long long>(required_ticks),
            static_cast<unsigned>(status.luau_watch_active),
            static_cast<unsigned>(expected_luau_watch_active));
        return fail("vise_core.dll reported unexpected status counts, ticks, or matched image base");
    }

    using CountPlugins = uint32_t (VISE_CALL*)();
    using ReloadPlugin = int (VISE_CALL*)(const char*);
    const auto count_reloadable = reinterpret_cast<CountPlugins>(
        reinterpret_cast<void*>(GetProcAddress(core_module, "vise_core_get_reloadable_plugin_count")));
    const auto reload = reinterpret_cast<ReloadPlugin>(
        reinterpret_cast<void*>(GetProcAddress(core_module, "vise_core_reload_plugin")));
    if (!count_reloadable || !reload || count_reloadable() != 1u)
        return fail("core reload exports did not report the one eligible startup plugin");

    const auto watched = plugins_dir / "watched.asi";
    if (!copy_staged_file(c_fixture, watched))
        return fail("could not stage new watched plugin");
    const auto wait_for = [](auto predicate) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(4);
        while (std::chrono::steady_clock::now() < until) {
            if (predicate())
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }
        return false;
    };
    if (!wait_for([&] { return count_reloadable() == 2u; }))
        return fail("runtime watcher did not load the new plugin");
    if (reload("watched.asi") != 1 || !wait_for([&] {
        std::string log;
        return read_text_file(log_path, log) && contains(log, "C fixture shutdown");
    })) {
        return fail("runtime worker did not execute the queued reload");
    }

    // Shut down core outside the OS loader lock before FreeLibrary on the proxy DLL,
    // so the core worker thread can unload plugins and exit without loader-lock contention.
    if (!core_shutdown.armed())
        return fail("vise_core.dll did not export vise_core_shutdown");
    core_shutdown.shutdown();

    vise_core_status_info_t stopped_status{};
    stopped_status.size = static_cast<uint32_t>(sizeof(stopped_status));
    if (get_status(&stopped_status) != 1 ||
        stopped_status.state != VISE_CORE_STOPPED ||
        stopped_status.tick_count != 0u ||
        stopped_status.luau_watch_active != 0u) {
        std::fprintf(stderr,
                     "unexpected post-shutdown status: state=%d ticks=%llu watch=%u\n",
                     static_cast<int>(stopped_status.state),
                     static_cast<unsigned long long>(stopped_status.tick_count),
                     static_cast<unsigned>(stopped_status.luau_watch_active));
        return fail("vise_core.dll did not reset cleanly to VISE_CORE_STOPPED after shutdown");
    }

    if (!proxy_lib.reset()) {
        std::fprintf(stderr, "FreeLibrary failed with Win32 error %lu\n",
                     static_cast<unsigned long>(GetLastError()));
        return fail("could not cleanly unload staged xinput1_4.dll");
    }

    std::string log_contents;
    if (!read_text_file(log_path, log_contents))
        return fail("could not read vise.log after proxy unload");

    if (!contains(log_contents, synthetic_build) ||
        !contains(log_contents, "hello-asi loaded") ||
        !contains(log_contents, "hello-asi tick") ||
        !contains(log_contents, "loaded plain ASI '02-missing.asi'")) {
        std::fprintf(stderr, "vise.log contents:\n%s\n", log_contents.c_str());
        return fail("vise.log did not contain expected match, plugin load, tick, and diagnostic entries");
    }

    const std::size_t hello_tick_logs = count_occurrences(log_contents, "hello-asi tick");
    if (hello_tick_logs < 1u || hello_tick_logs > 3u || hello_tick_logs >= status.tick_count) {
        std::fprintf(stderr,
                     "unexpected hello-asi tick log count: %zu (total core ticks=%llu)\n",
                     hello_tick_logs,
                     static_cast<unsigned long long>(status.tick_count));
        return fail("hello.asi tick logging was not throttled as expected");
    }

#ifdef VISE_HAS_LUAU_FIXTURE
    if (!contains(log_contents, "boot luau tick 1")) {
        std::fprintf(stderr, "vise.log contents:\n%s\n", log_contents.c_str());
        return fail("vise.log did not contain expected Luau watch tick entry ('boot luau tick 1')");
    }
#endif

    std::printf(
        "VISE adapter boot tests passed (image=0x%016llX, xinput=%lu, loaded=%u, failed=%u, "
        "ticks=%llu, hello_tick_logs=%zu, luau_watch=%u)\n",
        static_cast<unsigned long long>(expected_base),
        static_cast<unsigned long>(xinput_result),
        static_cast<unsigned>(status.loaded_plugins),
        static_cast<unsigned>(status.failed_plugins),
        static_cast<unsigned long long>(status.tick_count),
        hello_tick_logs,
        static_cast<unsigned>(status.luau_watch_active));
    return 0;
}

int run_utility_skip_child()
{
    const std::wstring staged_adapter = get_env_wide(L"VISE_TEST_STAGED_ADAPTER");
    if (staged_adapter.empty())
        return fail("child test missing VISE_TEST_STAGED_ADAPTER environment variable");

    ScopedLibrary proxy_lib(LoadLibraryExW(
        staged_adapter.c_str(),
        nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32));
    if (proxy_lib.get() == nullptr) {
        std::fprintf(stderr, "child LoadLibraryExW failed with Win32 error %lu\n",
                     static_cast<unsigned long>(GetLastError()));
        return fail("child could not load staged xinput1_4.dll");
    }

    DWORD xinput_result = 0;
    if (!verify_xinput_exports(proxy_lib.get(), xinput_result))
        return fail("child staged xinput1_4.dll failed export or forwarding check");

    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    if (GetModuleHandleW(L"vise_core.dll") != nullptr)
        return fail("xinput1_4.dll unexpectedly bootstrapped vise_core.dll for utility subcommand");

    if (!proxy_lib.reset())
        return fail("child could not cleanly unload staged xinput1_4.dll");

    return 0;
}

int test_proxy_adapter_skips_utility_subcommands()
{
    const std::wstring self_exe = get_self_executable_path();
    if (self_exe.empty())
        return fail("could not resolve test executable path");

    ScopedTempDir temp_dir;
    if (!temp_dir.create("vise-adapter-skip"))
        return fail("could not create temporary staging directory for utility skip test");

    const auto staged_adapter = temp_dir.path() / "xinput1_4.dll";
    const auto staged_core = temp_dir.path() / "vise_core.dll";
    const auto staged_config = temp_dir.path() / "vise.ini";
    const auto log_path = temp_dir.path() / "vise.log";

    if (!copy_staged_file(adapter_xinput_path, staged_adapter) ||
        !copy_staged_file(core_dll_path, staged_core)) {
        return fail("could not copy staged binaries for utility skip test");
    }
    if (!write_text_file(staged_config, staged_config_ini))
        return fail("could not write staged vise.ini for utility skip test");

    ScopedEnvVar env_adapter(L"VISE_TEST_STAGED_ADAPTER", staged_adapter.c_str());
    if (!env_adapter.ok())
        return fail("could not set VISE_TEST_STAGED_ADAPTER environment variable");

    static constexpr const wchar_t* kUtilitySubcommands[] = {
        L"shaders",
        L"WARM",
        L"--help",
    };

    for (const wchar_t* subcmd : kUtilitySubcommands) {
        std::wstring cmd_line = L"\"";
        cmd_line.append(self_exe);
        cmd_line.append(L"\" ");
        cmd_line.append(subcmd);
        cmd_line.append(L" --utility-skip-child");
        cmd_line.push_back(L'\0');

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(
                self_exe.c_str(),
                cmd_line.data(),
                nullptr,
                nullptr,
                FALSE,
                0,
                nullptr,
                nullptr,
                &si,
                &pi)) {
            std::fprintf(stderr, "CreateProcessW failed with Win32 error %lu\n",
                         static_cast<unsigned long>(GetLastError()));
            return fail("could not launch utility-skip child process");
        }

        const DWORD wait_rc = WaitForSingleObject(pi.hProcess, 5000);
        DWORD exit_code = 1;
        if (wait_rc == WAIT_OBJECT_0) {
            GetExitCodeProcess(pi.hProcess, &exit_code);
        } else {
            TerminateProcess(pi.hProcess, 1);
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);

        if (wait_rc != WAIT_OBJECT_0 || exit_code != 0) {
            std::fprintf(stderr,
                         "utility-skip child failed (wait=%lu, exit=%lu)\n",
                         static_cast<unsigned long>(wait_rc),
                         static_cast<unsigned long>(exit_code));
            return fail("utility-skip child process reported failure");
        }
    }

    std::error_code ec;
    if (std::filesystem::exists(log_path, ec))
        return fail("vise.log was unexpectedly created during utility subcommand invocations");

    return 0;
}

template <typename Condition>
bool wait_until(Condition condition)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!condition()) {
        if (std::chrono::steady_clock::now() >= deadline)
            return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

// A host may unload the proxy while the core is still booting. The proxy has to
// stay mapped until its boot thread is done, then unload without stopping a core
// that is running.
int test_proxy_unload_during_boot()
{
    ScopedTempDir temp_dir;
    if (!temp_dir.create("vise-adapter-midboot"))
        return fail("could not create temporary staging directory for mid-boot unload");

    const auto staged_adapter = temp_dir.path() / "xinput1_4.dll";
    const auto staged_core = temp_dir.path() / "vise_core.dll";
    if (!copy_staged_file(adapter_xinput_path, staged_adapter) ||
        !copy_staged_file(slow_boot_core_fixture, staged_core)) {
        return fail("could not copy staged binaries for mid-boot unload");
    }

    const HMODULE proxy = LoadLibraryExW(
        staged_adapter.c_str(), nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (proxy == nullptr)
        return fail("could not load staged xinput1_4.dll for mid-boot unload");

    HMODULE core = nullptr;
    int(*is_booting)() = nullptr;
    void(*release_boot)() = nullptr;
    if (!wait_until([&] {
            core = GetModuleHandleW(staged_core.c_str());
            if (core == nullptr)
                return false;
            is_booting = reinterpret_cast<int(*)()>(
                reinterpret_cast<void*>(GetProcAddress(core, "slow_boot_is_booting")));
            release_boot = reinterpret_cast<void(*)()>(
                reinterpret_cast<void*>(GetProcAddress(core, "slow_boot_release")));
            return is_booting != nullptr && release_boot != nullptr && is_booting() != 0;
        })) {
        return fail("proxy never started booting the slow core");
    }

    if (!FreeLibrary(proxy))
        return fail("FreeLibrary failed during boot");
    if (GetModuleHandleW(staged_adapter.c_str()) == nullptr)
        return fail("proxy unloaded while its boot thread was still running");

    release_boot();
    if (!wait_until([&] { return GetModuleHandleW(staged_adapter.c_str()) == nullptr; }))
        return fail("proxy stayed loaded after its boot thread finished");
    if (GetModuleHandleW(staged_core.c_str()) == nullptr)
        return fail("proxy freed a core that was still running");

    FreeLibrary(core);
    return 0;
}

HANDLE g_game_thread_inside = nullptr;
HANDLE g_game_thread_resume = nullptr;

void fake_script_body(void*)
{
    SetEvent(g_game_thread_inside);
    WaitForSingleObject(g_game_thread_resume, 5000);
}

// Shutting down while a game thread is inside the hooked script interpreter:
// that thread still has to return through vise_core's detour afterwards.
int test_shutdown_with_game_thread_in_hook(const ScopedVirtualImage& image)
{
    // A stand-in interpreter at rva 0x1000 of the synthetic image:
    //   sub rsp, 28h / mov rax, fake_script_body / call rax / add rsp, 28h / ret
    constexpr uint32_t interp_rva = 0x1000u;
    uint8_t code[] = {0x48, 0x83, 0xEC, 0x28, 0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0,
                      0xFF, 0xD0, 0x48, 0x83, 0xC4, 0x28, 0xC3};
    constexpr std::size_t patch_len = 14u;
    const auto body = reinterpret_cast<uint64_t>(&fake_script_body);
    std::memcpy(code + 6, &body, sizeof(body));

    auto* interp = reinterpret_cast<uint8_t*>(image.address() + interp_rva);
    DWORD old_protect = 0;
    if (!VirtualProtect(interp, sizeof(code), PAGE_READWRITE, &old_protect))
        return fail("could not make the stand-in interpreter writable");
    std::memcpy(interp, code, sizeof(code));
    if (!VirtualProtect(interp, sizeof(code), PAGE_EXECUTE_READ, &old_protect))
        return fail("could not make the stand-in interpreter executable");

    std::string prologue;
    for (std::size_t i = 0; i < patch_len; ++i) {
        char hex[4]{};
        std::snprintf(hex, sizeof(hex), "%02X ", static_cast<unsigned>(code[i]));
        prologue += hex;
    }
    prologue.pop_back();

    std::string profile(synthetic_profile_json);
    profile.insert(profile.rfind('}'),
                   ",\"hooks\":{\"script_tick\":{\"rva\":4096,\"prologue\":\"" + prologue +
                       "\",\"patch_len\":14}}\n");

    ScopedTempDir temp_dir;
    if (!temp_dir.create("vise-core-hooked"))
        return fail("could not create temporary staging directory for the hooked core");
    std::error_code ec;
    const auto staged_core = temp_dir.path() / "vise_core.dll";
    if (!std::filesystem::create_directory(temp_dir.path() / "profiles", ec) ||
        !copy_staged_file(core_dll_path, staged_core) ||
        !write_text_file(temp_dir.path() / "vise.ini", staged_config_ini) ||
        !write_text_file(temp_dir.path() / "profiles" / "synthetic.json", profile)) {
        return fail("could not stage the hooked core");
    }

    const HMODULE core = LoadLibraryExW(
        staged_core.c_str(), nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (core == nullptr)
        return fail("could not load the staged core");
    const auto bootstrap = reinterpret_cast<int(VISE_CALL*)(const wchar_t*)>(
        reinterpret_cast<void*>(GetProcAddress(core, "vise_core_bootstrap")));
    const auto shutdown = reinterpret_cast<CoreShutdownFn>(
        reinterpret_cast<void*>(GetProcAddress(core, "vise_core_shutdown")));
    if (bootstrap == nullptr || shutdown == nullptr || bootstrap(temp_dir.path().c_str()) != 1)
        return fail("could not bootstrap the staged core");

    // The core logs this once install() has returned. The patched bytes show up
    // earlier, while the rest of the jump may still be unwritten.
    std::string log_contents;
    if (!wait_until([&] {
            return read_text_file(temp_dir.path() / "vise.log", log_contents) &&
                   contains(log_contents, "script-thread inline hook installed");
        }))
        return fail("the core never hooked the stand-in interpreter");

    g_game_thread_inside = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_game_thread_resume = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const auto call_interp = reinterpret_cast<void (*)(void*)>(reinterpret_cast<void*>(interp));
    std::thread game_thread([call_interp] { call_interp(nullptr); });
    const bool inside = WaitForSingleObject(g_game_thread_inside, 5000) == WAIT_OBJECT_0;

    shutdown();
    FreeLibrary(core);
    if (GetModuleHandleW(staged_core.c_str()) == nullptr) {
        // Letting the thread go now would return into unmapped memory.
        fail("vise_core unloaded while a game thread was still inside its hook");
        std::fflush(stderr);
        std::_Exit(1);
    }

    SetEvent(g_game_thread_resume);
    game_thread.join();
    CloseHandle(g_game_thread_inside);
    CloseHandle(g_game_thread_resume);

    if (!inside)
        return fail("the game thread never reached the stand-in interpreter");
    if (std::memcmp(interp, code, sizeof(code)) != 0)
        return fail("shutdown did not restore the hooked bytes");
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc == 3 && std::string_view(argv[2]) == "--utility-skip-child")
        return run_utility_skip_child();

    ScopedVirtualImage synthetic_image;
    if (!synthetic_image.create_synthetic_pe32plus()) {
        std::fprintf(stderr, "VirtualAlloc/VirtualProtect failed with Win32 error %lu\n",
                     static_cast<unsigned long>(GetLastError()));
        return fail("could not allocate synthetic PE32+ image");
    }

    if (const int status = test_process_scanner(synthetic_image); status != 0)
        return status;

    if (const int status = test_proxy_adapter_boot(synthetic_image); status != 0)
        return status;

    if (const int status = test_proxy_adapter_skips_utility_subcommands(); status != 0)
        return status;

    if (const int status = test_proxy_unload_during_boot(); status != 0)
        return status;

    if (const int status = test_shutdown_with_game_thread_in_hook(synthetic_image); status != 0)
        return status;

    return 0;
}
