#include <vise/offline_core.hpp>
#include <vise.hpp>
#include <vise_luau.h>

#include <vise/offline_plugin.hpp>

#include <array>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

namespace {

namespace fs = std::filesystem;

fs::path executable_path()
{
    std::array<wchar_t, 32768> path{};
    const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length >= path.size())
        throw std::runtime_error("Could not locate the demo executable");
    return fs::path(path.data(), path.data() + length);
}

class ScriptWorkspace {
public:
    ScriptWorkspace()
    {
        const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
        directory_ = fs::temp_directory_path() / ("VISE offline demo " + std::to_string(nonce));
        script_ = directory_ / "demo.luau";
        if (!fs::create_directory(directory_))
            throw std::runtime_error("Could not create a fresh demo script directory");
    }

    ~ScriptWorkspace()
    {
        std::error_code ignored;
        fs::remove(script_, ignored);
        fs::remove(directory_, ignored);
    }

    const fs::path& directory() const noexcept { return directory_; }
    const fs::path& script() const noexcept { return script_; }

private:
    fs::path directory_;
    fs::path script_;
};

void print_log(void*, vise_log_level_t level, vise_str_view_t message) noexcept
{
    const char* label = level >= VISE_LOG_ERROR ? "[error] " :
                        level == VISE_LOG_WARN ? "[warning] " : "[Luau] ";
    std::fputs(label, stdout);
    if (message.data)
        std::fwrite(message.data, 1, message.len, stdout);
    std::fputc('\n', stdout);
}

bool advance(vise::offline::Core& core)
{
    // The directory watcher needs two observations 250 ms apart.
    for (int tick = 0; tick < 2; ++tick) {
        if (core.dispatch(0.25) != VISE_OK)
            return false;
    }
    return true;
}

int run(const fs::path& directory, const fs::path& script = {})
{
    const auto bin = executable_path().parent_path();
    const auto examples = bin.parent_path() / "examples" / "demo";
    const bool walkthrough = !script.empty();

    OfflineModule module(bin / "vise-luau.asi");
    if (!module.loaded())
        throw std::runtime_error(vise::offline::make_load_error(module).message);

    const auto init = module.symbol<vise_plugin_entry_fn>("vise_plugin_init");
    if (!init)
        throw std::runtime_error(
            vise::offline::make_missing_export_error(module, "vise_plugin_init").message);

    const auto stop = module.symbol<vise_plugin_shutdown_fn>("vise_plugin_shutdown");
    if (!stop)
        throw std::runtime_error(
            vise::offline::make_missing_export_error(module, "vise_plugin_shutdown").message);

    const auto watch = module.symbol<vise_luau_watch_directory_fn>("vise_luau_watch_directory");
    if (!watch)
        throw std::runtime_error(
            vise::offline::make_missing_export_error(module, "vise_luau_watch_directory").message);

    vise::offline::Core core(print_log);
    vise::offline::Core::Plugin session(core);
    if (session.start(init, stop) != VISE_OK) {
        const auto diagnostic = vise::offline::make_start_error(module, session.start_diagnostic());
        throw std::runtime_error(diagnostic.message);
    }

    const auto utf8 = directory.u8string();
    const std::string watched_path(utf8.begin(), utf8.end());
    if (const auto status = watch(vise::view(watched_path)); status != VISE_OK)
        throw std::runtime_error(std::string("Could not watch the demo script: ") + vise_status_name(status));

    if (walkthrough) {
        const auto script_utf8 = script.u8string();
        std::cout << "VISE offline Luau demo\n"
                     "Commands: edit, break, reset, quit. Press Enter to tick.\n"
                     "You can also edit this temporary script and then press Enter:\n"
                  << std::string(script_utf8.begin(), script_utf8.end()) << '\n';
    } else {
        std::cout << "VISE offline Luau watch\nWatching: " << watched_path << '\n'
                  << "Save edits in that folder. Press Enter to advance 500 ms of host time, or type quit.\n";
    }
    if (!advance(core))
        throw std::runtime_error("Could not run the initial host ticks");

    std::string command;
    while (std::cout << (walkthrough ? "demo> " : "watch> ") && std::getline(std::cin, command)) {
        if (command == "quit")
            break;
        if (!walkthrough && !command.empty()) {
            std::cout << "Press Enter to advance host time, or type quit.\n";
            continue;
        }
        if (command == "edit") {
            std::cout << "Applying the working edit.\n";
            fs::copy_file(examples / "edited.luau", script, fs::copy_options::overwrite_existing);
        } else if (command == "break") {
            std::cout << "Applying a syntax error. Watch the previous script keep ticking.\n";
            std::ofstream output(script, std::ios::binary | std::ios::trunc);
            output.exceptions(std::ios::failbit | std::ios::badbit);
            output << "vise.on_tick(function(\n";
            output.close();
        } else if (command == "reset") {
            std::cout << "Restoring the original script.\n";
            fs::copy_file(examples / "original.luau", script, fs::copy_options::overwrite_existing);
        } else if (!command.empty()) {
            std::cout << "Use edit, break, reset, quit, or press Enter.\n";
            continue;
        }

        if (!advance(core))
            throw std::runtime_error("Could not advance host ticks");
    }

    session.stop();
    std::cout << (walkthrough ? "Demo stopped.\n" : "Watch stopped.\n");
    return 0;
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    try {
        if (argc == 1) {
            const auto examples = executable_path().parent_path().parent_path() / "examples" / "demo";
            ScriptWorkspace workspace;
            fs::copy_file(examples / "original.luau", workspace.script());
            return run(workspace.directory(), workspace.script());
        }
        if (argc == 3 && std::wstring_view(argv[1]) == L"--watch")
            return run(fs::absolute(argv[2]));
        std::cerr << "Usage: vise-offline-demo.exe [--watch <script directory>]\n";
        return 1;
    } catch (const std::exception& error) {
        std::cerr << "VISE demo: " << error.what() << '\n';
        return 1;
    }
}
