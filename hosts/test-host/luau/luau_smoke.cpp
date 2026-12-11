#include <vise/offline_core.hpp>
#include <vise.hpp>
#include <vise_luau.h>

#include <vise/offline_plugin.hpp>
#include "luau_fixture.hpp"
#include "tick_source.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <limits>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using vise::offline::Core;

struct Logs {
    std::array<char, 128> last_info{};
    std::size_t info_size = 0;
    unsigned info_count = 0;
    unsigned reload_failures = 0;
    unsigned tick_failures = 0;
    unsigned ui_failures = 0;
    unsigned execution_limits = 0;
    unsigned memory_limits = 0;

    std::string_view last() const noexcept
    {
        return {last_info.data(), info_size};
    }

    static void write(void* ctx, vise_log_level_t level, vise_str_view_t message) noexcept
    {
        auto& logs = *static_cast<Logs*>(ctx);
        const auto text = vise::view(message);
        if (level == VISE_LOG_INFO) {
            logs.info_size = std::min(text.size(), logs.last_info.size());
            std::copy_n(text.data(), logs.info_size, logs.last_info.data());
            ++logs.info_count;
        } else if (text.starts_with("Luau reload rejected")) {
            ++logs.reload_failures;
        } else if (text.starts_with("Luau tick failed")) {
            ++logs.tick_failures;
        } else if (text.starts_with("Luau UI failed")) {
            ++logs.ui_failures;
        } else if (text.find("execution budget exceeded") != std::string_view::npos) {
            ++logs.execution_limits;
        } else if (text.find("memory budget exceeded") != std::string_view::npos) {
            ++logs.memory_limits;
        }
        std::fwrite(text.data(), 1, text.size(), stdout);
        std::fputc('\n', stdout);
    }
};

struct Host {
    Logs logs;
    OfflineModule module{luau_fixture};
    Core core{Logs::write, &logs};
    Core::Plugin plugin{core};
    vise_plugin_entry_fn init = module.symbol<vise_plugin_entry_fn>("vise_plugin_init");
    vise_plugin_shutdown_fn shutdown =
        module.symbol<vise_plugin_shutdown_fn>("vise_plugin_shutdown");
    vise_luau_queue_source_fn queue_source =
        module.symbol<vise_luau_queue_source_fn>("vise_luau_queue_source");

    vise_luau_watch_directory_fn watch_directory =
        module.symbol<vise_luau_watch_directory_fn>("vise_luau_watch_directory");
    vise_luau_set_ui_bridge_fn set_ui_bridge =
        module.symbol<vise_luau_set_ui_bridge_fn>("vise_luau_set_ui_bridge");
    vise_luau_dispatch_ui_fn dispatch_ui =
        module.symbol<vise_luau_dispatch_ui_fn>("vise_luau_dispatch_ui");

    bool start()
    {
        if (!module.loaded()) {
            const auto diagnostic = vise::offline::make_load_error(module);
            std::fprintf(stderr, "%s\n", diagnostic.message.c_str());
            return false;
        }
        if (!init) {
            const auto diagnostic =
                vise::offline::make_missing_export_error(module, "vise_plugin_init");
            std::fprintf(stderr, "%s\n", diagnostic.message.c_str());
            return false;
        }
        if (!shutdown) {
            const auto diagnostic =
                vise::offline::make_missing_export_error(module, "vise_plugin_shutdown");
            std::fprintf(stderr, "%s\n", diagnostic.message.c_str());
            return false;
        }
        if (!queue_source) {
            const auto diagnostic =
                vise::offline::make_missing_export_error(module, "vise_luau_queue_source");
            std::fprintf(stderr, "%s\n", diagnostic.message.c_str());
            return false;
        }
        if (plugin.start(init, shutdown) != VISE_OK) {
            const auto diagnostic =
                vise::offline::make_start_error(module, plugin.start_diagnostic());
            std::fprintf(stderr, "%s\n", diagnostic.message.c_str());
            return false;
        }
        return true;
    }

    vise_status_t queue(std::string_view source)
    {
        return queue_source(vise::view(source));
    }
};

#define CHECK(condition) do { \
    if (!(condition)) { \
        std::fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #condition); \
        return false; \
    } \
} while (false)

