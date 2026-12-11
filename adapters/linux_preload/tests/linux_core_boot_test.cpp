#include <vise/core_runtime.h>

#include <dlfcn.h>
#include <unistd.h>

#include <chrono>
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

namespace {

int g_failures = 0;

void expect(bool condition, const char* expr, int line)
{
    if (!condition) {
        std::fprintf(stderr, "[FAIL] line %d: %s\n", line, expr);
        ++g_failures;
    }
}

#define EXPECT(expr) expect(static_cast<bool>(expr), #expr, __LINE__)

template <typename FnPtr>
FnPtr resolve_symbol(void* handle, const char* name)
{
    dlerror();
    void* raw = dlsym(handle, name);
    FnPtr fn = nullptr;
    if (raw != nullptr)
        std::memcpy(&fn, &raw, sizeof(fn));
    return fn;
}

struct TempDirGuard {
    std::filesystem::path path;
    ~TempDirGuard()
    {
        if (!path.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    }
};

bool write_text_file(const std::filesystem::path& path, std::string_view content)
{
    std::ofstream out(path, std::ios::out | std::ios::binary | std::ios::trunc);
    if (!out.is_open())
        return false;
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    return out.good();
}

bool read_text_file(const std::filesystem::path& path, std::string& out_content)
{
    std::ifstream in(path, std::ios::in | std::ios::binary);
    if (!in.is_open())
        return false;
    out_content.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return !in.bad();
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 2 || argv[1] == nullptr || argv[1][0] == '\0') {
        std::fprintf(stderr, "usage: %s <path-to-libvise_core.so>\n", argv[0]);
        return 2;
    }

    // Prevent the library constructor from auto-bootstrapping on dlopen.
    EXPECT(setenv("VISE_LINUX_DISABLE", "1", 1) == 0);

    void* handle = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        std::fprintf(stderr, "[FAIL] dlopen(%s) failed: %s\n", argv[1], dlerror());
        return 1;
    }

    using BootstrapUtf8Fn = int (VISE_CALL*)(const char*);
    using GetStatusFn = int (VISE_CALL*)(vise_core_status_info_t*);
    using ShutdownFn = void (VISE_CALL*)(void);

    const auto bootstrap_utf8 = resolve_symbol<BootstrapUtf8Fn>(handle, "vise_core_bootstrap_utf8");
    const auto get_status = resolve_symbol<GetStatusFn>(handle, "vise_core_get_status");
    const auto shutdown = resolve_symbol<ShutdownFn>(handle, "vise_core_shutdown");
    EXPECT(bootstrap_utf8 != nullptr);
    EXPECT(get_status != nullptr);
    EXPECT(shutdown != nullptr);

    if (!bootstrap_utf8 || !get_status || !shutdown) {
        dlclose(handle);
        return 1;
    }

    // Before explicit bootstrap, constructor skip leaves runtime stopped.
    {
        vise_core_status_info_t pre{};
        pre.size = static_cast<uint32_t>(sizeof(pre));
        EXPECT(get_status(&pre) == 1);
        EXPECT(pre.size == sizeof(vise_core_status_info_t));
        EXPECT(pre.state == VISE_CORE_STOPPED);
    }

    const auto stamp = static_cast<unsigned long long>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    TempDirGuard root_guard{
        std::filesystem::temp_directory_path() /
        ("vise_linux_core_boot_" + std::to_string(static_cast<long long>(getpid())) + "_" +
         std::to_string(stamp))
    };

    std::error_code ec;
    EXPECT(std::filesystem::create_directories(root_guard.path / "profiles", ec) && !ec);

    EXPECT(write_text_file(
        root_guard.path / "vise.ini",
        "[vise]\n"
        "tick_hz = 30\n"
        "poll_interval_ms = 25\n"
        "log_level = info\n"
        "profiles_dir = profiles\n"
        "plugins_dir = plugins\n"
        "scripts_dir = scripts\n"));

    EXPECT(write_text_file(
        root_guard.path / "profiles" / "schema.json",
        "{\"$schema\":\"https://json-schema.org/draft/2020-12/schema\"}\n"));

    EXPECT(write_text_file(
        root_guard.path / "profiles" / "custom_schema_doc.json",
        "{\"$schema\":\"https://json-schema.org/draft/2020-12/schema\",\"type\":\"object\"}\n"));

