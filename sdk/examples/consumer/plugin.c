#include <vise.h>
#include <vise_luau.h>

#include <string.h>

static struct {
    const vise_host_api_v1 *host;
    vise_handle_t tick;
} session;

static vise_str_view_t view(const char *text)
{
    const vise_str_view_t result = {text, strlen(text)};
    return result;
}

static void VISE_CALL on_tick(void *user, double dt_seconds)
{
    (void)user;
    if (dt_seconds > 0)
        session.host->log(session.host->ctx, VISE_LOG_INFO, view("SDK C tick"));
}

VISE_PLUGIN_ENTRY(const vise_host_api_v1 *host, vise_plugin_info_v1 *info)
{
    vise_status_t status;
    if (!vise_host_compatible(host))
        return VISE_ERR_ABI_MISMATCH;
    if (!info || !host->log || !host->register_tick || !host->unregister_tick)
        return VISE_ERR_INVALID_ARG;
    if (session.host)
        return VISE_ERR_ALREADY_REGISTERED;

    status = host->register_tick(host->ctx, on_tick, NULL, &session.tick);
    if (status != VISE_OK)
        return status;

    *info = (vise_plugin_info_v1){
        sizeof(*info), VISE_ABI_MAJOR, VISE_ABI_MINOR,
        view("SDK C example"), view("0.1.0"), view("VISE")
    };
    session.host = host;
    host->log(host->ctx, VISE_LOG_INFO, view("SDK C init"));
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1 *host)
{
    if (!session.host || host != session.host)
        return;
    if (host->unregister_tick(host->ctx, session.tick) == VISE_OK)
        host->log(host->ctx, VISE_LOG_INFO, view("SDK C shutdown"));
    session.host = NULL;
}
