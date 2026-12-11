# Phone

[Back to the UI docs index](README.md)

## Phone

Phone surfaces are being landed in milestones. M0 (wallpaper) and M1 (one grid app) are live; the
rest answer **NOT_SUPPORTED** with argument validation in place. The phone is not native UI: its home
grid, reminders, WhatUp conversations, social feed and wallpaper are **script-heap objects owned by
the phone's script** (`cellphone` `0xC44A10D7`). The handbook's proven implementations hook the
script command stream and mutate those objects with the VM's type registration, GC handles and list
writes; VISE core has no general VM object writer, so calling a title constructor alone would produce
an unregistered object and no draw.

| Surface | State | Missing piece |
|---|---|---|
| `phone.app_add` / `app_remove` | implemented | One grid icon added inside the phone's fill window; remove takes only ours out. |
| `phone.reminder_add` | NOT_SUPPORTED | reminder item `0x3233D6B0` in the home object's list `+0x30` |
| `phone.message_send` | NOT_SUPPORTED | WhatUp `0xCBA665B2` conversation `0xE6AAEE78` and its message list |
| `phone.feed_post` | NOT_SUPPORTED | social app `0x09D28E26` / post `0x94B462FC` list |
| `phone.wallpaper_set` | implemented | Home object `+0x50` write and field notify; repeated at each open. |
| `phone.picture_set` | NOT_SUPPORTED | the same app-object picture fields |
| `phone.is_open` / `screen_rect` / `set_screen_rect` | implemented | Lock-free phone open state and normalized (`0..1`) phone screen rect calibration for custom apps and live canvases. |

Icons and wallpaper pictures are ready on the native side once the object layer exists: `picture_load`
returns an asset id and the asset override/gate above answers it. The Lua names, argument checks and
offline error paths are live.

### Phone script-object writer (M0: wallpaper)

The first phone milestone is live. It does not allocate and does not add a GC handle; it only writes
one 8-byte field into the object the phone's script already registered and tells the UI.

- **Home object.** `_REGISTER_OBJECT` (handler `0x044CCEE0`, RVA; `movabs 0xa6f162820ac173a1` at
  `+0x9e`) is detoured with a `NearHook` over its first 13 whole instructions (the next byte is a
  relative branch, so it must not move). A call whose name is `0x5AF9E133` and whose class
  `[object]` has type `0x910D6A0F` at `+0x18` gives the home object; VISE keeps the field base
  (`object + 8`, as field offsets are measured from `+8`) and clears it on
  `_DATABINDING_UNREGISTER_OBJECT` (handler `0x044CE460`, first 12 bytes).
- **Wallpaper field.** `home + 0x50` is the 64-bit picture key (`0x1DB2724F`). `phone.wallpaper_set`
  writes the key and calls the title's own field-notify implementation `0x141517F10` (RVA
  `0x01517F10`) on `&home+0x50`, under the scripts' UI lock `0x14AAD44E0`.
- **Repeat at each open.** The script rewrites `+0x50` from its own state as the phone opens, so a
  `NearHook` (first 13 bytes) on `_EVENTS_UI_NOTIFY_FIELD_CHANGED` (handler `0x044CC9A0`) notices
  `&home+0x50` after the script's own notification and writes our key back, then notifies again.
  The key is also re-applied when the home object registers.
- **Errors.** `NOT_SUPPORTED` when the phone symbols or the home object are absent; the wanted key is
  kept for the next open. `UNAVAILABLE` off the script thread or after a fault. No barrier is needed:
  the value is a raw 64-bit picture key, not a heap reference.
- **Diagnostics.** `phone.wallpaper_set` logs
  `game ui phone: wallpaper write key=0x... home=... ok|failed` (or `home=(null) queued`);
  `picture_load` logs `game ui picture: decoded first=#RRGGBBAA checksum=0x...` so a blank or white
  decode is visible; the asset override logs
  `game ui asset override: asset=0x... picture=0x... size=WxH` once per changed asset, so a run
  shows whether the home asks our key at all. These are user-call/open-time lines, not per-frame.

The name-table path (`0x149E24948`, lookup `0x1459D44B0`, binding `+0x4C8` handle) is documented in
the handbook but is not used: the registration hook yields the live object pointer directly, which
avoids relying on the runtime hash table and handle encoding. All phone symbols are byte-checked
(14/14) before any hook installs; a mismatch leaves the surface `NOT_SUPPORTED`.

### Phone grid app (M1: one icon)

