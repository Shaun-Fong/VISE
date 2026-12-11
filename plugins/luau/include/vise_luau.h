#ifndef VISE_LUAU_H
#define VISE_LUAU_H

#include <vise.h>
#include <vise/game_ui.hpp>

#ifdef __cplusplus
extern "C" {
#endif

#define VISE_LUAU_MAX_SOURCE_BYTES (256u * 1024u)

/* Optional cooperating host interface. Calls share the plugin's host thread.
 * Queue UTF-8 source after init. The plugin copies it and attempts the latest
 * queued edit on the next host tick. A failed edit preserves the running VM. */
typedef vise_status_t (VISE_CALL *vise_luau_queue_source_fn)(vise_str_view_t source);

#define VISE_LUAU_QUEUE_SOURCE \
    VISE_PLUGIN_ENTRY_LINKAGE VISE_PLUGIN_EXPORT vise_status_t VISE_CALL vise_luau_queue_source

/* Select one trusted, absolute UTF-8 directory on the host thread before
 * queueing source. Watches regular direct .luau children in filename order. */
typedef vise_status_t (VISE_CALL *vise_luau_watch_directory_fn)(vise_str_view_t directory);

#define VISE_LUAU_WATCH_DIRECTORY \
    VISE_PLUGIN_ENTRY_LINKAGE VISE_PLUGIN_EXPORT vise_status_t VISE_CALL vise_luau_watch_directory

/* Color targets for vise_luau_ui_bridge_v1::push_color. */
typedef enum vise_luau_ui_color_target {
    VISE_LUAU_UI_COLOR_WINDOW_BG = 0,
    VISE_LUAU_UI_COLOR_TEXT = 1,
    VISE_LUAU_UI_COLOR_BUTTON = 2,
    VISE_LUAU_UI_COLOR_BUTTON_HOVER = 3,
    VISE_LUAU_UI_COLOR_BORDER = 4,
    VISE_LUAU_UI_COLOR_TITLE_BG = 5
} vise_luau_ui_color_target_t;

/* Bitflags for vise_luau_ui_bridge_v1::begin_window. */
enum {
    VISE_LUAU_UI_WINDOW_NONE = 0u,
    VISE_LUAU_UI_WINDOW_NO_TITLE = 1u << 0u,
    VISE_LUAU_UI_WINDOW_NO_RESIZE = 1u << 1u,
    VISE_LUAU_UI_WINDOW_NO_MOVE = 1u << 2u,
    VISE_LUAU_UI_WINDOW_NO_BG = 1u << 3u,
    VISE_LUAU_UI_WINDOW_AUTO_RESIZE = 1u << 4u
};

/*
 * Size-tagged optional C UI bridge supplied by a host overlay renderer.
 * All callbacks must be non-throwing (noexcept) C functions invoked on the
 * host's render thread during vise_luau_dispatch_ui().
 *
 * - Set size = sizeof(vise_luau_ui_bridge_v1).
 * - Negative x/y/w/h values in begin_window request host default positioning/sizing.
 * - end_window is always paired once after every begin_window call (matching
 *   Dear ImGui Begin/End semantics); the script body runs only when begin_window
 *   returns non-zero.
 */
typedef struct vise_luau_ui_bridge_v1 {
    uint32_t size;
    void *ctx;

    int (VISE_CALL *begin_window)(
        void *ctx,
        const char *title,
        float x,
        float y,
        float w,
        float h,
        uint32_t flags);
    void (VISE_CALL *end_window)(void *ctx);

    void (VISE_CALL *text)(void *ctx, const char *text);
    int (VISE_CALL *button)(void *ctx, const char *label);
    int (VISE_CALL *checkbox)(void *ctx, const char *label, int *in_out_checked);
    int (VISE_CALL *slider_float)(
        void *ctx,
        const char *label,
        float *in_out_val,
        float min_v,
        float max_v);
    int (VISE_CALL *slider_int)(
        void *ctx,
        const char *label,
        int *in_out_val,
        int min_v,
        int max_v);
    void (VISE_CALL *separator)(void *ctx);
    void (VISE_CALL *same_line)(void *ctx);

    void (VISE_CALL *push_color)(
        void *ctx,
        uint32_t target,
        float r,
        float g,
        float b,
        float a);
    void (VISE_CALL *pop_color)(void *ctx, int count);

    void (VISE_CALL *draw_rect)(
        void *ctx,
        float x,
        float y,
        float w,
        float h,
        float r,
        float g,
        float b,
        float a,
        float rounding);
    void (VISE_CALL *draw_text)(
        void *ctx,
        float x,
        float y,
        const char *text,
        float r,
        float g,
        float b,
        float a);
    void (VISE_CALL *draw_line)(
        void *ctx,
        float x1,
        float y1,
        float x2,
        float y2,
        float r,
        float g,
        float b,
        float a,
        float thickness);
    int (VISE_CALL *draw_image)(
        void *ctx,
        const char *path,
        float x,
        float y,
        float w,
        float h,
        float r,
        float g,
        float b,
        float a);

    /* Appended. Hosts older than custom fonts omit these; check
     * size >= offsetof(field) + sizeof(field) before calling. */
    uint32_t (VISE_CALL *load_font)(void *ctx, const char *path, float size_px);
    int (VISE_CALL *push_font)(void *ctx, uint32_t font_id);
    void (VISE_CALL *pop_font)(void *ctx);
    void (VISE_CALL *measure_text)(
        void *ctx,
        const char *text,
        uint32_t font_id,
        float *out_w,
        float *out_h);
    void (VISE_CALL *draw_text_ex)(
        void *ctx,
        float x,
        float y,
        const char *text,
        float r,
        float g,
        float b,
        float a,
        uint32_t font_id);

    /* Appended for live streaming RGBA8 canvases and clipped phone/HUD layout.
     * Check size >= offsetof(field) + sizeof(field) before calling. */
    uint32_t (VISE_CALL *create_canvas)(void *ctx, uint32_t width, uint32_t height);
    int (VISE_CALL *update_canvas)(
        void *ctx,
        uint32_t canvas_id,
        const uint8_t *rgba,
        size_t byte_len,
        uint32_t stride_bytes);
    int (VISE_CALL *draw_canvas)(
        void *ctx,
        uint32_t canvas_id,
        float x,
        float y,
        float w,
        float h,
        float r,
        float g,
        float b,
        float a);
    void (VISE_CALL *destroy_canvas)(void *ctx, uint32_t canvas_id);
    void (VISE_CALL *get_viewport_size)(void *ctx, float *out_w, float *out_h);
    void (VISE_CALL *push_clip_rect)(void *ctx, float x, float y, float w, float h);
    void (VISE_CALL *pop_clip_rect)(void *ctx);
    void (VISE_CALL *draw_rect_outline)(
        void *ctx,
        float x,
        float y,
        float w,
        float h,
        float r,
        float g,
        float b,
        float a,
        float rounding,
        float thickness);
} vise_luau_ui_bridge_v1;

/* Bind or clear the optional host UI bridge. Passing NULL clears the bridge.
 * Thread-safe with respect to host ticks and UI dispatch. */
typedef vise_status_t (VISE_CALL *vise_luau_set_ui_bridge_fn)(
    const vise_luau_ui_bridge_v1 *bridge);

#define VISE_LUAU_SET_UI_BRIDGE \
    VISE_PLUGIN_ENTRY_LINKAGE VISE_PLUGIN_EXPORT vise_status_t VISE_CALL vise_luau_set_ui_bridge

/* Bind or clear the native Game UI table (vise/game_ui.hpp). The core passes
 * its table after it verified the game's code; NULL clears it. Until a table
 * is bound, every vise.gameui call returns false and an error string. */
typedef vise_status_t (VISE_CALL *vise_luau_set_gameui_bridge_fn)(
    const vise_gameui_api_v1 *bridge);

#define VISE_LUAU_SET_GAMEUI_BRIDGE \
    VISE_PLUGIN_ENTRY_LINKAGE VISE_PLUGIN_EXPORT vise_status_t VISE_CALL \
        vise_luau_set_gameui_bridge

/* Invoke registered vise.ui.on_menu (when overlay_open != 0) and vise.ui.on_hud
 * (every frame) callbacks across all loaded scripts on the render thread.
 * Thread-safe with respect to script ticks; vise.native.call remains unavailable
 * inside UI callbacks. */
typedef vise_status_t (VISE_CALL *vise_luau_dispatch_ui_fn)(int overlay_open);

#define VISE_LUAU_DISPATCH_UI \
    VISE_PLUGIN_ENTRY_LINKAGE VISE_PLUGIN_EXPORT vise_status_t VISE_CALL vise_luau_dispatch_ui

#ifdef __cplusplus
}
#endif

#endif
