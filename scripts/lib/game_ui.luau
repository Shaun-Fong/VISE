--!strict
-- VISE GameUI (`scripts/lib/game_ui.luau`)
-- One small facade over the title's own UI surfaces for GTA VI 1.0.2.1
-- (VISE C ABI 1.1), with an optional native-provider contract for the surfaces
-- Luau cannot reach yet. Load it with `local GameUI = require("game_ui")`.
--
-- Usable today (Luau fallback):
--   hint/notice("hint")  the game's own hint box (VISE::_SHOW_HINT)
--   prompt               interaction prompts (prompt_helpers); groups need a bridge
--   menu/ask             the title's list menu (list_menu_helpers)
--   label                game text labels (VISE::_SET_TEXT_LABEL)
--   blip                 minimap blips (MAP::)
--   radio.station/genre  read-only radio state (AUDIO::)
--   image/sound          the VISE overlay image and WAV APIs, when this build has them
--
-- Native-bridge surfaces (routed by `game_ui_native` when `vise.gameui` is
-- there, and "not installed" otherwise):
--   notice kinds tip/toast/banner/big/card/choice, HUD message types/cards,
--   interaction groups, own pages, phone entries, pause rows, Settings rows/
--   sections, and adding radio stations or their wheel tiles.
--   The hint box, list menu, movie, prompt at/entity and labels stay Luau.
--
-- Call `GameUI.update()` once per `vise.on_tick` and `GameUI.close_all()` when
-- your mod turns off. Every native call is behind `vise.native.available()` and
-- `pcall`; offline hosts log nothing and change nothing. There are no natives at
-- load time, so hot reload is safe.

local Prompt = require("prompt_helpers")
local ListMenu = require("list_menu_helpers")

-- Optional: maps the native `vise.gameui` table to the provider shape below.
-- A host without the module keeps the Luau fallbacks.
local NativeAdapter: any = nil
do
    local ok, module = pcall(require, "game_ui_native")
    if ok and type(module) == "table" then
        NativeAdapter = module
    end
end

local GameUI = {}

export type Capability = "luau" | "native" | false

export type PromptHandle = {
    remove: (self: PromptHandle) -> (boolean, string?),
    set_text: (self: PromptHandle, text: string) -> (boolean, string?),
    exists: (self: PromptHandle) -> boolean,
}

export type MenuRow = string | number | {
    text: string | number,
    enabled: boolean?,
}

export type MenuOptions = {
    highlight: number?,
    stay_open: boolean?,
    on_select: (index: number, label: string | number) -> (),
    on_cancel: (() -> ())?,
}

export type PromptOptions = {
    text: string,
    at: { [any]: any }?,
    entity: string?,
    offset: { [any]: any }?,
    on_press: ((handle: PromptHandle) -> ())?,
}

export type AskOptions = {
    title: string?,
    body: string?,
    seconds: number?,
    options: { MenuRow },
    on_select: (index: number, label: string | number) -> (),
    on_cancel: (() -> ())?,
}

export type NoticeOptions = {
    seconds: number?,
    picture: string?,
    answers: { any }?,
    category: number?,
}

export type IdResult = number | false

export type BlipOptions = {
    coords: { [any]: any }?,
    entity: string?,
    style: number?,
    color: number?,
    sprite: number?,
    scale: number?,
}

export type MapCategoryOptions = {
    label: string | number?,
    sprite: number?,
    style: number?,
    colour: number?,
    color: number?,
    scale: number?,
}

export type MapPoiOptions = {
    label: string | number?,
    persist: boolean?,
}

export type MapPoi = {
    id: number,
    name: string,
    coords: { x: number, y: number, z: number },
    category: string,
}

GameUI.capabilities = {} :: { [string]: Capability }

local MAX_BYTES = 255
local MAX_MENU_ROWS = 12
local MAX_POIS = 128
local DEFAULT_HINT_SECONDS = 6
local DEFAULT_ASK_SECONDS = 8
local DEFAULT_BLIP_STYLE = 0x85C4987B -- BLIP_STYLE_WAYPOINT
local POI_STORAGE_KEY = "gameui_map_pois"

-- The only style this build draws as a world marker is the player waypoint
-- style (read from [g_minimapMgr+0x118] at runtime; joaat32 of
-- "BLIP_STYLE_WAYPOINT"). BLIP_STYLE_NORTH is the radar compass and
-- BLIP_STYLE_DEBUG_PINK is debug-only: both create a handle but draw nothing.
-- Colours go to HudColorMgr::GetColorByHash.
local BLIP_STYLE_WAYPOINT = 0x85C4987B -- joaat32("BLIP_STYLE_WAYPOINT")
local COLOR_WHITE = 0x41DD2EAF -- joaat32("COLOR_WHITE")
local COLOR_YELLOW = 0x96085F9C -- joaat32("COLOR_YELLOW")
local COLOR_RED = 0x333FC632 -- joaat32("COLOR_RED")
local NOT_AVAILABLE = "natives are not available here"
local NOT_INSTALLED = "native bridge not installed"

local ZERO_ENTITY = string.rep("\0", 16)

local NOTICE_KINDS: { [string]: boolean } = {
    hint = true,
    tip = true,
    toast = true,
    banner = true,
    big = true,
    card = true,
    choice = true,
}

type PromptEntry = {
    handle: PromptHandle,
    on_press: ((handle: PromptHandle) -> ())?,
}

type MenuEntry = {
    labels: { [number]: string | number },
    on_select: (index: number, label: string | number) -> (),
    on_cancel: (() -> ())?,
}

local prompts: { [number]: PromptEntry } = {}
local menu_state: MenuEntry? = nil
local updating = false
local blips: { [number]: boolean } = {}
local labels: { [number]: boolean } = {}

local function log(message: string)
    pcall(vise.log, "game_ui: " .. message)
end

-- The native bridge. Reading this table is not a native call; it is rebuilt on
-- every provider() call so a bridge (or its available() answer) that appears
-- later is seen by the next GameUI.update() and by capability refresh. A table
-- without `available` is treated as a plain future provider and used as-is.
local function provider(): any
    local p = (vise :: any).gameui
    if type(p) ~= "table" then
        return nil
    end
    if type(p.available) == "function" then
        if NativeAdapter == nil then
            return nil
        end
        local ok, adapter = pcall(NativeAdapter.provider_from, p)
        if ok and type(adapter) == "table" then
            return adapter
        end
        return nil
    end
    return p