The second milestone adds one icon of ours to the home grid. It allocates, so it does so **only inside
the phone's own fill window**.

- **Window and landing.** The grid list is `home+0x28` (storage at `list+8`, count `list+0x10`,
  changes `list+0x14`; storage length at `storage+0x8`, room at `storage+0xC`, elements from
  `storage+0x28`). A `NearHook` (first 13 bytes) on `_EVENTS_UI_NOTIFY_ARRAY_CLEARED` (handler
  `0x044CC860`) sees `&home+0x28` and opens the window. A `NearHook` (first 14 bytes) on
  `_CREATE_LOCALIZED_TEXT` (handler `0x037589B0`) sees the `0xA7853678` card text the script creates
  immediately after the grid and closes it; the hash is accepted in any of the three arguments.
  Nothing is allocated at any other time. A home registration never closes an open window: the script
  can clear the grid before it registers the (new) home on a reopen, and that clear is the only fill
  start available. A new home only marks every tracked app not-yet-added, so the pending app lands in
  the new grid at the fill end. An app added while the phone is closed stays tracked until the next
  clear + fill end. The unregister clears the window and the added flags.
- **Grid length.** The stock grid's storage length equals its used count (14 slots in room 16), not
  its capacity. Appending must only require `count < room`; the old `count < length` test refused
  every append to a filled grid, so the app stayed tracked but never landed. The append also grows
  `storage+0x8` to `max(length, count+1)` before the item allocation, so the parked element stays in
  the collector's scanned range.
- **Diagnostics.** The fill logs `grid clear field=... home=...` (and a near-home mismatch when the
  clear is on another field), `fill end args=...`, one `text during fill args=...` line per distinct
  call while the window is open, `app add id=... home=... pending fill=active|closed`,
  `app add id=... landing count=... room=... length=... template_icon=0x...`, `app add id=... landed`,
  and `app add id=... write failed at <step>` (step names: `grid read`, `grid full`, `wrapper alloc`,
  `wrapper park`, `array length`, `item alloc`, `live wrapper read`, `item fields`,
  `wrapper fields`, `field notify`, `item verify`, `count write`, `append notify`). The `landing` line
  prints the counts the append is about to write and the stock icon it clones.
- **Item layout (0x5E564F80, 0x20 bytes).** `+0x0` u32 app id (joaat of the name),
  `+0x4` u32 label text hash, `+0x8` u64 icon asset key (TxdStore/asset-override key, not a
  dictionary/texture pair or a text handle), `+0x10` u8 red-dot badge, `+0x11`/`+0x12` two bools not
  read by the UI. The rest is copied from the template. The stock keys are answered by the title's
  own asset table, so they need no gate. A picture of ours is the same kind of key and needs the
  picture gate (ready test and natural size), which this build leaves off; until then a custom icon
  may draw blank while the stock clone is visible.
- **Template.** The wrapper class must be `0x3300F2B0` and the item class `0x5E564F80`. The template
  is the last grid element that has a non-zero stock icon key (falling back to the last valid
  element), so cloning a trailing blank/dot element cannot make our app invisible. The wrapper class
  flags at `+0x6C` must show no finalizer or value-class bits, which is what keeps `new` in the
  nursery.
