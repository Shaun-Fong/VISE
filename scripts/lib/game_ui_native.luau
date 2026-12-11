--!strict
-- VISE GameUI native adapter (`scripts/lib/game_ui_native.luau`)
-- Turns the native `vise.gameui` table into the facade's provider shape
-- (`scripts/lib/game_ui.luau`, "Native bridge contract"). The native table is
-- player-facing and takes flat arguments; the facade passes option tables, so
-- every function here is a mapping, not a pass-through.
--
-- `provider_from(g)` rebuilds on every call. It returns nil unless the bridge
-- reports `available()` and every mapped native function is present, so the
-- facade keeps its Luau fallbacks when the bridge is missing, offline or partial.
--
-- Routed to native: notice kinds, HUD types/cards, interaction groups, pages,
-- phone entries, pause rows, Settings sections/rows and radio stations/tiles.
-- Stays Luau: the hint box (the native table has no hint kind), interaction
-- prompts with at/entity (the native prompt is at the player only), the list
-- menu / ask page, text labels, blips, image and sound.

type NativeTable = { [string]: any }

local M = {}

local NOTICE_KINDS: { [string]: boolean } = {
    tip = true,
    toast = true,
    banner = true,
    big = true,
    card = true,
    choice = true,
}

-- The facade names the HUD kinds; the native `hud` takes the title's raw type.
local HUD_TYPES: { [string]: number } = {
    tip = 4,
    toast = 11,
    banner = 0,
    big = 1,
    card = 12,
    choice = 7,
}

-- One shared adapter state per native table, so a provider rebuilt on the next
-- `provider()` call still sees the groups the previous one made.
local states: any = setmetatable({}, { __mode = "k" })

local function state_for(g: NativeTable): any
    local state = states[g]
    if state == nil then
        state = { groups = {}, pages = {}, next_id = 0, settings_rows = {}, settings_sections = {} }
        states[g] = state
    end
    return state
end

local function call(f: any, ...: any): (any, any)
    local ok, a, b = pcall(f, ...)
    if not ok then
        return false, tostring(a)
    end
    return a, b
end

local function is_zero_key(key: any): boolean
    if key == nil or key == 0 then
        return true
    end
    if type(key) == "string" then
        local n = tonumber(key)
        return n ~= nil and n == 0
    end
    return false
end

local function valid_seconds(value: any): (boolean, string?)
    if value == nil then
        return true, nil
    end
    if type(value) ~= "number" or value ~= value or value < 0 or value > 60 then
        return false, "seconds must be a number between 0 and 60"
    end
    return true, nil
end

local function is_key(text: string): boolean
    return string.match(text, "^%d+$") ~= nil or string.match(text, "^0[xX]%x+$") ~= nil
end

-- A picture option is an asset path or an already loaded key. Paths go through
-- `picture_load` when the native pictures phase is installed; otherwise the
-- caller gets a reason instead of a path being read as a number.
local function picture_key(g: NativeTable, value: any, name: string?): (any, string?)
    if value == nil then
        return nil, nil
    end
    if type(value) == "number" then
        return tostring(value), nil
    end
    if type(value) ~= "string" then
        return nil, "picture is not an image path or a picture key"
    end
    local text = value :: string
    if is_key(text) then
        return text, nil
    end
    local load = g.picture_load
    if type(load) ~= "function" then
        return nil, "native pictures are not installed; pass a picture key instead of a path"
    end
    local key, err = call(load, text, name)
    if key == false or key == nil then
        return nil, err or "the native bridge could not load the picture"
    end
    if type(key) ~= "string" and type(key) ~= "number" then
        return nil, "the native bridge returned no picture key"
    end
    return tostring(key), nil
end

-- `answers` rows may be strings or `{ text, enabled?, hold_ms? }`. The native
-- table takes plain strings; a disabled answer would become pressable, so it is
-- refused. `hold_ms` has no native counterpart and is ignored.
local function answer_texts(answers: any): (any, string?)
    if answers == nil then
        return nil, nil
    end
    if type(answers) ~= "table" then
        return nil, "answers is not a table"
    end
    local rows = answers :: { any }
    local count = #rows
    if count > 4 then
        return nil, "answers takes at most 4 rows"
    end
    local out: { string } = {}
    for i = 1, count do
        local row = rows[i]
        local text = if type(row) == "table" then row.text else row
        if type(text) ~= "string" then
            return nil, string.format("answer %d has no text", i)
        end
        if type(row) == "table" and row.enabled == false then
            return nil, string.format("answer %d is disabled; native choice answers cannot be disabled", i)
        end
        out[i] = text
    end
    return out, nil
