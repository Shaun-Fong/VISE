#include <vise/offline_plugin_manager.hpp>

#include "fixtures.hpp"
#include "reload_fixtures.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <string_view>

#ifndef _WIN32
#  include <unistd.h>
#endif

namespace {

using namespace std::chrono_literals;
using namespace vise::offline;
namespace fs = std::filesystem;

#ifdef _WIN32
constexpr auto extension = u8".asi";
constexpr const char* bridges[] = {"vise-menu.asi", "vise-luau.asi", "vise-vfs.asi", "vise-mnk.asi"};
#else
constexpr auto extension = u8".so";
constexpr const char* bridges[] = {"libvise-menu.so", "libvise-luau.so", "libvise-vfs.so", "libvise-mnk.so"};
#endif

#define CHECK(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); return false; \
} } while (false)

class TempDir {
public:
    TempDir()
    {
#ifdef _WIN32
        const auto pid = GetCurrentProcessId();
#else
        const auto pid = getpid();
#endif
        const auto stamp = PluginManager::Clock::now().time_since_epoch().count();
        path_ = fs::temp_directory_path() /
                ("vise-reload-" + std::to_string(pid) + "-" + std::to_string(stamp));
        fs::create_directory(path_);
    }

    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(path_, ec);
    }

    fs::path plugin(std::string_view stem) const
    {
        auto file = path_ / stem;
        file += extension;
        return file;
    }

    const fs::path& path() const { return path_; }
    fs::path hot() const { return path_ / ".vise-hot"; }

private:
    fs::path path_;
};

struct Logs {
    static void capture(void* context, vise_log_level_t level, vise_str_view_t msg) noexcept
    {
        auto& logs = *static_cast<Logs*>(context);
        try {
            logs.messages.emplace_back(msg.data, msg.len);
            if (level == VISE_LOG_WARN)
                ++logs.warnings;
        } catch (...) {
            std::terminate();
        }
    }

    std::size_t count(std::string_view message) const
    {
        return static_cast<std::size_t>(std::count(messages.begin(), messages.end(), message));
    }

    std::vector<std::string> messages;
    unsigned warnings = 0;
};

bool copy(const char8_t* fixture, const fs::path& target)
{
    return fs::copy_file(fixture, target, fs::copy_options::overwrite_existing);
}

bool resident(const fs::path& path)
{
#ifdef _WIN32
    return GetModuleHandleW(path.c_str()) != nullptr;
#else
    void* handle = dlopen(path.c_str(), RTLD_NOW | RTLD_NOLOAD);
    if (!handle)
        return false;
    dlclose(handle);
    return true;
#endif
}

std::vector<fs::path> shadows(const TempDir& temp)
{
    std::vector<fs::path> paths;
    for (const auto& entry : fs::directory_iterator(temp.hot()))
        paths.push_back(entry.path());
    return paths;
}

bool break_binary_machine(const fs::path& path)
{
    std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
#ifdef _WIN32
    int32_t pe_offset = 0;
    file.seekg(0x3c);
    file.read(reinterpret_cast<char*>(&pe_offset), sizeof(pe_offset));
    file.seekp(static_cast<std::streamoff>(pe_offset) + 4);
#else
    file.seekp(18); // ELF e_machine
#endif
    file.put(0).put(0);
    return file.good();
}

