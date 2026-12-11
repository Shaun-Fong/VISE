# UI kit gallery

Every screen and HUD piece of the [UI kit](kit.md), with the code that drew
it. Each picture comes from that code, run in the offline host
(`scripts/ui-kit-preview.py`).

These pictures use the kit's own font, buttons and stand-in art, over a plain
background: nothing in them comes from the game. In the game, VISE reads the
game's own font, buttons and pictures while it runs, and the same code draws in
the game's look, with its menu icons, alert art and page art.

Every piece below assumes:

```lua
local UI = require("ui_kit")
vise.on_tick(UI.tick)
```

## A menu

![A menu with a heading, a toggle, a slider, a choice, an action and an info row](gallery/menu.jpg)

```lua
local menu = UI.menu("Options", {
    UI.header("Driving"),
    UI.toggle("Cruise Control", true),
    UI.slider("Traffic", { min = 0, max = 10, step = 1, value = 6 }),
    UI.choice("Weather", { "Clear", "Rain", "Fog" }, 1),
    UI.action("Reset Everything"),
    UI.info("Version", "1.2"),
})
UI.open_with(menu, { key = "F5", pad = { "LB", "DPAD_RIGHT" } })
```

## The pause menu's home

![The pause home: the VI logo and its rows](gallery/pause.jpg)

```lua
local game = UI.menu("Game", { UI.action("Save Game"), UI.action("Load Game") })
local home = UI.pause({
    rows = {
        UI.action("Map", nil, { icon = "menu_map" }),
        UI.submenu("Game", game, { icon = "menu_game" }),
        UI.action("Settings", nil, { icon = "menu_settings" }),
    },
})
home:open() -- or UI.open_with(home, { key = "F5" }): a screen shows once opened
```

## A purple page with tabs

![A Settings page: tabs, rows with values, and the selected row's description](gallery/page.jpg)

```lua
local page = UI.page({ title = "Settings", tabs = {
    { name = "Display", rows = {
        UI.toggle("Subtitles", true, nil, { desc = "Show what people say at the bottom of the screen." }),
        UI.slider("Brightness", { min = 0, max = 10, step = 1, value = 5, desc = "How bright the picture is." }),
        UI.choice("Units", { "Metric", "Imperial" }, 1, nil, { desc = "Distances in metres or feet." }),
    } },
    { name = "Audio", rows = { UI.slider("Music", { min = 0, max = 10, step = 1, value = 7 }) } },
} })
page:open()
```

## An alert

![A full-screen alert: a title, a line under it, one button](gallery/alert.jpg)

```lua
UI.alert({ title = "Shift Over", body = "Head back to the station to sign off.",
    hints = { { "A", "Got it" } } })
```

## A question

![A full-screen question with three answers](gallery/choose.jpg)

```lua
UI.choose("Where To?", "Pick a drop-off point.", { "Docks", "Airport", "Hills" }, function(i, text) end)
UI.confirm("Sell the Car?", "The car goes for good.", function(yes) end) -- yes or no
```

## A quick-pick wheel

![A ring of eight choices, Map pointed at](gallery/wheel.jpg)

```lua
local wheel = UI.wheel({ "Map", "Phone", "Camera", "Radio", "Horn", "Lights", "Wave", "Whistle" },
    function(i, item) end, { title = "Quick Actions" })
UI.open_with(wheel, { key = "HOME", pad = { "RB", "DPAD_RIGHT" } })
```

## Text entry

![An on-screen keyboard with a field holding "Coupe"](gallery/keyboard.jpg)

```lua
UI.keyboard({ title = "Name Your Car", value = "Coupe", max = 16,
    on_done = function(text) end }):open()
```

## The Mods menu

![The shared Mods page listing three mods](gallery/mods.jpg)

```lua
UI.register("Delivery Jobs", menu, { desc = "Deliveries across the city, with a timer." })
```

Every script that registers is on the same page: F10 or LB + RB opens it.

## HUD pieces

![A timer, an info panel with a meter, a checklist, an objective and a hold prompt](gallery/hud.jpg)

```lua
UI.timer(83, { label = "Time Left" })
UI.panel({ title = "Delivery", value = "$450", anchor = "top_right",
    lines = { "Parcels: 3 of 5", "Late: 0" }, meter = { 0.7, "Cargo", "70%" } })
UI.checklist({ title = "Jobs", items = { { "Pick up the van", true }, "Load the parcels", { "Avoid the police", false } } })
UI.objective("Take the parcel to **Vice Beach**.", { time = math.huge })
UI.hold("extra", "Hold to Drop the Cargo", { time = 1.5, on_done = function() end })
```

Not pictured: `UI.label` (a label over a person, car or place), `UI.subtitles`,
`UI.spinner`, `UI.bar`, and the game's own notices and list menu, which the
game draws itself. See [kit.md](kit.md#ready-made-hud-pieces).