bool reload()
{
    Host host;
    CHECK(host.start());
    auto& logs = host.logs;
    CHECK(host.queue(sample_source) == VISE_OK);
    CHECK(logs.info_count == 0);
    CHECK(host.core.dispatch(0.25) == VISE_OK && logs.last() == "offline Luau tick 1 at 0.25");

    CHECK(host.queue("vise.on_tick(function(") == VISE_OK);
    CHECK(logs.reload_failures == 0 && logs.info_count == 1);
    CHECK(host.core.dispatch(0.5) == VISE_OK && logs.last() == "offline Luau tick 2 at 0.5");
    CHECK(logs.reload_failures == 1 && logs.info_count == 2);

    CHECK(host.queue(R"(
        vise.log("discard this init log")
        vise.on_tick(function() vise.log("abandoned callback") end)
        local missing
        missing()
    )") == VISE_OK);
    CHECK(host.core.dispatch(0.5) == VISE_OK && logs.last() == "offline Luau tick 3 at 0.5");
    CHECK(logs.reload_failures == 2 && logs.info_count == 3);

    CHECK(host.queue(R"(
        if os or io or loadfile or dofile or require or debug then
            local unexpected_library
            unexpected_library()
        end
        vise.log("replacement initialized")
        vise.on_tick(function()
            vise.log("replacement callback")
            local missing
            missing()
        end)
    )") == VISE_OK);
    CHECK(host.core.dispatch(0.5) == VISE_OK && logs.last() == "replacement callback");
    CHECK(logs.tick_failures == 1 && logs.info_count == 5);
    CHECK(host.core.dispatch(0.5) == VISE_OK && logs.tick_failures == 1 && logs.info_count == 5);

    CHECK(host.queue(sample_source) == VISE_OK);
    CHECK(host.core.dispatch(0.5) == VISE_OK && logs.last() == "offline Luau tick 1 at 0.5");
    CHECK(logs.info_count == 6);
    return true;
}

bool scheduling()
{
    Host host;
    CHECK(host.start());
    auto& logs = host.logs;
    CHECK(host.queue(R"(
        vise.on_tick(function()
            vise.log("start")
            WAIT(250)
            vise.log("resumed")
            vise.wait(0)
            vise.log("next tick")
        end)
        vise.on_tick(function() vise.log("second handler") end)
    )") == VISE_OK);
    CHECK(host.core.dispatch(0.125) == VISE_OK);
    CHECK(logs.info_count == 2 && logs.last() == "second handler");
    CHECK(host.core.dispatch(0.125) == VISE_OK && logs.info_count == 3);
    CHECK(host.core.dispatch(0.125) == VISE_OK && logs.info_count == 5);
    CHECK(host.core.dispatch(0) == VISE_OK && logs.info_count == 7);
    CHECK(host.core.dispatch(0) == VISE_OK && logs.info_count == 9);
    CHECK(logs.tick_failures == 0);

    CHECK(host.queue("vise.log('queued edit before stop')") == VISE_OK);
    host.plugin.stop();
    CHECK(host.queue(sample_source) == VISE_ERR_UNAVAILABLE);
    CHECK(host.core.dispatch(0.5) == VISE_OK && logs.info_count == 9);
    CHECK(host.start());
    CHECK(host.core.dispatch(0.5) == VISE_OK && logs.info_count == 9);

    CHECK(host.queue(R"(
        vise.on_tick(function()
            WAIT(60000)
            vise.log("old timer ran")
        end)
    )") == VISE_OK);
    CHECK(host.core.dispatch(0) == VISE_OK);
    CHECK(host.queue(sample_source) == VISE_OK);
    CHECK(host.core.dispatch(61) == VISE_OK);
    CHECK(logs.info_count == 10 && logs.last() == "offline Luau tick 1 at 61");
    return true;
}

bool wait_errors()
{
    Host host;
    CHECK(host.start());
    CHECK(host.queue(R"(
        vise.on_tick(function()
            vise.log("waiting on finite host time")
            WAIT(100)
            vise.log("resumed after finite host time")
        end)
        vise.on_tick(function() WAIT(-1) end)
        vise.on_tick(function() WAIT(60001) end)
        vise.on_tick(function() WAIT(0 / 0) end)
    )") == VISE_OK);

    CHECK(host.core.dispatch(0) == VISE_OK);
    CHECK(host.logs.tick_failures == 3 && host.logs.info_count == 1);
    CHECK(host.logs.last() == "waiting on finite host time");

    CHECK(host.queue("WAIT(0)") == VISE_OK);
    CHECK(host.core.dispatch(0) == VISE_OK);
    CHECK(host.logs.reload_failures == 1 && host.logs.info_count == 1);
    CHECK(host.core.dispatch(std::numeric_limits<double>::quiet_NaN()) == VISE_OK);
    CHECK(host.core.dispatch(-1) == VISE_OK);
    CHECK(host.core.dispatch(0.0625) == VISE_OK && host.logs.info_count == 1);
    CHECK(host.core.dispatch(0.0625) == VISE_OK);
    CHECK(host.logs.tick_failures == 3 && host.logs.info_count == 2);
    CHECK(host.logs.last() == "resumed after finite host time");
    return true;
}

bool limits()
{
    Host host;
    CHECK(host.start());
    auto& logs = host.logs;
    CHECK(host.queue_source({"x", VISE_LUAU_MAX_SOURCE_BYTES + 1}) == VISE_ERR_INVALID_ARG);
    CHECK(host.queue(sample_source) == VISE_OK);
    CHECK(host.core.dispatch(0.5) == VISE_OK && logs.info_count == 1);

    CHECK(host.queue("while true do end") == VISE_OK);
    CHECK(host.core.dispatch(0.5) == VISE_OK);
    CHECK(logs.execution_limits == 1 && logs.last() == "offline Luau tick 2 at 0.5");

    CHECK(host.queue(R"(
        local text = "abcdefgh"
        while true do text ..= text end
    )") == VISE_OK);
    CHECK(host.core.dispatch(0.5) == VISE_OK);
    CHECK(logs.memory_limits == 1 && logs.last() == "offline Luau tick 3 at 0.5");

    CHECK(host.queue("for i = 1, 9 do vise.on_tick(function() end) end") == VISE_OK);
    CHECK(host.core.dispatch(0.5) == VISE_OK);
    CHECK(logs.reload_failures == 3 && logs.last() == "offline Luau tick 4 at 0.5");

    CHECK(host.queue(R"(
        vise.on_tick(function() while true do end end)
        vise.on_tick(function() vise.log("peer handler") end)
    )") == VISE_OK);
    CHECK(host.core.dispatch(0.5) == VISE_OK);
    CHECK(logs.execution_limits == 2 && logs.tick_failures == 1 && logs.last() == "peer handler");
    CHECK(host.core.dispatch(0.5) == VISE_OK);
    CHECK(logs.execution_limits == 2 && logs.tick_failures == 1 && logs.info_count == 6);
    return true;
}

bool memory_quota()
{
    Host host;
    CHECK(host.start());
    auto& logs = host.logs;

    // A small live heap spread over every Luau size class, in both its GC page
    // set (strings) and its plain page set (table arrays). Luau keeps at least
    // one page per class in use, so this holds over 1 MiB of pages.
    CHECK(host.queue(R"(
        local keep = {}
        for n = 1, 1000, 8 do keep[#keep + 1] = string.rep("x", n) end
        for n = 1, 64 do keep[#keep + 1] = table.create(n, n) end
        assert(gcinfo() < 512, "live heap should stay small")
        vise.on_tick(function() vise.log("mixed heap " .. #keep) end)
    )") == VISE_OK);
    CHECK(host.core.dispatch(0.5) == VISE_OK);
    CHECK(logs.memory_limits == 0 && logs.reload_failures == 0);
    CHECK(logs.last() == "mixed heap 189");

    // Small objects allocated without end still hit the quota, before the
    // execution budget, and the previous script keeps running.
    CHECK(host.queue(R"(
        local keep, i = {}, 0
        while true do
            i += 1
            keep[i] = {{i, i, i, i, i, i, i, i}, {x = i, y = i, z = i, w = i}, {i, i, i}}
        end
    )") == VISE_OK);
    CHECK(host.core.dispatch(0.5) == VISE_OK);
    CHECK(logs.memory_limits == 1 && logs.execution_limits == 0 && logs.reload_failures == 1);
    CHECK(logs.last() == "mixed heap 189" && logs.info_count == 2);
    return true;
}

class FixtureDirectory {
public:
    FixtureDirectory()
    {
        const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
        const auto root = std::filesystem::path(luau_watch_base) /
                          ("watch-" + std::to_string(nonce));
        if (std::filesystem::create_directory(root))
            path = root;
    }

    ~FixtureDirectory()
    {
        if (path.empty())
            return;
        std::error_code error;
        for (const char* name : {"a.luau", "z.luau", "ignored.txt"})
            std::filesystem::remove(path / name, error);
        std::filesystem::remove(path, error);
    }

    bool write(const char* name, std::string_view source) const
    {
        std::ofstream stream(path / name, std::ios::binary | std::ios::trunc);
        stream.write(source.data(), static_cast<std::streamsize>(source.size()));
        stream.close();
        return !!stream;
    }

    std::filesystem::path path;
};

bool watch()
{
    FixtureDirectory directory;
    CHECK(!directory.path.empty());
    CHECK(directory.write("a.luau", R"(
        local ticks = 0
        vise.on_tick(function()
            ticks += 1
            vise.log("peer " .. ticks)
        end)
    )"));
    CHECK(directory.write("z.luau", sample_source));
    CHECK(directory.write("ignored.txt", "vise.log('wrong extension')"));

    Host host;
    CHECK(host.start() && host.watch_directory);
    CHECK(host.watch_directory(vise::view("relative")) == VISE_ERR_INVALID_ARG);
    const auto utf8_path = directory.path.u8string();
    const std::string path(utf8_path.begin(), utf8_path.end());
    CHECK(host.watch_directory(vise::view(path)) == VISE_OK);
    CHECK(host.watch_directory(vise::view(path)) == VISE_ERR_ALREADY_REGISTERED);
    CHECK(host.queue(sample_source) == VISE_ERR_UNAVAILABLE);
    CHECK(host.core.dispatch(0) == VISE_OK && host.logs.info_count == 0);
    CHECK(host.core.dispatch(0.125) == VISE_OK && host.logs.info_count == 0);
    CHECK(host.core.dispatch(0.125) == VISE_OK && host.logs.info_count == 2);
    CHECK(host.logs.last() == "offline Luau tick 1 at 0.125");

    CHECK(directory.write("z.luau", "vise.log('transient candidate')"));
    CHECK(host.core.dispatch(0.25) == VISE_OK && host.logs.info_count == 4);
    CHECK(directory.write("z.luau", "vise.on_tick(function("));
    CHECK(host.core.dispatch(0.25) == VISE_OK && host.logs.info_count == 6);
    CHECK(host.logs.reload_failures == 0);
    CHECK(host.core.dispatch(0.25) == VISE_OK && host.logs.info_count == 8);
    CHECK(host.logs.reload_failures == 1 && host.logs.last() == "offline Luau tick 4 at 0.25");
    CHECK(host.core.dispatch(0.25) == VISE_OK && host.logs.info_count == 10);
    CHECK(host.logs.reload_failures == 1);

    CHECK(directory.write("z.luau", R"(
        vise.on_tick(function()
            vise.log("replacement")
            WAIT(1000)
            vise.log("removed timer resumed")
        end)
    )"));
    CHECK(host.core.dispatch(0.25) == VISE_OK && host.logs.info_count == 12);
    CHECK(host.core.dispatch(0.25) == VISE_OK && host.logs.info_count == 14);
    CHECK(host.logs.last() == "replacement");

    CHECK(std::filesystem::remove(directory.path / "z.luau"));
    CHECK(host.core.dispatch(0.25) == VISE_OK && host.logs.info_count == 15);
    CHECK(host.core.dispatch(1) == VISE_OK && host.logs.info_count == 16);
    CHECK(host.logs.last() == "peer 9");
    CHECK(directory.write("a.luau", std::string(VISE_LUAU_MAX_SOURCE_BYTES + 1, 'x')));
    CHECK(host.core.dispatch(0.25) == VISE_OK && host.logs.last() == "peer 10");
    host.plugin.stop();
    CHECK(host.core.dispatch(1) == VISE_OK && host.logs.info_count == 17);
    return true;
}

bool watch_undo()
{
    FixtureDirectory directory;
    CHECK(!directory.path.empty());
    constexpr std::string_view original = R"(
        vise.on_tick(function()
            vise.log("timer started")
            WAIT(1000)
            vise.log("timer resumed")
        end)
    )";
    constexpr std::string_view broken = "vise.on_tick(function(";
    CHECK(directory.write("z.luau", original));

    Host host;
    CHECK(host.start() && host.watch_directory);
    const auto utf8_path = directory.path.u8string();
    const std::string path(utf8_path.begin(), utf8_path.end());
    CHECK(host.watch_directory(vise::view(path)) == VISE_OK);
    CHECK(host.core.dispatch(0) == VISE_OK);
    CHECK(host.core.dispatch(0.25) == VISE_OK && host.logs.last() == "timer started");

    CHECK(directory.write("z.luau", broken));
    CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(host.logs.reload_failures == 1 && host.logs.info_count == 1);

    CHECK(directory.write("z.luau", original));
    CHECK(host.core.dispatch(0.25) == VISE_OK && host.logs.info_count == 1);
    CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(host.logs.info_count == 2 && host.logs.last() == "timer resumed");

    CHECK(directory.write("z.luau", broken));
    CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(host.logs.reload_failures == 2);
    return true;
}

struct RejectedHost {
    bool script_tick = false;
    unsigned register_calls = 0;

    static vise_status_t VISE_CALL query(void* ctx, vise_str_view_t name, int32_t* present)
    {
        auto& probe = *static_cast<RejectedHost*>(ctx);
        *present = probe.script_tick && vise::view(name) == "script_tick";
        return VISE_OK;
    }

    static vise_status_t VISE_CALL register_tick(void* ctx, vise_tick_fn, void*, vise_handle_t*)
    {
        ++static_cast<RejectedHost*>(ctx)->register_calls;
        return VISE_ERR_OUT_OF_MEMORY;
    }

    static vise_status_t VISE_CALL unregister_tick(void*, vise_handle_t)
    {
        return VISE_ERR_NOT_FOUND;
    }
};

bool lifecycle()
{
    Host host;
    CHECK(host.init && host.shutdown && host.queue_source && host.watch_directory);
    CHECK(host.queue(sample_source) == VISE_ERR_UNAVAILABLE);
    CHECK(host.watch_directory({}) == VISE_ERR_UNAVAILABLE);

    RejectedHost probe;
    vise_host_api_v1 capabilities{};
    capabilities.size = sizeof(capabilities.size);
    capabilities.abi_major = VISE_ABI_MAJOR;
    capabilities.abi_minor = VISE_ABI_MINOR;
    capabilities.ctx = &probe;
    capabilities.query_capability = RejectedHost::query;
    capabilities.register_tick = RejectedHost::register_tick;
    capabilities.unregister_tick = RejectedHost::unregister_tick;
    vise_plugin_info_v1 info{};

    CHECK(host.init(&capabilities, &info) == VISE_ERR_ABI_MISMATCH);
    capabilities.size = sizeof(capabilities);
    CHECK(host.init(&capabilities, &info) == VISE_ERR_NOT_SUPPORTED);
    probe.script_tick = true;
    capabilities.unregister_tick = nullptr;
    CHECK(host.init(&capabilities, &info) == VISE_ERR_NOT_SUPPORTED);
    CHECK(probe.register_calls == 0);
    capabilities.unregister_tick = RejectedHost::unregister_tick;
    CHECK(host.init(&capabilities, &info) == VISE_ERR_OUT_OF_MEMORY);
    CHECK(probe.register_calls == 1);
    CHECK(host.queue(sample_source) == VISE_ERR_UNAVAILABLE);

    CHECK(host.start());
    Core::Plugin competing(host.core);
    CHECK(competing.start(host.init, host.shutdown) == VISE_ERR_ALREADY_REGISTERED);
    competing.stop();
    host.shutdown(&capabilities);

    CHECK(host.queue(R"(
        vise.on_tick(function()
            vise.log("waiting")
            WAIT(500)
            vise.log("resumed after rejected edit")
        end)
    )") == VISE_OK);
    CHECK(host.queue_source({nullptr, 1}) == VISE_ERR_INVALID_ARG);
    CHECK(host.watch_directory(vise::view("unused")) == VISE_ERR_UNAVAILABLE);
    CHECK(host.core.dispatch(0) == VISE_OK && host.logs.last() == "waiting");

    CHECK(host.queue("local missing; missing()") == VISE_OK);
    CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(host.logs.reload_failures == 1 && host.logs.info_count == 1);
    CHECK(host.core.dispatch(0.25) == VISE_OK);
    CHECK(host.logs.info_count == 2 && host.logs.last() == "resumed after rejected edit");

    host.plugin.stop();
    CHECK(host.queue(sample_source) == VISE_ERR_UNAVAILABLE);
    CHECK(host.start());
    CHECK(host.core.dispatch(1) == VISE_OK && host.logs.info_count == 2);
    return true;
}

struct MockNativeState {
    static constexpr uint64_t ped_lo = 0x1122334455667788ULL;
    static constexpr uint64_t ped_hi = 0x99AABBCCDDEEFF01ULL;

    bool set_coords_called = false;
    float set_x = 0.0f;
    float set_y = 0.0f;
    float set_z = 0.0f;
    bool set_b0 = false;
    bool set_b1 = false;
    bool set_b2 = false;
    float set_heading = 0.0f;

    bool set_clock_called = false;
    int32_t clock_hours = -1;
    int32_t clock_minutes = -1;
    int32_t clock_seconds = -1;
    bool clock_paused = false;

    bool scalars_called = false;
    bool interface_called = false;
};

vise_status_t mock_player_ped_id(void*, vise::core::NativeCallContext& ctx) noexcept
{
    ctx.set_return_u64(MockNativeState::ped_lo, 0u);
    ctx.set_return_u64(MockNativeState::ped_hi, 1u);
    return VISE_OK;
}

vise_status_t mock_get_entity_coords(void*, vise::core::NativeCallContext& ctx) noexcept
{
    if (ctx.arg_count != 3u)
        return VISE_ERR_INVALID_ARG;
    if (ctx.arg_u64(0u) != MockNativeState::ped_lo || ctx.arg_u64(1u) != MockNativeState::ped_hi)
        return VISE_ERR_INVALID_ARG;
    if (ctx.arg_u64(2u) != 1u)
        return VISE_ERR_INVALID_ARG;
    const uint32_t bx = std::bit_cast<uint32_t>(123.5f);
    const uint32_t by = std::bit_cast<uint32_t>(-45.25f);
    const uint32_t bz = std::bit_cast<uint32_t>(18.75f);
    ctx.set_return_u64(static_cast<uint64_t>(bx) | (static_cast<uint64_t>(by) << 32u), 0u);
    ctx.set_return_u64(static_cast<uint64_t>(bz), 1u);
    return VISE_OK;
}

vise_status_t mock_set_entity_coords(void* user, vise::core::NativeCallContext& ctx) noexcept
{
    auto& state = *static_cast<MockNativeState*>(user);
    if (ctx.arg_count != 8u)
        return VISE_ERR_INVALID_ARG;
    if (ctx.arg_u64(0u) != MockNativeState::ped_lo || ctx.arg_u64(1u) != MockNativeState::ped_hi)
        return VISE_ERR_INVALID_ARG;
    const uint64_t lo = ctx.arg_u64(2u);
    const uint64_t hi = ctx.arg_u64(3u);
    state.set_x = std::bit_cast<float>(static_cast<uint32_t>(lo & 0xFFFFFFFFu));
    state.set_y = std::bit_cast<float>(static_cast<uint32_t>(lo >> 32u));
    state.set_z = std::bit_cast<float>(static_cast<uint32_t>(hi & 0xFFFFFFFFu));
    state.set_b0 = ctx.arg_u64(4u) != 0u;
    state.set_b1 = ctx.arg_u64(5u) != 0u;
    state.set_b2 = ctx.arg_u64(6u) != 0u;
    state.set_heading = ctx.arg_f32(7u);
    state.set_coords_called = true;
    return VISE_OK;
}

vise_status_t mock_get_clock_hours(void*, vise::core::NativeCallContext& ctx) noexcept
{
    ctx.set_return_i32(14, 0u);
    return VISE_OK;
}

vise_status_t mock_get_clock_minutes(void*, vise::core::NativeCallContext& ctx) noexcept
{
    ctx.set_return_i32(35, 0u);
    return VISE_OK;
}

vise_status_t mock_set_clock_time(void* user, vise::core::NativeCallContext& ctx) noexcept
{
    auto& state = *static_cast<MockNativeState*>(user);
    if (ctx.arg_count != 4u)
        return VISE_ERR_INVALID_ARG;
    state.clock_hours = ctx.arg_i32(0u);
    state.clock_minutes = ctx.arg_i32(1u);
    state.clock_seconds = ctx.arg_i32(2u);
    state.clock_paused = ctx.arg_u64(3u) != 0u;
    state.set_clock_called = true;
    return VISE_OK;
}

vise_status_t mock_roundtrip_scalars(void* user, vise::core::NativeCallContext& ctx) noexcept
{
    auto& state = *static_cast<MockNativeState*>(user);
    if (ctx.arg_count != 6u)
        return VISE_ERR_INVALID_ARG;
    if (ctx.arg_i32(0u) != -42)
        return VISE_ERR_INVALID_ARG;
    if (static_cast<uint32_t>(ctx.arg_u64(1u)) != 0xDEADBEEFu)
        return VISE_ERR_INVALID_ARG;
    if (ctx.arg_u64(2u) != 1u)
        return VISE_ERR_INVALID_ARG;
    if (ctx.arg_f32(3u) != 3.5f)
        return VISE_ERR_INVALID_ARG;
    if (ctx.arg_i64(4u) != -900000000000LL)
        return VISE_ERR_INVALID_ARG;
    if (ctx.arg_u64(5u) != 0xFEDCBA9876543210ULL)
        return VISE_ERR_INVALID_ARG;

    state.scalars_called = true;
    ctx.set_return_i32(-99, 0u);
    ctx.set_return_u64(0xCAFEBABEu, 1u);
    ctx.set_return_u64(0u, 2u);
    ctx.set_return_u64(0x123456789ABCDEF0ULL, 3u);
    return VISE_OK;
}

vise_status_t mock_interface_method(void* user, vise::core::NativeCallContext& ctx) noexcept
{
    auto& state = *static_cast<MockNativeState*>(user);
    if (ctx.arg_count != 2u)
        return VISE_ERR_INVALID_ARG;
    const int32_t count = ctx.arg_i32(0u);
    const float scale = ctx.arg_f32(1u);
    state.interface_called = true;
    ctx.set_return_f32(static_cast<float>(count) * scale, 0u);
    ctx.set_return_u64(count > 0 ? 1u : 0u, 1u);
    return VISE_OK;
}

bool read_file_text(const std::filesystem::path& path, std::string& out)
{
    std::ifstream stream(path, std::ios::binary);
    if (!stream)
        return false;
    out.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
    return !out.empty();
}

bool natives()
{
    std::string trainer_source;
    CHECK(read_file_text(std::filesystem::path(luau_trainer_script), trainer_source));

    const uint32_t expected_adder = vise::core::joaat("adder");
    const uint32_t expected_ped_id = vise::core::joaat("PLAYER_PED_ID");

    // Part A: without a NativeRegistry attached.
    {
        Host host;
        CHECK(host.start());

        const std::string offline_script =
            "assert(vise.joaat('') == 0)\n"
            "assert(vise.joaat('adder') == " + std::to_string(expected_adder) + ")\n"
            "assert(vise.joaat('ADDER') == vise.joaat('adder'))\n"
            "assert(vise.joaat('PLAYER_PED_ID') == " + std::to_string(expected_ped_id) + ")\n"
            "assert(vise.native.available() == false)\n"
            "assert(vise.native.resolve('PLAYER::PLAYER_PED_ID') == nil)\n"
            "assert(vise.native.handle_valid(string.rep('\\0', 16)) == false)\n"
            "assert(vise.native.handle_valid(string.rep('\\0', 15) .. '\\1') == true)\n"
            "assert(vise.native.handle_valid('') == false)\n"
            "assert(vise.native.handle_valid(string.rep('a', 15)) == false)\n"
            "assert(vise.native.handle_valid(string.rep('a', 17)) == false)\n"
            "assert(vise.native.handle_valid(nil) == false)\n"
            "assert(vise.native.handle_valid(42) == false)\n"
            "assert(type(vise.input.is_key_down(0x74)) == 'boolean')\n"
            "assert(vise.input.is_key_down(-1) == false)\n"
            "assert(vise.input.is_key_down(256) == false)\n"
            "assert(vise.input.is_key_down(0 / 0) == false)\n"
            "local ok_bad_vk = pcall(vise.input.is_key_down, 'F5')\n"
            "assert(not ok_bad_vk)\n"
            "local ok_ro1 = pcall(function() vise.native.call = nil end)\n"
            "local ok_ro2 = pcall(function() vise.input.is_key_down = nil end)\n"
            "local ok_ro3 = pcall(function() vise.joaat = nil end)\n"
            "assert(not ok_ro1 and not ok_ro2 and not ok_ro3)\n"
            "vise.on_tick(function()\n"
            "    local ok1, err1 = pcall(vise.native.call, '0xD80958FC74E988A6', '->h')\n"
            "    assert(not ok1 and string.find(tostring(err1), 'unavailable', 1, true) ~= nil)\n"
            "    local ok2, err2 = pcall(vise.native.interface_call, 42, 3, '->')\n"
            "    assert(not ok2 and string.find(tostring(err2), 'unavailable', 1, true) ~= nil)\n"
            "    vise.log('offline natives ok')\n"
            "end)\n";

        CHECK(host.queue(offline_script) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.last() == "offline natives ok");

        // Showcase trainer stays idle gracefully when natives are unavailable.
        const unsigned prior_info = host.logs.info_count;
        CHECK(host.queue(trainer_source) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.info_count == prior_info + 1u);
        CHECK(host.logs.last() == "vise_trainer: natives capability unavailable; trainer idle");
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.info_count == prior_info + 1u);
    }

    // Part B: with a populated NativeRegistry attached.
    {
        MockNativeState state{};
        vise::core::NativeRegistry registry;
        CHECK(registry.register_native(0xD80958FC74E988A6ULL, mock_player_ped_id, &state,
                                       "PLAYER::PLAYER_PED_ID") == VISE_OK);
        CHECK(registry.register_native(0x3FEF770D40960D5AULL, mock_get_entity_coords, &state,
                                       "ENTITY::GET_ENTITY_COORDS") == VISE_OK);
        CHECK(registry.register_native(0x06843DA7060A026BULL, mock_set_entity_coords, &state,
                                       "ENTITY::SET_ENTITY_COORDS") == VISE_OK);
        CHECK(registry.register_native(0x25223CA6B4D20B7FULL, mock_get_clock_hours, &state,
                                       "CLOCK::GET_CLOCK_HOURS") == VISE_OK);
        CHECK(registry.register_native(0x13D2B8ADD79640F2ULL, mock_get_clock_minutes, &state,
                                       "CLOCK::GET_CLOCK_MINUTES") == VISE_OK);
        CHECK(registry.register_native(0x47C3B5848C3E45D8ULL, mock_set_clock_time, &state,
                                       "CLOCK::SET_CLOCK_TIME") == VISE_OK);
        CHECK(registry.register_native(0xABCDEF0123456789ULL, mock_roundtrip_scalars, &state,
                                       "TEST::ROUNDTRIP_SCALARS") == VISE_OK);
        CHECK(registry.register_interface_method({42u, 3u}, mock_interface_method, &state, 0u,
                                                 "TEST::IFACE_SCALE") == VISE_OK);

        Host host;
        host.core.set_native_registry(&registry);
        CHECK(host.start());

        CHECK(host.queue(R"(
            assert(vise.native.available() == true)
            assert(vise.native.resolve("PLAYER::PLAYER_PED_ID") == "0xD80958FC74E988A6")
            assert(vise.native.resolve("NO::SUCH_NATIVE") == nil)

            -- Off-tick calls during init must fail with unavailable and be caught by pcall.
            local off_ok, off_err = pcall(vise.native.call, "PLAYER::PLAYER_PED_ID", "->h")
            assert(not off_ok and string.find(tostring(off_err), "unavailable", 1, true) ~= nil)
            local off_if_ok, off_if_err = pcall(vise.native.interface_call, 42, 3, "i32,f32->f32,b", 10, 2.5)
            assert(not off_if_ok and string.find(tostring(off_if_err), "unavailable", 1, true) ~= nil)

            vise.on_tick(function()
                local ped = vise.native.call("PLAYER::PLAYER_PED_ID", "->h")
                local ped_by_hash = vise.native.call("0xD80958FC74E988A6", "->handle")
                assert(#ped == 16 and ped == ped_by_hash)
                assert(vise.native.handle_valid(ped) == true)

                local x, y, z = vise.native.call("ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped, true)
                assert(x == 123.5 and y == -45.25 and z == 18.75)

                vise.native.call("ENTITY::SET_ENTITY_COORDS", "h,v3,b,b,b,f32->", ped, x, y, z + 3.0, false, true, false, 1.5)
                vise.native.call("CLOCK::SET_CLOCK_TIME", "i32,i32,i32,b->", 16, 45, 12, true)

                local r_i32, r_u32, r_b, r_u64 = vise.native.call(
                    "TEST::ROUNDTRIP_SCALARS",
                    "i32,u32,bool,f32,i64,u64->i32,u32,b,u64",
                    -42,
                    0xDEADBEEF,
                    true,
                    3.5,
                    "-900000000000",
                    "0xFEDCBA9876543210"
                )
                assert(r_i32 == -99)
                assert(r_u32 == 0xCAFEBABE)
                assert(r_b == false)
                assert(r_u64 == "0x123456789ABCDEF0")

                local scaled, positive = vise.native.interface_call(42, 3, "i32,f32->f32,b", 10, 2.5)
                assert(scaled == 25.0 and positive == true)

                -- Error paths must stay contained in pcall.
                local nf_name_ok, nf_name_err = pcall(vise.native.call, "NO::SUCH_NATIVE", "->")
                assert(not nf_name_ok and string.find(tostring(nf_name_err), "not_found", 1, true) ~= nil)

                local nf_hash_ok, nf_hash_err = pcall(vise.native.call, "0xDEADBEEFCAFEBABE", "->")
                assert(not nf_hash_ok and string.find(tostring(nf_hash_err), "not_found", 1, true) ~= nil)

                local nf_if_ok, nf_if_err = pcall(vise.native.interface_call, 42, 99, "->")
                assert(not nf_if_ok and string.find(tostring(nf_if_err), "not_found", 1, true) ~= nil)

                local bad_sig_ok = pcall(vise.native.call, "PLAYER::PLAYER_PED_ID", "bad_sig")
                local bad_argc_ok = pcall(vise.native.call, "CLOCK::SET_CLOCK_TIME", "i32,i32,i32,b->", 12)
                local bad_handle_ok = pcall(vise.native.call, "ENTITY::GET_ENTITY_COORDS", "h,b->v3", "short", true)
                assert(not bad_sig_ok and not bad_argc_ok and not bad_handle_ok)

                vise.log("natives ok")
            end)
        )") == VISE_OK);

        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.last() == "natives ok");
        CHECK(state.set_coords_called);
        CHECK(state.set_x == 123.5f && state.set_y == -45.25f && state.set_z == 21.75f);
        CHECK(!state.set_b0 && state.set_b1 && !state.set_b2 && state.set_heading == 1.5f);
        CHECK(state.set_clock_called);
        CHECK(state.clock_hours == 16 && state.clock_minutes == 45 &&
              state.clock_seconds == 12 && state.clock_paused);
        CHECK(state.scalars_called && state.interface_called);

        // Verify showcase trainer script loads, logs clock + coords on first tick, then
        // says its hotkeys stay off until its settings turn them on.
        auto trainer_before = host.logs.info_count;
        CHECK(host.queue(trainer_source) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.info_count == trainer_before + 2);
        CHECK(host.logs.last() ==
              "vise_trainer: hotkeys off; set hotkeys = true at the top of vise_trainer.luau to use them");

        // With hotkeys = true the first tick logs clock + coords only.
        constexpr std::string_view hotkeys_off = "hotkeys = false";
        std::string trainer_on = trainer_source;
        const auto setting = trainer_on.find(hotkeys_off);
        CHECK(setting != std::string::npos);
        trainer_on.replace(setting, hotkeys_off.size(), "hotkeys = true");
        trainer_before = host.logs.info_count;
        CHECK(host.queue(trainer_on) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        // Reload runs the previous script's on_unload (one info line) before
        // the new script's first tick logs the clock line.
        CHECK(host.logs.info_count == trainer_before + 2);
        CHECK(host.logs.last() == "vise_trainer: clock=14:35 | pos=(123.50, -45.25, 18.75)");

        host.plugin.stop();
        host.core.set_native_registry(nullptr);
    }

    return true;
}

struct MockUiBridge {
    struct WindowCall {
        std::string title;
        float x = 0.0f;
        float y = 0.0f;
        float w = 0.0f;
        float h = 0.0f;
        uint32_t flags = 0;
    };

    struct ColorCall {
        uint32_t target = 0;
        float r = 0.0f;
        float g = 0.0f;
        float b = 0.0f;
        float a = 0.0f;
    };

    struct RectCall {
        float x = 0.0f;
        float y = 0.0f;
        float w = 0.0f;
        float h = 0.0f;
        float r = 0.0f;
        float g = 0.0f;
        float b = 0.0f;
        float a = 0.0f;
        float rounding = 0.0f;
    };

    struct DrawTextCall {
        float x = 0.0f;
        float y = 0.0f;
        std::string text;
        float r = 0.0f;
        float g = 0.0f;
        float b = 0.0f;
        float a = 0.0f;
    };

    struct LineCall {
        float x1 = 0.0f;
        float y1 = 0.0f;
        float x2 = 0.0f;
        float y2 = 0.0f;
        float r = 0.0f;
        float g = 0.0f;
        float b = 0.0f;
        float a = 0.0f;
        float thickness = 0.0f;
    };

    struct DrawImageCall {
        std::string path;
        float x = 0.0f;
        float y = 0.0f;
        float w = 0.0f;
        float h = 0.0f;
        float r = 0.0f;
        float g = 0.0f;
        float b = 0.0f;
        float a = 0.0f;
    };

    bool window_open = true;
    int window_depth = 0;
    int begin_count = 0;
    int end_count = 0;
    int color_depth = 0;
    int push_color_count = 0;
    int pop_color_total = 0;
    int separator_count = 0;
    int same_line_count = 0;

    std::string click_button_label;
    std::string click_second_button_label;
    std::string toggle_checkbox_label;
    std::string edit_slider_float_label;
    float edit_slider_float_value = 0.0f;
    std::string edit_slider_int_label;
    int edit_slider_int_value = 0;

    std::vector<WindowCall> windows;
    std::vector<std::string> texts;
    std::vector<ColorCall> colors;
    std::vector<RectCall> rects;
    std::vector<DrawTextCall> draw_texts;
    std::vector<LineCall> lines;
    std::vector<DrawImageCall> images;

    void clear_frame()
    {
        windows.clear();
        texts.clear();
        colors.clear();
        rects.clear();
        draw_texts.clear();
        lines.clear();
        images.clear();
        separator_count = 0;
        same_line_count = 0;
    }

    vise_luau_ui_bridge_v1 table() noexcept
    {
        vise_luau_ui_bridge_v1 b{};
        b.size = sizeof(b);
        b.ctx = this;
        b.begin_window = &MockUiBridge::begin_window;
        b.end_window = &MockUiBridge::end_window;
        b.text = &MockUiBridge::text;
        b.button = &MockUiBridge::button;
        b.checkbox = &MockUiBridge::checkbox;
        b.slider_float = &MockUiBridge::slider_float;
        b.slider_int = &MockUiBridge::slider_int;
        b.separator = &MockUiBridge::separator;
        b.same_line = &MockUiBridge::same_line;
        b.push_color = &MockUiBridge::push_color;
        b.pop_color = &MockUiBridge::pop_color;
        b.draw_rect = &MockUiBridge::draw_rect;
        b.draw_text = &MockUiBridge::draw_text;
        b.draw_line = &MockUiBridge::draw_line;
        b.draw_image = &MockUiBridge::draw_image;
        return b;
    }

    static int VISE_CALL begin_window(void* ctx, const char* title, float x, float y, float w,
                                      float h, uint32_t flags)
    {
        auto& self = *static_cast<MockUiBridge*>(ctx);
        ++self.begin_count;
        ++self.window_depth;
        self.windows.push_back({title ? title : "", x, y, w, h, flags});
        return self.window_open ? 1 : 0;
    }

    static void VISE_CALL end_window(void* ctx)
    {
        auto& self = *static_cast<MockUiBridge*>(ctx);
        ++self.end_count;
        --self.window_depth;
    }

    static void VISE_CALL text(void* ctx, const char* value)
    {
        auto& self = *static_cast<MockUiBridge*>(ctx);
        self.texts.emplace_back(value ? value : "");
    }

    static int VISE_CALL button(void* ctx, const char* label)
    {
        auto& self = *static_cast<MockUiBridge*>(ctx);
        const std::string_view name(label ? label : "");
        if (!self.click_button_label.empty() && name == self.click_button_label)
            return 1;
        if (!self.click_second_button_label.empty() && name == self.click_second_button_label)
            return 1;
        return 0;
    }

    static int VISE_CALL checkbox(void* ctx, const char* label, int* in_out_checked)
    {
        auto& self = *static_cast<MockUiBridge*>(ctx);
        if (!in_out_checked)
            return 0;
        if (!self.toggle_checkbox_label.empty() &&
            std::string_view(label ? label : "") == self.toggle_checkbox_label) {
            *in_out_checked = (*in_out_checked == 0) ? 1 : 0;
            return 1;
        }
        return 0;
    }

    static int VISE_CALL slider_float(void* ctx, const char* label, float* in_out_val,
                                      float min_v, float max_v)
    {
        auto& self = *static_cast<MockUiBridge*>(ctx);
        if (!in_out_val)
            return 0;
        if (!self.edit_slider_float_label.empty() &&
            std::string_view(label ? label : "") == self.edit_slider_float_label) {
            *in_out_val = std::clamp(self.edit_slider_float_value, min_v, max_v);
            return 1;
        }
        return 0;
    }

    static int VISE_CALL slider_int(void* ctx, const char* label, int* in_out_val, int min_v,
                                    int max_v)
    {
        auto& self = *static_cast<MockUiBridge*>(ctx);
        if (!in_out_val)
            return 0;
        if (!self.edit_slider_int_label.empty() &&
            std::string_view(label ? label : "") == self.edit_slider_int_label) {
            *in_out_val = std::clamp(self.edit_slider_int_value, min_v, max_v);
            return 1;
        }
        return 0;
    }

    static void VISE_CALL separator(void* ctx)
    {
        ++static_cast<MockUiBridge*>(ctx)->separator_count;
    }

    static void VISE_CALL same_line(void* ctx)
    {
        ++static_cast<MockUiBridge*>(ctx)->same_line_count;
    }

    static void VISE_CALL push_color(void* ctx, uint32_t target, float r, float g, float b,
                                     float a)
    {
        auto& self = *static_cast<MockUiBridge*>(ctx);
        ++self.push_color_count;
        ++self.color_depth;
        self.colors.push_back({target, r, g, b, a});
    }

    static void VISE_CALL pop_color(void* ctx, int count)
    {
        auto& self = *static_cast<MockUiBridge*>(ctx);
        self.pop_color_total += count;
        self.color_depth -= count;
    }

    static void VISE_CALL draw_rect(void* ctx, float x, float y, float w, float h, float r,
                                    float g, float b, float a, float rounding)
    {
        auto& self = *static_cast<MockUiBridge*>(ctx);
        self.rects.push_back({x, y, w, h, r, g, b, a, rounding});
    }

    static void VISE_CALL draw_text(void* ctx, float x, float y, const char* text, float r,
                                    float g, float b, float a)
    {
        auto& self = *static_cast<MockUiBridge*>(ctx);
        self.draw_texts.push_back({x, y, text ? text : "", r, g, b, a});
    }

    static void VISE_CALL draw_line(void* ctx, float x1, float y1, float x2, float y2, float r,
                                    float g, float b, float a, float thickness)
    {
        auto& self = *static_cast<MockUiBridge*>(ctx);
        self.lines.push_back({x1, y1, x2, y2, r, g, b, a, thickness});
    }

    static int VISE_CALL draw_image(void* ctx, const char* path, float x, float y, float w,
                                    float h, float r, float g, float b, float a)
    {
        auto& self = *static_cast<MockUiBridge*>(ctx);
        self.images.push_back({path ? path : "", x, y, w, h, r, g, b, a});
        return 1;
    }
};

bool ui()
{
    std::string hud_example_source;
    const auto hud_example_path =
        std::filesystem::path(luau_trainer_script).parent_path() / "custom_hud_example.luau";
    CHECK(read_file_text(hud_example_path, hud_example_source));

    // Part A: bridge lifecycle, validation, all widgets, HUD drawing, and error containment.
    {
        Host host;
        CHECK(host.set_ui_bridge && host.dispatch_ui);
        CHECK(host.set_ui_bridge(nullptr) == VISE_ERR_UNAVAILABLE);
        CHECK(host.dispatch_ui(1) == VISE_ERR_UNAVAILABLE);

        CHECK(host.start());

        // Size-tag rejection and unavailable dispatch when unbound.
        vise_luau_ui_bridge_v1 undersized{};
        undersized.size = sizeof(undersized.size);
        CHECK(host.set_ui_bridge(&undersized) == VISE_ERR_ABI_MISMATCH);
        CHECK(host.dispatch_ui(1) == VISE_ERR_UNAVAILABLE);

        MockUiBridge mock;
        mock.click_button_label = "Launch";
        mock.toggle_checkbox_label = "Boost";
        mock.edit_slider_float_label = "Scale";
        mock.edit_slider_float_value = 0.75f;
        mock.edit_slider_int_label = "Level";
        mock.edit_slider_int_value = 7;

        CHECK(host.queue(R"(
            assert(vise.ui.available() == false)
            local ro_ok = pcall(function() vise.ui.text = nil end)
            assert(not ro_ok)
            local outside_ok = pcall(vise.ui.text, "bad")
            assert(not outside_ok)

            local enabled = false
            local scale = 0.25
            local level = 2
            local menu_runs = 0
            local hud_runs = 0
            local button_clicks = 0

            vise.on_tick(function()
                local tick_ui_ok = pcall(vise.ui.draw_rect, 0, 0, 10, 10, 1, 1, 1, 1)
                assert(not tick_ui_ok)
                if vise.ui.available() then
                    vise.log("avail=true menu=" .. menu_runs .. " hud=" .. hud_runs .. " clicks=" .. button_clicks)
                else
                    vise.log("avail=false")
                end
            end)

            vise.ui.on_menu(function()
                menu_runs += 1
                assert(vise.ui.available() == true)

                -- Natives & WAIT must stay unavailable inside UI callbacks.
                local nat_ok, nat_err = pcall(vise.native.call, "0xD80958FC74E988A6", "->h")
                assert(not nat_ok and string.find(tostring(nat_err), "unavailable", 1, true) ~= nil)
                local wait_ok = pcall(WAIT, 10)
                assert(not wait_ok)

                vise.ui.push_color("title_bg", 0.2, 0.1, 0.3, 1.0)
                vise.ui.push_color(4, 0.9, 0.3, 0.6, 0.9)
                vise.ui.window("Custom Panel", function()
                    vise.ui.text("hello panel")
                    vise.ui.separator()
                    local next_enabled, cb_changed = vise.ui.checkbox("Boost", enabled)
                    assert(cb_changed == true and next_enabled == true)
                    enabled = next_enabled

                    local next_scale, sf_changed = vise.ui.slider_float("Scale", scale, 0.0, 1.0)
                    assert(sf_changed == true and math.abs(next_scale - 0.75) < 0.001)
                    scale = next_scale

                    local next_level, si_changed = vise.ui.slider_int("Level", level, 1, 10)
                    assert(si_changed == true and next_level == 7)
                    level = next_level

                    if vise.ui.button("Launch") then
                        button_clicks += 1
                    end
                    vise.ui.same_line()
                    assert(vise.ui.button("Other") == false)
                end, {
                    x = 12,
                    y = 34,
                    w = 240,
                    h = 180,
                    no_title = true,
                    bg = { 0.1, 0.2, 0.3, 0.85 },
                })
                vise.ui.pop_color(2)
                -- Extra pop must be clamped without underflowing the host stack.
                vise.ui.pop_color(5)
            end)

            vise.ui.on_hud(function()
                hud_runs += 1
                vise.ui.draw_rect(10, 20, 150, 40, 0.1, 0.1, 0.2, 0.8, 6.0)
                vise.ui.draw_text(18, 28, "HUD OK", 1.0, 1.0, 1.0, 1.0)
                vise.ui.draw_line(10, 62, 160, 62, 0.9, 0.2, 0.6, 1.0, 2.5)
                local img_ok = vise.ui.draw_image("earnedit_icons/1.png", 12, 70, 32, 32, 1, 1, 1, 1)
                if img_ok then vise.log("img=true") else vise.log("img=false") end
            end)
        )") == VISE_OK);

        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);
        CHECK(host.logs.last() == "avail=false");

        const auto bridge = mock.table();
        CHECK(host.set_ui_bridge(&bridge) == VISE_OK);

        // Overlay closed: only on_hud runs, not on_menu.
        CHECK(host.dispatch_ui(0) == VISE_OK);
        CHECK(host.logs.ui_failures == 0);
        CHECK(mock.windows.empty());
        CHECK(mock.rects.size() == 1u && mock.rects[0].rounding == 6.0f);
        CHECK(mock.draw_texts.size() == 1u && mock.draw_texts[0].text == "HUD OK");
        CHECK(mock.lines.size() == 1u && mock.lines[0].thickness == 2.5f);
        CHECK(mock.images.size() == 1u && mock.images[0].path == "earnedit_icons/1.png" &&
              mock.images[0].w == 32.0f);
        CHECK(host.logs.last() == "img=true");
        CHECK(mock.window_depth == 0 && mock.color_depth == 0);

        // Overlay open: both on_menu and on_hud run.
        mock.clear_frame();
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.logs.ui_failures == 0);
        CHECK(mock.windows.size() == 1u);
        CHECK(mock.windows[0].title == "Custom Panel");
        CHECK(mock.windows[0].x == 12.0f && mock.windows[0].y == 34.0f &&
              mock.windows[0].w == 240.0f && mock.windows[0].h == 180.0f);
        CHECK((mock.windows[0].flags & VISE_LUAU_UI_WINDOW_NO_TITLE) != 0u);
        CHECK(mock.texts.size() == 1u && mock.texts[0] == "hello panel");
        CHECK(mock.separator_count == 1 && mock.same_line_count == 1);
        CHECK(mock.colors.size() == 3u);
        CHECK(mock.colors[0].target == VISE_LUAU_UI_COLOR_TITLE_BG);
        CHECK(mock.colors[1].target == VISE_LUAU_UI_COLOR_BORDER);
        CHECK(mock.colors[2].target == VISE_LUAU_UI_COLOR_WINDOW_BG);
        CHECK(mock.window_depth == 0 && mock.color_depth == 0);
        CHECK(mock.begin_count == mock.end_count);
        CHECK(mock.push_color_count == mock.pop_color_total);

        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.last() == "avail=true menu=1 hud=2 clicks=1");

        // Without a draw_image entry point the call returns false.
        mock.clear_frame();
        auto no_image_bridge = bridge;
        no_image_bridge.draw_image = nullptr;
        CHECK(host.set_ui_bridge(&no_image_bridge) == VISE_OK);
        CHECK(host.dispatch_ui(0) == VISE_OK);
        CHECK(mock.images.empty());
        CHECK(host.logs.last() == "img=false");
        CHECK(host.set_ui_bridge(&bridge) == VISE_OK);

        // When begin_window returns 0 (collapsed), body is skipped but end_window still balances.
        mock.clear_frame();
        mock.window_open = false;
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(mock.windows.size() == 1u && mock.texts.empty());
        CHECK(mock.window_depth == 0 && mock.color_depth == 0);
        CHECK(mock.begin_count == mock.end_count);
        mock.window_open = true;

        // Error containment & execution-budget protection inside UI callbacks.
        CHECK(host.queue(R"(
            vise.ui.on_menu(function()
                vise.ui.push_color("text", 1, 0, 0, 1)
                vise.ui.window("Exploding", function()
                    vise.ui.push_color("button", 0, 1, 0, 1)
                    error("menu boom")
                end, { bg = { r = 0.2, g = 0.2, b = 0.2, a = 0.9 } })
            end)
            vise.ui.on_menu(function()
                vise.ui.text("peer menu survived")
            end)
            vise.ui.on_hud(function()
                while true do end
            end)
            vise.ui.on_hud(function()
                vise.ui.draw_text(1, 2, "peer hud survived", 1, 1, 1, 1)
            end)
        )") == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        mock.clear_frame();
        const unsigned prior_ui_failures = host.logs.ui_failures;
        const unsigned prior_exec_limits = host.logs.execution_limits;
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.logs.ui_failures == prior_ui_failures + 2u);
        CHECK(host.logs.execution_limits == prior_exec_limits + 1u);
        CHECK(mock.window_depth == 0 && mock.color_depth == 0);
        CHECK(mock.begin_count == mock.end_count);
        CHECK(mock.push_color_count == mock.pop_color_total);
        CHECK(mock.texts.size() == 1u && mock.texts[0] == "peer menu survived");
        CHECK(mock.draw_texts.size() == 1u && mock.draw_texts[0].text == "peer hud survived");

        // Second frame: failed callbacks were retired, peers still run cleanly.
        mock.clear_frame();
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.logs.ui_failures == prior_ui_failures + 2u);
        CHECK(mock.texts.size() == 1u && mock.texts[0] == "peer menu survived");
        CHECK(mock.draw_texts.size() == 1u && mock.draw_texts[0].text == "peer hud survived");

        // Clearing bridge detaches cleanly.
        CHECK(host.set_ui_bridge(nullptr) == VISE_OK);
        CHECK(host.dispatch_ui(1) == VISE_ERR_UNAVAILABLE);
        host.plugin.stop();
        CHECK(host.set_ui_bridge(&bridge) == VISE_ERR_UNAVAILABLE);
    }

    // Part B: custom_hud_example.luau end-to-end with mock NativeRegistry + mock UI bridge,
    // plus concurrent render-thread / tick-thread safety check.
    {
        MockNativeState native_state{};
        vise::core::NativeRegistry registry;
        CHECK(registry.register_native(0xD80958FC74E988A6ULL, mock_player_ped_id, &native_state,
                                       "PLAYER::PLAYER_PED_ID") == VISE_OK);
        CHECK(registry.register_native(0x3FEF770D40960D5AULL, mock_get_entity_coords, &native_state,
                                       "ENTITY::GET_ENTITY_COORDS") == VISE_OK);
        CHECK(registry.register_native(0x06843DA7060A026BULL, mock_set_entity_coords, &native_state,
                                       "ENTITY::SET_ENTITY_COORDS") == VISE_OK);
        CHECK(registry.register_native(0x25223CA6B4D20B7FULL, mock_get_clock_hours, &native_state,
                                       "CLOCK::GET_CLOCK_HOURS") == VISE_OK);
        CHECK(registry.register_native(0x13D2B8ADD79640F2ULL, mock_get_clock_minutes, &native_state,
                                       "CLOCK::GET_CLOCK_MINUTES") == VISE_OK);
        CHECK(registry.register_native(0x47C3B5848C3E45D8ULL, mock_set_clock_time, &native_state,
                                       "CLOCK::SET_CLOCK_TIME") == VISE_OK);

        Host host;
        host.core.set_native_registry(&registry);
        CHECK(host.start());

        MockUiBridge mock;
        const auto bridge = mock.table();
        CHECK(host.set_ui_bridge(&bridge) == VISE_OK);

        CHECK(host.queue(hud_example_source) == VISE_OK);
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.reload_failures == 0 && host.logs.tick_failures == 0);

        // Overlay closed: HUD draws telemetry box with live clock & coords.
        CHECK(host.dispatch_ui(0) == VISE_OK);
        CHECK(host.logs.ui_failures == 0);
        CHECK(mock.windows.empty());
        CHECK(mock.rects.size() == 2u);
        CHECK(mock.lines.size() == 1u);
        CHECK(mock.draw_texts.size() == 3u);
        CHECK(mock.draw_texts[0].text.find("14:35") != std::string::npos);
        CHECK(mock.draw_texts[1].text.find("123.50") != std::string::npos);
        CHECK(mock.draw_texts[2].text.find("18.75") != std::string::npos);

        // Overlay open: user toggles crosshair, adjusts clock hour to 22, clicks both buttons.
        mock.clear_frame();
        mock.toggle_checkbox_label = "Show Center Crosshair";
        mock.edit_slider_int_label = "Clock Hour";
        mock.edit_slider_int_value = 22;
        mock.click_button_label = "Apply Clock";
        mock.click_second_button_label = "Nudge +3m";
        CHECK(host.dispatch_ui(1) == VISE_OK);
        CHECK(host.logs.ui_failures == 0);
        CHECK(mock.windows.size() == 1u && mock.windows[0].title == "Neon Dusk Telemetry");
        CHECK(mock.window_depth == 0 && mock.color_depth == 0);
        CHECK(mock.lines.size() == 3u); // HUD accent line + 2 crosshair lines
        // Natives must NOT have executed yet on the render thread.
        CHECK(!native_state.set_clock_called && !native_state.set_coords_called);

        // Next tick executes the queued actions safely on the script thread.
        CHECK(host.core.dispatch(0.016) == VISE_OK);
        CHECK(host.logs.tick_failures == 0);
        CHECK(native_state.set_clock_called && native_state.clock_hours == 22 &&
              native_state.clock_minutes == 0 && !native_state.clock_paused);
        CHECK(native_state.set_coords_called && native_state.set_x == 123.5f &&
              native_state.set_y == -45.25f && native_state.set_z == 21.75f);

        // Concurrent stress: tick thread + render thread serialized cleanly by runtime mutex.
        mock.click_button_label.clear();
        mock.click_second_button_label.clear();
        mock.toggle_checkbox_label.clear();
        mock.edit_slider_int_label.clear();
        std::atomic<bool> render_ok{true};
        std::thread render_thread([&]() {
            for (int i = 0; i < 60; ++i) {
                if (host.dispatch_ui(i & 1) != VISE_OK)
                    render_ok.store(false);
            }
        });
        for (int i = 0; i < 60; ++i) {
            CHECK(host.core.dispatch(0.016) == VISE_OK);
        }
        render_thread.join();
        CHECK(render_ok.load());
        CHECK(host.logs.tick_failures == 0 && host.logs.ui_failures == 0);
        CHECK(mock.window_depth == 0 && mock.color_depth == 0);

        host.plugin.stop();
        host.core.set_native_registry(nullptr);
    }

    // Custom font sandbox, dedupe, optional draw_text font, and leaked push_font.
    {
        struct FontMock {
            struct Slot {
                std::string path;
                float size = 0.0f;
                uint32_t id = 0;
            };
            std::vector<Slot> slots;
            int push_depth = 0;
            int push_calls = 0;
            int pop_calls = 0;
            int depth_at_end_window = -1;
            std::vector<uint32_t> drawn_fonts;
            std::vector<std::string> plain_draws;

            vise_luau_ui_bridge_v1 table() noexcept
            {
                vise_luau_ui_bridge_v1 b{};
                b.size = sizeof(b);
                b.ctx = this;
                b.begin_window = &FontMock::begin_window;
                b.end_window = &FontMock::end_window;
                b.load_font = &FontMock::load_font;
                b.push_font = &FontMock::push_font;
                b.pop_font = &FontMock::pop_font;
                b.measure_text = &FontMock::measure_text;
                b.draw_text = &FontMock::draw_text;
                b.draw_text_ex = &FontMock::draw_text_ex;
                return b;
            }

            static int VISE_CALL begin_window(void*, const char*, float, float, float, float, uint32_t)
            {
                return 1;
            }

            static void VISE_CALL end_window(void* ctx)
            {
                auto& self = *static_cast<FontMock*>(ctx);
                self.depth_at_end_window = self.push_depth;
            }

            static uint32_t VISE_CALL load_font(void* ctx, const char* path, float size_px)
            {
                auto& self = *static_cast<FontMock*>(ctx);
                const float rounded = std::round(size_px * 2.0f) * 0.5f;
                const std::string key = path != nullptr ? path : "";
                for (const Slot& slot : self.slots) {
                    if (slot.path == key && std::fabs(slot.size - rounded) < 0.01f)
                        return slot.id;
                }
                Slot slot;
                slot.path = key;
                slot.size = rounded;
                slot.id = static_cast<uint32_t>(self.slots.size() + 1u);
                self.slots.push_back(slot);
                return slot.id;
            }

            static int VISE_CALL push_font(void* ctx, uint32_t font_id)
            {
                auto& self = *static_cast<FontMock*>(ctx);
                if (font_id == 0u || font_id > self.slots.size())
                    return 0;
                ++self.push_calls;
                ++self.push_depth;
                return 1;
            }

            static void VISE_CALL pop_font(void* ctx)
            {
                auto& self = *static_cast<FontMock*>(ctx);
                ++self.pop_calls;
                if (self.push_depth > 0)
                    --self.push_depth;
            }

            static void VISE_CALL measure_text(void* ctx, const char*, uint32_t font_id,
                                               float* out_w, float* out_h)
            {
                (void)ctx;
                if (out_w != nullptr)
                    *out_w = font_id == 0u ? 10.0f : 40.0f;
                if (out_h != nullptr)
                    *out_h = font_id == 0u ? 13.0f : 22.0f;
            }

            static void VISE_CALL draw_text(void* ctx, float, float, const char* text, float,
                                            float, float, float)
            {
                static_cast<FontMock*>(ctx)->plain_draws.emplace_back(text != nullptr ? text : "");
            }

            static void VISE_CALL draw_text_ex(void* ctx, float, float, const char*, float, float,
                                               float, float, uint32_t font_id)
            {
                static_cast<FontMock*>(ctx)->drawn_fonts.push_back(font_id);
            }
        };

        const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
        const auto root = std::filesystem::path(luau_watch_base) /
                          ("fonts-" + std::to_string(nonce));
        std::error_code ec;
        std::filesystem::create_directories(root / "assets", ec);
        CHECK(!ec);
        {
            std::ofstream ttf(root / "assets" / "Demo.ttf", std::ios::binary);
            ttf << "otf-bytes";
            std::ofstream empty_ttf(root / "assets" / "Empty.ttf", std::ios::binary);
            std::ofstream png(root / "assets" / "Demo.png", std::ios::binary);
            png << "png";
            CHECK(ttf && empty_ttf && png);
        }

        const char* source = R"(
            local top = vise.ui.load_font("assets/Demo.ttf", 22)
            local bad_size = vise.ui.load_font("assets/Demo.ttf", 0)
            local bad_dot = vise.ui.load_font("../Demo.ttf", 22)
            local bad_abs = vise.ui.load_font("/tmp/nope.ttf", 22)
            local bad_png = vise.ui.load_font("assets/Demo.png", 22)
            local bad_miss = vise.ui.load_font("assets/missing.ttf", 22)
            local bad_empty = vise.ui.load_font("assets/Empty.ttf", 22)
            vise.log("top=" .. tostring(top))
            vise.ui.on_hud(function()
                local id = vise.ui.load_font("assets/Demo.ttf", 22)
                local again = vise.ui.load_font("assets/Demo.ttf", 22.2)
                local pushed = vise.ui.push_font(id)
                vise.ui.window("FontScope", function()
                    vise.ui.pop_font()
                    vise.ui.push_font(id)
                end)
                vise.ui.push_font(id)
                vise.ui.pop_font()
                local w, h = vise.ui.measure_text("Hi", id)
                local w0, h0 = vise.ui.measure_text("Hi")
                vise.ui.draw_text(3, 4, "Hi", 1, 1, 1, 1, id)
                vise.ui.draw_text(5, 6, "Def", 1, 1, 1, 1)
                vise.log("id=" .. tostring(id) .. " again=" .. tostring(again) ..
                    " push=" .. tostring(pushed) ..
                    " w=" .. tostring(w) .. " h=" .. tostring(h) ..
                    " w0=" .. tostring(w0) ..
                    " bad=" .. tostring(bad_size) .. "," .. tostring(bad_dot) .. "," ..
                    tostring(bad_abs) .. "," .. tostring(bad_png) .. "," .. tostring(bad_miss) ..
                    "," .. tostring(bad_empty))
            end)
            vise.ui.on_hud(function()
                local id = vise.ui.load_font("assets/Demo.ttf", 22)
                vise.ui.push_font(id)
                error("font boom")
            end)
        )";

        {
            std::ofstream script(root / "hud.luau", std::ios::binary);
            script << source;
            CHECK(!!script);
        }

        Host early;
        CHECK(early.start() && early.watch_directory);
        const auto utf8 = root.u8string();
        const std::string path(utf8.begin(), utf8.end());
        CHECK(early.watch_directory(vise::view(path)) == VISE_OK);
        bool saw_nil = false;
        for (int i = 0; i < 6 && !saw_nil; ++i) {
            CHECK(early.core.dispatch(0.3) == VISE_OK);
            saw_nil = early.logs.last() == "top=nil";
        }
        CHECK(saw_nil);
        early.plugin.stop();

        {
            std::ofstream script(root / "hud.luau", std::ios::binary);
            script << source << "\n";
            CHECK(!!script);
        }

        Host late;
        FontMock fonts;
        CHECK(late.start() && late.watch_directory);
        CHECK(late.watch_directory(vise::view(path)) == VISE_OK);
        const auto bridge = fonts.table();
        CHECK(late.set_ui_bridge(&bridge) == VISE_OK);
        bool saw_top = false;
        for (int i = 0; i < 8 && !saw_top; ++i) {
            CHECK(late.core.dispatch(0.3) == VISE_OK);
            const auto last = late.logs.last();
            saw_top = last.starts_with("top=") && last != "top=nil";
        }
        CHECK(late.logs.last() == "top=1");
        const unsigned prior_ui = late.logs.ui_failures;
        CHECK(late.dispatch_ui(0) == VISE_OK);
        CHECK(late.logs.ui_failures == prior_ui + 1u);
        CHECK(late.logs.last().find("id=1 again=1 push=true") != std::string_view::npos);
        CHECK(late.logs.last().find("w=40 h=22 w0=10") != std::string_view::npos);
        CHECK(late.logs.last().find("bad=nil,nil,nil,nil,nil,nil") != std::string_view::npos);
        CHECK(fonts.depth_at_end_window == 1);
        CHECK(fonts.push_depth == 0);
        CHECK(fonts.push_calls == fonts.pop_calls);
        CHECK(fonts.drawn_fonts.size() == 1u && fonts.drawn_fonts[0] == 1u);
        CHECK(fonts.plain_draws.size() == 1u && fonts.plain_draws[0] == "Def");
        CHECK(fonts.slots.size() == 1u);
        late.plugin.stop();
        std::filesystem::remove_all(root, ec);
    }

    return true;
}

} // namespace

int main(int argc, char** argv)
{
    const std::string_view scenario = argc == 2 ? argv[1] : "";
    if (scenario == "reload")
        return reload() ? 0 : 1;
    if (scenario == "scheduling")
        return scheduling() ? 0 : 1;
    if (scenario == "limits")
        return limits() ? 0 : 1;
    if (scenario == "memory")
        return memory_quota() ? 0 : 1;
    if (scenario == "watch")
        return watch() ? 0 : 1;

    if (scenario == "lifecycle")
        return lifecycle() ? 0 : 1;
    if (scenario == "watch_undo")
        return watch_undo() ? 0 : 1;
    if (scenario == "wait_errors")
        return wait_errors() ? 0 : 1;
    if (scenario == "natives")
        return (natives() && ui()) ? 0 : 1;
    if (scenario == "ui")
        return ui() ? 0 : 1;
    std::fputs("Expected reload, scheduling, limits, memory, watch, lifecycle, watch_undo, wait_errors, natives, or ui\n", stderr);
    return 2;
}