bool test_swap()
{
    const TempDir temp;
    const auto source = temp.plugin("rebuild");
    fs::create_directory(temp.hot());
    auto stale = temp.hot() / "stale.17.2147483647";
    stale += extension;
    CHECK(copy(reload_old, stale));
    CHECK(copy(reload_old, source));

    Logs logs;
    Core core(&Logs::capture, &logs, true);
    std::mutex dispatch_mutex;
    PluginManager manager(core, {.shadow_copy = true, .extension = extension,
                                 .dispatch_mutex = &dispatch_mutex});
    CHECK(manager.load_directory(temp.path()).loaded == 1u);
    CHECK(!fs::exists(stale));
    const auto initial_shadows = shadows(temp);
    CHECK(initial_shadows.size() == 1u);
    const auto& old_shadow = initial_shadows.front();
    CHECK(!resident(source) && resident(old_shadow));
    const auto dispatch = [&] {
        const std::lock_guard lock(dispatch_mutex);
        return core.dispatch(0.1) == VISE_OK && core.dispatch_ui() == VISE_OK;
    };

    CHECK(copy(reload_new, source));
    {
        std::ofstream output(source, std::ios::binary | std::ios::trunc);
        CHECK(static_cast<bool>(output << "incomplete binary"));
    }
    CHECK(manager.reload_plugin(source).error == PluginLoadError::module_load_failed);
    CHECK(copy(missing_export_fixture, source));
    CHECK(manager.reload_plugin("rebuild").missing_export == "vise_plugin_init");
    CHECK(copy(reload_new, source));
    CHECK(break_binary_machine(source));
    const auto rejected_module = manager.reload_plugin(source);
    CHECK(rejected_module.error == PluginLoadError::module_load_failed);
    CHECK(logs.warnings == 3u && shadows(temp) == initial_shadows);
    CHECK(dispatch());
    CHECK(logs.count("reload tick old") == 1u && logs.count("reload ui old") == 1u);
    CHECK(logs.count("reload stop old") == 0u && resident(old_shadow));

    CHECK(copy(reload_new, source));
    CHECK(manager.reload_plugin(source).status == VISE_OK);
    const auto stopped = std::find(logs.messages.begin(), logs.messages.end(), "reload stop old");
    const auto started = std::find(logs.messages.begin(), logs.messages.end(), "reload init new");
    CHECK(stopped < started && started != logs.messages.end());
    CHECK(core.ui_count() == 1u);
    CHECK(dispatch());
    CHECK(logs.count("reload tick old") == 1u && logs.count("reload ui old") == 1u);
    CHECK(logs.count("reload tick new") == 1u && logs.count("reload ui new") == 1u);
    CHECK(resident(old_shadow) && shadows(temp).size() == 2u);

    CHECK(copy(rejected_fixture, source));
    CHECK(manager.reload_plugin(source).error == PluginLoadError::init_failed);
    CHECK(manager.loaded_count() == 0u && core.ui_count() == 0u);
    CHECK(dispatch() && logs.count("rejected fixture tick") == 0u);
    CHECK(logs.count("reload stop new") == 1u);
    CHECK(copy(reload_new, source));
    CHECK(manager.reload_plugin(source).status == VISE_OK);
    CHECK(dispatch());
    CHECK(logs.count("reload tick new") == 2u && logs.count("reload ui new") == 2u);

    manager.unload_all();
    CHECK(!resident(old_shadow) && shadows(temp).empty());
    CHECK(dispatch() && logs.count("reload tick new") == 2u && core.ui_count() == 0u);
    return true;
}

