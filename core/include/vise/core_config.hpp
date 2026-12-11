#pragma once

#include <vise.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace vise::core {

struct CoreConfig {
    uint32_t tick_hz = 60;
    uint32_t poll_interval_ms = 25;
    vise_log_level_t min_log_level = VISE_LOG_INFO;
    bool enable_luau_watch = true;
    bool enable_plugin_watch = false;
    bool enable_overlay = false;
    // For debugging plugins: stop the game's own 30 s hang check (see
    // vise/game_watchdog.hpp), so a breakpoint does not end the game.
    bool stop_game_watchdog = false;
    std::string profiles_dir = "profiles";
    std::string plugins_dir = "plugins";
    std::string scripts_dir = "scripts";
};

struct CoreConfigResult {
    bool ok = true;
    bool file_found = false;
    CoreConfig config{};
    std::string error;
};

CoreConfigResult parse_core_config(std::string_view ini_text);
CoreConfigResult load_core_config_file(const std::filesystem::path& path);

} // namespace vise::core
