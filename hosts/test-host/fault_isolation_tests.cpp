#include <vise/offline_core.hpp>
#include <vise.hpp>

#include "fault_isolation_config.hpp"
#include <vise/offline_module.hpp>
#include <vise/offline_plugin.hpp>
#include <vise/offline_plugin_manager.hpp>

#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#ifdef exception_code
#  undef exception_code
#endif

#if defined(_MSC_VER)
#  define VISE_ISO_NOINLINE __declspec(noinline)
#elif defined(__GNUC__) && !defined(__clang__)
#  define VISE_ISO_NOINLINE __attribute__((noinline, noipa))
#else
#  define VISE_ISO_NOINLINE __attribute__((noinline))
#endif

namespace {

using vise::offline::Core;
using vise::offline::PluginLoadError;
using vise::offline::PluginManager;
using vise::offline::start_offline_plugin;

struct LogEntry {
    vise_log_level_t level = VISE_LOG_INFO;
    std::string text;
};

struct CapturedLogs {
    unsigned hello_init = 0;
    unsigned hello_ticks = 0;
    unsigned fault_init_leaked_ticks = 0;
    unsigned fault_tick_entries = 0;
    unsigned fault_tick_unexpected_shutdowns = 0;
    std::vector<LogEntry> entries;
};

void capture_log(void* ctx, vise_log_level_t level, vise_str_view_t message) noexcept
{
    auto& logs = *static_cast<CapturedLogs*>(ctx);
    const auto text = message.data ? vise::view(message) : std::string_view{};
    if (text == "hello-asi loaded")
        ++logs.hello_init;
    if (text == "hello-asi tick")
        ++logs.hello_ticks;
    if (text == "fault-init leaked tick")
        ++logs.fault_init_leaked_ticks;
    if (text == "fault-tick entering")
        ++logs.fault_tick_entries;
    if (text == "fault-tick unexpected shutdown")
        ++logs.fault_tick_unexpected_shutdowns;

    try {
        logs.entries.push_back(LogEntry{level, std::string(text)});
    } catch (...) {
    }
}

int fail(const char* reason)
{
    std::fprintf(stderr, "VISE fault isolation tests: %s\n", reason);
    return 1;
}

bool contains(std::string_view text, std::string_view needle) noexcept
{
    return text.find(needle) != std::string_view::npos;
}

#if (defined(_WIN32) && defined(_MSC_VER)) || defined(__linux__)
bool has_error_log(const CapturedLogs& logs,
                   std::string_view first_needle,
                   std::string_view second_needle,
                   std::string_view third_needle = {}) noexcept
{
    for (const auto& entry : logs.entries) {
        if (entry.level == VISE_LOG_ERROR &&
            contains(entry.text, first_needle) &&
            contains(entry.text, second_needle) &&
            (third_needle.empty() || contains(entry.text, third_needle))) {
            return true;
        }
    }
    return false;
}

VISE_ISO_NOINLINE void trigger_bad_read_at(std::uintptr_t target)
{
    const volatile std::uintptr_t addr = target;
    const auto* bad_ptr = reinterpret_cast<const volatile int*>(addr);
    const int value = *bad_ptr;
    (void)value;
}

void VISE_CALL faulting_ui_callback(void*)
{
    trigger_bad_read_at(0x48u);
}

vise_status_t VISE_CALL ui_fault_plugin_init(const vise_host_api_v1* host,
                                             vise_plugin_info_v1* info)
{
    const vise::Host api(host);
    if (const auto status = api.check(); status != VISE_OK)
        return status;
    if (const auto status = vise::fill_info(info, "ui-fault-inline", "0.1.0", "VISE");
        status != VISE_OK)
        return status;

    vise_handle_t ui_handle{};
    return api.register_ui("FaultTab", faulting_ui_callback, nullptr, &ui_handle);
}

vise_status_t VISE_CALL shutdown_fault_plugin_init(const vise_host_api_v1* host,
                                                   vise_plugin_info_v1* info)
{
    const vise::Host api(host);
    if (const auto status = api.check(); status != VISE_OK)
        return status;
    return vise::fill_info(info, "shutdown-fault-inline", "0.1.0", "VISE");
}

void VISE_CALL faulting_shutdown_callback(const vise_host_api_v1*)
{
    trigger_bad_read_at(0x60u);
}

int test_fault_during_ui_and_shutdown()
{
    CapturedLogs logs;
    Core core(capture_log, &logs, /*enable_overlay=*/true);

    Core::Plugin ui_plugin(core);
    if (ui_plugin.start(ui_fault_plugin_init, nullptr) != VISE_OK || core.ui_count() != 1u)
        return fail("ui-fault-inline did not start cleanly");

    if (core.dispatch_ui() != VISE_OK)
        return fail("core.dispatch_ui failed during UI fault isolation test");

    if (!ui_plugin.faulted() ||
        ui_plugin.info() != nullptr ||
        core.ui_count() != 0u ||
        ui_plugin.last_fault().exception_code != 0xC0000005u ||
        ui_plugin.last_fault().fault_ip == 0u ||
        !ui_plugin.last_fault().has_access_info ||
        ui_plugin.last_fault().access_type != vise::core::fault_access_read ||
        ui_plugin.last_fault().fault_addr != 0x48u ||
        ui_plugin.last_fault().module_rva == 0u ||
        ui_plugin.last_fault().module_name[0] == '\0') {
        return fail("ui-fault-inline did not record rich AV fault metadata and quarantine");
    }

    if (!has_error_log(logs, "plugin ui faulted: EXCEPTION_ACCESS_VIOLATION",
                       "reading 0x0000000000000048", "+0x")) {
        return fail("core did not log rich formatted UI fault telemetry");
    }

    Core::Plugin shutdown_plugin(core);
    if (shutdown_plugin.start(shutdown_fault_plugin_init, faulting_shutdown_callback) != VISE_OK)
        return fail("shutdown-fault-inline did not start cleanly");

    shutdown_plugin.stop();
    if (!shutdown_plugin.faulted() ||
        shutdown_plugin.info() != nullptr ||
        shutdown_plugin.last_fault().exception_code != 0xC0000005u ||
        shutdown_plugin.last_fault().fault_ip == 0u ||
        !shutdown_plugin.last_fault().has_access_info ||
        shutdown_plugin.last_fault().fault_addr != 0x60u ||
        shutdown_plugin.last_fault().module_rva == 0u ||
        shutdown_plugin.last_fault().module_name[0] == '\0') {
        return fail("shutdown-fault-inline did not record rich AV fault metadata");
    }

    if (!has_error_log(logs, "plugin shutdown faulted: EXCEPTION_ACCESS_VIOLATION",
                       "reading 0x0000000000000060", "+0x")) {
        return fail("core did not log rich formatted shutdown fault telemetry");
    }

    // Core must remain healthy for subsequent dispatches.
    if (core.dispatch(0.016) != VISE_OK || core.dispatch_ui() != VISE_OK)
        return fail("core was not healthy after UI and shutdown faults");
    return 0;
}

struct NestedGuardState {
    vise::core::FaultReport inner_report{};
    bool outer_should_fault = false;
};

void nested_inner_fault_fn(void*)
{
    trigger_bad_read_at(0x48u);
}

void nested_outer_fn(void* user)
{
    auto& state = *static_cast<NestedGuardState*>(user);
    state.inner_report = vise::core::invoke_guarded(nested_inner_fault_fn, nullptr);
    if (state.outer_should_fault)
        trigger_bad_read_at(0x60u);
}

int test_nested_invoke_guarded_isolation()
{
    // Inner fault must be caught without disturbing the outer guarded frame.
    {
        NestedGuardState state{};
        state.outer_should_fault = false;
        const auto outer = vise::core::invoke_guarded(nested_outer_fn, &state);
        if (outer.faulted ||
            !state.inner_report.faulted ||
            state.inner_report.exception_code != 0xC0000005u ||
            !state.inner_report.has_access_info ||
            state.inner_report.fault_addr != 0x48u) {
            return fail("nested inner fault corrupted outer invoke_guarded frame");
        }
    }

    // After an inner fault unwinds cleanly, a subsequent outer fault must still be caught.
    {
        NestedGuardState state{};
        state.outer_should_fault = true;
        const auto outer = vise::core::invoke_guarded(nested_outer_fn, &state);
        if (!state.inner_report.faulted ||
            state.inner_report.fault_addr != 0x48u ||
            !outer.faulted ||
            outer.exception_code != 0xC0000005u ||
            !outer.has_access_info ||
            outer.fault_addr != 0x60u) {
            return fail("outer invoke_guarded did not catch fault after inner guarded fault");
        }
    }

    return 0;
}
#endif

int test_fault_during_init()
{
    CapturedLogs logs;
    Core core(capture_log, &logs);

    {
        OfflineModule module(fault_init_fixture);
        if (!module.loaded())
            return fail("could not load fault-init.asi");

        Core::Plugin session(core);
        const auto diagnostic = start_offline_plugin(module, session);

        if (diagnostic.error != PluginLoadError::init_failed ||
            diagnostic.status != VISE_ERR_INTERNAL ||
            session.info() != nullptr ||
            !contains(diagnostic.message, "fault-init.asi")) {
            std::fprintf(stderr, "unexpected fault-init diagnostic: %s\n",
                         diagnostic.message.c_str());
            return fail("fault-init.asi did not report init failure cleanly");
        }

#if defined(_WIN32) && defined(_MSC_VER)
        const auto& fault = session.last_fault();
        if (diagnostic.start.failure != Core::StartFailure::plugin_faulted ||
            !diagnostic.start.fault.faulted ||
            diagnostic.start.fault.exception_code != 0xC0000005u ||
            !session.faulted() ||
            !fault.faulted ||
            fault.exception_code != 0xC0000005u ||
            fault.fault_ip == 0u ||
            fault.fault_ip != fault.exception_address ||
            !fault.has_access_info ||
            fault.access_type != vise::core::fault_access_read ||
            fault.fault_addr != 0u ||
            fault.module_base == 0u ||
            fault.module_rva == 0u ||
            fault.fault_ip != fault.module_base + fault.module_rva ||
            !contains(fault.module_name.data(), "fault-init.asi")) {
            std::fprintf(stderr, "unexpected fault-init fault metadata: %s\n",
                         diagnostic.message.c_str());
            return fail("fault-init.asi did not record rich EXCEPTION_ACCESS_VIOLATION SEH fault");
        }

        if (!contains(diagnostic.message, "faulted during vise_plugin_init") ||
            !contains(diagnostic.message, "EXCEPTION_ACCESS_VIOLATION") ||
            !contains(diagnostic.message, "reading 0x0000000000000000") ||
            !contains(diagnostic.message, "fault-init.asi+0x") ||
            !contains(diagnostic.message, "(ip=0x")) {
            std::fprintf(stderr, "unexpected fault-init message: %s\n",
                         diagnostic.message.c_str());
            return fail("fault-init.asi diagnostic message missing expected rich telemetry fields");
        }

        if (!has_error_log(logs, "EXCEPTION_ACCESS_VIOLATION", "reading 0x0000000000000000",
                           "fault-init.asi+0x")) {
            return fail("core did not log rich EXCEPTION_ACCESS_VIOLATION for fault-init.asi");
        }
#endif
    }

    if (core.dispatch(0.016) != VISE_OK || logs.fault_init_leaked_ticks != 0)
        return fail("fault-init.asi leaked a registered tick callback after init fault");

    {
        PluginManager manager(core);
        const auto pm_diag = manager.load_plugin(fault_init_fixture);
        if (pm_diag.error != PluginLoadError::init_failed ||
            pm_diag.status != VISE_ERR_INTERNAL ||
            manager.loaded_count() != 0 ||
            !contains(pm_diag.message, "fault-init.asi")) {
            std::fprintf(stderr, "unexpected PluginManager fault-init diagnostic: %s\n",
                         pm_diag.message.c_str());
            return fail("PluginManager did not reject fault-init.asi cleanly");
        }

#if defined(_WIN32) && defined(_MSC_VER)
        if (pm_diag.start.failure != Core::StartFailure::plugin_faulted ||
            !pm_diag.start.fault.faulted ||
            pm_diag.start.fault.exception_code != 0xC0000005u ||
            pm_diag.start.fault.fault_ip == 0u ||
            pm_diag.start.fault.module_rva == 0u ||
            !contains(pm_diag.message, "faulted during vise_plugin_init") ||
            !contains(pm_diag.message, "EXCEPTION_ACCESS_VIOLATION") ||
            !contains(pm_diag.message, "fault-init.asi+0x")) {
            std::fprintf(stderr, "unexpected PluginManager fault-init message: %s\n",
                         pm_diag.message.c_str());
            return fail("PluginManager fault-init diagnostic missing rich SEH details");
        }
#endif
    }

    if (core.dispatch(0.016) != VISE_OK || logs.fault_init_leaked_ticks != 0)
        return fail("PluginManager leaked a fault-init.asi tick callback");

    return 0;
}

int test_fault_during_tick_isolation()
{
    CapturedLogs logs;
    Core core(capture_log, &logs);

    {
        OfflineModule fault_module(fault_tick_fixture);
        if (!fault_module.loaded())
            return fail("could not load fault-tick.asi");

        OfflineModule hello_module(hello_fixture);
        if (!hello_module.loaded())
            return fail("could not load hello.asi");

        Core::Plugin fault_session(core);
        Core::Plugin hello_session(core);

        const auto fault_diag = start_offline_plugin(fault_module, fault_session);
        if (fault_diag.error != PluginLoadError::none ||
            fault_diag.status != VISE_OK ||
            fault_session.faulted() ||
            !fault_session.info() ||
            !fault_session.info()->name.data ||
            vise::view(fault_session.info()->name) != "fault-tick-fixture") {
            std::fprintf(stderr, "fault-tick.asi init failed: %s\n", fault_diag.message.c_str());
            return fail("fault-tick.asi did not initialize cleanly");
        }

        const auto hello_diag = start_offline_plugin(hello_module, hello_session);
        if (hello_diag.error != PluginLoadError::none ||
            hello_diag.status != VISE_OK ||
            hello_session.faulted() ||
            !hello_session.info() ||
            !hello_session.info()->name.data ||
            vise::view(hello_session.info()->name) != "hello-asi" ||
            logs.hello_init != 1) {
            std::fprintf(stderr, "hello.asi init failed: %s\n", hello_diag.message.c_str());
            return fail("hello.asi did not initialize cleanly");
        }

        for (unsigned tick = 0; tick < 3; ++tick) {
            if (core.dispatch(0.016) != VISE_OK)
                return fail("core.dispatch failed during side-by-side tick isolation test");
        }

#if defined(_WIN32) && defined(_MSC_VER)
        const auto& fault = fault_session.last_fault();
        if (!fault_session.faulted() ||
            !fault.faulted ||
            fault.exception_code != 0xC0000005u ||
            fault.fault_ip == 0u ||
            fault.fault_ip != fault.exception_address ||
            !fault.has_access_info ||
            fault.access_type != vise::core::fault_access_read ||
            fault.fault_addr != 0u ||
            fault.module_base == 0u ||
            fault.module_rva == 0u ||
            fault.fault_ip != fault.module_base + fault.module_rva ||
            !contains(fault.module_name.data(), "fault-tick.asi") ||
            fault_session.info() != nullptr) {
            return fail("fault-tick.asi did not record rich EXCEPTION_ACCESS_VIOLATION fault and quarantine");
        }

        if (!has_error_log(logs, "EXCEPTION_ACCESS_VIOLATION", "reading 0x0000000000000000",
                           "fault-tick.asi+0x")) {
            return fail("core did not log rich EXCEPTION_ACCESS_VIOLATION for fault-tick.asi");
        }

        if (logs.fault_tick_entries != 1)
            return fail("fault-tick.asi was not quarantined after faulting on tick 1");

        if (logs.fault_tick_unexpected_shutdowns != 0)
            return fail("quarantined fault-tick.asi unexpectedly had shutdown invoked");

        if (logs.hello_ticks != 3 || hello_session.faulted())
            return fail("hello.asi did not survive and execute all 3 ticks");

        // Stopping an already-quarantined session must remain a no-op without invoking shutdown.
        fault_session.stop();
        if (logs.fault_tick_unexpected_shutdowns != 0)
            return fail("stop() on quarantined fault-tick.asi unexpectedly invoked shutdown");
#else
        if (fault_session.faulted() || logs.fault_tick_entries != 3 || logs.hello_ticks != 3)
            return fail("unexpected non-Windows side-by-side tick counts");
        fault_session.stop();
#endif

        hello_session.stop();
        if (hello_session.info() != nullptr)
            return fail("hello.asi did not stop cleanly");
    }

    if (core.dispatch(0.016) != VISE_OK || logs.hello_ticks != 3)
        return fail("callbacks executed after stopping hello.asi and unloading modules");

#if defined(_WIN32) && defined(_MSC_VER)
    if (logs.fault_tick_unexpected_shutdowns != 0)
        return fail("destroying quarantined fault-tick.asi unexpectedly invoked shutdown");
#endif

    return 0;
}

} // namespace

int main()
{
    if (const int status = test_fault_during_init(); status != 0)
        return status;
    if (const int status = test_fault_during_tick_isolation(); status != 0)
        return status;
#if (defined(_WIN32) && defined(_MSC_VER)) || defined(__linux__)
    if (const int status = test_fault_during_ui_and_shutdown(); status != 0)
        return status;
    if (const int status = test_nested_invoke_guarded_isolation(); status != 0)
        return status;
#endif

    std::puts("VISE fault isolation tests: init fault rollback, tick/ui quarantine, and shutdown fault logging passed");
    return 0;
}