end

local function provider_fn(name: string): any
    local p = provider()
    if p == nil then
        return nil
    end
    local f = p[name]
    if type(f) == "function" then
        return f
    end
    return nil
end

local function has_provider(name: string): boolean
    return provider_fn(name) ~= nil
end

-- True for the native map, which has no hint kind; a plain future provider is
-- not marked, so its notice() still owns every kind including "hint".
local function is_native_adapter(): boolean
    local p = provider()
    return p ~= nil and p.__native_adapter == true
end

-- A function on a VISE namespace, or nil when this build has no such namespace.
local function api_function(namespace: unknown, name: string): any
    if type(namespace) ~= "table" then
        return nil
    end
    local f = (namespace :: { [string]: any })[name]
    if type(f) == "function" then
        return f
    end
    return nil
end

local function provider_id(name: string, args: { any }): (number?, string?)
    local f = provider_fn(name)
    if f == nil then
        return nil, NOT_INSTALLED
    end
    local ok, id, err = pcall(f, table.unpack(args))
    if not ok then
        return nil, tostring(id)
    end
    if id == false or id == nil then
        return nil, err or "the native bridge refused the call"
    end
    if type(id) ~= "number" then
        return nil, "the native bridge returned no id"
    end
    return id, err
end

local function provider_bool(name: string, args: { any }): (boolean, string?)
    local f = provider_fn(name)
    if f == nil then
        return false, NOT_INSTALLED
    end
    local ok, answer, err = pcall(f, table.unpack(args))
    if not ok then
        return false, tostring(answer)
    end
    if type(answer) ~= "boolean" then
        return false, err or "the native bridge returned no answer"
    end
    return answer, err
end

local function provider_string(name: string, args: { any }): (string?, string?)
    local f = provider_fn(name)
    if f == nil then
        return nil, NOT_INSTALLED
    end
    local ok, answer, err = pcall(f, table.unpack(args))
    if not ok then
        return nil, tostring(answer)
    end
    if answer == false or answer == nil then
        return nil, err or "the native bridge refused the call"
    end
    if type(answer) ~= "string" then
        return nil, "the native bridge returned no text"
    end
    return answer, err
end

local function provider_handle(name: string, args: { any }): (PromptHandle?, string?)
    local f = provider_fn(name)
    if f == nil then
        return nil, NOT_INSTALLED
    end
    local ok, handle, err = pcall(f, table.unpack(args))
    if not ok then
        return nil, tostring(handle)
    end
    if handle == false or handle == nil then
        return nil, err or "the native bridge refused the call"
    end
    if type(handle) ~= "table" then
        return nil, "the native bridge returned no handle"
    end
    return handle :: PromptHandle, err
end

local function is_finite_number(value: unknown): boolean
    return type(value) == "number" and value == value and value ~= math.huge and value ~= -math.huge
end

local function is_u32(value: unknown): boolean
    if not is_finite_number(value) then
        return false
    end
    local n = value :: number
    return n >= 0 and n <= 0xFFFFFFFF and n == math.floor(n)
end

local function is_valid_id(value: unknown): boolean
    if not is_finite_number(value) then
        return false
    end
    local n = value :: number
    return n ~= 0 and n == math.floor(n)
end