- **Write.** `new` is `0x1407CD470` (`new(out, class)`, whole prologue checked). The wrapper (the
  array's own element class) is allocated first and parked in `storage[count]` with the array store
  `0x143DFDBB0` (past the count, invisible). The item is allocated next; storing the item there first
  would make the collector scan it as a wrapper. Every address is re-read from the home object after
  each `new` because the heap may move; the live wrapper and item are read back from
  `storage[count]`. The template's 0x20 field bytes are copied, then the id (`+0x0`), label hash
  (`+0x4`), icon key (`+0x8`) and dot byte (`+0x10`, 0 for ours) are written. The wrapper's `+0x8`
  item and `+0x10` word (0 in the grid) are set, then the item is verified in the array by id before
  the count is committed.
- **Tell the UI.** Notifies in the script's order: item `+0x0`, `+0x8`, `+0x10`, `+0x4`, then count
  and changes +1, then `_EVENTS_UI_NOTIFY_ARRAY_APPENDED(&home+0x28)`. The four field notifies use
  `0x141517F10`; append uses `0x1444D1310`; all under the scripts' UI lock.
- **Bounds.** The list is not grown: `count < room` (the title's grid is 14 in room 16) and room is at
  most 64; the storage length is raised with the count, never used as a second capacity bound. The
  template scan is bounded by count (at most 64). `new_array` `0x140AEB590` is byte-checked but not
  called. `_REGISTER_TYPE` is not called (the script registers the type and fields at each open), and
  no GC handle is made (the notify makes its own). At most 8 apps of ours are tracked.
- **API.** `phone.app_add(name, label?, icon?)` returns a stable synthetic id (`0x4C415001..`) and
  deduplicates by `joaat(name)`. The label is a text-hook hash. The icon is a `picture_load` key the
  asset override answers; when it is 0 the template's stock icon key is kept, so the app draws a stock
  icon instead of an empty cell or a lone badge. The dot is 0. While the phone is open it returns
  `OK` (the app is queued and lands at the next grid clear); while the phone is closed it returns
  `UNAVAILABLE` and keeps the app for the next open. `phone.app_remove(id)` untracks it and, when the
  live list still holds that id, moves later elements down, nulls the last slot, decrements
  count/increments changes and calls `_EVENTS_UI_NOTIFY_ARRAY_REMOVED_AT` (`0x145E526E0`). It only
  ever removes a wrapper whose item id is ours.
- **Crash risk.** This is the first core path that writes the title's script heap. It is not run in
  game. Every write is gated by the home class/name, the wrapper and item class type hashes, list
  bounds and null checks, and the whole fill runs under the fault guard; one fault turns the phone
  surface off until restart. A wrong pointer that is still writable could corrupt a live script
  object rather than fault, so the class and bounds checks above are the real safety line. The home
  object is old and stable across openings per the handbook, but a collection could move the list
  storage; that is why every step re-reads it. Do not hold a pointer from one tick to the next.

### Custom Phone App UI & Live RGBA8 Canvas API

Mods can render either native-styled phone app pages or full-rate custom pixel framebuffers (60-144 FPS) directly inside GTA VI's phone screen region using the overlay bridge and `scripts/lib/phone_app.luau`:

- **Phone geometry & open state (`vise.gameui.phone`):**
  - `vise.gameui.phone.is_open()` returns `true` while the phone home object is registered (lock-free, safe from both `vise.on_tick` and `vise.ui.on_hud`).
  - `vise.gameui.phone.screen_rect()` returns the normalized `(x, y, w, h)` phone screen rectangle in `0..1` coordinates (defaults to `0.775, 0.445, 0.175, 0.485` for 16:9).
  - `vise.gameui.phone.set_screen_rect(x, y, w, h)` recalibrates the phone rect for ultrawide or custom aspect ratios.
- **Overlay primitives & live streaming textures (`vise.ui` and `vise_core_get_ui_bridge`):**
  - `vise.ui.viewport_size()` returns the active swap-chain dimensions `(w, h)` in pixels.
  - `vise.ui.push_clip_rect(x, y, w, h)` / `vise.ui.pop_clip_rect()` clip app widgets cleanly to the phone screen bezel (auto-balanced on callback exit or error).
  - `vise.ui.draw_rect_outline(x, y, w, h, r, g, b, a, rounding?, thickness?)` draws crisp borders and selection rings.
  - `vise.ui.canvas_create(width, height)` allocates a live RGBA8 streaming texture (1..1024 per axis, up to 16 active canvases; auto-destroyed on script reload/unload).
  - `vise.ui.canvas_update(id, buf, stride?)` copies RGBA8 pixels from a Luau `buffer` into the canvas staging buffer; the DX12 overlay flushes dirty canvases via persistently-mapped per-frame-slot `UPLOAD` ring buffers with zero per-frame allocations or GPU stalls.
  - `vise.ui.canvas_draw(id, x, y, w, h, r?, g?, b?, a?)` renders the live texture inside an active UI callback; `vise.ui.canvas_destroy(id)` frees it immediately.
  - Native C++ `.asi` plugins can access the exact same bridge via `vise_core_get_ui_bridge(&bridge, sizeof(bridge))` (defined in `core/include/vise/core_runtime.h`).
- **Luau Toolkit & Example:**
  - `local PhoneApp = require("phone_app")` (`scripts/lib/phone_app.luau`) provides `PhoneApp.screen_pixels()`, `PhoneApp.create_app(...)` (status bar, header, scrollable action/toggle/choice/uninstall rows, keyboard & gamepad navigation), and `PhoneApp.create_canvas(w, h)`.
  - See `scripts/examples/phone_app_arcade.luau` for a complete showcase combining a native-styled phone app launcher, in-app uninstall toggle, and a live 128x192 RGBA8 canvas mini-game clipped to the phone screen.
