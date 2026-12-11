# GameUI framework

`scripts/lib/game_ui.luau` is one small facade over the title's own UI surfaces:
the interaction prompt, the hint box, the vertical list menu, text labels,
minimap blips and map points of interest, and read-only radio state, plus the
VISE overlay image and WAV APIs when the build has them.

It is honest about the boundary. Everything below marked **Luau** works today
with the natives VISE already exposes. Everything marked **Native** needs the
future `vise.gameui` bridge described at the end; the facade exposes the same
call shape now and returns a clear `"native bridge not installed"` until then.
No addresses, hooks or guessed natives are added here.

- Quickstart: [below](#quickstart)
- Surface status: [surface matrix](#surface-matrix)
- Full API and provider contract: [API](#api)
- Limits and roadmap: [limits](#limits) and [roadmap](#roadmap)

---

## Quickstart

Put `game_ui.luau` (with `prompt_helpers.luau` and `list_menu_helpers.luau`) in
`scripts/lib/`, then:

```luau
local GameUI = require("game_ui")
local shown = false

-- Call once per tick. It polls live prompts, the list menu and any bridge.
vise.on_tick(function(_dt)
    GameUI.update()

    if shown or not vise.native.available() then
        return
    end
    shown = true -- first tick with natives; the game is in play

    -- The game's hint box (the one notice kind usable without the bridge).
    GameUI.hint("CRATE", "Press A to open it.")

    -- A world interaction prompt with a callback on the tick it is pressed.
    GameUI.prompt_at(120.5, -440.0, 14.2, "OPEN CRATE", function(prompt)
        GameUI.hint("CRATE", "It is open.")
    end)

    -- A page: hint + title list, one callback per pick.
    GameUI.ask({
        title = "CRATE",
        body = "What do you want to do?",
        options = { "Open", { text = "Locked", enabled = false }, "Leave" },
        on_select = function(index, label)
            GameUI.hint("CRATE", string.format("Picked %d: %s", index, tostring(label)))
        end,
    })
end)
```

Call these inside the tick (or from a hotkey handled in the tick), not at load
time: even the Luau surfaces call natives. `GameUI.update` is a no-op offline;
`GameUI.hint`/`prompt`/`menu` return their reason instead of erroring.

`GameUI.close_all()` removes the prompts, list menu, bridge objects, blips and
labels this module made. Call it when the mod turns off.

A runnable demo is
[`scripts/examples/game_ui_tour.luau`](../scripts/examples/game_ui_tour.luau)
(F7).

---

## Surface matrix

`GameUI.capabilities` reports the live answer at script load and again on every
`GameUI.update()`. A value is `"luau"` (works through the existing VISE natives),
`"native"` (the `vise.gameui` bridge supplies it), or `false` (not available).
A surface is `"native"` only when its complete provider set is present; a
partial bridge shows up in the detailed keys (`phone_apps`, `settings_rows`, ...).

| Surface | Usable today | Needs native bridge | Handbook |
| :--- | :--- | :--- | :--- |
| Hint box (`hint`, `notice("hint")`) | **Luau** | - | 7 |
| Notice kinds `tip`, `toast`, `banner`, `big`, `card`, `choice` | - | **Native** (`notice`) | 7 |
| HUD message types/cards (`hud.show`, `hud.clear`, `hud.status`, `hud.empty`) | - | **Native** | 7 |
| Interaction prompt (`prompt`, `prompt_at`, `prompt_on`) | **Luau** | Optional (`prompt`) | 4 |
| Interaction group / menu beside a thing (`group`) | - | **Native** | 4 |
| List menu (`menu`, `close_menu`, `is_menu_open`) | **Luau** | Optional (`menu`) | 5 |
| Hint + list page (`ask`) | **Luau** | Optional (`ask`) | 4, 5 |
| Own page in the title UI (`page`, `close_page`) | - | **Native** | 3 |
| Own Scaleform movie (`movie`, `close_movie`) | - | **Native** | 3 |
| Phone apps/grid (`phone.app`, `phone.open`) | - | **Native** | 6 |
| Phone reminders (`phone.reminder`) | - | **Native** | 6 |
| WhatUp/messages (`phone.message`) | - | **Native** | 6 |
| Social feed/posts (`phone.post`) | - | **Native** | 6 |
| Phone wallpaper (`phone.wallpaper`) | - | **Native** | 6 |
| Phone pictures (`phone.picture`) | - | **Native** | 6 |
| Pause rows (`pause.row`, `pause.remove`) | - | **Native** | 5 |
| Settings rows/sections (`settings.row`, `settings.section`) | - | **Native** | 5 |
| Radio read (`radio.station`, `radio.genre`) | **Luau** | - | 9 |
| Radio station/tile (`radio.add_station`, `radio.set_tile`) | - | **Native** | 9 |
| Text labels (`set_label`, `label`, `clear_label`) | **Luau** | - | - |
| Minimap blips (`blip`, `remove_blip`) | **Luau** | - | 10 |
| Map categories and POIs (`map.*`) | **Luau** | - | 10 |
| Overlay image (`image`) | **Luau**, if this build has `vise.ui.draw_image` | - | 8 |
| Overlay sound (`sound`) | **Luau**, if this build has `vise.audio.play` | - | 9 |

Without the bridge `capabilities.notice` is `false` (the six notice kinds are
not installed) and `capabilities.hint` is `"luau"`; with it, `capabilities.notice`
is `"native"` while `capabilities.hint` stays `"luau"`. That is deliberate: the
hint box is not the tip/toast/banner/big/card/choice family and the native table
has no hint kind. The detailed capability keys are
`notice_kinds`, `phone_apps`, `phone_reminders`, `phone_messages`, `phone_feed`,
`phone_wallpaper`, `phone_pictures`, `pause_rows`, `settings_rows` and
`radio_stations`. `capabilities.map` is `"luau"` while the blip natives are
available and `false` otherwise.

### Why these surfaces need a bridge

The phone, radio wheel, pause menu, Settings app, HUD message manager and own
pages are not script commands with a safe public surface. The handbook shows
them as title UI-manager objects, data-bound app trees, retained widget lists or
Scaleform pages reached by hooks inside the game's UI code. Driving them from
Luau would mean adding addresses, struct layouts and code patches, and testing
them in-game; that is reverse-engineering work for a separate native PR, not
something this facade can fake. The bridge boundary below is what that PR would
implement.

---

## API

All facade calls are ordinary dot calls (prompt handles use `handle:method`).
`GameUI.hint` is `GameUI.notice` with the hint kind; `GameUI.label` is
`GameUI.set_label`.

### Core

| Call | Returns | Notes |
| :--- | :--- | :--- |
| `GameUI.capabilities` | table | `"luau"`, `"native"` or `false` per surface; refreshed on `update`. |
| `GameUI.update()` | - | Polls prompts and the list menu once, calls a bridge's `update`, and runs callbacks on this tick. |
| `GameUI.close_all()` | - | Bridge `close_all`, then prompts, menu, blips and labels this module made. |

`GameUI.update` must be called once per `vise.on_tick`. It is re-entrancy safe:
a callback may open or close a menu or a prompt. It uses one menu and one hint
at a time, as the title does.

### Notices and the hint box

```luau
GameUI.notice(kind, title, body, opts?) -> id | false?, err?
GameUI.hint(title, body, seconds?) -> id | false?, err?
```

`kind` is `"hint"`, `"tip"`, `"toast"`, `"banner"`, `"big"`, `"card"` or
`"choice"`. Without the bridge only `"hint"` works, through
`VISE::_SHOW_HINT`; every other kind returns `false, "native notice types not
installed"`. `opts` is `{ seconds?, picture?, answers?, category? }` and is
passed to the bridge unchanged: `picture` is an image path for `card`,
`answers` is 1..4 `string` or `{ text = ..., enabled = ..., hold_ms = ... }`
rows for `choice`, and `category` is an optional joaat filter.

The hint is UTF-8, at most 255 bytes per buffer, with no control characters.
`seconds` is 0..60 (0 means leave it up); the hint default is 6. `ask` uses 8.
There is no unverified "clear hint" native, so a hint left up is allowed to
expire; `close_all` does not force it away.

### Interaction prompts

```luau
GameUI.prompt(opts) -> handle?, err?
GameUI.prompt_at(x, y, z, text, on_press?) -> handle?, err?
GameUI.prompt_on(entity, text, offset?, on_press?) -> handle?, err?
GameUI.group(opts) -> handle?, err?
```

`opts` is `{ text = string, at = { x, y, z } | entity = <16-byte handle>,
offset = { x, y, z }?, on_press = function(handle)? }`. Give `at` or `entity`,
not both. A world point cannot be `0, 0, 0`. `on_press` runs from
`GameUI.update` on the tick the game reports the press.

A handle has:

```luau
handle:remove() -> boolean, err?
handle:set_text(text) -> boolean, err?
handle:exists() -> boolean
```

A prompt belongs to the game script VISE was ticking in; when it disappears
(for example on a save load) `exists` turns false and `update` drops it. Remove
your prompts when the mod turns off.

`group` is the title's interaction menu beside a thing. It takes
`{ heading, at | entity, offset?, options = { { text, enabled?, on_select } },
on_cancel? }`. It is bridge-only: without `vise.gameui.group` it returns
`nil, "native interaction groups not installed"`.

### List menu and pages

```luau
GameUI.menu(rows, opts) -> boolean, err?
GameUI.close_menu()
GameUI.is_menu_open() -> boolean
GameUI.ask(opts) -> boolean, err?
```

Rows are 1..12 of:

- a string of your words,
- a game text label as its joaat number,
- `{ text = words_or_label, enabled = false }` for a greyed row.

`opts` is `{ highlight?, stay_open?, on_select, on_cancel? }`. `on_select`
receives `(row, label)` once per pick; `label` is the original string or label
hash. `on_cancel` runs on B. A pick closes the menu unless `stay_open` is true.
`"blocked"` (A on a greyed row) is ignored by the facade.

`ask` adds a hint (default 8 seconds) above the menu:

```luau
GameUI.ask({
    title = "GARAGE",
    body = "Choose a car.",
    seconds = 8,
    options = { "Sedan", { text = "Locked", enabled = false }, "Leave" },
    on_select = function(index, label) ... end,
    on_cancel = function() ... end,
})
```

`on_select` is called once. On cancel, the hint is left to expire.

Only the title's one HUD list exists: `menu` replaces a list this module has
open, and the game cannot tell us if another script replaced ours. Close your
list when the reason for it goes away. No native reads the highlight back, so
`list_menu_helpers` follows the d-pad itself.

### Own pages and movies

```luau
GameUI.page(opts) -> id?, err?
GameUI.close_page(id) -> boolean, err?
GameUI.movie(opts) -> id?, err?
GameUI.close_movie(id) -> boolean, err?
```

Bridge-only. `page` is the title's alert screen: heading, literal body, 1..5
buttons and one of its six backgrounds, drawn by the title. `movie` is a
Scaleform movie and is not installed yet. `page` takes
`{ id?, title?, body?, buttons?, priority?, background?, on_button? }`; buttons
are labels (or `{ text = ... }`), `background` is 1..6 (0 = none), and
`on_button(slot)` gets the pressed slot 1..5; the page closes on that press.
`movie` takes `{ name, x?, y?, w?, h?, on_close? }`. `movie` returns
`"native movies not installed"` today.

### HUD messages

```luau
GameUI.hud.show(kind, title, body, opts?) -> id | false?, err?
GameUI.hud.clear(id) -> boolean, err?
GameUI.hud.status(id) -> "queued" | "shown" | "done" | nil, err?
GameUI.hud.empty() -> boolean, err?
```

Bridge-only for the HUD message manager's types and cards. `hud.show("hint", ...)`
falls back to the hint box, the same as `GameUI.hint`.

### Phone (bridge-only)

```luau
GameUI.phone.app(opts) -> id?, err?
GameUI.phone.open(app) -> boolean, err?
GameUI.phone.reminder(opts) -> id?, err?
GameUI.phone.message(opts) -> id?, err?
GameUI.phone.post(opts) -> id?, err?
GameUI.phone.wallpaper(opts_or_path) -> boolean, err?
GameUI.phone.picture(opts) -> id?, err?
GameUI.phone.remove(kind, id) -> boolean, err?
```

`kind` for `remove` is `"app"`, `"reminder"`, `"message"`, `"post"` or
`"picture"`. Option shapes are in the provider contract below.

### Pause and Settings (bridge-only)

```luau
GameUI.pause.row(opts) -> id?, err?
GameUI.pause.remove(id) -> boolean, err?
GameUI.settings.row(opts) -> id?, err?
GameUI.settings.section(opts) -> id?, err?
GameUI.settings.remove(id) -> boolean, err?
```

### Radio

```luau
GameUI.radio.station() -> u32?, err?    -- AUDIO::_GET_PLAYER_RADIO_STATION_HASH
GameUI.radio.genre() -> i32?, err?      -- AUDIO::GET_PLAYER_RADIO_STATION_GENRE
GameUI.radio.add_station(opts) -> id?, err?
GameUI.radio.remove_station(id) -> boolean, err?
GameUI.radio.set_tile(station, opts) -> boolean, err?
```

Read is Luau and works now. Adding a station, its name/tile, or its track list is
bridge-only: 1.0.2.1 has no string station setter in the exposed native set.

### Labels, blips, image and sound

```luau
GameUI.set_label(label, words) -> boolean, err?   -- label: name or joaat
GameUI.clear_label(label) -> boolean
GameUI.label = GameUI.set_label

GameUI.blip(opts) -> id?, err?
GameUI.remove_blip(id) -> boolean

GameUI.image(path, x, y, w, h, r, g, b, a) -> boolean
GameUI.sound(path) -> boolean
```

`set_label` words are 1..255 bytes, no control characters. Words stay until
cleared or the game exits; `close_all` clears labels this module set.

`blip` takes exactly one of `coords = { x, y, z }` or `entity = <16-byte
handle>`, plus optional `style` (default `0x85C4987B`), `color`, `sprite` and
`scale`. `color`/`sprite` are joaat hashes. `remove_blip` passes the id through a
4-byte buffer because `MAP::REMOVE_BLIP` takes an `i32*` out-ref and zeroes it.
`MAP::REMOVE_BLIP` only removes a blip the calling game script made, and VISE's
ticks run under more than one script. A blip the game left in place on the
tick of the call is tried again on every `GameUI.update` and goes on the next
tick under the script that made it, so `remove_blip`, `map.remove_poi` and
`map.clear` answer `true` for it. A script that unloads before that tick
leaves the blip on the map.

`image` draws through `vise.ui.draw_image` from a `vise.ui.on_hud` /
`vise.ui.on_menu` callback, not from the tick. `sound` calls `vise.audio.play`.
Both return `false` when this build does not have the API.

### Map: categories, POIs and blips

```luau
GameUI.map.blip(coords, opts?) -> id?, err?
GameUI.map.remove_blip(id) -> boolean, err?
GameUI.map.category(name, opts?) -> boolean, err?
GameUI.map.poi(name, coords, category, opts?) -> id?, err?
GameUI.map.remove_poi(id) -> boolean, err?
GameUI.map.clear(category?) -> boolean, err?
GameUI.map.list_categories() -> { string }
GameUI.map.list_pois() -> { { id, name, coords, category } }
GameUI.map.open() -> boolean, err?
GameUI.map.close() -> boolean, err?
```

`map.blip` is `GameUI.blip` with `coords` first; `opts` takes the same
`style`, `color`, `sprite` and `scale` hashes. `map.category` registers or
overrides a category: `label` (a game text label name or hash), `sprite`,
`style`, `colour` (also accepted as `color`) and `scale`. Fields left out keep
their current value. `map.poi` names a point in a category; `opts.label`
overrides the category label and `opts.persist` (default `true`) saves it.

Built-in categories and their verified hashes:

| Category | Style | Colour | Sprite |
| :--- | :--- | :--- | :--- |
| `shops` | `BLIP_STYLE_WAYPOINT` `0x85C4987B` | `COLOR_YELLOW` `0x96085F9C` | none |
| `services` | `BLIP_STYLE_WAYPOINT` `0x85C4987B` | `COLOR_WHITE` `0x41DD2EAF` | none |
| `activities` | `BLIP_STYLE_WAYPOINT` `0x85C4987B` | `COLOR_RED` `0x333FC632` | none |
| `collectibles` | `BLIP_STYLE_WAYPOINT` `0x85C4987B` | `COLOR_YELLOW` `0x96085F9C` | none |
| `custom` | `BLIP_STYLE_WAYPOINT` `0x85C4987B` | `COLOR_WHITE` `0x41DD2EAF` | none |

`BLIP_STYLE_WAYPOINT` is the player waypoint style the game loads from its map
metadata (read from `[g_minimapMgr+0x118]`); it is the one style proven to draw
a world marker. `BLIP_STYLE_NORTH` is the radar compass and
`BLIP_STYLE_DEBUG_PINK` is debug-only: both return a handle but draw nothing.
The three colours were read out of the binary (passed to
`HudColorMgr::GetColorByHash`). No shop, service or activity sprite hash is
verified in 1.0.2.1; the only verified sprites are the four compass sprites
(`BLIP_COMPASS_NORTH` `0xE6BBF69D`, `..._SOUTH` `0xD2A0A319`, `..._EAST`
`0xB1974EAE`, `..._WEST` `0x490F931E`). Those are not POI icons, so the built-in
categories set no sprite. Pass your own verified hash to `map.category` if you
have one.

Verified blip natives used or documented (build 1.0.2.1):

| Native | Hash | Signature | Use |
| :--- | :--- | :--- | :--- |
| `MAP::BLIP_ADD_FOR_COORDS` | `0x09692FFDAAB262AC` | `u32,v3->i32` | blip at a point |
| `MAP::BLIP_ADD_FOR_ENTITY` | `0x2591839EDC08B3D0` | `u32,h,u32,i32,v3,b->i32` | blip on an entity |
| `MAP::BLIP_ADD_FOR_RADIUS` | `0x15C345EFBC2ED6F4` | `u32,v3,f32,b->i32` | radius blip (not used) |
| `MAP::REMOVE_BLIP` | `0xB8555AB50D3C3625` | `u64->` | 4-byte out-ref |
| `MAP::DOES_BLIP_EXIST` | `0xBF7F4C4E327D05E8` | `i32->b` | re-add check at the origin |
| `MAP::GET_BLIP_COORDS` | `0x684259FCDFE3CE68` | `i32->v3` | re-add check |
| `MAP::SET_BLIP_SPRITE` | `0xF812ADA38B08B2CD` | `i32,u32,b->` | sprite hash |
| `MAP::_BLIP_SET_STYLE` | `0x67B53D6E12269B48` | `i32,u32->b` | style hash |
| `MAP::_BLIP_OVERRIDE_COLOUR` | `0xB8122E322D15FD34` | `i32,b,i32->b` | colour hash |
| `HUD::SET_BLIP_SCALE` | `0x84D05DA82C78BBE9` | `i32,f32->b` | scale |
| `MAP::_BLIP_SET_TEXT_BY_HASH` | `0xDDBB343E2839E45E` | `i32,u32->` | name/label |
| `MAP::_BLIP_OVERRIDE_FLASHING` | `0x432C7F795B63E048` | `i32,b,b->b` | flashing (not used) |
| `MAP::_PLAYER_ADD_ROUTE_TO_BLIP` | `0x0CC0B6F6B3F609C7` | `i32,i32->` | route (not used) |
| `MAP::_SET_VERTICAL_INDICATOR_ON_BLIP` | `0xB4FE99E6417FB9C0` | `i32,b->b` | short range (not used) |

`opts.label` is a game text label, not free text: the label hash goes through
`_BLIP_SET_TEXT_BY_HASH`, so arbitrary words show nothing unless the title
already has that label. `GameUI.set_label` can only rewrite labels the game
already has.

Custom POIs (default `persist = true`) are saved as JSON under the
`gameui_map_pois` key in `vise.storage`, at most 128. Coordinates and names are
validated before anything reaches a native. Saved POIs reload when
`game_ui.luau` is required and are added when natives are available.
`GameUI.update` checks their blips (about every 30 updates) with
`MAP::GET_BLIP_COORDS` and re-adds the missing ones, which covers a save load
or a world that comes back. `MAP::DOES_BLIP_EXIST` answers only for blips the
calling game script made, and VISE's ticks run under more than one script, so
it is asked only for a blip at `0, 0, 0`, which `GET_BLIP_COORDS` cannot tell
from a missing one. Only POIs are re-added, because their coords are
stored; a plain `GameUI.blip` stays the caller's to keep or remove.
`GameUI.close_all` removes the live blips but keeps the saved entries so they
return on the next load; `map.clear` deletes them.

`map.open` and `map.close` return `false` with a reason. There is no verified
way to open just the Map screen: the pause menu launches app `0x8646B488`, and
`UIAPPS::_PUSH_UI_NAVIGATION` takes a 20-byte navigation request, not an app
hash. `UIAPPS::_CLOSE_ALL_UIAPPS` is verified but closes every UI app, so it is
not used here.

---

## Native bridge contract (`vise.gameui`)

The future bridge exposes a plain table at `vise.gameui`. The facade reads the
table on every call; a bridge added later is picked up on the next `update`.
Every field is optional. A function is dot-called with exactly the arguments
shown and returns `(id, err?)` or `(ok, err?)`. `err` is a string when it fails.
The bridge must not throw; if it does, the facade catches it and returns the
error text.

| Provider function | Arguments | Returns |
| :--- | :--- | :--- |
| `notice(kind, title, body, opts)` | `kind` is `hint` or one of the six notice kinds; `opts = { seconds?, picture?, answers?, category? }` | `id, err?` |
| `hud_show(kind, title, body, opts)` | same as `notice` | `id, err?` |
| `hud_clear(id)` | message id | `ok, err?` |
| `hud_status(id)` | message id | `"queued"`, `"shown"` or `"done"`, err? |
| `hud_empty()` | - | `bool, err?` |
| `prompt(opts)` | `{ text, at = {x,y,z} or entity, offset?, on_press? }` | `handle, err?` |
| `group(opts)` | `{ heading, at or entity, offset?, options = { { text, enabled?, on_select } }, on_cancel? }` | `handle, err?` |
| `menu(rows, opts)` | same rows/options as `GameUI.menu` | `bool, err?` |
| `menu_close()` | - | `bool, err?` |
| `menu_open()` | - | `bool` |
| `ask(opts)` | same options as `GameUI.ask` | `bool, err?` |
| `page_show(opts)` | `{ id, title?, movie?, picture?, on_close? }` | `id, err?` |
| `page_close(id)` | page id | `bool, err?` |
| `movie_play(opts)` | `{ name, x?, y?, w?, h?, on_close? }` | `id, err?` |
| `movie_close(id)` | movie id | `bool, err?` |
| `phone_app(opts)` | `{ id, label, icon?, on_select? }` | `id, err?` |
| `phone_open(app)` | app id | `bool, err?` |
| `phone_reminder(opts)` | `{ title, body, icon?, due? }` | `id, err?` |
| `phone_message(opts)` | `{ conversation, sender, body, picture? }` | `id, err?` |
| `phone_post(opts)` | `{ author, body, picture? }` | `id, err?` |
| `phone_wallpaper(opts)` | `{ path }` or a path string | `bool, err?` |
| `phone_picture(opts)` | `{ path, name? }` | `id, err?` |
| `phone_remove(kind, id)` | `kind` is `app`, `reminder`, `message`, `post` or `picture` | `bool, err?` |
| `pause_row(opts)` | `{ text, on_select?, enabled?, section? }` | `id, err?` |
| `pause_remove(id)` | row id | `bool, err?` |
| `settings_row(opts)` | `{ section, label, kind = toggle/choice/slider, value?, on_change? }` | `id, err?` |
| `settings_section(opts)` | `{ title, icon? }` | `id, err?` |
| `settings_remove(id)` | row/section id | `bool, err?` |
| `radio_add_station(opts)` | `{ name, genre?, icon?, tracks? }` | `id, err?` |
| `radio_remove_station(id)` | station id | `bool, err?` |
| `radio_set_tile(station, opts)` | station id, `{ picture?, label? }` | `bool, err?` |
| `update()` | - | - |
| `close_all()` | - | - |

A provider prompt/group handle must have `remove()`, `set_text(text)` and
`exists()` with the same meanings as the Luau handle. Prompt/menu/ask callbacks
are invoked by the provider, from `provider.update()`; `GameUI.update()` calls
that once per tick and wraps it in `pcall`. `provider.close_all()` must remove
every provider object the mod made, the way `GameUI.close_all()` removes the
Luau ones.

The facade does not route blips, labels, image or sound through the provider:
those already have working VISE APIs.

### Native adapter

`scripts/lib/game_ui_native.luau` maps the real `vise.gameui` table (HUD
notices, HUD types, groups, pages, phone, pause, Settings and radio) to the
provider contract above. The facade's `provider()` builds it on every call; it is used
only while `vise.gameui.available()` is true and the expected native functions
are present, so offline or partial hosts keep the Luau fallbacks unchanged.
Notice kinds, HUD types, groups, pages, phone entries, pause rows, Settings
sections/rows and radio stations/tiles are native when the bridge is there.

What stays Luau even with the bridge:

- **Hint box and `hint` fallbacks.** The native table has no hint kind, so
  `GameUI.hint`, `notice("hint")` and `hud.show("hint")` keep using
  `VISE::_SHOW_HINT`.
- **Interaction prompts with `at` or `entity`.** The native prompt is drawn at
  the player only, so `prompt`, `prompt_at` and `prompt_on` keep the Luau
  helper; `capabilities.prompt` stays `"luau"`.
- **List menu and `ask`.** No native list reader exists, so the title list menu
  stays Luau.

Native limits the adapter reports instead of faking: a group choice cannot be
`enabled = false`, a group cannot change its text after opening, a group has no
cancel signal (so `on_cancel` does not fire), pause/Settings rows do not report
presses or changes and Settings rows are label-only, phone apps cannot be
opened and only apps can be removed, and a HUD message has no status read.
Group positions (`at`/`entity`) are ignored because the native prompt is at the
player. `opts.category` is documented as ignored: the native record picks its
own category. Fields with no native counterpart are ignored too: pause row
`section`, station `genre`/`tracks`, tile `label`, phone reminder `due`/`icon`
and message `picture`. A picture path is loaded with `picture_load` only when
that native phase is present; otherwise pass an already loaded picture key, or
the call returns a reason. Phone pictures have no native remove, so the adapter
mints an id for the facade and `phone.remove("picture", id)` returns a reason.

---

## Behavior notes

- **One hint, one menu.** The title has one hint box (type 7) and one HUD list.
  A new hint replaces the old one; a new menu replaces the open list.
- **Callbacks run on the tick.** `on_press`, `on_select` and `on_cancel` are
  invoked from `GameUI.update`, not from a native. A callback may open or close
  another prompt or menu; the facade clears the event it is handling first, so
  a new menu survives the callback.
- **Prompt lifecycle.** A prompt is owned by the game script VISE is ticking in
  and disappears on a save load. `update` drops prompts whose `exists()` is
  false. Remove your own prompts when the mod turns off; VISE has no unload
  hook.
- **Offline.** `vise.native.available()` is checked before every native.
  Offline, prompts/menus/hints/labels/blips return their reason; `update` is a
  no-op; image/sound return `false` if the build lacks them.
- **Hot reload.** No natives at load time. A hot reload leaves old prompts and
  a menu behind until `close_all` runs in the new version or the next save
  load; call `GameUI.close_all()` from `vise.on_unload` when available.
- **Text bytes.** Every title text is UTF-8, at most 255 bytes, with no control
  characters. The facade rejects the call before a native sees it.
- **Menu rows of your words** borrow labels from `ListMenu.LABEL_POOL` while the
  list is open. One label per row; long or changing words fill VISE's 64 KiB
  text store, so keep row words fixed.

---

## Native vs overlay

`GameUI` draws nothing itself. The hint box, the list menu, prompts, labels and
blips are the title's own UI surfaces, so they look and place themselves like
the game. `image` and `sound` are the exception: they use VISE's overlay and
WinMM APIs, are screen-space, and need an overlay/image/sound-capable build.

The bridge surfaces will still be the title's UI (pages, HUD cards, phone
pages, pause and Settings rows, the radio wheel), not an imitation drawn on the
VISE overlay.

---

## Limits

- List menu: at most 12 rows, about three visible at a time; the title's list
  only. No mouse focus.
- Hint: 255 bytes per title/body, one type-7 box at a time; no verified clear
  native, so let it expire.
- One menu; another script or a save load can replace it without notice.
- Interaction prompts: 255 bytes, no control characters; a prompt needs the
  profile's `hooks.interaction_text` for words.
- Labels: 255 bytes; one label can be lent to one menu row at a time.
- Blips: styles, colours and sprites are joaat hashes; `remove_blip` zeroes a
  4-byte out-ref.
- Map POIs: at most 128 saved; a `label` must be a game text label, and the
  built-in categories have no sprite because no POI sprite hash is verified.
- Radio: read-only in Luau. No string station setter in the exposed 1.0.2.1
  natives.
- Notice kinds, HUD types/cards, groups, pages, movies, phone, pause, Settings
  and radio stations are not available until the native bridge exists.
- `image`/`sound` only work on a build with `vise.ui.draw_image` /
  `vise.audio.play`; `image` must be called from a UI callback.
- No C++ changes, addresses or hooks are part of this framework.

---

## Roadmap

The bridge PRs follow the handbook's order, each tested in-game before the next:

1. **HUD messages/types** (`notice`, `hud.show/clear/status/empty`) - the HUD
   message manager and its 13 record types, including type 7 choice rows and
   type 12 cards.
2. **Prompts/groups** (`group`) - the title's interaction groups and their
   option rows.
3. **Pause/Settings rows** (`pause`, `settings`) - the pause app's row builder
   and the native Settings app's data-bound rows.
4. **Phone** (`phone`) - grid apps, reminders, WhatUp conversations, social
   feed posts, wallpaper and pictures.
5. **Radio wheel** (`radio.add_station`, `radio.set_tile`) - a station of ours
   and its wheel tile.
6. **Own Scaleform pages** (`page`, `movie`) - a page or movie of ours drawn by
   the title's UI pass.

Until then, `GameUI` keeps the same surface names and returns
`"native bridge not installed"` (or `"native notice types not installed"`) so a
mod can feature-detect with `GameUI.capabilities` and ship now.