end

local function fn(t: any, name: string): boolean
    return type(t) == "table" and type(t[name]) == "function"
end

-- The native table always covers every surface, including stubs. Require the
-- functions this adapter actually maps so a partial table falls back whole.
local function ready(g: NativeTable): boolean
    if not (fn(g, "notice") and fn(g, "cancel") and fn(g, "hud")
        and fn(g, "group") and fn(g, "group_poll") and fn(g, "group_close")
        and fn(g, "page") and fn(g, "page_poll") and fn(g, "page_close")) then
        return false
    end
    local phone = g.phone
    if not (fn(phone, "app_add") and fn(phone, "app_remove")
        and fn(phone, "reminder_add") and fn(phone, "message_send")
        and fn(phone, "feed_post") and fn(phone, "wallpaper_set")
        and fn(phone, "picture_set")) then
        return false
    end
    local pause = g.pause
    if not (fn(pause, "row_add") and fn(pause, "row_remove")) then
        return false
    end
    local settings = g.settings
    if not (fn(settings, "section_add") and fn(settings, "section_remove")
        and fn(settings, "row_add") and fn(settings, "row_remove")) then
        return false
    end
    local radio = g.radio
    if not (fn(radio, "station_add") and fn(radio, "station_remove")
        and fn(radio, "tile_set")) then
        return false
    end
    return true
end