bool test_settle()
{
    const TempDir temp;
    const auto source = temp.plugin("watched");
    const auto plain = temp.plugin("plain");
    CHECK(copy(reload_old, source));
    CHECK(copy(missing_export_fixture, plain));
    for (const auto* bridge : bridges)
        CHECK(copy(reload_old, temp.path() / bridge));
    fs::create_directory(temp.path() / ".hidden");
    CHECK(copy(reload_new, temp.path() / ".hidden" / source.filename()));

    Logs logs;
    Core core(&Logs::capture, &logs, true);
    PluginManager manager(core, {.watch = true, .extension = extension});
    const auto report = manager.load_directory(temp.path());
    CHECK(report.loaded == 5u && report.plain.size() == 1u && report.failures.empty());
    CHECK(manager.counts().reloadable == 1u && shadows(temp).size() == 1u);
    CHECK(resident(plain));
    for (const auto* bridge : bridges) {
        CHECK(resident(temp.path() / bridge));
        CHECK(manager.reload_plugin(bridge).status == VISE_ERR_NOT_SUPPORTED);
    }
    CHECK(manager.reload_plugin("plain").status == VISE_ERR_NOT_SUPPORTED);

    {
        std::ofstream output(source, std::ios::binary | std::ios::trunc);
        CHECK(static_cast<bool>(output << "linking"));
    }
    const auto now = PluginManager::Clock::now();
    manager.poll(now);
    manager.poll(now + 200ms);
    CHECK(logs.warnings == 0u && logs.count("reload stop old") == 0u);
    CHECK(copy(reload_new, source));
    const auto drop = temp.plugin("dropped");
    CHECK(copy(reload_new, drop));
    const auto dropped_plain = temp.plugin("dropped-plain");
    CHECK(copy(missing_export_fixture, dropped_plain));
    manager.poll(now + 290ms);
    manager.poll(now + 580ms);
    CHECK(logs.count("reload init new") == 0u && logs.count("reload stop old") == 0u);
    manager.poll(now + 610ms);
    manager.poll(now + 1s);
    CHECK(logs.count("reload init new") == 2u && logs.count("reload stop old") == 1u);
    CHECK(logs.warnings == 0u && manager.loaded_count() == 6u && shadows(temp).size() == 3u);
    CHECK(!resident(dropped_plain) && manager.plain_names() == report.plain);

    manager.reload_all_eligible();
    CHECK(logs.count("reload init new") == 4u && logs.count("reload stop old") == 1u);
    CHECK(logs.count("reload stop new") == 2u && manager.loaded_count() == 6u);
    return true;
}

bool test_recovery()
{
    const TempDir temp;
    const auto source = temp.plugin("quarantined");
    CHECK(copy(reload_fault, source));

    Logs logs;
    Core core(&Logs::capture, &logs, true);
    PluginManager manager(core, {.shadow_copy = true, .extension = extension});
    CHECK(manager.load_directory(temp.path()).loaded == 1u);
    const auto fault_shadow = shadows(temp).front();
    using FixtureHost = const vise_host_api_v1* (VISE_CALL*)();
    const auto query_host = manager.find_loaded_symbol<FixtureHost>("vise_reload_fixture_host");
    CHECK(query_host != nullptr);
    const auto* old_host = query_host();
    CHECK(old_host != nullptr);

    CHECK(core.dispatch(0.1) == VISE_OK);
    CHECK(core.dispatch(0.1) == VISE_OK && core.dispatch_ui() == VISE_OK);
    CHECK(logs.count("reload tick fault") == 1u && logs.count("reload ui fault") == 0u);
    CHECK(core.ui_count() == 0u);
    CHECK(manager.counts().failed == 1u && manager.counts().reloadable == 1u);

    CHECK(copy(reload_new, source));
    manager.poll(PluginManager::Clock::now() + 1s);
    CHECK(manager.loaded_count() == 0u);
    CHECK(manager.reload_plugin(source.filename()).status == VISE_OK);
    CHECK(manager.loaded_count() == 1u && resident(fault_shadow));
    CHECK(core.dispatch(0.1) == VISE_OK && core.dispatch_ui() == VISE_OK);
    CHECK(logs.count("reload tick new") == 1u && logs.count("reload ui new") == 1u);
    CHECK(logs.count("reload stop fault") == 0u);

    manager.unload_all();
    CHECK(resident(fault_shadow));
    CHECK(shadows(temp) == std::vector{fault_shadow});
    int32_t supported = 1;
    CHECK(old_host->query_capability(old_host->ctx, {"overlay", 7}, &supported) == VISE_OK && !supported);
    return true;
}

} // namespace

int run_plugin_reload_test(std::string_view scenario)
{
    if (scenario == "swap")
        return test_swap() ? 0 : 1;
    if (scenario == "settle")
        return test_settle() ? 0 : 1;
    if (scenario == "recovery")
        return test_recovery() ? 0 : 1;
    return 1;
}
