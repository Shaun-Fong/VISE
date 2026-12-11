#include <vise.hpp>

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#else
#  include <csignal>
#endif

namespace {

const vise_host_api_v1* instance = nullptr;

void VISE_CALL tick(void* user, double)
{
    vise::Host(static_cast<const vise_host_api_v1*>(user)).log(
        VISE_LOG_INFO, "reload tick " VISE_RELOAD_VERSION);
#ifdef VISE_RELOAD_FAULT
#  ifdef _WIN32
    RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, nullptr);
#  else
    std::raise(SIGSEGV);
#  endif
#endif
}

void VISE_CALL ui(void* user)
{
    vise::Host(static_cast<const vise_host_api_v1*>(user)).log(
        VISE_LOG_INFO, "reload ui " VISE_RELOAD_VERSION);
}

} // namespace

extern "C" VISE_PLUGIN_EXPORT const vise_host_api_v1* VISE_CALL vise_reload_fixture_host()
{
    return instance;
}

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info)
{
    const vise::Host api(host);
    if (instance)
        return VISE_ERR_ALREADY_REGISTERED;
    const auto info_status = vise::fill_info(info, "reload-fixture", VISE_RELOAD_VERSION, "VISE");
    if (info_status != VISE_OK)
        return info_status;
    vise_handle_t tick_handle{};
    const auto tick_status = api.register_tick(tick, const_cast<vise_host_api_v1*>(host), &tick_handle);
    if (tick_status != VISE_OK)
        return tick_status;
    vise_handle_t ui_handle{};
    const auto ui_status = api.register_ui("Reload " VISE_RELOAD_VERSION, ui,
                                           const_cast<vise_host_api_v1*>(host), &ui_handle);
    if (ui_status != VISE_OK)
        return ui_status;
    instance = host;
    api.log(VISE_LOG_INFO, "reload init " VISE_RELOAD_VERSION);
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host)
{
    // Leave both registrations for Core::Plugin::stop() to clear.
    vise::Host(host).log(VISE_LOG_INFO, "reload stop " VISE_RELOAD_VERSION);
}