local function build(g: NativeTable): any
    local state = state_for(g)
    -- Tells the facade this provider is the native map (no hint kind); a plain
    -- future provider table is not marked and keeps the whole notice contract.
    local provider: any = { __native_adapter = true }

    local function close_group(entry: any): (boolean, string?)
        if entry.closed then
            return false, "the group is gone"
        end
        entry.closed = true
        local ok, err = call(g.group_close, entry.id)
        if ok == false then
            return false, err or "the native bridge refused the close"
        end
        return true, nil
    end

    function provider.notice(kind: string, title: string?, body: string?, opts: any): (any, any)
        if kind == "hint" then
            return false, "native notices have no hint; the facade hint box stays Luau"
        end
        if not NOTICE_KINDS[kind] then
            return false, string.format("unknown notice kind %q", tostring(kind))
        end
        if opts ~= nil and type(opts) ~= "table" then
            return false, "opts is not a table"
        end
        -- opts.category is ignored: the native record picks its own category.
        local key, why = picture_key(g, if opts ~= nil then opts.picture else nil)
        if why ~= nil then
            return false, why
        end
        local answers, awhy = answer_texts(if opts ~= nil then opts.answers else nil)
        if awhy ~= nil then
            return false, awhy
        end
        local seconds = if opts ~= nil then opts.seconds else nil
        local sec_ok, sec_err = valid_seconds(seconds)
        if not sec_ok then
            return false, sec_err
        end
        local id, err = call(g.notice, kind, title or "", body or "", key, seconds, answers)
        if id == false or id == nil then
            return false, err or "the native bridge refused the notice"
        end
        if type(id) ~= "number" then
            return false, "the native bridge returned no notice id"
        end
        return id, nil
    end

    function provider.hud_show(kind: string, title: string?, body: string?, opts: any): (any, any)
        local native_type = HUD_TYPES[kind]
        if native_type == nil then
            if kind == "hint" then
                return false, "native HUDs have no hint; the facade hint box stays Luau"
            end
            return false, string.format("unknown HUD kind %q", tostring(kind))
        end
        if opts ~= nil and type(opts) ~= "table" then
            return false, "opts is not a table"
        end
        local key, why = picture_key(g, if opts ~= nil then opts.picture else nil)
        if why ~= nil then
            return false, why
        end
        local answers, awhy = answer_texts(if opts ~= nil then opts.answers else nil)
        if awhy ~= nil then
            return false, awhy
        end
        local seconds = if opts ~= nil then opts.seconds else nil
        local sec_ok, sec_err = valid_seconds(seconds)
        if not sec_ok then
            return false, sec_err
        end
        local id, err = call(g.hud, native_type, title or "", body or "", key, seconds, answers)
        if id == false or id == nil then
            return false, err or "the native bridge refused the HUD"
        end
        if type(id) ~= "number" then
            return false, "the native bridge returned no HUD id"
        end
        return id, nil
    end

    function provider.hud_clear(id: number): (boolean, string?)
        if type(id) ~= "number" then
            return false, "id is not a number"
        end
        local ok, err = call(g.cancel, id)
        if ok == false then
            return false, err or "the native bridge refused the cancel"
        end
        return true, nil
    end

    function provider.hud_status(_id: number): (string?, string?)
        return nil, "native HUD status not supported"
    end

    function provider.hud_empty(): (boolean, string?)
        return false, "native HUD status not supported"
    end

    -- Interaction groups are one native prompt per choice, at the player. The
    -- facade's at/entity position is ignored; the native prompt cannot move.
    function provider.group(opts: any): (any, any)
        if type(opts) ~= "table" then
            return nil, "opts is not a table"
        end
        local options = opts.options
        if type(options) ~= "table" then
            return nil, "options is not a table"
        end
        local rows = options :: { any }
        local count = #rows
        if count == 0 or count > 4 then
            return nil, string.format("%d choices; native groups take 1 to 4", count)
        end
        if opts.heading ~= nil and type(opts.heading) ~= "string" then
            return nil, "heading is not a string"
        end
        local choices: { string } = {}
        for i = 1, count do
            local row = rows[i]
            local text = if type(row) == "table" then row.text else row
            if type(text) ~= "string" then
                return nil, string.format("choice %d has no text", i)
            end
            if type(row) == "table" and row.enabled == false then
                return nil, string.format("choice %d is disabled; native groups cannot show disabled choices", i)
            end
            choices[i] = text
        end
        local id, err = call(g.group, opts.heading or "", choices)
        if id == false or id == nil then
            return nil, err or "the native bridge refused the group"
        end
        if type(id) ~= "number" then
            return nil, "the native bridge returned no group id"
        end
        local entry: any = { id = id, options = rows, closed = false }
        local handle: any = {}
        function handle.remove(_self: any): (boolean, string?)
            return close_group(entry)
        end
        function handle.set_text(_self: any, _text: string): (boolean, string?)
            return false, "native interaction group text cannot change; remove the group and make a new one"
        end
        function handle.exists(_self: any): boolean
            return not entry.closed
        end
        entry.handle = handle
        table.insert(state.groups, entry)
        return handle, nil
    end

    function provider.update()
        local groups = state.groups
        local i = 1
        while i <= #groups do
            local entry = groups[i]
            if entry.closed then
                table.remove(groups, i)
            else
                local pressed = call(g.group_poll, entry.id)
                if type(pressed) == "number" and pressed >= 1 and pressed <= #entry.options then
                    entry.closed = true
                    table.remove(groups, i)
                    local row = entry.options[pressed]
                    local on_select = if type(row) == "table" then row.on_select else nil
                    if type(on_select) == "function" then
                        pcall(on_select, pressed)
                    end
                else
                    i += 1
                end
            end
        end
        for id, entry in pairs(state.pages) do
            local slot, why = call(g.page_poll, entry.handle)
            if type(slot) == "number" and slot >= 1 then
                state.pages[id] = nil
                call(g.page_close, entry.handle)
                if type(entry.on_button) == "function" then
                    pcall(entry.on_button, slot)
                end
            elseif slot == false and type(why) == "string" and
                string.find(why, "not_found", 1, true) then
                -- Only a genuinely missing handle closes; other poll errors
                -- keep the entry so a later poll can recover and the callback
                -- stays attached.
                state.pages[id] = nil
                call(g.page_close, entry.handle)
            end
        end
    end

    function provider.close_all()
        local groups = state.groups
        for i = #groups, 1, -1 do
            local entry = groups[i]
            if not entry.closed then
                entry.closed = true
                pcall(g.group_close, entry.id)
            end
        end
        state.groups = {}
        for id, entry in pairs(state.pages) do
            state.pages[id] = nil
            pcall(g.page_close, entry.handle)
        end
        for id in pairs(state.settings_rows) do
            state.settings_rows[id] = nil
            pcall(g.settings.row_remove, id)
        end
        for id in pairs(state.settings_sections) do
            state.settings_sections[id] = nil
            pcall(g.settings.section_remove, id)
        end
    end

    function provider.page_show(opts: any): (any, any)
        if type(opts) ~= "table" then
            return nil, "opts is not a table"
        end
        if opts.title ~= nil and type(opts.title) ~= "string" then
            return nil, "title is not a string"
        end
        if opts.body ~= nil and type(opts.body) ~= "string" then
            return nil, "body is not a string"
        end
        local labels: { string } = {}
        if opts.buttons ~= nil then
            if type(opts.buttons) ~= "table" or #opts.buttons < 1 or #opts.buttons > 5 then
                return nil, "buttons must be an array of 1 to 5 labels"
            end
            for i = 1, #opts.buttons do
                local row = opts.buttons[i]
                local text = if type(row) == "table" then row.text else row
                if type(text) ~= "string" then
                    return nil, string.format("button %d has no text", i)
                end
                labels[i] = text
            end
        else
            labels = { "OK" }
        end
        local handle, err = call(
            g.page,
            opts.title or "",
            opts.body or "",
            labels,
            opts.priority or 0,
            opts.background or 0
        )
        if handle == false or handle == nil then
            return false, err or "the native bridge refused the page"
        end
        state.next_id += 1
        local id = state.next_id
        state.pages[id] = { handle = tostring(handle), on_button = opts.on_button }
        return id, nil
    end

    -- A page closes on its button press; `on_button(slot)` gets 1..5.
    function provider.page_close(id: number): (boolean, string?)
        if type(id) ~= "number" then
            return false, "id is not a number"
        end
        local entry = state.pages[id]
        if entry == nil then
            return false, "the page is gone"
        end
        state.pages[id] = nil
        local ok, err = call(g.page_close, entry.handle)
        if ok == false then
            return false, err or "the native bridge refused the page close"
        end
        return true, nil
    end

    function provider.phone_app(opts: any): (any, any)
        if type(opts) ~= "table" then
            return nil, "opts is not a table"
        end
        local name = opts.id
        if type(name) ~= "string" and type(name) ~= "number" then
            return nil, "app needs a string id"
        end
        if opts.label ~= nil and type(opts.label) ~= "string" then
            return nil, "label is not a string"
        end
        if opts.on_select ~= nil then
            return nil, "native phone apps do not report presses"
        end
        local key, why = picture_key(g, opts.icon)
        if why ~= nil then
            if string.find(why, "not installed", 1, true) then
                -- No picture path in this build: add the app with the stock icon.
                key = nil
            else
                -- A requested icon that failed to load is an error, not a cue
                -- to silently use the template icon.
                return nil, why
            end
        end
        local id, err = call(g.phone.app_add, tostring(name), opts.label, key)
        if id == false or id == nil then
            return false, err or "the native bridge refused the app"
        end
        return id, nil
    end

    function provider.phone_open(_app: string): (boolean, string?)
        return false, "native phone apps cannot be opened; add an app entry instead"
    end

    function provider.phone_reminder(opts: any): (any, any)
        if type(opts) ~= "table" then
            return nil, "opts is not a table"
        end
        if type(opts.title) ~= "string" then
            return nil, "title is not a string"
        end
        if opts.body ~= nil and type(opts.body) ~= "string" then
            return nil, "body is not a string"
        end
        local id, err = call(g.phone.reminder_add, opts.title, opts.body)
        if id == false or id == nil then
            return false, err or "the native bridge refused the reminder"
        end
        return id, nil
    end

    function provider.phone_message(opts: any): (any, any)
        if type(opts) ~= "table" then
            return nil, "opts is not a table"
        end
        local thread = if opts.conversation ~= nil then opts.conversation else opts.sender
        if type(thread) ~= "string" then
            return nil, "message needs a conversation"
        end
        if type(opts.body) ~= "string" then
            return nil, "body is not a string"
        end
        local id, err = call(g.phone.message_send, thread, opts.body)
        if id == false or id == nil then
            return false, err or "the native bridge refused the message"
        end
        return id, nil
    end

    function provider.phone_post(opts: any): (any, any)
        if type(opts) ~= "table" then
            return nil, "opts is not a table"
        end
        if type(opts.author) ~= "string" then
            return nil, "author is not a string"
        end
        if opts.body ~= nil and type(opts.body) ~= "string" then
            return nil, "body is not a string"
        end
        local key, why = picture_key(g, opts.picture)
        if why ~= nil then
            return false, why
        end
        local id, err = call(g.phone.feed_post, opts.author, opts.body, key)
        if id == false or id == nil then
            return false, err or "the native bridge refused the post"
        end
        return id, nil
    end

    function provider.phone_wallpaper(opts: any): (boolean, string?)
        local value = if type(opts) == "table" then opts.path else opts
        local name = if type(opts) == "table" then opts.name else nil
        local key, why = picture_key(g, value, name)
        if why ~= nil then
            return false, why
        end
        if is_zero_key(key) then
            return false, "wallpaper needs a path or picture key"
        end
        local ok, err = call(g.phone.wallpaper_set, key)
        if ok == false then
            return false, err or "the native bridge refused the wallpaper"
        end
        return true, nil
    end

    -- The native picture set has no handle or remove call. The facade wants an
    -- id, so the adapter mints one; `phone.remove("picture", id)` says why it
    -- cannot be removed.
    function provider.phone_picture(opts: any): (any, any)
        if type(opts) ~= "table" then
            return nil, "opts is not a table"
        end
        local key, why = picture_key(g, opts.path)
        if why ~= nil then
            return false, why
        end
        if is_zero_key(key) then
            return false, "picture needs a path or picture key"
        end
        local ok, err = call(g.phone.picture_set, key)
        if ok == false then
            return false, err or "the native bridge refused the picture"
        end
        state.next_id += 1
        return state.next_id, nil
    end

    function provider.phone_remove(kind: string, id: number): (boolean, string?)
        if type(id) ~= "number" then
            return false, "id is not a number"
        end
        if kind == "app" then
            local ok, err = call(g.phone.app_remove, id)
            if ok == false then
                return false, err or "the native bridge refused the app removal"
            end
            return true, nil
        end
        return false, string.format("native phone %s removal is not supported", tostring(kind))
    end

    function provider.pause_row(opts: any): (any, any)
        if type(opts) ~= "table" then
            return nil, "opts is not a table"
        end
        if type(opts.text) ~= "string" then
            return nil, "text is not a string"
        end
        if opts.enabled == false then
            return false, "native pause rows cannot be disabled"
        end
        if opts.on_select ~= nil then
            -- The native row opens an alert page; it has no selection callback.
            return false, "native pause rows do not report selection"
        end
        local id, err = call(g.pause.row_add, opts.text)
        if id == false or id == nil then
            return false, err or "the native bridge refused the pause row"
        end
        return id, nil
    end

    function provider.pause_remove(id: number): (boolean, string?)
        if type(id) ~= "number" then
            return false, "id is not a number"
        end
        local ok, err = call(g.pause.row_remove, id)
        if ok == false then
            return false, err or "the native bridge refused the row removal"
        end
        return true, nil
    end

    function provider.settings_section(opts: any): (any, any)
        if type(opts) ~= "table" then
            return nil, "opts is not a table"
        end
        if type(opts.title) ~= "string" then
            return nil, "title is not a string"
        end
        local id, err = call(g.settings.section_add, opts.title)
        if id == false or id == nil then
            return false, err or "the native bridge refused the section"
        end
        state.settings_sections[id] = true
        return id, nil
    end

    function provider.settings_row(opts: any): (any, any)
        if type(opts) ~= "table" then
            return nil, "opts is not a table"
        end
        if type(opts.section) ~= "number" then
            return nil, "section is not a section id"
        end
        if type(opts.label) ~= "string" then
            return nil, "label is not a string"
        end
        local kind = opts.kind
        if kind ~= nil and kind ~= 0 and kind ~= "bool" and kind ~= "toggle" and kind ~= "label" then
            return false, string.format("native Settings rows support bool switches only; kind %q is not supported", tostring(kind))
        end
        if opts.value ~= nil and type(opts.value) ~= "boolean" and opts.value ~= 0 and opts.value ~= 1 then
            return false, "value must be a boolean or 0/1"
        end
        if opts.on_change ~= nil and type(opts.on_change) ~= "function" then
            return false, "on_change is not a function"
        end
        local native_kind = if kind == nil or kind == "label" then nil else "bool"
        local id, err = call(g.settings.row_add, opts.section, opts.label, native_kind, opts.value, opts.on_change)
        if id == false or id == nil then
            return false, err or "the native bridge refused the Settings row"
        end
        state.settings_rows[id] = true
        return id, nil
    end

    -- The facade has one settings remove; remember which native kind each id was.
    function provider.settings_remove(id: number): (boolean, string?)
        if type(id) ~= "number" then
            return false, "id is not a number"
        end
        local ok: any, err: any
        if state.settings_sections[id] then
            ok, err = call(g.settings.section_remove, id)
            if ok ~= false then
                state.settings_sections[id] = nil
            end
        elseif state.settings_rows[id] then
            ok, err = call(g.settings.row_remove, id)
            if ok ~= false then
                state.settings_rows[id] = nil
            end
        else
            return false, "unknown Settings row or section id"
        end
        if ok == false then
            return false, err or "the native bridge refused the removal"
        end
        return true, nil
    end

    function provider.radio_add_station(opts: any): (any, any)
        if type(opts) ~= "table" then
            return nil, "opts is not a table"
        end
        if type(opts.name) ~= "string" then
            return nil, "name is not a string"
        end
        local key, why = picture_key(g, opts.icon)
        if why ~= nil then
            -- No picture path in this build: still add the station, without an
            -- icon, so the entry is usable.
            key = nil
        end
        local id, err = call(g.radio.station_add, opts.name, key)
        if id == false or id == nil then
            return false, err or "the native bridge refused the station"
        end
        return id, nil
    end

    function provider.radio_remove_station(id: number): (boolean, string?)
        if type(id) ~= "number" then
            return false, "id is not a number"
        end
        local ok, err = call(g.radio.station_remove, id)
        if ok == false then
            return false, err or "the native bridge refused the station removal"
        end
        return true, nil
    end

    function provider.radio_set_tile(station: number, opts: any): (boolean, string?)
        if type(station) ~= "number" then
            return false, "station is not a station id"
        end
        if type(opts) ~= "table" then
            return false, "opts is not a table"
        end
        local key, why = picture_key(g, opts.picture)
        if why ~= nil then
            return false, why
        end
        if is_zero_key(key) then
            return false, "a radio tile needs a picture"
        end
        local ok, err = call(g.radio.tile_set, station, key)
        if ok == false then
            return false, err or "the native bridge refused the radio tile"
        end
        return true, nil
    end

    -- Surface truth from the native status line, so the facade does not claim a
    -- surface the native bridge still refuses. The status format is the core's
    -- own; only the tokens below are read.
    function provider.capabilities(): any
        local status = call(g.status)
        if type(status) ~= "string" then
            return nil
        end
        local function has(token: string): boolean
            return string.find(status, token, 1, true) ~= nil
        end
        local c: any = {}
        if has("hud=ready") then
            c.notice = "native"
            c.notice_kinds = "native"
            c.hud = "native"
        end
        if has("groups=prompts") then
            c.group = "native"
        end
        if has("pages=ready") or has("pages=symbols_ok") then
            c.page = "native"
        end
        if has("radio=ready") or has("radio=symbols_ok") then
            c.radio_stations = "native"
        end
        if has("phone=not_supported") then
            c.phone = false
            c.phone_apps = false
            c.phone_reminders = false
            c.phone_messages = false
            c.phone_feed = false
            c.phone_wallpaper = false
            c.phone_pictures = false
        end
        if has("pause/settings=not_supported") or has("pause=not_supported") then
            c.pause = false
            c.pause_rows = false
        end
        if has("pause/settings=not_supported") or has("settings=not_supported") then
            c.settings = false
            c.settings_rows = false
        end
        return c
    end

    return provider
end

-- Builds a facade provider from a native `vise.gameui` table, or nil when the
-- bridge is unavailable or does not match the table this adapter maps.
function M.provider_from(g: any): any
    if type(g) ~= "table" then
        return nil
    end
    if type(g.available) ~= "function" then
        return nil
    end
    local ok, available = pcall(g.available)
    if not ok or available ~= true then
        return nil
    end
    if not ready(g) then
        return nil
    end
    return build(g)
end

return M
