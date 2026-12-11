# Building Mods for VISE

This guide covers writing, validating, and testing both **Luau scripts** (`.luau`) with the VS Code Modder Kit (`sdk/vscode/` + `sdk/luau/vise.d.luau`) and **native plugins** (`.asi` on Windows x64 or `.so` on Linux x64 in C++20 or C11) against VISE's public `C ABI 1.1`, invoking any of the **6,829** binary-audited `1.0.2.1` natives via `<vise_game.hpp>`, `<vise_natives.hpp>`, or `vise.native.*`, avoiding critical **GTA VI `1.0.2.1` Modder Gotchas**, building HUD/menu overlays, configuring `vise.ini`, and diagnosing plugin load or runtime faults.

For deeper specifications, see the [Getting Started Guide](getting-started.md), [C ABI Specification](abi.md), [Natives & Interface Invocation (ABI 1.1)](natives-abi-1.1.md), [GTA VI `1.0.2.1` ECS & Engine Reference](architecture/gta6-scarlett-ecs-reference.md), [Installer & Diagnostics CLI (`vise-manage`)](installer-cli.md), [Linux Compatibility Runner Guide (`LD_PRELOAD`)](linux-runner-guide.md), and [Luau Plugin Guide](../plugins/luau/README.md).

---

## Quick-Start: Generate a Mod in One Command

Scaffold a ready-to-build **C++20**, **strict C11**, or **hot-reloadable Luau** mod with zero external dependencies using [`scripts/create-vise-mod.ps1`](../scripts/create-vise-mod.ps1) (Windows PowerShell 5.1 & 7), [`scripts/create-vise-mod.sh`](../scripts/create-vise-mod.sh) (Linux / macOS / Git Bash), or `vise-manage new-mod`:

**Windows (PowerShell):**

```powershell
# C++20 native plugin (.asi / .so) with <vise.hpp> + <vise_natives.hpp>
.\scripts\create-vise-mod.ps1 -Name MyMod -Language cpp -OutDir .\my-mod -Author "YourName"

# Strict C11 native plugin (.asi / .so) with <vise.h>
.\scripts\create-vise-mod.ps1 -Name MyCMod -Language c -OutDir .\my-c-mod -Author "YourName"

# Hot-reloadable Luau mod with HUD/menu callbacks + luau-lsp VS Code config
.\scripts\create-vise-mod.ps1 -Name MyLuauMod -Language luau -OutDir .\my-luau-mod -Author "YourName"
```

**Linux / Bash:**

```bash
./scripts/create-vise-mod.sh --name MyMod --lang cpp --out ./my-mod --author "YourName"
./scripts/create-vise-mod.sh --name MyCMod --lang c --out ./my-c-mod --author "YourName"
./scripts/create-vise-mod.sh --name MyLuauMod --lang luau --out ./my-luau-mod --author "YourName"
```

| Template (`-Language` / `--lang`) | Generated Files | Highlights |
| :--- | :--- | :--- |
| `cpp` | `CMakeLists.txt`, `src/plugin.cpp`, `README.md` | C++20 ABI 1.1 plugin using `find_package(VISE 0.1 CONFIG)` or `VISE_ROOT/sdk/include`, compile-time `PLAYER`/`ENTITY`/`CLOCK` natives, offline-safe guard, `/W4 /WX` clean |
| `c` | `CMakeLists.txt`, `src/plugin.c`, `README.md` | Strict C11 ABI 1.1 plugin using `VISE_PLUGIN_ENTRY`/`VISE_PLUGIN_SHUTDOWN`, `register_tick`, `log`, and `resolve_native_name` |
| `luau` | `<slug>.luau`, `.luaurc`, `.vscode/settings.json`, `README.md` | Offline-safe starter with `vise.native.available()`, `vise.on_tick`, `vise.input` edge detection, `vise.ui.on_hud` + `vise.ui.on_menu`, and `luau-lsp` pointing to `sdk/luau/vise.d.luau` |

Both scaffolders validate the mod name, auto-detect the VISE SDK root (overridable via `-ViseRoot` / `--vise-root`), and refuse to overwrite a non-empty target directory unless `-Force` / `--force` is passed.

---

## 1. Quickstart with Luau

VISE's first-party Luau `0.748` runtime (`vise-luau.asi` with a **`KERNEL32.dll`-only** static runtime on Windows, and native `libvise-luau.so` on Linux) runs on the public C ABI and lets you hot-reload scripts without a C/C++ compiler.

### VS Code Modder Kit (`sdk/vscode/` + `sdk/luau/vise.d.luau`)