    EXPECT(write_text_file(
        root_guard.path / "profiles" / "test.json",
        "{\n"
        "  \"schema\": \"vise.profile.v1\",\n"
        "  \"build\": \"0.0.0.1-test\",\n"
        "  \"executable\": \"vise_synthetic_nonexistent.exe\",\n"
        "  \"sha256\": \"0000000000000000000000000000000000000000000000000000000000000000\",\n"
        "  \"pe_image_size\": 65536,\n"
        "  \"coff_timestamp\": \"0x00000001\",\n"
        "  \"validation\": { \"identity\": \"unverified\", \"integration\": \"not_verified\" },\n"
        "  \"host\": { \"adapter\": null, \"approved_runner_builds\": [] },\n"
        "  \"capabilities\": []\n"
        "}\n"));

    const std::string root_utf8 = root_guard.path.string();
    EXPECT(bootstrap_utf8(root_utf8.c_str()) == 1);

    // Reject undersized status struct.
    {
        vise_core_status_info_t small{};
        small.size = VISE_CORE_STATUS_INFO_V1_SIZE - 1u;
        EXPECT(get_status(&small) == 0);
    }

    // Verify V1 (24-byte) size-tagged status snapshot preserves tail sentinel bytes.
    static_assert(VISE_CORE_STATUS_INFO_V1_SIZE == 24u);
    static_assert(sizeof(vise_core_status_info_t) == 40u);
    {
        vise_core_status_info_t v1{};
        v1.size = VISE_CORE_STATUS_INFO_V1_SIZE;
        v1.tick_count = 0xDEADBEEFCAFEBABEull;
        v1.luau_watch_active = 0x12345678u;
        v1.reserved = 0x9ABCDEF0u;
        EXPECT(get_status(&v1) == 1);
        EXPECT(v1.size == VISE_CORE_STATUS_INFO_V1_SIZE);
        EXPECT(v1.state == VISE_CORE_WAITING_FOR_IMAGE);
        EXPECT(v1.loaded_plugins == 0u);
        EXPECT(v1.failed_plugins == 0u);
        EXPECT(v1.matched_image_base == 0u);
        EXPECT(v1.tick_count == 0xDEADBEEFCAFEBABEull);
        EXPECT(v1.luau_watch_active == 0x12345678u);
        EXPECT(v1.reserved == 0x9ABCDEF0u);
    }

    // Verify V2 (40-byte) full status snapshot.
    {
        vise_core_status_info_t v2{};
        v2.size = static_cast<uint32_t>(sizeof(v2));
        EXPECT(get_status(&v2) == 1);
        EXPECT(v2.size == 40u);
        EXPECT(v2.state == VISE_CORE_WAITING_FOR_IMAGE);
        EXPECT(v2.loaded_plugins == 0u);
        EXPECT(v2.failed_plugins == 0u);
        EXPECT(v2.matched_image_base == 0u);
        EXPECT(v2.tick_count == 0u);
        EXPECT(v2.luau_watch_active == 0u);
        EXPECT(v2.reserved == 0u);
    }

    // Verify vise.log was created, loaded test.json, and skipped JSON Schema files without warnings.
    const std::filesystem::path log_path = root_guard.path / "vise.log";
    EXPECT(std::filesystem::is_regular_file(log_path, ec) && !ec);
    EXPECT(std::filesystem::file_size(log_path, ec) > 0u && !ec);
    {
        std::string log_text;
        EXPECT(read_text_file(log_path, log_text));
        EXPECT(log_text.find("loaded profile build='0.0.0.1-test'") != std::string::npos);
        EXPECT(log_text.find("failed to load profile 'schema.json'") == std::string::npos);
        EXPECT(log_text.find("failed to load profile 'custom_schema_doc.json'") == std::string::npos);
    }

    // Verify re-bootstrap resets g_skip_tls_check when env var is unset.
    shutdown();
    setenv("VISE_LINUX_SKIP_TLS_CHECK", "1", 1);
    EXPECT(bootstrap_utf8(root_utf8.c_str()) == 1);
    shutdown();
    unsetenv("VISE_LINUX_SKIP_TLS_CHECK");
    EXPECT(bootstrap_utf8(root_utf8.c_str()) == 1);

    // Shutdown and verify idempotent double-shutdown both leave state STOPPED.
    shutdown();
    {
        vise_core_status_info_t post1{};
        post1.size = static_cast<uint32_t>(sizeof(post1));
        EXPECT(get_status(&post1) == 1);
        EXPECT(post1.state == VISE_CORE_STOPPED);
    }

    shutdown();
    {
        vise_core_status_info_t post2{};
        post2.size = static_cast<uint32_t>(sizeof(post2));
        EXPECT(get_status(&post2) == 1);
        EXPECT(post2.state == VISE_CORE_STOPPED);
    }

    EXPECT(dlclose(handle) == 0);
    return g_failures == 0 ? 0 : 1;
}
