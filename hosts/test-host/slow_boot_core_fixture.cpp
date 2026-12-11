// Stands in for vise_core.dll with a boot the adapter boot tests can hold open.
// Like the real core, it reports VISE_CORE_STOPPED until the boot is far along.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <vise/core_runtime.h>

#include <atomic>

namespace {
std::atomic<bool> g_booting{false};
std::atomic<bool> g_release{false};
std::atomic<int32_t> g_state{VISE_CORE_STOPPED};
} // namespace

extern "C" {

VISE_CORE_API int VISE_CALL vise_core_bootstrap(const wchar_t*)
{
    g_booting.store(true);
    while (!g_release.load())
        Sleep(1);
    g_state.store(VISE_CORE_WAITING_FOR_IMAGE);
    return 1;
}

VISE_CORE_API void VISE_CALL vise_core_shutdown(void)
{
    g_state.store(VISE_CORE_STOPPED);
}

VISE_CORE_API int VISE_CALL vise_core_get_status(vise_core_status_info_t* out_status)
{
    out_status->state = g_state.load();
    return 1;
}

__declspec(dllexport) int slow_boot_is_booting()
{
    return g_booting.load() ? 1 : 0;
}

__declspec(dllexport) void slow_boot_release()
{
    g_release.store(true);
}

} // extern "C"
