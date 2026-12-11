# C ABI

[Back to the UI docs index](README.md)

## C ABI

`core/include/vise/game_ui.hpp`:

```c
typedef struct vise_gameui_api_v1 {
    uint32_t size;       /* sizeof(vise_gameui_api_v1) */
    uint32_t version;    /* VISE_GAMEUI_API_VERSION (1) */
    uint32_t available;  /* 1 when at least one surface verified */
    uint32_t reserved;
    void* ctx;

    vise_status_t (*status)(void* ctx, const char** out_text);

    vise_status_t (*notice_show)(void* ctx, int32_t kind, const char* title,
                                 const char* body, uint64_t picture_key,
                                 float seconds, const char* const* answers,
                                 uint32_t answer_count, uint32_t* out_id);
    vise_status_t (*notice_cancel)(void* ctx, uint32_t id);

    vise_status_t (*hud_show)(void* ctx, int32_t type, const char* title,
                              const char* body, uint64_t picture_key,
                              float seconds, const char* const* answers,
                              uint32_t answer_count, uint32_t* out_id);
    vise_status_t (*hud_poll)(void* ctx, uint32_t id, int32_t* out_answer);

    vise_status_t (*prompt_show)(void* ctx, const char* desc, uint32_t* out_id);
    vise_status_t (*prompt_pressed)(void* ctx, uint32_t id, int32_t* out_pressed);
    vise_status_t (*prompt_hide)(void* ctx, uint32_t id);

    vise_status_t (*group_show)(void* ctx, const char* heading,
                                const char* const* choices, uint32_t choice_count,
                                uint32_t* out_id);
    vise_status_t (*group_poll)(void* ctx, uint32_t id, int32_t* out_choice);
    vise_status_t (*group_close)(void* ctx, uint32_t id);

    vise_status_t (*picture_load)(void* ctx, const char* path, const char* name,
                                  uint64_t* out_key);
    vise_status_t (*picture_release)(void* ctx, uint64_t key);

    vise_status_t (*page_show)(void* ctx, const char* heading, const char* body,
                               const char* const* buttons, uint32_t button_count,
                               uint32_t priority, uint32_t background,
                               uint64_t* out_handle);
    vise_status_t (*page_close)(void* ctx, uint64_t handle);
    vise_status_t (*page_update)(void* ctx, uint64_t handle, const char* heading,
                                 const char* body);
    vise_status_t (*page_poll)(void* ctx, uint64_t handle, int32_t* out_slot);

    /* phone, pause/settings, radio ... */
} vise_gameui_api_v1;
```

Every function takes `ctx` first. `size` and `version` are checked before use. Text is
NUL-terminated UTF-8, at most 255 bytes, no control characters.

The struct only grows at its end. The newest entries, after `picture_bind`, are `game_atlas`
(the UI kit's atlas of the game's own font and button icons) and `texture_set_request` /
`texture_set_release` (the game's own texture sets); [pictures.md](pictures.md) describes them.

Notice kinds: `VISE_GAMEUI_NOTICE_TIP/TOAST/BANNER/BIG/CARD/CHOICE`. `picture_key` is an asset key
already present in the title's picture store (0 = none); only banner and card use it. `seconds <= 0`
takes the kind default (tip 7.5, toast 5, banner 4, big 4, card 5, choice 8); the maximum is 60.

`notice_show` and `hud_show` answer the title's message id. The record's ownership moves to the queue
when posted; a refused record is freed by the queue's own filter path, so the caller never frees it.
`answers` is used by type 7 only: each string becomes a prompt-manager prompt. `hud_poll` returns the
pressed answer as 1..4, or 0 while none is pressed; a type 7 notice with answers that runs out of
prompt support answers `NOT_SUPPORTED` before posting.

`notice_cancel` and `hud_poll` work on a table of up to 32 posted notices. The title ends a notice
by itself without reporting it, so a notice stays in the table until it is cancelled. When the
table is full, a new notice takes the place of the oldest one that holds no answer prompts, and
that one's id answers `NOT_FOUND` from then on. A choice that still waits for its answer holds
its prompts and never gives way, so later notices cannot take the answers off a choice that is
still up. It leaves the table when it is cancelled, or once its answer has been read and a newer
notice needs the place. If all 32 entries are choices waiting for an answer, a new notice is shown
but not put in the table: cancelling or polling it answers `NOT_FOUND`, and a new choice is shown
without answers. Cancel a choice that is no longer wanted. Cancelling a notice the title has
already ended is harmless: the title ignores a clear request for an id it no longer has.
