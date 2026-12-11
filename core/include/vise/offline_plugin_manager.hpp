#pragma once

#include <vise/offline_plugin.hpp>

#include <chrono>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace vise::offline {

// The host worker owns the manager. If the host dispatches on other threads,
// pass the mutex held around all Core tick and UI dispatch. Reload calls belong
// on the worker, outside plugin callbacks.
class PluginManager {
public:
    using Clock = std::chrono::steady_clock;

    struct Options {
        bool shadow_copy = false;
        bool watch = false;
        std::u8string_view extension = u8".asi";
        std::mutex* dispatch_mutex = nullptr;
    };

    struct DirectoryLoadReport {
        std::size_t loaded = 0;
        std::vector<PluginLoadDiagnostic> failures;
        std::vector<std::string> plain;
    };

    explicit PluginManager(Core& core);
    PluginManager(Core& core, Options options);
    ~PluginManager();

    PluginManager(const PluginManager&) = delete;
    PluginManager& operator=(const PluginManager&) = delete;

    PluginLoadDiagnostic load_plugin(const std::filesystem::path& path);
    DirectoryLoadReport load_directory(const std::filesystem::path& directory);
    PluginLoadDiagnostic reload_plugin(const std::filesystem::path& name_or_path);
    void reload_all_eligible();
    void poll(Clock::time_point now = Clock::now());
    void unload_all() noexcept;

    struct Counts {
        std::size_t loaded = 0;
        std::size_t failed = 0;
        std::size_t reloadable = 0;
    };
    Counts counts() const;
    std::size_t loaded_count() const;
    std::vector<std::string> plain_names() const;
    std::vector<std::string> loaded_names() const;

    template <typename Function>
    Function find_loaded_symbol(const char* name, std::string_view plugin_name = {}) const
    {
        const auto lock = lock_dispatch();
        for (const auto& plugin : plugins_) {
            if (plugin.plain || !plugin.generation ||
                (!plugin_name.empty() && !matches_filename(plugin.path, plugin_name))) {
                continue;
            }
            const auto& generation = *plugin.generation;
            if (!generation.session.info())
                continue;
            if (auto sym = generation.module->own_symbol<Function>(name))
                return sym;
        }
        return nullptr;
    }

private:
    struct Generation {
        Generation(Core& core, std::unique_ptr<OfflineModule> lib) noexcept
            : session(core), module(std::move(lib)) {}

        // Keep the host API alive through native module destruction.
        Core::Plugin session;
        std::unique_ptr<OfflineModule> module;
        Generation* pinned_next = nullptr;
    };

    struct LoadedPlugin {
        std::filesystem::path path;
        std::string display_name;
        bool protected_bridge = false;
        bool plain = false;
        std::unique_ptr<Generation> generation;
    };

    struct FileStamp {
        uintmax_t size = 0;
        std::filesystem::file_time_type mtime{};
        bool operator==(const FileStamp&) const = default;
    };

    struct Observation {
        FileStamp stamp;
        Clock::time_point stable_since{};
        bool attempted = false;
    };

    static std::optional<FileStamp> file_stamp(const std::filesystem::path& path);
    static bool matches_filename(const std::filesystem::path& path, std::string_view utf8);
    static void release_generation(std::unique_ptr<Generation> generation) noexcept;
    std::unique_lock<std::mutex> lock_dispatch() const;
    std::vector<std::filesystem::path> scan(const std::filesystem::path& directory) const;
    LoadedPlugin* find_path(const std::filesystem::path& path);
    PluginLoadDiagnostic load(LoadedPlugin& plugin, bool reload, bool allow_plain,
                              const std::optional<FileStamp>& stamp);
    PluginLoadDiagnostic reload(LoadedPlugin& plugin, const std::optional<FileStamp>& stamp,
                                bool automatic);
    LoadedPlugin& add_plugin(const std::filesystem::path& path);
    std::filesystem::path shadow_directory(const std::filesystem::path& path);

    Core& core_;
    const bool shadow_copy_;
    const bool watch_;
    const std::u8string extension_;
    std::mutex* const dispatch_mutex_;
    std::filesystem::path watch_directory_;
    std::vector<std::filesystem::path> cleaned_directories_;
    std::vector<LoadedPlugin> plugins_;
    std::vector<std::unique_ptr<Generation>> retired_modules_;
    std::map<std::filesystem::path, Observation> observations_;
};

using DirectoryLoadReport = PluginManager::DirectoryLoadReport;

} // namespace vise::offline