1. Install the [Luau Language Server](https://marketplace.visualstudio.com/items?itemName=JohnnyMorganz.luau-lsp) extension in VS Code.
2. Copy [`sdk/vscode/settings.recommended.json`](../sdk/vscode/settings.recommended.json) into `.vscode/settings.json` (sets `*.luau` association, strict diagnostics, inlay hints, and `"luau-lsp.types.definitionFiles": ["sdk/luau/vise.d.luau"]`).
3. Copy [`sdk/vscode/vise-luau.code-snippets`](../sdk/vscode/vise-luau.code-snippets) and [`sdk/vscode/vise-cpp.code-snippets`](../sdk/vscode/vise-cpp.code-snippets) into `.vscode/` for ready-made VISE Luau and C++20 snippets.

`sdk/luau/vise.d.luau` provides full hover docs, type checking, and autocomplete for `vise.log`, `vise.on_tick`, `vise.wait`/`WAIT`, `require`, `vise.joaat`, `vise.joaat_lit`, `vise.mm3_64`, `vise.version`, `vise.platform`, `vise.stats`, `vise.timer.*`, `vise.events.*`, `vise.storage.*`, `vise.audio.play`, `vise.menu.*`, `vise.input.*`, `vise.memory.*`, `vise.native.*`, `vise.ui.*`, and all **6,829** verified GTA VI `1.0.2.1` natives across **58** namespaces (callable by canonical name or `"0x..."` 64-bit hash at runtime).

### Static Luau Script Validator & Offline Catalog Lookup (`validate-luau-scripts.py` / `vise-manage`)

Before dropping a script into GTA VI, validate it statically against `profiles/natives.1.0.2.1.json` and `docs/ragetools-pr-patches.json` (backed by **31** unit tests in `scripts/test-validate-luau.py`), or query natives/assets offline via `vise-manage lookup`:

```bash
# Validate all 18 bundled scripts (runs in CI) — or via `vise-manage validate --strict --check`
python scripts/validate-luau-scripts.py --strict --check

# Validate a single custom script or directory
python scripts/validate-luau-scripts.py ./my-luau-mod --strict

# Instant offline lookup across 1.0.2.1 natives, vehicles, weapons, explosions, radio, and mods
python scripts/vise-manage.py lookup SET_PLAYER_WANTED_LEVEL
```

The validator catches unknown/hallucinated 64-bit native hashes, typoed `NAMESPACE::NAME` identifiers (with suggestions), known crash/overflow ABI hazards and NOOP stubs, dead `PLAYER::SET_PLAYER_MODEL` calls, Wave 4/5 scale & misnaming traps (`SET_VEHICLE_ENGINE_HEALTH`/`DIRT_LEVEL` > `1.0`, `SET_PED_ARMOUR` timer trap, `NEW_LOAD_SCENE_STOP`, `SET_RAIN`/`SET_WIND_DIRECTION`), and degree-vs-radian conversion mistakes on `GET_ENTITY_HEADING` / `GET_GAMEPLAY_CAM_ROT`.

### 18 Strict-Validated `.luau` Scripts (`scripts/examples/` & `scripts/lib/`)

VISE ships [`scripts/lib/vise_helpers.luau`](../scripts/lib/vise_helpers.luau) (entity/vehicle/world/input helpers + bit-for-bit MurmurHash3_x64_128 `model_hash64()`) and **17** strict-validated `.luau` example scripts in [`scripts/examples/`](../scripts/examples/) (**18** total strict-validated `.luau` files; see [`scripts/examples/README.md`](../scripts/examples/README.md) for the complete hotkey matrix):

| Script | Highlights |
| :--- | :--- |
| [`leonida_tour.luau`](../scripts/examples/leonida_tour.luau) | Guided sightseeing tour across 10 binary-verified `1.0.2.1` Leonida landmarks with collision-streaming ground placement, Auto-Tour slideshow, persistent last-stop memory (`vise.storage`), and `leonida_tour:arrived` broadcasts (`vise.events`) |
| [`stunt_vehicle_plus.luau`](../scripts/examples/stunt_vehicle_plus.luau) | Rocket Boost, Car Jump vertical impulse, Instant Flip & Full 6-Tyre Repair + Wash, and Siren/Fullbeam Lightshow with `vise.storage` tuning |
| [`storm_director.luau`](../scripts/examples/storm_director.luau) | Dynamic Vice Coast Hurricane & Ocean Wave Director cycling weather via `SET_CURR_WEATHER_STATE`, Beaufort wave scale (`0`–`12`), lightning flashes, and `leonida_tour:arrived` coastal synergy |
| [`gravity_sandbox.luau`](../scripts/examples/gravity_sandbox.luau) | Camera-aimed gravity wells (`PED::CREATE_GRAVITY_WELL` using radian `GET_GAMEPLAY_CAM_ROT`), Zero-Gravity float thruster, and Slow-Mo Bullet Time |
| [`native_inspector.luau`](../scripts/examples/native_inspector.luau) | Live entity/coord/heading (radians + `math.deg`)/64-bit model/protagonist (`Jason`/`Lucia`) inspector with persistent JSON bookmarks (`vise.storage`) and `"inspector:snapshot"` events |
| [`protagonist_switcher.luau`](../scripts/examples/protagonist_switcher.luau) | Safe synchronous **Path A `Jason <-> Lucia` Switcher** (`PLAYER::_CHANGE_PLAYER_TO_PED`, zero TLS crash risk) with configurable hotkey & `"protagonist:swapped"` events |
| [`super_powers.luau`](../scripts/examples/super_powers.luau) | Super Jump, Low-Gravity Glide, Velocity Dash, Explosive Punch, and Super Sprint with `vise.storage` persistence and `vise.events` telemetry |
| [`session_logger_hud.luau`](../scripts/examples/session_logger_hud.luau) | Cross-script `vise.events` telemetry HUD & persistent Favorite Warp Book with compass heading, odometer, and undo warp |
| [`freecam.luau`](../scripts/examples/freecam.luau) | Smooth 6-DoF cinematic camera with roll, FOV zoom, streaming focus, and teleport-to-camera (`F7`) |
| [`chaos_guns.luau`](../scripts/examples/chaos_guns.luau) | Weapon effects cycler (**Teleport / Explosion / Lightning Strike Gun**) + color-coded `vise.ui.*` HUD badge (`F9`) |
| [`world_director.luau`](../scripts/examples/world_director.luau) | Weather, Clock, Slow-Mo, Rain/Wind, Lightning, and City Blackout studio panel + status bar |
| [`vehicle_sandbox.luau`](../scripts/examples/vehicle_sandbox.luau) | Smooth Nitro Boost (`Hold E`), Instant Repair & Wash (`F5`), Auto-Flip, and pure-Luau Digital Speedometer HUD |
| [`ped_companions.luau`](../scripts/examples/ped_companions.luau) | Combat Aura, Peacekeeper (Police Ignore / Friendly), Clear Nearby Threats, hostile radar, and Nearest Road Teleport |
| [`vise_trainer.luau`](../scripts/examples/vise_trainer.luau) | All-in-one hotkey trainer (Godmode, Never Wanted, Infinite Ammo, Waypoint TP, Vehicle Boost/Repair, Clock, Slow-Mo); hotkeys off until `hotkeys = true` at its top |
| [`custom_hud_example.luau`](../scripts/examples/custom_hud_example.luau) | Custom-styled *Neon Dusk* floating `vise.ui.on_menu` window paired with a screen-space telemetry HUD |
| [`heartbeat.luau`](../scripts/examples/heartbeat.luau) & [`state_machine.luau`](../scripts/examples/state_machine.luau) | Minimal `WAIT(ms)` coroutine, `dt` accumulator, and multi-handler state-machine references |

Every example runs cleanly in offline hosts (`vise.native.available() == false`), passes `validate-luau-scripts.py --strict --check`, and hot-reloads live when saved in your watched `scripts/` directory.

### Live Watch Loop with `vise-offline-demo.exe`

```powershell
New-Item -ItemType Directory -Path '.\my-scripts' -Force | Out-Null
Copy-Item -LiteralPath '.\scripts\examples\leonida_tour.luau' -Destination '.\my-scripts\leonida_tour.luau'
.\bin\vise-offline-demo.exe --watch '.\my-scripts'
```

- Pressing **Enter** dispatches two `250 ms` host ticks (`500 ms` total host time).
- Saving a `.luau` file triggers hot reload once two matching snapshots are observed at least `250 ms` of host time apart.
- Type `quit` to stop the host cleanly.

### Luau Script API

Every `.luau` file runs inside its own isolated VM initialized with only the VISE bindings:

| Binding | Signature | Behavior |
| :--- | :--- | :--- |
| `vise.log` | `vise.log(message)` | Logs an info message to the host console or `vise.log` (truncated to `256` bytes). |
| `vise.on_tick` | `vise.on_tick(function(dt) ... end)` | Registers a tick handler during top-level init. Handlers run in registration order. |
| `vise.on_unload` | `vise.on_unload(function(reason) ... end)` | Registers a cleanup handler at any time. Handlers run once, newest first, when the script is replaced by a reload (`"reload"`), leaves the scripts folder (`"removed"`), or the plugin stops (`"shutdown"`). Natives work for `"reload"` and `"removed"`, which run on the script tick. |
| `WAIT` / `vise.wait` | `WAIT(ms)` or `vise.wait(ms)` | Yields the active tick handler for `0` to `60000` ms of positive finite host time. `WAIT(0)` yields until the next tick. |
| `vise.joaat` | `vise.joaat(text): number` | Case-insensitive ASCII 32-bit Jenkins One-At-A-Time hash, matching `vise::core::joaat`. |
| `vise.version` | `vise.version(): {version, abi_major, abi_minor, engine}` | Returns VISE runtime version, C ABI major/minor (`1.1`), and Luau engine identifier. |
| `vise.platform` | `vise.platform(): "windows" \| "linux" \| "unknown"` | Returns the active host platform identifier. |
| `vise.stats` | `vise.stats(): {uptime_ms, ticks, scripts_loaded, active_listeners, storage_keys, last_tick_us, max_tick_us}` | Returns a live snapshot of runtime tick latency, loaded scripts, event listeners, and storage telemetry. |
| `vise.events` | `on(name, fn) -> token`, `off(token) -> bool`, `emit(name, payload?) -> number` | Cross-script pub/sub event bus with isolated value marshaling, recursion-depth caps, and automatic subscription cleanup on hot reload or unload. |
| `vise.storage` | `get(k)`, `set(k, v)`, `remove(k)`, `clear()`, `keys()` | Sandboxed per-script JSON KV persistence under `<scripts_dir>/.data/<script_stem>.json` with atomic replacement, strict path-traversal rejection, and a `64 KiB` cap. |
| `vise.input` | `is_key_down(vk)`, `is_down(vk_or_name)`, `just_pressed(vk_or_name)` | Polls held keys or per-script rising-edge presses using numeric VKs (`0..255`) or case-insensitive friendly names (`"F7"`, `"W"`, `"SPACE"`, `"SHIFT"`, `"NUMPAD5"`, etc.); returns `false` on Linux/offline. |
| `vise.input` (gamepad) | `pad_connected()`, `pad_is_down(button)`, `pad_just_pressed(button)`, `pad_axis(axis)` | Reads the gamepad the game reads through XInput (the physical pad or the `vise-mnk` virtual pad, minus buttons `vise-menu` masks while open). Buttons: `"A"`, `"B"`, `"X"`, `"Y"`, `"LB"`, `"RB"`, `"LT"`, `"RT"`, `"LS"`, `"RS"`, `"START"`, `"BACK"`, `"DPAD_UP"` ... (PlayStation names work too). Axes: `"LX"`, `"LY"`, `"RX"`, `"RY"` in `-1..1`, `"LT"`, `"RT"` in `0..1`. Answers `false` / `0` on Linux, offline, with no pad, and for unknown names. |
| `vise.memory` | `read(address, size): buffer?`, `read_string(address): string?` | Checked, read-only copies of game memory at an address a native returned (the `"0x..."` string of a `u64` return, or a number): up to `4096` bytes into a new `buffer`, or NUL-terminated text (cut at `4096` bytes). `nil` when the memory is not readable; never crashes the game. Windows and Linux. |
| `vise.native.available` | `vise.native.available(): boolean` | Returns `true` when the host exposes the ABI 1.1 `"natives"` capability. |
| `vise.native.resolve` | `vise.native.resolve(name): string?` | Resolves any of the 6,829 canonical native names (e.g. `"PLAYER::PLAYER_PED_ID"`) to an uppercase `"0x%016llX"` hex string, or `nil`. |
| `vise.native.handle_valid` | `vise.native.handle_valid(handle): boolean` | Returns `true` iff `handle` is a 16-byte raw string with at least one non-zero byte. |
| `vise.native.call` | `vise.native.call(target, sig, ...)` | Invokes a native on the active script tick by `"0x..."` hex hash or canonical name using `"<args>-><rets>"` (`i32`, `u32`, `b`/`bool`, `f32`, `i64`, `u64`, `h`/`handle`, `v3`/`vec3`, `str`/`string`: text, a Luau string as an argument and a string or `nil` as a return, and, for arguments only, `buf`/`buffer`: a non-empty Luau `buffer` passed as the address of its bytes, valid for the call). `u64` returns `"0x%016llX"` to preserve full 64-bit precision. Non-`VISE_OK` raises a contained Luau error catchable with `pcall`. |
| `vise.native.interface_call` | `vise.native.interface_call(type_id, slot, sig, ...)` | Invokes a typed interface virtual-slot method on the active script tick with the same signature marshaling. |
| `vise.ui.on_menu` / `vise.ui.on_hud` | `vise.ui.on_menu(fn)` / `vise.ui.on_hud(fn)` | Registers overlay menu or always-on screen-space HUD draw callbacks (`window`, `text`, `button`, `checkbox`, `slider_float`, `slider_int`, `draw_rect`, `draw_text`, `draw_line`, `draw_image`, `load_font`, `push_font`, `pop_font`, `measure_text` - see [`sdk/luau/vise.d.luau`](../sdk/luau/vise.d.luau)). `load_font` may also run at top level or in `on_tick`. Never call `vise.native.*` inside UI callbacks; exchange state/flags with `vise.on_tick`. |

#### Calling Natives, Friendly Input, Storage & Events in Luau

Always gate native calls on `vise.native.available()` and wrap them in `pcall` inside `vise.on_tick` (never at top-level init or inside `vise.ui.*` callbacks):

```lua
local last_x = vise.storage.get("last_x")
if last_x then
    vise.log("restored previous X bookmark: " .. tostring(last_x))
end

vise.events.on("bookmark:dump", function()
    vise.log("bookmark:dump requested, last_x=" .. tostring(vise.storage.get("last_x")))
end)

if not vise.native.available() then
    vise.log("natives unavailable on this host; staying idle")
    return
end

vise.on_tick(function()
    if vise.input.just_pressed("F6") then
        local ok, ped = pcall(vise.native.call, "PLAYER::PLAYER_PED_ID", "->h")
        if ok and vise.native.handle_valid(ped) then
            local ok_pos, x, y, z = pcall(vise.native.call, "ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped, true)
            local ok_h, h_rad = pcall(vise.native.call, "ENTITY::GET_ENTITY_HEADING", "h->f32", ped)
            if ok_pos and ok_h then
                local h_deg = (math.deg(h_rad) % 360 + 360) % 360
                vise.storage.set("last_x", x)
                vise.events.emit("bookmark:saved", { x = x, y = y, z = z, heading_deg = h_deg })
                vise.log(string.format("saved: (%.1f, %.1f, %.1f) hdg=%.1f deg", x, y, z, h_deg))
            end
        end
    end
end)
```

#### Coroutine & `dt` Semantics

- **Looping coroutine (`while true do ... WAIT(ms) ... end`)**: The handler stays yielded across ticks and resumes right after `WAIT(ms)` with its local variables preserved.
- **Returning handler (no loop)**: When a handler returns normally, its thread is released and it starts fresh on the next tick with that tick's `dt` (in seconds).

### Error Recovery & Last-Good Reload

- **Syntax or initialization errors**: Candidate edits compile and initialize inside an isolated VM before committing. On error, the candidate is discarded and the previously running VM and its timers continue uninterrupted.
- **Undo preservation**: Restoring the exact previously running source after a rejected edit keeps the active VM and its in-flight timers intact without resetting.
- **Per-handler fault isolation**: A runtime error inside one tick handler retires only that handler and its timer; peer handlers keep ticking. The log shows the error, its stack trace (`  at boom.luau:2 function explode`, one line per frame) and `on_tick handler stopped; edit and save boom.luau to reload it`: the script reloads, with all its handlers, once the file is saved with changes.
- **Too many scripts**: When the scripts folder holds more loadable `.luau` files than `max_scripts`, new files and edits are not loaded (running scripts keep running) and the log says once how many there are, the limit, and to raise `max_scripts` under `[luau]` in `vise.ini` or run `vise-manage scripts disable <name>`. The folder may also hold at most 4 entries of any kind per script (at least 64).
- **Files over the source limit**: A `.luau` file larger than `max_source_bytes` is not loaded and the log names it and the limit once. If a version of the script is already running it keeps running, unless the folder is at its `max_scripts` limit and a loadable file needs the slot.
- **Clean replacement**: Valid edits replace the script with a fresh interpreter and automatically clean up prior `vise.events` subscriptions and timers.
- **Unload handlers**: Before the previous version is released, its `vise.on_unload` handlers run so it can delete what it spawned and put game state back. A rejected edit runs no handlers: the running version stays as it is.

### Sandbox Limits

The Luau interpreter starts with **no OS/IO libraries** (`os`, `io`, `debug`, `coroutine`, `utf8`, `require`, `loadfile`, `dofile` are unavailable). `print` raises `print is not available in VISE Luau; use vise.log(message)`, and [`sdk/vscode/settings.recommended.json`](../sdk/vscode/settings.recommended.json) hides these globals from luau-lsp. Safe pure libraries (`math`, `string`, `table`, `bit32`, `buffer`) alongside the read-only `vise` table, `WAIT`, and `pcall` are exposed.

| Resource | Limit |
| :--- | :--- |
| Script source size (`VISE_LUAU_MAX_SOURCE_BYTES`) | `256 KiB` (`262,144` bytes) |
| Tick handlers per script | `8` (`vise.on_tick` allowed during init only) |
| Unload handlers per script | `8` (`vise.on_unload` allowed at any time) |
| Interpreter memory quota | `8 MiB` per script VM (counts Luau's object pages, not only live data) |
| Execution budget | `20,000` VM safepoints per init or handler resume |
| `WAIT(ms)` / `vise.wait(ms)` range | `0` to `60,000` ms (finite number) |
| Log budget | `16` buffered messages during init, `16` per tick, `256` bytes max per line |
| `vise.storage` per-script JSON file | `64 KiB` max under `<scripts_dir>/.data/<script_stem>.json` |
| Watched directory | Up to `8` direct regular `.luau` files, `64` total directory entries, `250 ms` debounce |

---

## 2. Building a Native `.asi` / `.so` Mod (C++20 & C11)

Native plugins communicate with VISE strictly through the versioned C ABI (`sdk/include/vise.h`, currently **ABI 1.1**, strictly backward compatible with ABI 1.0 plugins). No C++ runtime objects, STL types, or exceptions cross the module boundary.

### Complete Standalone C++20 Examples (`examples/`)

VISE ships **2** complete, standalone C++20 example mods that build cleanly out of the box against either the repository's `sdk/include` or an installed VISE SDK under `/W4 /WX` (MSVC) and `-Wall -Wextra -Wpedantic -Werror` (GCC/Clang):

- [`examples/cpp-native-mod/`](../examples/cpp-native-mod/) ([README](../examples/cpp-native-mod/README.md)) — Minimal ABI 1.1 `.asi`/`.so` template using `<vise_game.hpp>` and `<vise_natives.hpp>` with graceful offline execution and zero static `user32.dll` imports.
- [`examples/cpp-telemetry-hud/`](../examples/cpp-telemetry-hud/) ([README](../examples/cpp-telemetry-hud/README.md)) — Standalone zero-ImGui C++20 telemetry HUD demonstrating `<vise_game.hpp>`, radian-to-compass conversion (`GET_ENTITY_HEADING`), protagonist detection (`Jason`/`Lucia`), Leonida region classification (`X ∈ [-10156, +4712], Y ∈ [-8574, +10742]`), mutex-guarded tick-to-UI snapshotting (`register_ui`), and standalone C++20 unit tests (`telemetry_math_tests`).

```powershell
# Build & test examples/cpp-telemetry-hud directly against in-tree sdk/
cmake -S examples/cpp-telemetry-hud -B build/telemetry-hud -G "Visual Studio 17 2022" -A x64 -DVISE_SDK_ROOT=sdk
cmake --build build/telemetry-hud --config Release
ctest --test-dir build/telemetry-hud -C Release --output-on-failure
```

### Obtaining the SDK & CMake Setup

Choose either option:
1. **From a Windows x64 package ZIP**: Extract `VISE-Offline-Luau-0.1.0-windows-x64.zip` (contains `include/`, relocatable `lib/cmake/VISE/`, `examples/sdk-consumer/`, and `bin/vise-sdk-host.exe`).
2. **Header-only install from source**:
   ```powershell
   cmake -S . -B build/sdk
   cmake --install build/sdk --prefix "C:/path/to/VISE-SDK"
   ```

Link one of the header-only CMake targets (no runtime `.lib` required):
- `vise::sdk_cpp` — C++20 headers (`<vise.hpp>`, `<vise_natives.hpp>`, `<vise_game.hpp>`)
- `vise::sdk` — Pure C11 public ABI (`<vise.h>`)
- `vise::luau_host_api` — Optional Luau cooperating-host header (`<vise_luau.h>`)

> [!NOTE]
> The CMake package version follows the `0.1` release line (`find_package(VISE 0.1 CONFIG REQUIRED)`), while the binary plugin contract is `C ABI 1.1` (`VISE_ABI_MAJOR == 1`, `VISE_ABI_MINOR == 1`). Compiled ABI `1.0` plugins remain compatible on `1.1` hosts.

```cmake
cmake_minimum_required(VERSION 3.24)
project(MyViseMod LANGUAGES C CXX)

find_package(VISE 0.1 CONFIG REQUIRED)

add_library(my_mod MODULE src/plugin.cpp)
target_link_libraries(my_mod PRIVATE vise::sdk_cpp)
set_target_properties(my_mod PROPERTIES
    PREFIX ""
    SUFFIX ".asi"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/modules"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/modules"
)
```

### High-Level C++20 SDK (`<vise_game.hpp>`)

For most C++20 mods, include [`<vise_game.hpp>`](../sdk/include/vise_game.hpp) instead of packing `vise::NativeCall` cells by hand. It is pure portable C++20 (zero `<Windows.h>` or third-party dependencies, `/W4 /WX` & `-Werror` clean) and encodes verified GTA VI `1.0.2.1` ABI conventions directly into type-safe wrappers:

- **`constexpr` Hashing**: `vise::game::model_hash64("comet7")` (64-bit case-insensitive MurmurHash3_x64_128 low64 for `CModelInfo`/IPLs/MLOs) and `vise::game::joaat32("NITROUS_BOOST_BASIC")` (32-bit case-insensitive JOAAT for mod items, weapons, radio, weather, timecycles, AnimPostFX).
- **`vise::game::AlignedVec3`**: `alignas(16)` 4-float buffer for native out-pointers that emit aligned `vmovaps` stores (`GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD`, `GET_SHAPE_TEST_RESULT`).
- **`vise::game::NativeInvoker`**: Variadic `call<Ret>(hash, args...)`, `try_call<Ret>(...)`, and `invoke_void(...)` over `vise::Host` with automatic 16-byte `NativeHandle`, packed 16-byte `Vec3`, scalar, and pointer marshaling.
- **Verified `1.0.2.1` Domain Wrappers (`vise::game::*`)**:
  - `Protagonist` — `get_character_hash()`, `is_jason()`, `is_lucia()`, `get_partner_ped()`, safe synchronous Path A `change_player_to_ped(...)`, `PersChar` helpers, and bit-30 guarded async Path B `change_player_perschar_async(...)` (automatically refuses `script_res_id` with bit 30 set such as `-1`).
  - `Player` — Local player access, invincibility, **6-star Ped-handle wanted API** (`0..6`), police/everyone ignore, and persistent native cheats (`set_explosive_ammo_cheat`, `set_fire_ammo_cheat`).
  - `Ped` & `Task` — Health, **real 6-zone body armour** (`force_set_armour_on_body_part` / `set_armour_zone_health`), verified `1.0.2.1` **`ePedScriptConfigFlags`** (`6=Seatbelt`, `51=PreventAutoShuffle`, `209=NoCriticalHits`, `211=DrownsInWater`, `540=InfiniteStamina`), **true outgoing damage modifiers** (`set_damage_modifier_for_damage_type`), ragdoll blocking, and safe `Task` / scenario hash helpers.
  - `Entity` — Coords, velocity (with `boneIdx = -1`), explicit `heading_rad()` / `heading_deg()`, teleport, proofs, and existence/model queries.
  - `Vehicle` — Repair/wash/boost using verified **normalized `[0..1]` engine/body/petrol health and dirt level**, **Infinite Nitrous & Fuel** (`override_nitrous_capacity`, `set_nitrous_level`, `set_min_petrol_level_fraction`), lights (`1`/`2` + `_SET_VEHICLE_ALL_LIGHTS_ON`), doors/windows/tyres, and `1.0.2.1` **Vehicle Mod Shop** (`add_mod_item`, `remove_mod_item`, slot queries).
  - `Fire` — Exact 7-cell packed-`Vec3` `add_explosion(...)`, 8-cell `add_explosion_with_user_vfx(...)`, 9-cell `add_owned_explosion(...)`, and the binary-verified `ExplosionTag` enum (`Rocket = 38`, `Flashbang = 53`, `BreachingCharge = 58`, `CarElectric = 61`, etc.).
  - `Audio` — JOAAT32 radio controls (`change_entity_radio_station`, `skip_radio_forward`, `get_player_radio_station_hash`, `get_num_unlocked_radio_stations`, `get_radio_station_hash`, `turn_player_radio_on`/`off`).
  - `Object` — `create_object(...)` & `create_object_no_offset(...)` (automatically zero-inserting the unread `+0x28` padding slot at cell 5) and `delete_object(handle&)` (automatically using an `alignas(16)` 16-byte handle buffer).
  - `Graphics` — `animpostfx_play`/`play_timed`/`stop`/`stop_all`/`is_playing` (with verified stack hash constants), `set_nightvision`, `set_thermal_vision`, and JOAAT32 timecycle controls.
  - `Camera` — Explicit `*_rad()` / `*_deg()` rotations & FOV `[1..130]`, `JOAAT32` camera creation & shakes, screen fade initiate/revoke, and trailing dirty-flag `BOOL` cells on `SET_CAM_COORD`/`SET_CAM_ROT`.
  - `Map` & `Streaming` — Waypoint queries + unpacked-`f32` `HUD::_SET_NEW_WAYPOINT_AT_COORD`, `JOAAT32` blips, 64-bit `MM3-64` model/IPL streaming, and safe `LOAD_SCENE_START_SPHERE` / `LOAD_SCENE_STOP` (avoiding misnamed `NEW_LOAD_SCENE_STOP`).
  - `Weapon` & `Inventory` — Weapon acquire/equip, Infinite Ammo / No Reload, **Longarm Carry Limit (`2..50`)** (`set_longarm_carry_limit`), and **Wallet / Bank / Stash** currency (`PATHSET_PLAYER_CURRENCY*`).
  - `Water`, `Clock` & `World` — **Beaufort Ocean Waves (`-1..12`)**, **Global Water Height Offset (Flood Leonida)**, 4-arg `CLOCK::SET_CLOCK_TIME`, unified 7-arg `MISC::SET_WEATHER_TYPE`, surface wetness override, and lock-free `alignas(16)` ground-Z probes.

```cpp
#include <vise_game.hpp>

void VISE_CALL on_tick(void* /*user*/, double /*dt_seconds*/)
{
    const vise::game::NativeInvoker inv(g_host);
    if (!inv.ready())
        return;

    const auto player = vise::game::Player::local(inv);
    const vise::game::Protagonist protag(inv);
    const vise::game::Fire fire(inv);
    const vise::game::Audio audio(inv);
    const vise::game::Object objects(inv);
    const vise::game::Graphics gfx(inv);

    // 1. Safe Path A Jason <-> Lucia check
    if (protag.is_jason()) {
        if (const auto partner = protag.get_partner_ped();
            partner.valid() && protag.is_ped_ready_for_switch(partner)) {
            // protag.change_player_to_ped(0, partner);
        }
    }

    // 2. Vehicle Mod Shop (1.0.2.1 hash-addressed shop items) + JOAAT32 Radio
    if (const auto veh = player.current_vehicle(); veh.valid()) {
        veh.add_mod_item("NITROUS_BOOST_BASIC");
        veh.repair();
        audio.turn_entity_radio_on(veh.handle());
    }

    // 3. Object spawn (auto-zeroes unread +0x28 padding cell) & Graphics PostFX
    (void)objects;
    (void)fire; // e.g. fire.add_explosion(pos, vise::game::ExplosionTag::Rocket);
    (void)gfx;  // e.g. gfx.animpostfx_play(vise::game::Graphics::kPostFxNightVision);
}
```

### Low-Level `<vise_natives.hpp>` & Pointer Out-Parameters

Include [`<vise_natives.hpp>`](../sdk/include/vise_natives.hpp) alongside `<vise.hpp>` for direct compile-time constants across all **6,829** synced `1.0.2.1` natives (`vise::natives::<NAMESPACE>::<NAME>`). Native C++20 plugins can pass `alignas(16)` stack out-pointers as `uint64_t` argument slots:

```cpp
#include <vise.hpp>
#include <vise_natives.hpp>

alignas(16) vise::Vec3 impact{};
vise::NativeCall call{};
call.push_handle(ped);
call.push_u64(reinterpret_cast<std::uintptr_t>(&impact));
if (g_host.invoke_native(vise::natives::WEAPON::GET_PED_LAST_WEAPON_IMPACT_COORD, call) == VISE_OK &&
    call.return_bool()) {
    // impact.x, impact.y, impact.z now contain the last bullet impact point.
}
```

You can also resolve names dynamically at init with `api.resolve_native_name("PLAYER::PLAYER_PED_ID", &hash)`.

<details>
<summary><strong>Pure C11 Plugin Entry & Shutdown Example</strong></summary>

```c
#include <vise.h>
#include <string.h>

static const vise_host_api_v1 *g_host = NULL;
static vise_handle_t g_tick = {0, 0};

static vise_str_view_t str_view(const char *text)
{
    const vise_str_view_t result = {text, strlen(text)};
    return result;
}

static void VISE_CALL on_tick(void *user, double dt_seconds)
{
    (void)user;
    if (dt_seconds > 0.0)
        g_host->log(g_host->ctx, VISE_LOG_INFO, str_view("my-mod-c tick"));
}

VISE_PLUGIN_ENTRY(const vise_host_api_v1 *host, vise_plugin_info_v1 *info)
{
    int32_t has_tick = 0;
    vise_status_t status;

    if (!vise_host_compatible(host))
        return VISE_ERR_ABI_MISMATCH;
    if (!info || !host->log || !host->query_capability ||
        !host->register_tick || !host->unregister_tick)
        return VISE_ERR_INVALID_ARG;
    if (g_host != NULL)
        return VISE_ERR_ALREADY_REGISTERED;

    if (host->query_capability(host->ctx, str_view("script_tick"), &has_tick) != VISE_OK ||
        !has_tick)
        return VISE_ERR_NOT_SUPPORTED;

    status = host->register_tick(host->ctx, on_tick, NULL, &g_tick);
    if (status != VISE_OK)
        return status;

    *info = (vise_plugin_info_v1){
        sizeof(*info), VISE_ABI_MAJOR, VISE_ABI_MINOR,
        str_view("my-mod-c"), str_view("0.2.0"), str_view("YourName")
    };
    g_host = host;
    host->log(host->ctx, VISE_LOG_INFO, str_view("my-mod-c loaded"));
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1 *host)
{
    if (!g_host || host != g_host)
        return;
    if (host->unregister_tick(host->ctx, g_tick) == VISE_OK)
        host->log(host->ctx, VISE_LOG_INFO, str_view("my-mod-c shutdown"));
    g_host = NULL;
    g_tick.id = 0;
    g_tick.generation = 0;
}
```

</details>

#### Lifetime & Contract Rules

- Always call `api.check()` (C++) or `vise_host_compatible(host)` (C) before reading any function pointer on `host`.
- `info->name`, `info->version`, and `info->author` views must remain valid for the lifetime of the loaded module (string literals are safest).
- If `vise_plugin_init` returns an error, release any resources already registered before returning; the host does not call `vise_plugin_shutdown` on failed init.
- Inside `vise_plugin_shutdown`, you may log and unregister handles, but cannot register new ticks.

### Testing Locally (`vise-sdk-host.exe` & Linux `.so`)

- **Windows x64**: Build and run `vise-sdk-host.exe` with the absolute `.asi` path:
  ```powershell
  cmake -S . -B build -G "Visual Studio 17 2022" -A x64 "-DCMAKE_PREFIX_PATH=C:\path\to\VISE-SDK"
  cmake --build build --config Release
  $mod = (Resolve-Path -LiteralPath '.\build\modules\Release\my_mod.asi').Path
  & 'C:\path\to\VISE-SDK\bin\vise-sdk-host.exe' $mod
  ```
- **Linux x86_64 (`libvise_core.so`)**: Compile portable ABI 1.1 plugins directly to `.so` with no source changes:
  ```bash
  g++ -std=c++20 -O2 -shared -fPIC -I sdk/include my_plugin.cpp -o plugins/my_plugin.so
  LD_PRELOAD=./libvise_core.so ./xmem --game /path/to/game_scarlett_master.exe
  ```
  See the [Linux Compatibility Runner Guide](linux-runner-guide.md) for environment variables and troubleshooting.

---

## 3. GTA VI `1.0.2.1` Modder Gotchas (Binary-Verified)

GTA VI `1.0.2.1` (`game_scarlett_master.exe`) breaks numerous GTA V assumptions. Every item below was verified by direct x64 disassembly in [`docs/re-deep/`](re-deep/) and [`docs/architecture/gta6-scarlett-ecs-reference.md`](architecture/gta6-scarlett-ecs-reference.md):

### 1. Headings & Camera Rotations Are RADIANS (Not Degrees)
Unlike GTA V (`0..360°` / `-180..+180°`), GTA VI `1.0.2.1` operates directly in **radians**:
- `ENTITY::GET_ENTITY_HEADING` (`0x91D0AAF83DCF226A`) returns **`[0, 2π)` radians**.
- `ENTITY::SET_ENTITY_HEADING`, `CAMERA::GET_GAMEPLAY_CAM_ROT` (`0xA7D6A859FDAD2D4A`), `CAMERA::SET_CAM_ROT`, `CAMERA::GET_CAM_ROT`, and `PED::_CREATE_PED_OUTFIT` (`+0x18`) all take/return **radians**.
- **Trap**: Multiplying a heading or camera Euler angle by `math.pi / 180` (or `math.rad()`) shrinks angles by ~57x and breaks aiming, freecam, and forward vectors. Use `vise::game::Player::heading_rad()` / `heading_deg()` or `math.deg()` explicitly when displaying degrees. `validate-luau-scripts.py` flags accidental degree-to-radian conversions automatically.

### 2. `PLAYER::SET_PLAYER_MODEL` Writes to a Dead Queue (Zero Consumers)
- `PLAYER::SET_PLAYER_MODEL` (`0x895CEAF912BFC7FF` @ `0x044FCDC0` -> `0x14451BDA0`) writes into a 16-slot ring buffer at `0x146D31698..0x146D31820` that has **zero readers or tick consumers anywhere in `game_scarlett_master.exe`**. Calling it silently drops requests once full and never changes the player model.
- Also note: GTA V leftover names `player_zero`..`player_three` belong only to legacy `audSpeech` audio checks — do **not** use them for GTA VI spawning (see [`scarlett-1.0.2.1-assets.md`](re-deep/scarlett-1.0.2.1-assets.md)).

### 3. `PLAYER::CHANGE_PLAYER_PED` Is Event-Only — Use Path A `_CHANGE_PLAYER_TO_PED`
- `PLAYER::CHANGE_PLAYER_PED` (`0xF4F8302A9720DDC6` @ `0x0445C5A0`) only dispatches script event `0x24A` to `g_EventMgr` — it **never** calls the real swap core (`0x01EBA830`) and never transfers `CPedECS_C33` (`CPedPlayerControlComponent`).
- **Working swaps** (see [`player-swap-and-mods-1.0.2.1.md`](re-deep/player-swap-and-mods-1.0.2.1.md)):
  - **Path A (safest, synchronous, zero `scrThread` TLS handle risk)**: `PLAYER::_CHANGE_PLAYER_TO_PED` (`0x0AB768C90340657C`, 6 cells: `playerIdx=0`, `Ped (16B)`, `bKeepTasks=false`, `p3=false`, `p4=false`). Note that `p4` **is** read by `CPlayerSwitchMgr::ChangePlayerToPed` (`0x0284A940`); pass `p4 = false` so post-swap cleanup runs on both peds.
  - **Path B (async `PersChar` swap when target ped is not yet spawned)**: `PLAYER::_CHANGE_PLAYER_PERSCHAR_ASYNC` (`0xA0A1CFBB9A79C349`) with `player_jason = 0x072B3FF4` or `player_lucia = 0xD058819F`. Must run on a live `scrThread`.

### 4. `scriptResourceId = -1` Crash Trap (Out-of-Bounds Read)
- Passing `scriptResourceId = -1` (`0xFFFFFFFF`, bit 30 set) to `PLAYER::_CHANGE_PLAYER_PERSCHAR_ASYNC` (or other `0x0192D3C0` async handle wrappers) hits `bt ebx, 0x1e` -> `0x014A2270`, which masks `ecx &= 0x3FFFFFFF` and dereferences `[base + 0x098C4858] + 0x1FFFFFFF8` — an **immediate out-of-bounds crash**.
- **Rule**: Always pass `scriptResourceId = 0` (never `-1`). `vise::game::Protagonist::change_player_perschar_async` and `vise::game::Object::create_object_no_offset` enforce this guard automatically.

### 5. `OBJECT::CREATE_OBJECT` Unread `+0x28` Padding Slot & 16-Byte `DELETE_OBJECT`
- Both `OBJECT::CREATE_OBJECT` (`0x62D7F2A8EC299D67`, 10 cells) and `OBJECT::CREATE_OBJECT_NO_OFFSET` (`0xB5D931480F975EE7`, 11 cells) **skip cell 5 (`+0x28`) completely** (see [`interiors-props-timecycles-1.0.2.1.md`](re-deep/interiors-props-timecycles-1.0.2.1.md)). Callers MUST insert a dummy `0` at cell 5, or every trailing argument (`bDynamic`, `bForceToBeObject`, `flags`, `ownerHandle`, `scriptResourceId`) shifts by 8 bytes. `vise::game::Object::create_object*` inserts this `0ULL` slot automatically.
- `OBJECT::DELETE_OBJECT` (`0x78DD3D9C6CE6EBD9`) takes a pointer to a **16-byte entity handle** and zeroes all 16 bytes via `vmovups [rcx], xmm0`. Passing a 4-byte or 8-byte stack variable corrupts adjacent stack memory; always pass a 16-byte `alignas(16)` `vise::NativeHandle` (or use `vise::game::Object::delete_object`).

### 6. Hash Width & Algorithm Rules (`MM3-64` vs `JOAAT32`)
Passing a 32-bit JOAAT hash where GTA VI expects a 64-bit `MurmurHash3_x64_128` (low 64 bits, lowercase + `\` -> `/`, seed `0`) fails silently:

| Subsystem / Native Family | Algorithm | Width | Helper |
| :--- | :--- | :---: | :--- |
| Vehicles, Peds, Props/Objects (`CModelInfo`, `STREAMING::REQUEST_MODEL`, `OBJECT::CREATE_OBJECT`, `PED::_CREATE_PED_OUTFIT`) | **`MurmurHash3_x64_128` low64** | **64-bit (`u64`)** | `vise::game::model_hash64()` / `vise_helpers.model_hash64()` |
| IPLs (`STREAMING::*_IPL_HASH`) & MLO Names (`INTERIOR::*`) | **`MurmurHash3_x64_128` low64** | **64-bit (`u64`)** | `vise::game::model_hash64()` |
| Weapons, Ammo, Vehicle Mod Items & Slots (`NITROUS_BOOST_BASIC`, `TRACKER`, `CHASSIS`), Weather, Radio Stations/Genres, Timecycles, AnimPostFX, Interior Entity Sets, PropSets, `persCharHash` (`player_jason` `0x072B3FF4`, `player_lucia` `0xD058819F`) | **`JOAAT32`** (case-insensitive) | **32-bit (`u32`)** | `vise::game::joaat32()` / `vise.joaat()` |

### 7. Packed 16-Byte `Vector3`, `alignas(16)` Out-Pointers, 7-Cell `ADD_EXPLOSION` & Renumbered `eExplosionTag`
- **Handles & Vectors**: Entity/Ped/Vehicle handles are **16-byte `scrGuid`** (2 cells), and `Vector3` parameters/returns are **packed 16-byte** `{x, y, z, pad}` (2 cells, not 3 separate floats).
- **Aligned SIMD Out-Pointers**: Natives like `GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD` and `GET_SHAPE_TEST_RESULT` emit aligned **`vmovaps`** stores to out-pointers — always back them with `alignas(16)` (`vise::game::AlignedVec3`).
- **`FIRE::ADD_EXPLOSION` (`0x6256DACF8290A709`)**: Takes **7 cells** (`0x38` bytes: 2-cell packed `Vec3 pos`, `i32 explosionTag`, `f32 damageScale`, `BOOL audible`, `BOOL invisible`, `f32 camShake` — no 9th `noDamage` arg).
- **Renumbered `eExplosionTag`**: GTA VI forked `eExplosionTag` from RDR2 and renumbered tags after `0` (`EXP_TAG_ROCKET = 38`, NOT `4`; `EXP_TAG_FLASHBANG = 53`; `EXP_TAG_BREACHING_CHARGE = 58`; `EXP_TAG_CAR_ELECTRIC = 61` — see [`explosions-radio-weapons-1.0.2.1.md`](re-deep/explosions-radio-weapons-1.0.2.1.md)).
- **Vehicle Mod Kits**: Unlike GTA V, `VEHICLE::SET_VEHICLE_MOD_KIT(veh, 0)` is a no-op (`0x04A9CD1C` rejects `<= 0` unless `-1` to clear). Call `VEHICLE::_ADD_MOD_ITEM_TO_VEHICLE` directly (4 cells: `Vehicle(16B)`, `u32 modItemHash`, `BOOL p2 = false`).

### 8. Script-Thread TLS & Thread Ownership
- Gameplay and spawner natives require an active `scrThread` with valid TLS (`gs:[0x58]->[0]+0x1454` and `+0x1478`). Never invoke `vise.native.*` or `invoke_native` from `vise.ui.*` / `register_ui` render callbacks, `vise_plugin_init`, or `vise_plugin_shutdown` — cache state in `on_tick` and exchange flags with the UI thread.

### 9. 6-Star Wanted Cap (`0..6`) & Ped-Handle Wanted ABI
- `PLAYER::SET_MAX_WANTED_LEVEL` (`0x11DC91E6D75B42D3`) hard-clamps to **`6`** (`WANTED_CLEAN (0)` .. `WANTED_LEVEL6 (6)`), and `PLAYER::SET_PLAYER_WANTED_LEVEL` (`0x88C97E5E37D82C5F`) applies immediately (`SET_PLAYER_WANTED_LEVEL_NOW` is **removed**) while automatically raising `g_MaxWantedLevel` when the requested star level exceeds the current cap.
- **Breaking ABI change vs GTA V**: Almost all `PLAYER::` wanted natives (`SET_PLAYER_WANTED_LEVEL`, `GET_PLAYER_WANTED_LEVEL`, `CLEAR_PLAYER_WANTED_LEVEL`, `IS_PLAYER_WANTED_LEVEL_GREATER`, `SET_POLICE_IGNORE_PLAYER`, `SET_EVERYONE_IGNORE_PLAYER`) now take a **16-byte `Ped` `scrGuid`**, **NOT** a 32-bit `Player` index! And `PLAYER::SET_DISPATCH_COPS_FOR_PLAYER` (`0x7042B9CCAD69C9EC`) takes an **`int32_t incidentId`**, not a `Player` index (see [`law-peds-world-1.0.2.1.md`](re-deep/law-peds-world-1.0.2.1.md)).

### 10. `PED::SET_PED_ARMOUR` Expiry-Timer Trap vs 6-Zone Body Armour
- `PED::ADD_ARMOUR_TO_PED` is **removed**, and `PED::SET_PED_ARMOUR` (`0x344739AAF8F29535`) **does NOT set body armour** — it writes a millisecond expiry timestamp (`g_GameTimeMs + arg1 * 1000`) to `CPedECS_C3E + 0x10` (or expiry flag `+0x14 = 1` when `<= 0`).
- Real ped armour uses GTA VI's **6-zone body-part system**: `PED::_FORCE_SET_PED_ARMOUR_ON_BODY_PART`, `PED::_SET_PED_ARMOUR_ZONE_HEALTH`, and `PED::_GET_PED_TOTAL_ARMOUR` (wrapped in `vise::game::Ped`; see [`law-peds-world-1.0.2.1.md`](re-deep/law-peds-world-1.0.2.1.md)).

### 11. Normalized `[0..1]` Vehicle Health/Dirt & `SET_VEHICLE_LIGHTS` `1`/`2` Only
- **Normalized `[0.0f .. 1.0f]` health (NOT `0..1000`!)**: `VEHICLE::SET_VEHICLE_ENGINE_HEALTH`, `SET_VEHICLE_BODY_HEALTH`, and `SET_VEHICLE_PETROL_TANK_HEALTH` compute `damage = 1.0f - normHealth` against `GlobalECS_G15` part groups (`0xC647B0E0`, `0x7570E9F7`, `0x1A5B72CC`). Passing GTA V's `1000.0f` submits `-999.0f` damage.
- **Normalized `[0.0f .. 1.0f]` dirt (NOT `0..15`!)**: `VEHICLE::SET_VEHICLE_DIRT_LEVEL` (`0x116EA2F58A73CB9F`) strictly rejects any value `< 0.0f` or `> 1.0f` (`15.0f` is silently discarded).
- **`SET_VEHICLE_LIGHTS` (`0x58E0259`) rejects `0`, `3`, and `4`**: Only **`mode = 1` (off)** and **`mode = 2` (on)** are accepted; use `VEHICLE::_SET_VEHICLE_ALL_LIGHTS_ON` (`0x330984446DA4D737`) for forced all-lights-on.
- **Nitrous & Infinite Fuel**: Call `VEHICLE::_OVERRIDE_NITROUS_CAPACITY(veh, cap)` + `_SET_NITROUS_LEVEL(veh, 1.0f)` for nitrous on any vehicle, and `VEHICLE::_SET_MIN_PETROL_LEVEL_FRACTION(veh, 1.0f)` to lock multi-tank fuel permanently full (see [`vehicle-physics-controls-1.0.2.1.md`](re-deep/vehicle-physics-controls-1.0.2.1.md)).

### 12. 2-Longarm / 2-Shortarm Carry Cap, `SET_AMMO_IN_CLIP` `Guid*` & `MONEY::` Removal
- **Strict carry caps**: Protagonist inventories (`0xC0xxxxxx`) default to **2 Longarms**, **2 Shortarms/Sidearms**, and **1 Class-1 weapon** (`CWeaponInventory+0x234/+0x238/+0x244`). Dumping dozens of weapons in one tick breaches carry limits, triggers world drops, and can exhaust fixed `fwPool`s. Raise the longarm cap up to **`50`** via `INVENTORY::_SET_LONGARM_CARRY_LIMIT` (`0x04A90490`, `2..50`).
- **`WEAPON::SET_AMMO_IN_CLIP` (`0x29A34B68232D56CB`) ABI break**: Takes `(Ped[16B], Guid* weaponGuid, int ammo)` — passing a 32-bit weapon hash dereferences it as a pointer and crashes.
- **`MONEY::` removed**: All player cash lives in `INVENTORY::` as `CURRENCY_CASH` (`0x7C407083`) across `PATHSET_PLAYER_CURRENCY` (`0x96F2DE61`, Wallet), `PATHSET_PLAYER_CURRENCY_BANK` (`0x545AA73A`, Bank), and `PATHSET_PLAYER_CURRENCY_STASH` (`0xA1768710`, Stash) (see [`inventory-weapons-combat-1.0.2.1.md`](re-deep/inventory-weapons-combat-1.0.2.1.md)).

### 13. `PED::_SET_TOTAL_PED_DAMAGE_MODIFIER` Incoming-Only Trap & Native Cheats
- `PED::_SET_TOTAL_PED_DAMAGE_MODIFIER` (`CPedDamageModifier+0x20`) scales **INCOMING damage taken by the ped**, NOT outgoing damage! Setting a high multiplier on the player makes the player die instantly instead of dealing one-hit kills.
- For **true outgoing One-Hit Kill**, use `PED::_SET_DAMAGE_MODIFIER_FOR_DAMAGE_TYPE(playerPed, 0..18, mult)`, `PED::_SET_DAMAGE_MODIFIER_FOR_WEAPON`, or `PED::_SET_DAMAGE_MODIFIER_FOR_WEAPON_GROUP`.
- Persistent native weapon cheats remain live in `CPlayerInfo+0x10A`: **`PLAYER::_SET_EXPLOSIVE_AMMO_CHEAT`** (`0xFC2FB742A0E6A6F3`) and **`PLAYER::_SET_FORCE_PLAYER_CHEAT_FLAG`** (`0x080FFE81EDA3499E`, Fire Ammo) (see [`inventory-weapons-combat-1.0.2.1.md`](re-deep/inventory-weapons-combat-1.0.2.1.md)).

### 14. `HUD::_SET_NEW_WAYPOINT_AT_COORD` Unpacked-`f32`, `NEW_LOAD_SCENE_STOP` Misnaming & Camera Dirty Flags
- **`HUD::_SET_NEW_WAYPOINT_AT_COORD` (`0x43D5F41AED047FF0`) takes 3 UNPACKED `f32` cells**: `+0x00 f32 x`, `+0x08 f32 y`, `+0x10 f32 z`, `+0x18 i32 flagsOrType`. Unlike nearly every other coordinate native in `1.0.2.1`, passing a packed 16-byte `Vector3` corrupts `y` and `z`.
- **`STREAMING::NEW_LOAD_SCENE_STOP` (`0x0027EED4D15D9B32`) is MISNAMED upstream and does NOT stop the load scene!** It only zeroes a timer if flag `0x08` matches the owning `scrThreadId`. Always stop load scenes with **`STREAMING::LOAD_SCENE_STOP`** (`0x63C1863CA574FEE6`).
- **Camera trailing dirty-flag cells**: `CAMERA::SET_CAM_COORD` (4 cells) and `CAMERA::SET_CAM_ROT` (5 cells) gained a trailing `BOOL bSetDirtyFlag` cell (`false` by default; omitting it reads stack garbage). Classic `CREATE_CAM*` and `DO_SCREEN_FADE_IN/OUT` are removed — use `JOAAT32`-based `CAMERA::CREATE_CAMERA*` and `_INITIATE_SCREEN_FADE_OUT` / `_REVOKE_SCREEN_FADE_OUT` (see [`cam-hud-streaming-1.0.2.1.md`](re-deep/cam-hud-streaming-1.0.2.1.md)).

### 15. `MISC::SET_RAIN` Orphaned, `MISC::SET_WIND_DIRECTION` Wetness Override & `WATER::` Flood Controls
- **`MISC::SET_RAIN` (`0xD97CF029E6C203FA`) is write-only / orphaned**: It writes `0x14AB46404`, which has **zero readers** anywhere in `.text`. Rain is driven by the volumetric cloud/weather state (`MISC::SET_WEATHER_TYPE`, 7 args, `JOAAT32` hash).
- **`MISC::SET_WIND_DIRECTION` (`0xA0A82DD5D52BBF6E`) & `_CLEAR_WIND_DIRECTION` (`0xA117AF47CF2C2E11`) are MISNAMED upstream**: They do **not** change wind direction — they write/clear **`g_wetnessOverride`** (`0x14AB46410`), controlling global surface wetness! Likewise `MISC::SET_SNOW` blends scripted weather rather than snow depth.
- **`CLOCK::SET_CLOCK_TIME` takes 4 args** (`hour, minute, second, bTriggerSkipTimeEvent`), and default game day length is **2 real hours** (`5000 ms` per game minute).
- **Ocean & Flood Leonida**: Classic `SET_DEEP_OCEAN_SCALER` / `MODIFY_WATER` are removed; use **`WATER::_OVERRIDE_OCEAN_BEAUFORT_SCALE`** (`-1..12`) and **`WATER::_SET_GLOBAL_WATER_HEIGHT_OFFSET`** (see [`weather-time-water-1.0.2.1.md`](re-deep/weather-time-water-1.0.2.1.md)).

### 16. Renumbered `ePedScriptConfigFlags` (`6`/`51`/`209`/`211`/`540`) & Removed Ped/Anim Natives
- **Never pass GTA V flag IDs to `PED::SET_PED_CONFIG_FLAG`!** `1.0.2.1` indexes the `1,116`-entry **`ePedScriptConfigFlags`** enum with completely renumbered (and inverted) IDs:
  - **`6`** (`PCF_DisableExitThroughWindscreen`) — **Seatbelt** (`true` = seatbelt ON; inverted & renumbered from GTA V `32`)
  - **`51`** (`PCF_PreventAutoShuffleToDriversSeat`, was `184`)
  - **`209`** (`PCF_NoCriticalHits` — headshot/crit immunity; replaces removed `SET_PED_SUFFERS_CRITICAL_HITS`, was `2`)
  - **`211`** (`PCF_DrownsInWater`, was `3` — set **`false`** for NeverDrown)
  - **`540`** (`PCF_InfiniteStamina` — single-flag Infinite Stamina)
- **Removals & ABI traps**: `PED::SET_PED_RESET_FLAG`, `PED::SET_PED_TO_RAGDOLL` (use `PED::_REQUEST_RAGDOLL_FOR_PED`), and `TASK::TASK_PLAY_ANIM` (use `TASK::PLAY_ENTITY_SCRIPTED_ANIM`) are removed. All `STREAMING::*ANIM_DICT*` / `*CLIP_SET*` and `ENTITY::*ANIM*` natives take **`JOAAT32` hashes** (not `const char*`). Never pass raw C strings to `TASK::TASK_START_SCENARIO_IN_PLACE` (managed `scrString` crash trap — use `TASK_START_SCENARIO_IN_PLACE_HASH`), and note `TASK::TASK_GO_STRAIGHT_TO_COORD` packs a native 4-byte-aligned C++ struct across cells `+0x10..+0x5F` (see [`ped-flags-anims-tasks-1.0.2.1.md`](re-deep/ped-flags-anims-tasks-1.0.2.1.md)).

### Deep Binary RE Reference Index (`docs/re-deep/` — 10 Subsystem Guides + Unnamed Discovery)

All **700+** individually disassembled `1.0.2.1` native implementations, `parEnumData` tables, ECS offsets, and ABI notes are cataloged in these **10** deep binary RE references (alongside the [349 Unnamed Native Discovery Report](re-deep/discovered-unnamed-natives.md)):

| # | Deep RE Reference | Coverage |
| :---: | :--- | :--- |
| 1 | [`scarlett-1.0.2.1-assets.md`](re-deep/scarlett-1.0.2.1-assets.md) | 329 vehicles (25 classes), MM3-64 hashing, Leonida bounds, `SET_PLAYER_MODEL` dead queue, `PED::_CREATE_PED_OUTFIT` |
| 2 | [`player-swap-and-mods-1.0.2.1.md`](re-deep/player-swap-and-mods-1.0.2.1.md) | `Jason <-> Lucia` swap core (`0x01EBA830`), Path A vs Path B, `scriptResourceId = -1` trap, `CVehicleModComponent` |
| 3 | [`explosions-radio-weapons-1.0.2.1.md`](re-deep/explosions-radio-weapons-1.0.2.1.md) | 69 `eExplosionTag` entries (59 dual-hash verified), 7-cell `ADD_EXPLOSION`, 79 `RadioGenre` & JOAAT32 `AUDIO::`, weapons/ammo |
| 4 | [`interiors-props-timecycles-1.0.2.1.md`](re-deep/interiors-props-timecycles-1.0.2.1.md) | 17 timecycles, 39 AnimPostFX stack hashes, 27 `INTERIOR::` natives, 64-bit IPLs, `CREATE_OBJECT` `+0x28` padding slot |
| 5 | [`law-peds-world-1.0.2.1.md`](re-deep/law-peds-world-1.0.2.1.md) | 6-star wanted (`0..6`, `CPedECS_C4A`, `CIncident`), Ped-handle wanted ABI, 14 `DispatchType`, `SET_PED_ARMOUR` trap vs 6-zone armour |
| 6 | [`cam-hud-streaming-1.0.2.1.md`](re-deep/cam-hud-streaming-1.0.2.1.md) | 100 `CAMERA::`/`MAP::`/`HUD::`/`STREAMING::` natives, radians vs degree FOV, unpacked-`f32` waypoint, `NEW_LOAD_SCENE_STOP` misnaming |
| 7 | [`vehicle-physics-controls-1.0.2.1.md`](re-deep/vehicle-physics-controls-1.0.2.1.md) | 90 `VEHICLE::` natives, normalized `[0..1]` health/dirt, `SET_VEHICLE_LIGHTS` `1/2`, nitrous/fuel (`CVehicleECS_C12`), 10 `parEnumData` tables |
| 8 | [`inventory-weapons-combat-1.0.2.1.md`](re-deep/inventory-weapons-combat-1.0.2.1.md) | 97 `INVENTORY::` natives, 2-longarm/2-shortarm caps (`2..50`), Wallet/Bank/Stash (`MONEY::` removed), native cheats, incoming-only damage trap |
| 9 | [`weather-time-water-1.0.2.1.md`](re-deep/weather-time-water-1.0.2.1.md) | 64 `MISC::` weather/wind/wetness natives, orphaned `SET_RAIN`, misnamed `SET_WIND_DIRECTION`, 4-arg `CLOCK::`, Beaufort waves & Flood Leonida |
| 10 | [`ped-flags-anims-tasks-1.0.2.1.md`](re-deep/ped-flags-anims-tasks-1.0.2.1.md) | 1,116 `ePedScriptConfigFlags` (`6`/`51`/`209`/`211`/`540`), `eCombatAttributes` (`163`), ragdoll, `JOAAT32` anims & scenario/task ABI traps |

---

## 4. Registering an Overlay Tab (`register_ui`)

Plugins do **not** hook DXGI or DirectX 12 `Present` directly. VISE exposes a shared, renderer-neutral UI surface gated by the `"overlay"` capability (standalone trainers like [`plugins/vise-menu/`](../plugins/vise-menu/) can alternatively render a separate click-through D3D11 overlay window without hooking DX12):

1. Check `api.has_capability("overlay")` during `vise_plugin_init`.
2. Register your tab callback with `api.register_ui(tab_name, callback, user, &ui_handle)`.
3. Unregister the handle with `api.unregister_ui(ui_handle)` inside `VISE_PLUGIN_SHUTDOWN`.

See [`examples/cpp-telemetry-hud/src/telemetry_hud.cpp`](../examples/cpp-telemetry-hud/src/telemetry_hud.cpp) for a complete, mutex-guarded `on_tick` -> `on_ui` implementation.

### Testing in `vise_dx12_fixture`

```powershell
$mod = (Resolve-Path -LiteralPath '.\build\modules\Release\my_overlay.asi').Path
.\build\hosts\dx12-fixture\Release\vise_dx12_fixture.exe --frames 60 $mod
```

Run `vise_dx12_fixture.exe --headless` with no arguments for a headless DXGI WARP smoke check.

---

## 5. Configuring `vise.ini`

Place an optional `vise.ini` in the VISE root directory next to `vise_core.dll` (Windows) or `libvise_core.so` (Linux). If absent, VISE uses safe defaults. Maximum file size is `256 KiB`.

| Key | Default | Valid Values | Purpose |
| :--- | :--- | :--- | :--- |
| `tick_hz` | `60` | Integer in `[1, 240]` | Steady-clock host tick frequency (Hz) on the fallback worker loop (`dt_seconds` clamped to `[0.001, 0.25]`). |
| `poll_interval_ms` | `25` | Integer in `[5, 1000]` | Milliseconds between address-space scans (`VirtualQuery` / `/proc/self/maps`) while waiting for a target PE matching `profiles/*.json`. |
| `log_level` | `info` | `trace`, `debug`, `info`, `warn`, `error` | Minimum severity logged for plugin messages in `vise.log` (core lifecycle messages are always logged). |
| `enable_luau_watch` | `true` | `true`, `false`, `1`, `0` | Automatically attaches `vise-luau.asi` / `libvise-luau.so` directory watching to `<root_dir>/<scripts_dir>`. |
| `enable_plugin_watch` | `false` | `true`, `false`, `1`, `0` | Shadow-copy and watch eligible native plugins in `<root_dir>/<plugins_dir>`. |
| `enable_overlay` | `false` | `true`, `false`, `1`, `0` | Opt-in switch for VISE's in-process DX12 Dear ImGui overlay hook (disabled by default for maximum stability; `vise-menu.asi` uses its own click-through D3D11 overlay and works with `enable_overlay = false`). |
| `stop_game_watchdog` | `false` | `true`, `false`, `1`, `0` | For debugging plugins only: stops the game's own watchdog thread, which otherwise ends the game after 30 s without progress (see [The game's own 30 s watchdog](#the-games-own-30-s-watchdog)). There is no way back until the game restarts: a real hang then lasts until you close the game. |
| `profiles_dir` | `profiles` | Safe relative subdirectory | Directory under `<root_dir>` containing `*.json` build profiles and `natives*.json` catalogs. |
| `plugins_dir` | `plugins` | Safe relative subdirectory | Directory under `<root_dir>` containing `.asi` / `.so` plugins, loaded in deterministic filename order. |
| `scripts_dir` | `scripts` | Safe relative subdirectory | Directory under `<root_dir>` watched for `.luau` scripts when `enable_luau_watch = true`. |

> [!IMPORTANT]
> Directory keys (`profiles_dir`, `plugins_dir`, `scripts_dir`) must be relative subdirectories under the VISE root. Absolute paths, drive prefixes (`C:`), leading slashes, control characters, and `..` path traversal segments are rejected.

```ini
[vise]
tick_hz = 60
poll_interval_ms = 25
log_level = info
enable_luau_watch = true
enable_plugin_watch = false
enable_overlay = false
profiles_dir = profiles
plugins_dir = plugins
scripts_dir = scripts
```

### Reloading native plugins

Set `enable_plugin_watch = true` before launching VISE. Rebuild or copy your usual SDK `.asi` on Windows or `.so` on Linux into `plugins/`. VISE loads eligible plugins from `plugins/.vise-hot/` so the source binary is available for replacement. New or changed files are considered after their size and modification time have held steady for at least 300 ms. Plain native libraries and the first-party menu, Luau, VFS, and MnK bridges stay outside the watcher.

If VISE cannot validate or load a replacement, the running generation stays active. Once the replacement loads, VISE clears the previous generation's callbacks and starts the new one. If initialization fails, fix the build and replace the file again. In vise-menu, open **Extensions & Custom Menus → Reload Eligible Plugins** to request a reload, including for quarantined plugins. Runtime hosts can also queue a specific filename through `vise_core_reload_plugin`. Watch mode lets you replace an already-loaded Windows source binary.

Stop background work and unregister external callbacks from `vise_plugin_shutdown`. VISE keeps retired code mapped until runtime teardown and pins quarantined code until process exit. Linux libraries that resolve private dependencies relative to `$ORIGIN` should account for the shadow directory being one level below `plugins/`.

---

## 6. Diagnostics, Crash Telemetry & Troubleshooting

Start with [`vise-manage doctor`](installer-cli.md) to check binaries, `vise.ini`, profiles, PE64/ELF64 `vise_plugin_init` exports, script caps, and `vise.log` warnings/errors in one pass:

```powershell
.\scripts\vise-manage.ps1 doctor --target "F:\gta6\ReVIctory"
```

### Cross-Platform Plugin Fault Isolation & Crash Telemetry

VISE wraps plugin `init`, `tick`, `ui`, `shutdown`, and native trampolines in a cross-platform fault guard (`core/src/fault_guard.cpp`):
- **Windows x64**: Structured Exception Handling (SEH) using `KERNEL32.dll`-only APIs (`GetModuleHandleExW`/`GetModuleFileNameW`, zero heap allocations in the filter).
- **Linux x64**: POSIX signal guard (`SIGSEGV`, `SIGBUS`, `SIGILL`, `SIGFPE`) via `sigaction` + `sigsetjmp` + `dladdr`.

When a plugin crashes, VISE quarantines the faulting plugin without crashing GTA VI and writes an actionable line to `vise.log` containing the exception/signal name, access-violation direction and target address, resolved module basename + RVA offset, and instruction pointer:

```text
EXCEPTION_ACCESS_VIOLATION (0xC0000005) reading 0x0000000000000000 at my_mod.asi+0x12A0 (ip=0x00007FF...)
```

Match the reported `+0xRVA` directly against your plugin's `.pdb` / `.map` or `objdump` disassembly to pinpoint the exact faulting instruction.

### The game's own 30 s watchdog

GTA VI has a watchdog thread of its own. Once a second it checks that the game is still moving on, and after 30 checks in a row without progress it ends the process on purpose by writing to address `0`. On `1.0.2.1` a crash report for it reads as an access violation **writing** `0x0000000000000000` at `game_scarlett_master.exe+0x23CF683`; the instruction there holds the constant `0x4D8BD421`. VISE's fault guard never sees this write, because it happens on the game's own thread, not inside a plugin call.

It is not a fault in the game or in VISE: something held the game for half a minute. Common causes:
- debugging a plugin: stepping through a `tick`, or a breakpoint that holds the game's main thread while other threads run, lets the watchdog thread run and count on;
- a slow synchronous load or wait inside a tick or a native call;
- a deadlock in a tick (for example two locks taken in opposite orders on two threads).

To debug a plugin with breakpoints, set `stop_game_watchdog = true` in `vise.ini`. VISE then finds the watchdog loop by its code pattern (`hooks.game_watchdog.locate` in the profile), checks that it leads to writable game data, and sets bit 0 of the byte the loop reads on every pass: the game's own request for that thread to stop, the same one its shutdown code makes. `vise.log` says which way it went:

```text
[INFO] stop_game_watchdog: the game's watchdog thread was asked to stop; the game no longer ends itself after 30 s without progress, so a real hang lasts until the game is closed
[WARN] stop_game_watchdog: the game's watchdog keeps running: its code pattern was not found (...)
```

Leave it off for normal play: with the watchdog stopped, a real hang no longer ends the game, and there is no way to start the thread again until the game restarts.

### Common Plugin Load Diagnostics

| Diagnostic Pattern | Cause | Fix |
| :--- | :--- | :--- |
| `loaded plain ASI 'name.asi' (no vise_plugin_init, so VISE keeps it loaded but does not call it)` | Module does not export an unmangled `vise_plugin_init`. Plain ASI mods that do their work in `DllMain` are meant to look like this. | Nothing for a plain ASI. For a VISE plugin, define the entry point with `VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info)`. |
| `declared incompatible ABI X.Y (host ABI is 1.1; ABI major version must match 1)` | `info->abi_major` does not match `VISE_ABI_MAJOR` (`1`). | Rebuild against matching SDK headers and use `vise::fill_info` / `VISE_ABI_MAJOR`. |
| `declared incompatible ABI 1.Y (host ABI is 1.1; plugin requires host ABI minor >= Y)` | Plugin requires a newer ABI minor than the host implements. | Upgrade the host, or compile against an older ABI minor header and gate optional features with `has_capability`. |
| `rejected host ABI 1.1 (...; vise_plugin_init returned abi_mismatch)` | Plugin returned `VISE_ERR_ABI_MISMATCH` from init. | Verify `api.check()` / `vise_host_compatible()` against the headers you compiled with. |
| `declared incompatible vise_plugin_info_v1 size N ...` | `info->size` left `0` or smaller than `sizeof(vise_plugin_info_v1)`. | Use `vise::fill_info(...)` in C++20 or set `info->size = sizeof(*info)` in C11. |
| `returned invalid metadata in vise_plugin_info_v1` | Non-empty string view with `data == NULL`. | Pass valid static strings (or `{NULL, 0}` for empty fields). |
| `failed to load plugin module '...' (Windows error ...)` | Architecture mismatch, missing DLL dependency, or bad path. | Compile for **x64** (not x86), link `/MT` for standalone distribution, and pass an absolute path to `vise-sdk-host.exe`. |
| `initialization failed (vise_plugin_init returned <status>)` | `vise_plugin_init` returned a non-`VISE_OK` status (e.g. `not_supported` when `"overlay"` is unavailable). | Check which capabilities the host exposes (`vise-sdk-host.exe` does not enable `"overlay"`; use `vise_dx12_fixture.exe` for UI plugins). |