local function text_error(text: unknown, min_bytes: number): string?
    if type(text) ~= "string" then
        return "text is not a string"
    end
    local words = text :: string
    if #words < min_bytes then
        return if min_bytes > 0 then "text is empty" else "text is too short"
    end
    if #words > MAX_BYTES then
        return string.format("text is %d bytes; at most %d", #words, MAX_BYTES)
    end
    if string.find(words, "%c") then
        return "text has a control character"
    end
    return nil
end

local function text_buffer(words: string): buffer
    local b = buffer.create(#words + 1) -- zero-filled, so the last byte is the NUL
    buffer.writestring(b, 0, words)
    return b
end

-- A world point as `{ x = ..., y = ..., z = ... }` or `{ x, y, z }`.
local function coordinates(value: unknown): (number?, number?, number?)
    if type(value) ~= "table" then
        return nil, nil, nil
    end
    local point = value :: { [any]: any }
    local x = if point.x ~= nil then point.x else point[1]
    local y = if point.y ~= nil then point.y else point[2]
    local z = if point.z ~= nil then point.z else point[3]
    if not is_finite_number(x) or not is_finite_number(y) or not is_finite_number(z) then
        return nil, nil, nil
    end
    return x :: number, y :: number, z :: number
end

local function is_entity(value: unknown): boolean
    if type(value) ~= "string" then
        return false
    end
    local handle = value :: string
    return #handle == 16 and handle ~= ZERO_ENTITY
end

local function label_hash(label: unknown): number?
    if is_u32(label) then
        return label :: number
    end
    if type(label) == "string" and #(label :: string) > 0 then
        local hash = vise.joaat(label :: string)
        if is_u32(hash) then
            return hash
        end
    end
    return nil
end

-- ---------------------------------------------------------------------------
-- Notices and the hint box
-- ---------------------------------------------------------------------------

-- Shows a title UI message. `kind` is "hint" (the hint box, available now) or
-- one of "tip", "toast", "banner", "big", "card", "choice" (need the native
-- bridge). `opts.seconds` is 0..60; for "hint" the default is 6.
function GameUI.notice(kind: string, title: string?, body: string?, opts: NoticeOptions?): (IdResult?, string?)
    if not NOTICE_KINDS[kind] then
        return nil, string.format("unknown notice kind %q", tostring(kind))
    end
    local head = if title == nil then "" else title
    local text = if body == nil then "" else body
    local bad = text_error(head, 0) or text_error(text, 0)
    if bad then
        return nil, bad
    end
    if opts ~= nil and type(opts) ~= "table" then
        return nil, "opts is not a table"
    end
    if opts ~= nil and opts.seconds ~= nil
        and (not is_finite_number(opts.seconds) or opts.seconds < 0 or opts.seconds > 60) then
        return nil, "seconds is not 0..60"
    end

    -- The native adapter has no hint kind; the hint box below stays Luau.
    if has_provider("notice") and not (kind == "hint" and is_native_adapter()) then
        return provider_id("notice", { kind, head, text, opts })
    end
    if kind ~= "hint" then
        return false, "native notice types not installed"
    end
    if not vise.native.available() then
        return nil, NOT_AVAILABLE
    end
    local seconds = if opts ~= nil and opts.seconds ~= nil then opts.seconds else DEFAULT_HINT_SECONDS
    local ok, id = pcall(vise.native.call, "VISE::_SHOW_HINT", "buf,buf,f32,u32,u32,u32,u32->i32",
        text_buffer(head), text_buffer(text), seconds, 0, 0, 0, 0)
    if not ok then
        return nil, tostring(id)
    end
    if type(id) ~= "number" or id == 0 then
        return nil, "the game made no hint"
    end
    return id, nil
end

-- The short form of `notice("hint", title, body, { seconds = seconds })`.
function GameUI.hint(title: string, body: string, seconds: number?): (IdResult?, string?)
    return GameUI.notice("hint", title, body, if seconds == nil then nil else { seconds = seconds })
end

-- ---------------------------------------------------------------------------
-- Interaction prompts
-- ---------------------------------------------------------------------------

local function track_prompt(id: number, err: string?, on_press: ((handle: PromptHandle) -> ())?): (PromptHandle, string?)
    local handle: PromptHandle = {
        remove = function(_self: PromptHandle): (boolean, string?)
            if prompts[id] == nil then
                return false, "the prompt is gone"
            end
            local ok, why = Prompt.remove(id)
            if ok then
                prompts[id] = nil
            end
            return ok, why
        end,
        set_text = function(_self: PromptHandle, text: string): (boolean, string?)
            if prompts[id] == nil then
                return false, "the prompt is gone"
            end
            return Prompt.set_text(id, text)
        end,
        exists = function(_self: PromptHandle): boolean
            return prompts[id] ~= nil and Prompt.exists(id)
        end,
    }
    prompts[id] = { handle = handle, on_press = on_press }
    return handle, err
end

-- A world interaction prompt ("A  OPEN CRATE"). `opts` needs `text` and one of
-- `at = { x, y, z }` or `entity = <16-byte handle>`; `offset = { x, y, z }`
-- moves an entity prompt off the entity. `on_press(handle)` runs on the tick
-- the player presses it (from GameUI.update).
function GameUI.prompt(opts: PromptOptions): (PromptHandle?, string?)
    if type(opts) ~= "table" then
        return nil, "opts is not a table"
    end
    if type(opts.text) ~= "string" then
        return nil, "text is not a string"
    end
    local bad = text_error(opts.text, 0)
    if bad then
        return nil, bad
    end
    if opts.on_press ~= nil and type(opts.on_press) ~= "function" then
        return nil, "on_press is not a function"
    end
    if opts.at ~= nil and opts.entity ~= nil then
        return nil, "give at or entity, not both"
    end
    if opts.at ~= nil then
        local x, y, z = coordinates(opts.at)
        if x == nil then
            return nil, "at is not three finite numbers"
        end
    elseif opts.entity ~= nil then
        if not is_entity(opts.entity) then
            return nil, "entity is not a 16-byte handle"
        end
        if opts.offset ~= nil then
            local ox, oy, oz = coordinates(opts.offset)
            if ox == nil then
                return nil, "offset is not three finite numbers"
            end
        end
    else
        return nil, "needs at or entity"
    end

    if has_provider("prompt") then
        return provider_handle("prompt", { opts })
    end

    if opts.at ~= nil then
        local x, y, z = coordinates(opts.at)
        local id, err = Prompt.at(x :: number, y :: number, z :: number, opts.text)
        if id == nil then
            return nil, err
        end
        return track_prompt(id, err, opts.on_press)
    end
    local ox, oy, oz = 0, 0, 0
    if opts.offset ~= nil then
        ox, oy, oz = coordinates(opts.offset)
    end
    local id, err = Prompt.on(opts.entity :: string, opts.text, ox, oy, oz)
    if id == nil then
        return nil, err
    end
    return track_prompt(id, err, opts.on_press)
end

function GameUI.prompt_at(x: number, y: number, z: number, text: string,
    on_press: ((handle: PromptHandle) -> ())?): (PromptHandle?, string?)
    return GameUI.prompt({ at = { x = x, y = y, z = z }, text = text, on_press = on_press })
end

function GameUI.prompt_on(entity: string, text: string, offset: { [any]: any }?,
    on_press: ((handle: PromptHandle) -> ())?): (PromptHandle?, string?)
    return GameUI.prompt({ entity = entity, text = text, offset = offset, on_press = on_press })
end

-- The title's interaction group (the menu beside a thing). The handbook's group
-- hooks are native work: without the bridge this returns nil and a reason.
function GameUI.group(opts: { [string]: any }): (PromptHandle?, string?)
    if type(opts) ~= "table" then
        return nil, "opts is not a table"
    end
    if not has_provider("group") then
        return nil, "native interaction groups not installed"
    end
    return provider_handle("group", { opts })
end

-- ---------------------------------------------------------------------------
-- List menu and the hint + menu page
-- ---------------------------------------------------------------------------

-- Opens the title's vertical list menu. Rows are 1..12 strings, game text
-- label hashes, or `{ text = ..., enabled = false }`. `on_select` fires once
-- per pick with the row number and its original text/label.
function GameUI.menu(rows: { MenuRow }, opts: MenuOptions?): (boolean, string?)
    if type(rows) ~= "table" then
        return false, "rows is not a table"
    end
    local count = #rows
    if count == 0 or count > MAX_MENU_ROWS then
        return false, string.format("%d rows; at most %d", count, MAX_MENU_ROWS)
    end
    if opts == nil then
        return false, "on_select is required"
    end
    if type(opts) ~= "table" then
        return false, "opts is not a table"
    end
    if type(opts.on_select) ~= "function" then
        return false, "on_select is not a function"
    end
    if opts.on_cancel ~= nil and type(opts.on_cancel) ~= "function" then
        return false, "on_cancel is not a function"
    end

    if has_provider("menu") then
        return provider_bool("menu", { rows, opts })
    end

    local labels: { [number]: string | number } = {}
    for i = 1, count do
        local row = rows[i]
        if type(row) == "table" then
            labels[i] = (row :: { text: string | number }).text
        else
            labels[i] = row
        end
    end
    local ok, err = ListMenu.open(rows, { highlight = opts.highlight, stay_open = opts.stay_open })
    if not ok then
        return false, err
    end
    menu_state = { labels = labels, on_select = opts.on_select, on_cancel = opts.on_cancel }
    return true, nil
end

function GameUI.close_menu()
    local f = provider_fn("menu_close")
    if f ~= nil then
        local ok, err = pcall(f)
        if not ok then
            log("menu_close failed: " .. tostring(err))
        end
    end
    menu_state = nil
    ListMenu.close()
end

function GameUI.is_menu_open(): boolean
    local f = provider_fn("menu_open")
    if f ~= nil then
        local ok, open = pcall(f)
        if ok and type(open) == "boolean" then
            return open
        end
    end
    return ListMenu.is_open()
end

-- A page: a hint (title/body) and the list menu, with `on_select` called once.
function GameUI.ask(opts: AskOptions): (boolean, string?)
    if type(opts) ~= "table" then
        return false, "opts is not a table"
    end
    if type(opts.on_select) ~= "function" then
        return false, "on_select is not a function"
    end
    if opts.on_cancel ~= nil and type(opts.on_cancel) ~= "function" then
        return false, "on_cancel is not a function"
    end
    if type(opts.options) ~= "table" then
        return false, "options is not a table"
    end
    if opts.seconds ~= nil and (not is_finite_number(opts.seconds) or opts.seconds < 0 or opts.seconds > 60) then
        return false, "seconds is not 0..60"
    end

    if has_provider("ask") then
        return provider_bool("ask", { opts })
    end

    local seconds = if opts.seconds == nil then DEFAULT_ASK_SECONDS else opts.seconds
    if opts.title ~= nil or opts.body ~= nil then
        GameUI.notice("hint", opts.title or "", opts.body or "", { seconds = seconds })
    end
    return GameUI.menu(opts.options, {
        on_select = opts.on_select,
        on_cancel = opts.on_cancel,
    })
end

-- ---------------------------------------------------------------------------
-- Pages and movies (native bridge only)
-- ---------------------------------------------------------------------------

-- A page of ours in the title's UI (handbook section 3). Provider-only.
function GameUI.page(opts: { [string]: any }): (number?, string?)
    if not has_provider("page_show") then
        return nil, "native pages not installed"
    end
    return provider_id("page_show", { opts })
end

function GameUI.close_page(id: number): (boolean, string?)
    return provider_bool("page_close", { id })
end

-- A Scaleform movie of ours (handbook section 3). Provider-only.
function GameUI.movie(opts: { [string]: any }): (number?, string?)
    if not has_provider("movie_play") then
        return nil, "native movies not installed"
    end
    return provider_id("movie_play", { opts })
end

function GameUI.close_movie(id: number): (boolean, string?)
    return provider_bool("movie_close", { id })
end

-- ---------------------------------------------------------------------------
-- HUD message types and cards (native bridge; hint fallback)
-- ---------------------------------------------------------------------------

local hud = {}
GameUI.hud = hud

-- `show` uses the bridge's HUD message types/cards. Without the bridge only
-- `kind == "hint"` works, through the same hint box as GameUI.hint.
function hud.show(kind: string, title: string?, body: string?, opts: NoticeOptions?): (IdResult?, string?)
    if not NOTICE_KINDS[kind] then
        return nil, string.format("unknown HUD kind %q", tostring(kind))
    end
    if kind == "hint" then
        local seconds = if opts ~= nil then opts.seconds else nil
        return GameUI.hint(title or "", body or "", seconds)
    end
    if has_provider("hud_show") then
        return provider_id("hud_show", { kind, title or "", body or "", opts })
    end
    return false, "native HUD message types not installed"
end

function hud.clear(id: number): (boolean, string?)
    return provider_bool("hud_clear", { id })
end

-- "queued", "shown" or "done" (the bridge's mapping of the game's status).
function hud.status(id: number): (string?, string?)
    return provider_string("hud_status", { id })
end

function hud.empty(): (boolean, string?)
    return provider_bool("hud_empty", {})
end

-- ---------------------------------------------------------------------------
-- Phone (native bridge only; handbook section 6)
-- ---------------------------------------------------------------------------

local phone = {}
GameUI.phone = phone

function phone.app(opts: { [string]: any }): (number?, string?)
    return provider_id("phone_app", { opts })
end

function phone.open(app: string): (boolean, string?)
    return provider_bool("phone_open", { app })
end

function phone.reminder(opts: { [string]: any }): (number?, string?)
    return provider_id("phone_reminder", { opts })
end

function phone.message(opts: { [string]: any }): (number?, string?)
    return provider_id("phone_message", { opts })
end

function phone.post(opts: { [string]: any }): (number?, string?)
    return provider_id("phone_post", { opts })
end

function phone.wallpaper(opts: { [string]: any } | string): (boolean, string?)
    return provider_bool("phone_wallpaper", { opts })
end

function phone.picture(opts: { [string]: any }): (number?, string?)
    return provider_id("phone_picture", { opts })
end

-- `kind` is "app", "reminder", "message", "post" or "picture".
function phone.remove(kind: string, id: number): (boolean, string?)
    return provider_bool("phone_remove", { kind, id })
end

-- ---------------------------------------------------------------------------
-- Pause and Settings rows (native bridge only; handbook section 5)
-- ---------------------------------------------------------------------------

local pause = {}
GameUI.pause = pause

function pause.row(opts: { [string]: any }): (number?, string?)
    return provider_id("pause_row", { opts })
end

function pause.remove(id: number): (boolean, string?)
    return provider_bool("pause_remove", { id })
end

local settings = {}
GameUI.settings = settings

function settings.row(opts: { [string]: any }): (number?, string?)
    return provider_id("settings_row", { opts })
end

function settings.section(opts: { [string]: any }): (number?, string?)
    return provider_id("settings_section", { opts })
end

function settings.remove(id: number): (boolean, string?)
    return provider_bool("settings_remove", { id })
end

-- ---------------------------------------------------------------------------
-- Radio
-- ---------------------------------------------------------------------------

local radio = {}
GameUI.radio = radio

-- The current station's joaat hash (AUDIO::_GET_PLAYER_RADIO_STATION_HASH).
function radio.station(): (number?, string?)
    if not vise.native.available() then
        return nil, NOT_AVAILABLE
    end
    local ok, hash = pcall(vise.native.call, "AUDIO::_GET_PLAYER_RADIO_STATION_HASH", "->u32")
    if not ok then
        return nil, tostring(hash)
    end
    if type(hash) ~= "number" then
        return nil, "the game returned no station hash"
    end
    return hash, nil
end

-- The current station's genre index (AUDIO::GET_PLAYER_RADIO_STATION_GENRE).
function radio.genre(): (number?, string?)
    if not vise.native.available() then
        return nil, NOT_AVAILABLE
    end
    local ok, genre = pcall(vise.native.call, "AUDIO::GET_PLAYER_RADIO_STATION_GENRE", "->i32")
    if not ok then
        return nil, tostring(genre)
    end
    if type(genre) ~= "number" then
        return nil, "the game returned no genre"
    end
    return genre, nil
end

-- Adding stations and their wheel tiles is native work (handbook section 9).
function radio.add_station(opts: { [string]: any }): (number?, string?)
    return provider_id("radio_add_station", { opts })
end

function radio.remove_station(id: number): (boolean, string?)
    return provider_bool("radio_remove_station", { id })
end

function radio.set_tile(station: number, opts: { [string]: any }): (boolean, string?)
    return provider_bool("radio_set_tile", { station, opts })
end

-- ---------------------------------------------------------------------------
-- Blips, labels, image and sound
-- ---------------------------------------------------------------------------

-- Adds a minimap blip at `coords = { x, y, z }` or on an `entity` handle.
-- `style` is a joaat blip style (default BLIP_STYLE_WAYPOINT); `color` and `sprite` are
-- joaat hashes; `scale` is a positive number.
function GameUI.blip(opts: BlipOptions): (number?, string?)
    if type(opts) ~= "table" then
        return nil, "opts is not a table"
    end
    if opts.coords == nil and opts.entity == nil then
        return nil, "needs coords or entity"
    end
    if opts.coords ~= nil and opts.entity ~= nil then
        return nil, "give coords or entity, not both"
    end
    local style = if opts.style == nil then DEFAULT_BLIP_STYLE else opts.style
    if not is_u32(style) then
        return nil, "style is not a u32 hash"
    end
    if opts.color ~= nil and not is_u32(opts.color) then
        return nil, "color is not a u32 hash"
    end
    if opts.sprite ~= nil and not is_u32(opts.sprite) then
        return nil, "sprite is not a u32 hash"
    end
    if opts.scale ~= nil and (not is_finite_number(opts.scale) or opts.scale <= 0) then
        return nil, "scale is not a positive number"
    end
    if opts.coords ~= nil then
        local x, y, z = coordinates(opts.coords)
        if x == nil then
            return nil, "coords is not three finite numbers"
        end
    elseif not is_entity(opts.entity) then
        return nil, "entity is not a 16-byte handle"
    end
    if not vise.native.available() then
        return nil, NOT_AVAILABLE
    end

    local ok, id
    if opts.coords ~= nil then
        local x, y, z = coordinates(opts.coords)
        ok, id = pcall(vise.native.call, "MAP::BLIP_ADD_FOR_COORDS", "u32,v3->i32", style,
            x :: number, y :: number, z :: number)
    else
        ok, id = pcall(vise.native.call, "MAP::BLIP_ADD_FOR_ENTITY", "u32,h,u32,i32,v3,b->i32",
            style, opts.entity, 0, 0, 0, 0, 0, false)
    end
    if not ok then
        return nil, tostring(id)
    end
    if type(id) ~= "number" or id == 0 then
        return nil, "the game made no blip"
    end

    if opts.sprite ~= nil then
        pcall(vise.native.call, "MAP::SET_BLIP_SPRITE", "i32,u32,b->", id, opts.sprite, true)
    end
    -- After the sprite: setting a sprite resets the colour override.
    if opts.color ~= nil then
        pcall(vise.native.call, "MAP::_BLIP_OVERRIDE_COLOUR", "i32,b,u32->b", id, true, opts.color)
    end
    if opts.scale ~= nil then
        pcall(vise.native.call, "HUD::SET_BLIP_SCALE", "i32,f32->b", id, opts.scale)
    end
    blips[id] = true
    return id, nil
end

-- MAP::DOES_BLIP_EXIST answers only for blips the calling game script made,
-- and ticks run under more than one script, so a live blip can read as gone.
-- MAP::GET_BLIP_COORDS finds a blip by id under any script and gives 0, 0, 0
-- for one the game does not have; only then is DOES_BLIP_EXIST asked, which
-- keeps a blip at the origin.
local function blip_exists(id: number): boolean
    if not vise.native.available() then
        return false
    end
    local found, x, y, z = pcall(vise.native.call, "MAP::GET_BLIP_COORDS", "i32->v3", id)
    if found and (x ~= 0 or y ~= 0 or z ~= 0) then
        return true
    end
    local ok, alive = pcall(vise.native.call, "MAP::DOES_BLIP_EXIST", "i32->b", id)
    return ok and alive == true
end

-- Blips the game would not remove yet, tried again on every update.
local leaving: { [number]: boolean } = {}

-- MAP::REMOVE_BLIP reads a 4-byte i32 out-ref, not the handle by value, so the
-- id goes through a buffer and the native zeroes it.
local function game_removes_blip(id: number): (boolean, string?)
    local b = buffer.create(4)
    buffer.writei32(b, 0, id)
    local ok, call_err = pcall(vise.native.call, "MAP::REMOVE_BLIP", "buf->", b)
    if not ok then
        return false, tostring(call_err)
    end
    if buffer.readi32(b, 0) == 0 then
        return true, nil
    end
    return false, "the game did not remove the blip"
end

-- MAP::REMOVE_BLIP, like DOES_BLIP_EXIST, only acts on a blip the calling game
-- script made. A blip still there after the call belongs to another script,
-- so it is kept in `leaving` and removed on a tick that script runs.
local function remove_blip_checked(id: number): (boolean, string?)
    if not is_valid_id(id) then
        return false, "not a blip id"
    end
    if not vise.native.available() then
        return false, NOT_AVAILABLE
    end
    local ok, why = game_removes_blip(id)
    if ok then
        blips[id] = nil
        leaving[id] = nil
        return true, nil
    end
    if blip_exists(id) then
        leaving[id] = true
        return true, nil
    end
    return false, why
end

local function retry_removals()
    if next(leaving) == nil or not vise.native.available() then
        return
    end
    local ids: { number } = {}
    for id in leaving do
        table.insert(ids, id)
    end
    for _, id in ids do
        if game_removes_blip(id) or not blip_exists(id) then
            leaving[id] = nil
            blips[id] = nil
        end
    end
end

function GameUI.remove_blip(id: number): boolean
    local ok = remove_blip_checked(id)
    return ok
end

-- ---------------------------------------------------------------------------
-- Map: categories, points of interest and blips
-- ---------------------------------------------------------------------------
--
-- A category picks a verified blip style and colour. No verified sprite hash
-- exists for shops, services or activities in 1.0.2.1 (the only verified
-- sprites are BLIP_COMPASS_NORTH/SOUTH/EAST/WEST), so those categories set no
-- sprite; a category may still override one with a hash the game knows.

type MapCategory = {
    label: number?,
    sprite: number?,
    style: number,
    color: number?,
    scale: number?,
}

type MapEntry = {
    id: number,
    name: string,
    x: number,
    y: number,
    z: number,
    category: string,
    label: number?,
    persist: boolean,
    blip: number?,
}

local map = {}
GameUI.map = map

local categories: { [string]: MapCategory } = {
    shops = { style = BLIP_STYLE_WAYPOINT, color = COLOR_YELLOW },
    services = { style = BLIP_STYLE_WAYPOINT, color = COLOR_WHITE },
    activities = { style = BLIP_STYLE_WAYPOINT, color = COLOR_RED },
    collectibles = { style = BLIP_STYLE_WAYPOINT, color = COLOR_YELLOW },
    custom = { style = BLIP_STYLE_WAYPOINT, color = COLOR_WHITE },
}

local pois: { MapEntry } = {}
local next_poi_id = 1
local poi_check = 29 -- check live blips about every 30 updates

local function save_pois()
    if type(vise.storage) ~= "table" then
        return
    end
    local storage = vise.storage :: { [string]: any }
    if type(storage.set) ~= "function" then
        return
    end
    local rows = {}
    for _, entry in ipairs(pois) do
        if entry.persist then
            rows[#rows + 1] = {
                name = entry.name,
                category = entry.category,
                x = entry.x,
                y = entry.y,
                z = entry.z,
                label = entry.label,
            }
        end
    end
    local ok
    if #rows == 0 and type(storage.remove) == "function" then
        ok = pcall(storage.remove, POI_STORAGE_KEY)
    else
        ok = pcall(storage.set, POI_STORAGE_KEY, rows)
    end
    if not ok then
        log("map POIs could not be saved")
    end
end

local function add_poi_blip(entry: MapEntry): (number?, string?)
    local category = categories[entry.category]
    if category == nil then
        return nil, string.format("category %q is not registered", entry.category)
    end
    local id, err = GameUI.blip({
        coords = { x = entry.x, y = entry.y, z = entry.z },
        style = category.style,
        color = category.color,
        sprite = category.sprite,
        scale = category.scale,
    })
    if id == nil then
        return nil, err
    end
    local label = entry.label or category.label
    if label ~= nil then
        -- A game text label hash; arbitrary words are not in the game's text table.
        pcall(vise.native.call, "MAP::_BLIP_SET_TEXT_BY_HASH", "i32,u32->", id, label)
    end
    return id, nil
end

-- A blip at `coords`; opts are the same hashes and scale as GameUI.blip.
function map.blip(coords: { [any]: any }, opts: BlipOptions?): (number?, string?)
    if type(coords) ~= "table" then
        return nil, "coords is not three finite numbers"
    end
    local settings: BlipOptions = if type(opts) == "table" then table.clone(opts :: BlipOptions) else {}
    settings.coords = coords
    settings.entity = nil
    return GameUI.blip(settings)
end

function map.remove_blip(id: number): (boolean, string?)
    return remove_blip_checked(id)
end

-- Registers or overrides a category. `label` is a game text label name/hash;
-- `colour` is accepted as a spelling of `color`.
function map.category(name: string, opts: MapCategoryOptions?): (boolean, string?)
    if type(name) ~= "string" then
        return false, "name is not a string"
    end
    local bad = text_error(name, 1)
    if bad then
        return false, bad
    end
    if opts ~= nil and type(opts) ~= "table" then
        return false, "opts is not a table"
    end
    local key = string.lower(name)
    local current = categories[key]
    local style = if current ~= nil then current.style else BLIP_STYLE_WAYPOINT
    local color = if current ~= nil then current.color else nil
    local sprite = if current ~= nil then current.sprite else nil
    local scale = if current ~= nil then current.scale else nil
    local label = if current ~= nil then current.label else nil
    if opts ~= nil then
        if opts.style ~= nil then
            if not is_u32(opts.style) then
                return false, "style is not a u32 hash"
            end
            style = opts.style
        end
        local wanted_color = if opts.color ~= nil then opts.color else opts.colour
        if wanted_color ~= nil then
            if not is_u32(wanted_color) then
                return false, "colour is not a u32 hash"
            end
            color = wanted_color
        end
        if opts.sprite ~= nil then
            if not is_u32(opts.sprite) then
                return false, "sprite is not a u32 hash"
            end
            sprite = opts.sprite
        end
        if opts.scale ~= nil then
            if not is_finite_number(opts.scale) or opts.scale <= 0 then
                return false, "scale is not a positive number"
            end
            scale = opts.scale
        end
        if opts.label ~= nil then
            local hash = label_hash(opts.label)
            if hash == nil then
                return false, "label is neither a name nor a u32 hash"
            end
            label = hash
        end
    end
    categories[key] = {
        label = label,
        sprite = sprite,
        style = style,
        color = color,
        scale = scale,
    }
    return true, nil
end

-- Adds a named point of interest in `category` at `coords`. `opts.persist`
-- (default true) keeps it in vise.storage under `gameui_map_pois`.
function map.poi(name: string, coords: { [any]: any }, category: string,
    opts: MapPoiOptions?): (number?, string?)
    if type(name) ~= "string" then
        return nil, "name is not a string"
    end
    local bad = text_error(name, 1)
    if bad then
        return nil, bad
    end
    local x, y, z = coordinates(coords)
    if x == nil then
        return nil, "coords is not three finite numbers"
    end
    if type(category) ~= "string" then
        return nil, "category is not a string"
    end
    local key = string.lower(category)
    if categories[key] == nil then
        return nil, string.format("category %q is not registered", category)
    end
    if opts ~= nil and type(opts) ~= "table" then
        return nil, "opts is not a table"
    end
    if #pois >= MAX_POIS then
        return nil, string.format("map already has %d POIs; remove one first", MAX_POIS)
    end
    local label: number? = nil
    local persist = true
    if opts ~= nil then
        if opts.label ~= nil then
            label = label_hash(opts.label)
            if label == nil then
                return nil, "label is neither a name nor a u32 hash"
            end
        end
        if opts.persist ~= nil then
            if type(opts.persist) ~= "boolean" then
                return nil, "persist is not a boolean"
            end
            persist = opts.persist
        end
    end
    local entry: MapEntry = {
        id = next_poi_id,
        name = name,
        x = x :: number,
        y = y :: number,
        z = z :: number,
        category = key,
        label = label,
        persist = persist,
        blip = nil,
    }
    local id, err = add_poi_blip(entry)
    if id == nil then
        return nil, err
    end
    entry.blip = id
    next_poi_id += 1
    pois[#pois + 1] = entry
    if persist then
        save_pois()
    end
    return entry.id, nil
end

function map.remove_poi(id: number): (boolean, string?)
    if not is_valid_id(id) then
        return false, "not a POI id"
    end
    local index: number? = nil
    local entry: MapEntry? = nil
    for i, poi in ipairs(pois) do
        if poi.id == id then
            index = i
            entry = poi
            break
        end
    end
    if index == nil or entry == nil then
        return false, "no POI with that id"
    end
    local ok = true
    local why: string? = nil
    if entry.blip ~= nil then
        if blip_exists(entry.blip) then
            ok, why = remove_blip_checked(entry.blip)
        else
            blips[entry.blip] = nil
        end
    end
    table.remove(pois, index)
    save_pois()
    return ok, why
end

-- Removes blips and stored POIs, all of them or one category.
function map.clear(category: string?): (boolean, string?)
    local filter: string? = nil
    if category ~= nil then
        if type(category) ~= "string" then
            return false, "category is not a string"
        end
        local key = string.lower(category)
        if categories[key] == nil then
            return false, string.format("category %q is not registered", category)
        end
        filter = key
    end
    local ok = true
    local why: string? = nil
    local kept: { MapEntry } = {}
    for _, entry in ipairs(pois) do
        if filter == nil or entry.category == filter then
            if entry.blip ~= nil then
                if blip_exists(entry.blip) then
                    local removed, reason = remove_blip_checked(entry.blip)
                    if not removed and why == nil then
                        ok = false
                        why = reason
                    end
                else
                    blips[entry.blip] = nil
                end
            end
        else
            kept[#kept + 1] = entry
        end
    end
    pois = kept
    save_pois()
    return ok, why
end

function map.list_categories(): { string }
    local names: { string } = {}
    for name in categories do
        names[#names + 1] = name
    end
    table.sort(names)
    return names
end

function map.list_pois(): { MapPoi }
    local rows: { MapPoi } = {}
    for _, entry in ipairs(pois) do
        rows[#rows + 1] = {
            id = entry.id,
            name = entry.name,
            coords = { x = entry.x, y = entry.y, z = entry.z },
            category = entry.category,
        }
    end
    return rows
end

-- There is no verified way to open or close just the title's Map screen.
function map.open(): (boolean, string?)
    return false,
        "no verified Map-screen launch path in 1.0.2.1; the pause menu opens app 0x8646B488"
end

function map.close(): (boolean, string?)
    return false,
        "no verified Map-only close; UIAPPS::_CLOSE_ALL_UIAPPS closes every UI app"
end

local function sync_pois()
    if #pois == 0 or not vise.native.available() then
        return
    end
    poi_check += 1
    if poi_check < 30 then
        return
    end
    poi_check = 0
    for _, entry in ipairs(pois) do
        if entry.blip == nil or not blip_exists(entry.blip) then
            if entry.blip ~= nil then
                blips[entry.blip] = nil
            end
            local id = add_poi_blip(entry)
            entry.blip = id
        end
    end
end

local function load_pois()
    if type(vise.storage) ~= "table" then
        return
    end
    local storage = vise.storage :: { [string]: any }
    if type(storage.get) ~= "function" then
        return
    end
    local ok, saved = pcall(storage.get, POI_STORAGE_KEY)
    if not ok or type(saved) ~= "table" then
        return
    end
    local rows = saved :: { any }
    for i = 1, math.min(#rows, MAX_POIS) do
        local row = rows[i]
        if type(row) == "table" then
            local item = row :: { [any]: any }
            local x, y, z = coordinates(item)
            local name = item.name
            local category = item.category
            local name_ok = type(name) == "string" and text_error(name, 1) == nil
            local category_ok = type(category) == "string" and text_error(category, 1) == nil
            if x ~= nil and name_ok and category_ok then
                local label: number? = nil
                if item.label ~= nil then
                    label = label_hash(item.label)
                end
                pois[#pois + 1] = {
                    id = next_poi_id,
                    name = name :: string,
                    x = x :: number,
                    y = y :: number,
                    z = z :: number,
                    category = string.lower(category :: string),
                    label = label,
                    persist = true,
                    blip = nil,
                }
                next_poi_id += 1
            end
        end
    end
end

load_pois()

-- Gives any game text label your words everywhere the game shows it.
function GameUI.set_label(label: string | number, words: string): (boolean, string?)
    local hash = label_hash(label)
    if hash == nil then
        return false, "label is neither a name nor a u32 hash"
    end
    local bad = text_error(words, 1)
    if bad then
        return false, bad
    end
    if not vise.native.available() then
        return false, NOT_AVAILABLE
    end
    local ok, shown = pcall(vise.native.call, "VISE::_SET_TEXT_LABEL", "u32,buf->b", hash,
        text_buffer(words))
    if not ok then
        return false, tostring(shown)
    end
    if shown ~= true then
        return false, "the game does not have that label"
    end
    labels[hash] = true
    return true, nil
end

GameUI.label = GameUI.set_label

-- Gives the label the game's own words back.
function GameUI.clear_label(label: string | number): boolean
    local hash = label_hash(label)
    if hash == nil or not vise.native.available() then
        return false
    end
    local ok, cleared = pcall(vise.native.call, "VISE::_CLEAR_TEXT_LABEL", "u32->b", hash)
    if ok and cleared == true then
        labels[hash] = nil
        return true
    end
    return false
end

-- Draws an image through the VISE overlay. Call it from a vise.ui.on_hud or
-- vise.ui.on_menu callback, not from the tick. False when this build has no
-- image API or the image cannot be drawn.
function GameUI.image(path: string, x: number, y: number, w: number, h: number,
    r: number, g: number, b: number, a: number): boolean
    local draw = api_function(vise.ui, "draw_image")
    if draw == nil then
        return false
    end
    local ok, drawn = pcall(draw, path, x, y, w, h, r, g, b, a)
    return ok and drawn == true
end

-- Plays a WAV through the VISE audio API. False when this build has no audio
-- API or the file cannot be played.
function GameUI.sound(path: string): boolean
    local play = api_function(vise.audio, "play")
    if play == nil then
        return false
    end
    local ok, played = pcall(play, path)
    return ok and played == true
end

-- ---------------------------------------------------------------------------
-- Tick and teardown
-- ---------------------------------------------------------------------------

local function refresh_capabilities()
    local c = GameUI.capabilities
    c.notice = if has_provider("notice") then "native" else false
    c.notice_kinds = if has_provider("notice") then "native" else false
    c.hint = "luau" -- the native table has no hint kind; the hint box stays Luau
    c.prompt = if has_provider("prompt") then "native" else "luau"
    c.group = if has_provider("group") then "native" else false
    c.menu = if has_provider("menu") then "native" else "luau"
    c.ask = if has_provider("ask") then "native" else "luau"
    c.page = if has_provider("page_show") and has_provider("page_close") then "native" else false
    c.movie = if has_provider("movie_play") and has_provider("movie_close") then "native" else false
    c.hud = if has_provider("hud_show") and has_provider("hud_clear")
        and has_provider("hud_status") and has_provider("hud_empty")
        then "native" else false
    c.phone = if has_provider("phone_app") and has_provider("phone_open")
        and has_provider("phone_reminder") and has_provider("phone_message")
        and has_provider("phone_post") and has_provider("phone_wallpaper")
        and has_provider("phone_picture") and has_provider("phone_remove")
        then "native" else false
    c.pause = if has_provider("pause_row") and has_provider("pause_remove")
        then "native" else false
    c.settings = if has_provider("settings_row") and has_provider("settings_section")
        and has_provider("settings_remove") then "native" else false
    c.radio = "luau"
    c.radio_stations = if has_provider("radio_add_station")
        and has_provider("radio_remove_station") and has_provider("radio_set_tile")
        then "native" else false
    c.blip = "luau"
    c.map = if vise.native.available() then "luau" else false
    c.label = "luau"
    c.image = if api_function(vise.ui, "draw_image") ~= nil then "luau" else false
    c.sound = if api_function(vise.audio, "play") ~= nil then "luau" else false
    c.phone_apps = if has_provider("phone_app") then "native" else false
    c.phone_reminders = if has_provider("phone_reminder") then "native" else false
    c.phone_messages = if has_provider("phone_message") then "native" else false
    c.phone_feed = if has_provider("phone_post") then "native" else false
    c.phone_wallpaper = if has_provider("phone_wallpaper") then "native" else false
    c.phone_pictures = if has_provider("phone_picture") then "native" else false
    c.pause_rows = if has_provider("pause_row") then "native" else false
    c.settings_rows = if has_provider("settings_row") then "native" else false

    -- The adapter knows which native surfaces are actually ready; its table wins
    -- over the provider-presence guesses above.
    local bridge_caps = provider_fn("capabilities")
    if bridge_caps ~= nil then
        local ok, caps = pcall(bridge_caps)
        if ok and type(caps) == "table" then
            for key, value in pairs(caps) do
                c[key] = value
            end
        end
    end
end

-- Call once per vise.on_tick: polls live prompts, the list menu and a bridge's
-- own objects, and runs the callbacks the same tick.
function GameUI.update()
    if updating then
        return
    end
    updating = true
    refresh_capabilities()

    local bridge_update = provider_fn("update")
    if bridge_update ~= nil then
        local ok, err = pcall(bridge_update)
        if not ok then
            log("bridge update failed: " .. tostring(err))
        end
    end

    retry_removals()
    sync_pois()

    local ids: { number } = {}
    for id in prompts do
        table.insert(ids, id)
    end
    for _, id in ids do
        local entry = prompts[id]
        if entry ~= nil then
            local handle = entry.handle
            if not handle:exists() then
                prompts[id] = nil
            else
                local ok, pressed = pcall(Prompt.pressed, id)
                if ok and pressed == true then
                    if entry.on_press ~= nil then
                        local called, why = pcall(entry.on_press, handle)
                        if not called then
                            log("on_press failed: " .. tostring(why))
                        end
                    end
                    if prompts[id] ~= nil and not handle:exists() then
                        prompts[id] = nil
                    end
                end
            end
        end
    end

    local event, row = ListMenu.update()
    if event ~= nil and menu_state ~= nil and (event == "picked" or event == "back") then
        local state = menu_state
        menu_state = nil -- let a callback open a new menu without losing it
        if event == "picked" and row ~= nil then
            local ok, why = pcall(state.on_select, row, state.labels[row])
            if not ok then
                log("on_select failed: " .. tostring(why))
            end
        elseif event == "back" and state.on_cancel ~= nil then
            local ok, why = pcall(state.on_cancel)
            if not ok then
                log("on_cancel failed: " .. tostring(why))
            end
        end
    end

    updating = false
end

-- Removes everything this module made: bridge objects, prompts, the list menu,
-- blips and labels. It does not touch overlay images or stop a sound.
function GameUI.close_all()
    local bridge_close = provider_fn("close_all")
    if bridge_close ~= nil then
        local ok, err = pcall(bridge_close)
        if not ok then
            log("bridge close_all failed: " .. tostring(err))
        end
    end

    local removed, why = Prompt.remove_all()
    if removed then
        prompts = {}
    elseif why ~= nil then
        log("a prompt could not be removed yet: " .. tostring(why))
    end
    menu_state = nil
    ListMenu.close()

    local live_blips: { number } = {}
    for id in blips do
        table.insert(live_blips, id)
    end
    for _, id in live_blips do
        GameUI.remove_blip(id)
    end
    for _, entry in ipairs(pois) do
        entry.blip = nil -- saved entries return on the next load
    end

    local live_labels: { number } = {}
    for hash in labels do
        table.insert(live_labels, hash)
    end
    for _, hash in live_labels do
        GameUI.clear_label(hash)
    end
end

refresh_capabilities()

return GameUI
