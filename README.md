<div align="center">

<img alt="VISE — VI Script Extender" src="docs/assets/banner.jpg" width="100%">

<br/>

[![Latest Release](https://img.shields.io/github/v/release/letilav0/VISE?style=flat-square&label=Download&color=ec4899)](https://github.com/letilav0/VISE/releases/latest)
[![Fluxer Community](https://img.shields.io/badge/Fluxer-Join%20Community-5865F2?style=flat-square)](https://fluxer.gg/qVj9nZUv)
[![Windows + Linux CI](https://img.shields.io/github/actions/workflow/status/letilav0/VISE/offline-smoke.yml?branch=main&style=flat-square&label=CI&logo=githubactions&logoColor=white)](https://github.com/letilav0/VISE/actions/workflows/offline-smoke.yml)
[![Natives](https://img.shields.io/badge/1.0.2.1%20Natives-6%2C829%20Verified-f59e0b?style=flat-square)](https://letilav0.github.io/VISE/)
[![Platforms](https://img.shields.io/badge/Windows%20%7C%20Linux-CNF--Larp%20%C2%B7%20LARPSLOP%20%C2%B7%20ReVIctory%20%C2%B7%20Vesper%20%C2%B7%20xmem-6366f1?style=flat-square)](#install-30-seconds)
[![License](https://img.shields.io/github/license/letilav0/VISE?style=flat-square&color=10b981)](LICENSE)

<br/>

[Install](#install-30-seconds) &nbsp;&middot;&nbsp;
[Menu Preview](#vise-menu-preview) &nbsp;&middot;&nbsp;
[Controls](#controls) &nbsp;&middot;&nbsp;
[Installing Mods](#installing-mods) &nbsp;&middot;&nbsp;
[Making Mods](#writing-a-mod) &nbsp;&middot;&nbsp;
[Fluxer Community](https://fluxer.gg/qVj9nZUv) &nbsp;&middot;&nbsp;
[Native DB Portal](https://letilav0.github.io/VISE/) &nbsp;&middot;&nbsp;
[Changelog](CHANGELOG.md) &nbsp;&middot;&nbsp;
[Technical Details](#technical-overview)

</div>

---

**VISE** (*VI Script Extender*) is an open-source mod loader, scripting framework (**hot-reloadable Luau** + **C++ `.asi`/`.so`**), and built-in trainer menu (`vise-menu.asi`) for offline single-player GTA VI (`1.0.2.1`).

It works out of the box on **CNF-Larp**, **Larp**, **LARPSLOP**, **ReVIctory**, **Vesper**, **VIctory**, and **Linux (`xmem`)** — no patching the game exe, no extra dependencies, just drag and drop. Join the official [**VISE Fluxer Community**](https://fluxer.gg/qVj9nZUv) for mod releases, troubleshooting, and scripting discussion.

---

## Install (30 Seconds)

### Windows (Ignition 1.3.11, CNF-Larp, Larp, LARPSLOP, GIMZZY, ReVIctory, Vesper, VIctory, Foxhound, Darner, OceanDrive)

- **Using Ignition `1.3.11`?** Open Ignition's **Mods** tab to auto-install and auto-update VISE in one click.
- **Manual / 1-Click Installer:**
  1. Go to [**Releases**](https://github.com/letilav0/VISE/releases/latest) and download **`VISE-Runner-Bundle-*-windows-x64.zip`** *(includes VISE Core + built-in **VISE Menu** + **PC Mouse & Keyboard (`vise-mnk.asi`)** + **Runtime VFS (`vise-vfs.asi`)** + **Luau script loader** + **`Install-VISE.cmd`**)*.
  2. **Extract the entire ZIP and double-click `Install-VISE.cmd`** *(1-click auto-detect installer + uninstaller; automatically redirects CNF-Larp/GIMZZY roots to `bin\`, backs up any pre-existing `xinput1_4.dll`, and preserves `vise.ini`, plugin settings, and custom mods; also supports `Install-VISE.cmd /install "<dir>"` & `/uninstall "<dir>"`)* — or manually drag-and-drop the files next to your runner `.exe` *(NOT into a raw GTA VI `.rpf` game files folder!)*:

| Runner | Where to drop the files |
| :--- | :--- |
| **CNF-Larp / Larp** | `Larp\bin\` *(same folder as `larp.exe`)* |
| **LARPSLOP** | `LARPSLOP\` *(same folder as `larp.exe`)* |
| **ReVIctory / VIctory** | Folder containing `victory.exe` |
| **Vesper** | `vesper\` *(same folder as `vesper.exe`)* |
| **Linux (`xmem` / Linux Vesper)** | Next to your runner binary, launched via `LD_PRELOAD` *(see below)* |

   Your runner folder should now have `xinput1_4.dll`, `vise_core.dll`, `vise.ini`, `profiles/`, `plugins/`, and `scripts/` sitting next to the runner `.exe`.
3. **Launch the game normally.** Wait for shader compilation to finish, then press **`F4`** (or **`Insert`**) to open VISE Menu.

> **Verify it worked:** After launching once, a `vise.log` file appears next to your runner `.exe`. You should see `matched target image: build='1.0.2.1'` and `loaded plugin 'vise-menu.asi'`.

### Linux (`xmem` / Linux Vesper)

1. Download **`VISE-Linux-Runner-Bundle-*-linux-x64.tar.gz`** from [**Releases**](https://github.com/letilav0/VISE/releases/latest) and extract it next to your runner binary.
2. Launch your runner with `LD_PRELOAD`:
   ```bash
   LD_PRELOAD=/path/to/libvise_core.so /path/to/runner ...
   ```
   See [docs/linux-runner-guide.md](docs/linux-runner-guide.md) for Wine/Proton notes and troubleshooting.

---

## Controls

| Action | Keyboard | Controller (Xbox / XInput) |
| :--- | :--- | :--- |
| **Open / Close VISE Menu** | `F4` or `Insert` | `RB + D-Pad Left` *(customizable in Settings)* |
| **Navigate** | `Arrow Keys` or `Numpad 8 / 2 / 4 / 6` | `D-Pad` |
| **Select / Toggle** | `Enter` or `Numpad 5` | `A` |
| **Back** | `Backspace` or `Numpad 0` | `B` |
| **Fast Scroll / Jump** | `PageUp` / `PageDown` / `Home` / `End` | — |
| **Favorite / Secondary** | `F7` or `Numpad *` | `X` |
| **Quick Hotkeys** | *Off by default* — opt-in bindable in **Settings -> Quick Hotkeys** (`Noclip`, `Freecam`, `First-Person`, `Waypoint TP`, `Heal + Repair`; zero conflict with Kerosene/third-party hooks) | — |
| **Mouse Look Lock (`vise-mnk.asi`)** | `F2` *(enabled by default; `LMB` Shoot/Accel, `RMB` Aim/Brake, `X` -> Xbox `X` QTE fix; auto-yields to hardware controllers)* | Auto-priority |

Full keybinds, ADS sensitivity tuning, and `plugins/vise-mnk.ini` reference: **[PC Mouse & Keyboard Controls Guide](docs/mnk-controls.md)**.

---

## Installing Mods

- **C++ / C mods (`.asi` on Windows, `.so` on Linux):** drop them into the **`plugins/`** folder next to your runner `.exe`. Plain ASI mods built without the VISE SDK go there too; VISE keeps them loaded but does not call them.
- **Luau script mods (`.luau`):** drop them into the **`scripts/`** folder — edits **hot-reload automatically in-game** without restarting!
- **Loose asset & data overrides (`mods/` & `mods/stream/` via `plugins/vise-vfs.asi`):**
  - **Mount overrides (`mods/<mount>/<path>`):** drop loose `.meta`, `.xml`, `.ymt`, or `.rpf` overrides into `mods/<mount>/<path>` (e.g., `mods/common/data/handling.meta` overrides `common:/data/handling.meta`, `mods/platform/...` overrides `platform:/...`, `mods/g/...` overrides `g:/...`).
  - **Single-file streaming overrides & add-ons (`mods/stream/`):** drop individual RAGE9 streaming files (`.zft`, `.zdr`, `.ztd`, `.zcd`, `.zdd`, `.zbn`, `.zmap`, `.ztyp`, `.zmt`, etc. — subfolders supported) directly into `mods/stream/` to override stock streaming assets or register brand-new add-ons with **zero `.rpf` copying**! See the **[VFS & Stream Modding Guide](docs/vfs-modding-guide.md)**.
- Want to disable a mod without deleting it? Move it into `plugins/disabled/` or `scripts/disabled/` (or toggle scripts / VFS redirection live inside VISE Menu).

---

## VISE Menu Preview

Built-in trainer (`plugins/vise-menu.asi`) written using VISE's own public SDK — includes **329 vehicles** across 25 classes (+ mod shop, paints, plates, infinite nitrous/fuel), **Human-Scale Object Spawner** (live `g_ObjectPool` AABB-filtered props, custom Name/`0xHash` input, nudge/rotate/attach/inspector), **Crash-Free NPC Model Changer & Wardrobe** (**2,319 categorized peds** incl. 22 Quick-Pick favorites & 94 animals + **Nearby NPC Inspector** + clean instant Jason/Lucia restore, **6,311 named Wardrobe items** across 43 categories, slot strip, snapshots, grooming & facial moods), **742 verified NPC Scenarios & Emotes** (10 searchable categories via `TASK_START_SCENARIO_IN_PLACE_HASH`), **106 weapons** + **Weapon Loadout Presets** + **Fun Guns** (**Carry / Telekinesis Throw**, Teleport Gun, Delete Gun, Vehicle Cannon, Launch Gun, explosive/fire ammo, one-hit kill), **2,757 verified Leonida World POIs & Shops** (16 searchable categories) + **27 Landmarks** + **Minimap Blips**, **Jason <-> Lucia swap**, **6-star wanted**, **godmode / noclip / freecam / Engine-Native First-Person View** with persistent startup toggles & opt-in quick hotkeys, **Clear Area (25–200m)**, **weather / time / ocean waves / flood**, **live telemetry HUD**, **5 themes**, **PC Mouse & Keyboard (`vise-mnk.asi`)** + **Runtime VFS (`vise-vfs.asi`)** status submenus, and an **in-game Luau script manager**:

<table>
  <tr>
    <td align="center" width="49%">
      <img src="docs/assets/vise-menu-preview.png" alt="VISE Menu — Classic Blue Theme" width="100%">
      <br/>
      <sub><strong>Classic Blue</strong> — Default GTA palette + Telemetry HUD</sub>
    </td>
    <td align="center" width="49%">
      <img src="docs/assets/vise-menu-vicedusk.png" alt="VISE Menu — Vice Dusk Theme" width="100%">
      <br/>
      <sub><strong>Vice Dusk</strong> — Neon sunset palette + Telemetry HUD</sub>
    </td>
  </tr>
</table>

---

## Technical Overview

**VISE** is MIT-licensed and does **not** patch the game executable or bundle any compatibility layer or game files. Everything above is built on a minimal core runtime (`vise_core.dll` / `libvise_core.so`) with a versioned C11/C++20 ABI (`1.1`) and sandboxed Luau (`0.748`) scripting engine:

- **Native Windows + Linux Core with Cross-Platform Fault Isolation (`vise_core.dll` / `libvise_core.so`)** — Drop-in Windows `xinput1_4.dll` proxy bootstrapping `vise_core.dll` on Windows x64 (including DX12 menu overlay support under Wine/Proton), plus native Linux x86_64 `LD_PRELOAD` core (`adapters/linux_preload/`, `libvise_core.so`) and native `libvise-luau.so` for Linux runners (`xmem` / Linux Vesper). Windows SEH (with stack-overflow guard recovery) and Linux POSIX (`SIGSEGV`/`SIGBUS`/`SIGILL`/`SIGFPE`) fault guards isolate crashing plugins with module+RVA crash telemetry without bringing down the game, alongside core hook primitives (`NearHook`, `CallHook`, `JumpHook`) and the native `vise_gameui_api_v1` GameUI bridge.
- **Versioned C ABI (`1.1`) & C++20 SDK (`sdk/`)** — Size-tagged structs (`vise_host_api_v1`, `vise_plugin_info_v1`, 32-slot `vise_native_ctx_v1`, `vise_menu_ext_v1` ABI 1.1 with `is_menu_open()`, and `vise_gameui_api_v1`), 128-byte AVX2-safe native return buffers across Windows & Linux trampolines, lossless 16-byte entity handles & 2-slot `Vec3`s, compile-time 6,829-native constants (`<vise_natives.hpp>`), high-level `<vise_game.hpp>` wrappers, and 3 complete C++20 example mods ([`examples/cpp-native-mod/`](examples/cpp-native-mod/), [`examples/cpp-telemetry-hud/`](examples/cpp-telemetry-hud/), and [`examples/cpp-v032-messenger/`](examples/cpp-v032-messenger/)).
- **100% (6,829 / 6,829) Binary-Audited `1.0.2.1` Native DB & Portal** — Full [`ragetools/vi-natives`](https://github.com/ragetools/vi-natives) sync across 58 namespaces ([`profiles/natives.1.0.2.1.json`](profiles/natives.1.0.2.1.json)), 13 deep RE subsystem references in [`docs/re-deep/`](docs/re-deep/), 1,051 ABI diffs ([`docs/ragetools-diff-report.md`](docs/ragetools-diff-report.md)), **648** binary-proven unnamed native discoveries across 3 passes ([Pass 1](docs/re-deep/discovered-unnamed-natives.md), [Pass 2](docs/re-deep/discovered-unnamed-natives-pass2.md), [Pass 3](docs/re-deep/discovered-unnamed-natives-pass3.md)), ECS component map ([`docs/architecture/gta6-scarlett-ecs-reference.md`](docs/architecture/gta6-scarlett-ecs-reference.md)), and the live [Developer Portal](https://letilav0.github.io/VISE/).
- **Sandboxed Hot-Reload Luau Runtime (`plugins/luau/`, `scripts/`, `sdk/vscode/`)** — `vise-luau.asi` (`KERNEL32.dll`-only static runtime on Windows) and `libvise-luau.so` (Linux) with sandboxed `require()` (`scripts/lib/`), `vise.gameui`, `vise.menu`, `vise.events`, `vise.storage`, `vise.input`, `vise.audio` (`.wav` + `.opus`), `vise.ui.*` (custom `.ttf`/`.otf` fonts & images), `vise.on_unload`, `vise.native.*` (incl. `VISE::_CREATE_VEHICLE`, `VISE::_CREATE_PED`, `VISE::_LOAD_OUTFIT_COLLECTION`, `VISE::_SHOW_OBJECTIVE`, `VISE::_SET_TIMECYCLE_VAR`, `VISE::_ADD_TEXT_MESSAGE`), `WAIT(ms)`, 256 KiB default source cap, a [**Luau Scripting Cookbook**](docs/luau-cookbook.md), a static profiler ([`scripts/vise-luau-prof.py`](scripts/vise-luau-prof.py)), and a VS Code Modder Kit ([`sdk/vscode/`](sdk/vscode/) + full 6,829-native [`sdk/luau/vise.d.luau`](sdk/luau/vise.d.luau)).
- **CLI Manager, Launcher Contract & Mod Scaffolder (`scripts/vise-manage.py`, `vise-bundle.json`)** — Zero-dependency Python 3 CLI for `install` (with automatic `vise.ini` backup on `--force-config`), `doctor` (`[vise]` + `[luau]` validation), `mods`, `toggle`, `mnk`, `diff`, `plugins`, `scripts`, `new-mod` (`--with-vscode`), offline `lookup` (with close-match suggestions), and strict Luau `validate` with `--json` output for launchers ([`docs/launcher-integration.md`](docs/launcher-integration.md)).

---

## Implementation Status

| Component | Status | Verification |
| :--- | :--- | :--- |
| Public C11 ABI (`1.1`) & C++20 SDK (`sdk/`) | **Live & Verified** | C11 x64 `_Static_assert` layout guards, `<vise_natives.hpp>` (6,829 constants), `<vise_game.hpp>` (`Protagonist`, `Player`, `Ped`, `Entity`, `Vehicle`, `Fire`, `Audio`, `Object`, `Graphics`, `Camera`, `Map`, `Streaming`, `Weapon`, `Inventory`, `Water`, `Clock`, `World`, `Task`, `Pathfind`, `Zones`, `Freecam`), `vise_menu_ext_v1` sample (`sdk/examples/custom_menu_plugin.cpp`), VS Code Modder Kit (`sdk/vscode/` + 6,829-native `sdk/luau/vise.d.luau`) |
| Pure Windows Core (`core/` + `adapters/xinput1_4/`) | **Live & Verified** | Script-thread inline detour (`0x03DE2550`), 128B AVX2 return buffer, `.pdata` native verification, mapped-PE scanner, `vise.ini`, Win32 fibers, Windows SEH plugin fault isolation with module+RVA+AV crash telemetry, 7-ordinal `xinput1_4.dll` proxy |
| Native Linux Core & Luau (`adapters/linux_preload/`, `plugins/luau/`) | **CI Verified (`ubuntu-latest`)** | `libvise_core.so` & `libvise-luau.so` ELF64 `-Werror` builds & exported symbol checks, `/proc/self/maps` PE64 scanner, `ms_abi` + 128B AVX2 bridge, W^X `mmap` detour, zero-X11 `evdev` input backend, Linux POSIX (`SIGSEGV`/`SIGBUS`/`SIGILL`/`SIGFPE`) fault isolation with `dladdr` telemetry, `vise.adapter.linux_portability` |
| `1.0.2.1` Native Audit, 13 Deep RE Docs & ECS Map (`profiles/`, `docs/`) | **100.0% Audited** | **6,829 / 6,829** native audit across 58 namespaces + **13** deep RE subsystem references + **1,051** ABI diffs (`ragetools-diff-report.md`, `ragetools-pr-patches.json`) + **648** binary-proven unnamed native discoveries across 3 passes (`349` Pass 1 + `110` Pass 2 + `189` Pass 3) + **494** fixed-domain (159 IDs) & **357** polymorphic (68 global IDs) ECS accessors |
| Live `vise-menu.asi` Trainer (`plugins/vise-menu/`) | **Built & Verified** | 6-star wanted, 6-zone body armour, **Object Spawner** (verified + live `CModelInfo` props, custom Name/`0xHash`, Object Inspector), **Wardrobe & Model Changer** (become ANY NPC via `_CREATE_PED_OUTFIT` + `_CHANGE_PLAYER_TO_PED`, live `COutfitManager` presets/items, slot stripping, snapshots, grooming & facial moods), **Fun Guns** (Teleport/Delete/Vehicle Cannon/Launch), Explosive/Fire Ammo, Infinite Ammo, One-Hit Kill, persistent core gameplay toggles, Longarm Carry Limit `2..50`, Wallet/Bank/Stash cash, normalized `[0..1]` vehicle health/dirt + Infinite Nitrous/Fuel, Beaufort Ocean Waves & Flood Leonida, **329** vehicles (25 classes), **106** weapons, **27** Leonida landmarks, **59** dual-hash-verified explosions, safe Path A swap, Vehicle Mod Shop & Paints, Freecam / Photo Mode, Weapon Kits & Atmosphere Presets, `vise_menu_ext_v1` & Luau custom menu bridge, input suppression while open, XInput gamepad nav, Live Telemetry HUD, Luau Script Manager; `vise.offline.menu_plugin_smoke` & `vise.offline.menu_ui_unit` |
| Luau Runtime, 30 Strict-Validated Scripts & Validator (`plugins/luau/`, `scripts/`) | **Live & Verified** | `vise-luau.asi` (`KERNEL32.dll`-only static runtime) & `libvise-luau.so` (Luau `0.748`) with sandboxed `require()` (`scripts/lib/`), `vise.menu`, `vise.events`, `vise.storage`, `vise.input`, configurable `vise.ini` limits, **30** strict-validated `.luau` scripts (`validate-luau-scripts.py --strict --check`, **49** validator unit tests), Windows + Linux Luau CTests |
| Tooling, Examples, Developer Portal & CI (`scripts/`, `examples/`, `site/`) | **CI Verified** | `vise-manage.{py,ps1,sh}` (`install`/`doctor`/`mods`/`toggle`/`mnk`/`diff`/`plugins`/`scripts`/`new-mod`/`lookup`/`validate`), `vise-luau-prof.py`, `create-vise-mod.{ps1,sh}`, [`examples/cpp-native-mod/`](examples/cpp-native-mod/), [`examples/cpp-telemetry-hud/`](examples/cpp-telemetry-hud/), [`examples/cpp-v032-messenger/`](examples/cpp-v032-messenger/), [`sdk/examples/custom_menu_plugin.cpp`](sdk/examples/custom_menu_plugin.cpp), GitHub Pages portal ([`site/`](site/)), **90** Windows + Linux offline/ABI/fuzz/unit CTest suites (incl. ASan+UBSan+LSan & Clang `-Werror`) + repo integrity (`10/10`) & Python unit suites |

---

## Architecture

```mermaid
flowchart LR
    subgraph WinLive["Windows x64 Runtime (Verified on 1.0.2.1)"]
        WinRunner["Windows Runner (CNF-Larp / LARPSLOP / ReVIctory / Vesper / VIctory)"] --> Proxy["xinput1_4.dll Proxy"]
        Proxy --> CoreDLL["vise_core.dll + SEH Fault Guard + profiles/natives.1.0.2.1.json"]
        CoreDLL -- "x64 Inline Hook (0x03DE2550)" --> ScriptThread["Game Script Thread + 6,829 Verified Natives"]
    end

    subgraph LinuxLive["Linux x64 Runtime (ubuntu-latest CI Verified)"]
        LinuxRunner["Linux Runner (xmem / Linux Vesper)"] -- "LD_PRELOAD" --> CoreSO["libvise_core.so (POSIX Signal Guard + ms_abi)"]
        CoreSO -- "W^X Inline Hook (0x03DE2550)" --> ScriptThread
    end

    subgraph Offline["Automated Offline Test Suite (90 CTests — Win + Linux CI)"]
        OfflineHost["Offline Hosts (smoke / demo / sdk-host / dx12-fixture)"] --> OfflineCore["vise::offline_core"]
    end

    CoreDLL -- "C ABI 1.1" --> ViseMenu["vise-menu.asi (D3D11 Click-Through Overlay + XInput)"]
    CoreDLL -- "C ABI 1.1" --> NativeMods["plugins/*.asi (C11 / C++20)"]
    CoreSO -- "C ABI 1.1" --> LinuxMods["plugins/*.so (C11 / C++20)"]
    CoreDLL -- "C ABI 1.1" --> LuauASI["vise-luau.asi (KERNEL32-only)"]
    CoreSO -- "C ABI 1.1" --> LuauSO["libvise-luau.so"]
    OfflineCore -- "C ABI 1.1" --> NativeMods
    OfflineCore -- "C ABI 1.1" --> LuauASI
    OfflineCore -- "C ABI 1.1" --> LuauSO
    LuauASI --> Scripts["scripts/*.luau (Hot-Reload + events + storage + input + native + ui)"]
    LuauSO --> Scripts
```

For design details, lifetime rules, and GTA VI engine internals, see [docs/architecture.md](docs/architecture.md), [docs/architecture/gta6-scarlett-ecs-reference.md](docs/architecture/gta6-scarlett-ecs-reference.md), [docs/abi.md](docs/abi.md), [docs/natives-abi-1.1.md](docs/natives-abi-1.1.md), and [docs/linux-runner-guide.md](docs/linux-runner-guide.md).

---

## Quick Install & Diagnostics (`vise-manage`)

Use the zero-dependency Python 3 CLI (`scripts/vise-manage.py` via `vise-manage.ps1` / `vise-manage.sh`) to install VISE safely, diagnose runner health and `vise.log`, toggle plugins/scripts, scaffold a new mod, search the `1.0.2.1` native/asset catalogs offline (`lookup`), or strict-validate Luau scripts (`validate`) — see [docs/installer-cli.md](docs/installer-cli.md) and [docs/getting-started.md](docs/getting-started.md):

```powershell
# Windows (ReVIctory / Vesper) — preview install, install, diagnose, and lookup natives offline
.\scripts\vise-manage.ps1 install  --target "F:\gta6\ReVIctory" --bundle .\VISE-Runner-Bundle-windows-x64.zip --dry-run
.\scripts\vise-manage.ps1 install  --target "F:\gta6\ReVIctory" --bundle .\VISE-Runner-Bundle-windows-x64.zip
.\scripts\vise-manage.ps1 doctor   --target "F:\gta6\ReVIctory"
.\scripts\vise-manage.ps1 lookup   SET_PLAYER_WANTED_LEVEL
.\scripts\vise-manage.ps1 validate --strict --check
```

```bash
# Linux (xmem / Linux Vesper) — install tarball, run diagnostics, and launch
./scripts/vise-manage.sh install --target /opt/xmem --bundle ./VISE-Linux-Runner-Bundle-linux-x64.tar.gz
./scripts/vise-manage.sh doctor  --target /opt/xmem
LD_PRELOAD=/opt/xmem/libvise_core.so /opt/xmem/xmem --game /path/to/game_scarlett_master.exe
```

---

## Writing a Mod

> **New to VISE modding?** Start with the **[5-Minute Modder Quickstart](docs/modder-quickstart.md)** — scaffold with `--with-vscode`, reuse `scripts/lib/` via sandboxed `require()`, and mount custom controls inside `vise-menu` in minutes. Track every release and ABI addition in **[CHANGELOG.md](CHANGELOG.md)**.

### 1-Command Mod Scaffolder (C++20 / C11 / Luau)

Generate a ready-to-build **C++20**, **C11**, or **Luau** (pre-configured with VS Code `luau-lsp`) mod in one command using [`scripts/create-vise-mod.ps1`](scripts/create-vise-mod.ps1), [`scripts/create-vise-mod.sh`](scripts/create-vise-mod.sh), or `vise-manage new-mod --with-vscode`:

```powershell
# Windows (PowerShell) — supports -Language cpp | c | luau
.\scripts\create-vise-mod.ps1 -Name MyMod -Language cpp -OutDir .\my-mod -Author "YourName"
.\scripts\create-vise-mod.ps1 -Name MyLuauMod -Language luau -OutDir .\my-luau-mod -Author "YourName"
```

```bash
# Linux / Bash — supports --lang cpp | c | luau
./scripts/create-vise-mod.sh --name MyMod --lang cpp --out ./my-mod --author "YourName"
./scripts/create-vise-mod.sh --name MyLuauMod --lang luau --out ./my-luau-mod --author "YourName"
```

### Luau Scripts (Hot Reload + `require()` + `vise.menu` + 27+ Validated Scripts)

Drop any `.luau` file into `scripts/` on Windows (`vise-luau.asi`, `KERNEL32.dll`-only) or Linux (`libvise-luau.so`) — edits hot-reload automatically on the next debounced tick with syntax/runtime errors isolated per script. See the **[Luau Modding Cookbook](docs/luau-cookbook.md)** for copy-paste `1.0.2.1` recipes, copy [`sdk/vscode/settings.recommended.json`](sdk/vscode/settings.recommended.json) and snippets from [`sdk/vscode/`](sdk/vscode/) (or pass `--with-vscode` to `vise-manage new-mod`) for full `luau-lsp` IntelliSense against all **6,829** natives in [`sdk/luau/vise.d.luau`](sdk/luau/vise.d.luau), and lint scripts statically before launching:

```bash
python scripts/validate-luau-scripts.py --strict --check
```

Explore the 6 sandboxed `require()` stdlib modules in [`scripts/lib/`](scripts/lib/) (`vise_helpers.luau`, `math_helpers.luau`, `vehicle_helpers.luau`, `menu_bridge.luau`, `prompt_helpers.luau`, `list_menu_helpers.luau`) and all **27+** strict-validated `.luau` scripts (see [`scripts/examples/README.md`](scripts/examples/README.md) for the complete hotkey table), including:
- [`leonida_tour.luau`](scripts/examples/leonida_tour.luau) — Guided sightseeing tour across 10 binary-verified `1.0.2.1` Leonida landmarks with `vise.storage` memory & `vise.events` broadcasts
- [`stunt_vehicle_plus.luau`](scripts/examples/stunt_vehicle_plus.luau) — Rocket boost, car jump, instant flip & 6-tyre repair, and siren/fullbeam lightshow
- [`storm_director.luau`](scripts/examples/storm_director.luau) — Vice Coast hurricane & Beaufort ocean wave director (`0`–`12`) with `leonida_tour:arrived` coastal synergy
- [`gravity_sandbox.luau`](scripts/examples/gravity_sandbox.luau) — Camera-aimed gravity wells (radian `GET_GAMEPLAY_CAM_ROT`), zero-gravity float, and slow-mo bullet time
- [`native_inspector.luau`](scripts/examples/native_inspector.luau) — Live entity/coord/heading/model/protagonist inspector with persistent JSON bookmarks & `"inspector:snapshot"` events
- [`protagonist_switcher.luau`](scripts/examples/protagonist_switcher.luau) — Safe synchronous Path A `Jason <-> Lucia` switcher (`PLAYER::_CHANGE_PLAYER_TO_PED`, zero TLS crash risk)
- Plus [`super_powers.luau`](scripts/examples/super_powers.luau), [`session_logger_hud.luau`](scripts/examples/session_logger_hud.luau), [`freecam.luau`](scripts/examples/freecam.luau), [`chaos_guns.luau`](scripts/examples/chaos_guns.luau), [`world_director.luau`](scripts/examples/world_director.luau), [`vehicle_sandbox.luau`](scripts/examples/vehicle_sandbox.luau), [`ped_companions.luau`](scripts/examples/ped_companions.luau), [`vise_trainer.luau`](scripts/examples/vise_trainer.luau), [`custom_hud_example.luau`](scripts/examples/custom_hud_example.luau), [`heartbeat.luau`](scripts/examples/heartbeat.luau), and [`state_machine.luau`](scripts/examples/state_machine.luau).

```lua
if not vise.native.available() then
    vise.log("natives unavailable; running offline")
    return
end

vise.on_tick(function()
    if vise.input.just_pressed("F8") then
        local ok_h, h = pcall(vise.native.call, "CLOCK::GET_CLOCK_HOURS", "->i32")
        local ok_m, m = pcall(vise.native.call, "CLOCK::GET_CLOCK_MINUTES", "->i32")
        if ok_h and ok_m then
            local next_h = (h + 2) % 24
            pcall(vise.native.call, "CLOCK::SET_CLOCK_TIME", "i32,i32,i32,b->", next_h, m, 0, false)
            vise.storage.set("last_hour", next_h)
            vise.events.emit("clock:advanced", { hour = next_h, minute = m })
            vise.log(string.format("Clock -> %02d:%02d", next_h, m))
        end
    end
end)
```

### Native C++20 Plugin (`.asi` / `.so` with `<vise_game.hpp>` & `<vise_natives.hpp>`)

Follow the **[C/C++ SDK Quickstart](docs/sdk-quickstart.md)**, scaffold with `create-vise-mod`, or start from VISE's two complete standalone C++20 example mods — [`examples/cpp-native-mod/`](examples/cpp-native-mod/) and [`examples/cpp-telemetry-hud/`](examples/cpp-telemetry-hud/) — using header-only [`<vise_game.hpp>`](sdk/include/vise_game.hpp) (`Protagonist`, `Player`, `Ped`, `Entity`, `Vehicle`, `Fire`, `Audio`, `Object`, `Graphics`, `Camera`, `Map`, `Streaming`, `Weapon`, `Inventory`, `Water`, `Clock`, `World`, `Task`):

```cpp
#include <vise_game.hpp>

namespace {

vise::Host g_host(nullptr);
vise_handle_t g_tick{};

void VISE_CALL on_tick(void*, double)
{
    const vise::game::NativeInvoker inv(g_host);
    if (!inv.ready())
        return;

    const auto player = vise::game::Player::local(inv);
    if (const auto veh = player.current_vehicle(); veh.valid()) {
        veh.add_mod_item("NITROUS_BOOST_BASIC"); // 1.0.2.1 hash-addressed Mod Shop
        veh.repair();
    }
}

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info)
{
    const vise::Host api(host);
    if (const auto status = api.check(); status != VISE_OK)
        return status;
    if (!api.has_capability("script_tick"))
        return VISE_ERR_NOT_SUPPORTED;
    if (const auto status = vise::fill_info(info, "example-asi", "0.2.0", "author");
        status != VISE_OK)
        return status;
    if (const auto status = api.register_tick(&on_tick, nullptr, &g_tick);
        status != VISE_OK)
        return status;

    g_host = api;
    g_host.log(VISE_LOG_INFO, "example-asi loaded");
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host)
{
    if (g_host.get() != host)
        return;
    g_host.unregister_tick(g_tick);
    g_host = vise::Host(nullptr);
}
```

<details>
<summary><strong>Pure C11 Plugin Example</strong></summary>

```c
#include <vise.h>
#include <string.h>

static const vise_host_api_v1 *g_host;
static vise_handle_t g_tick;

static vise_str_view_t str_view(const char *s)
{
    const vise_str_view_t v = {s, strlen(s)};
    return v;
}

static void VISE_CALL on_tick(void *user, double dt_seconds)
{
    (void)user;
    if (dt_seconds > 0.0)
        g_host->log(g_host->ctx, VISE_LOG_INFO, str_view("c11 tick"));
}

VISE_PLUGIN_ENTRY(const vise_host_api_v1 *host, vise_plugin_info_v1 *info)
{
    vise_status_t status;
    if (!vise_host_compatible(host))
        return VISE_ERR_ABI_MISMATCH;
    if (!info || !host->log || !host->register_tick || !host->unregister_tick)
        return VISE_ERR_INVALID_ARG;

    status = host->register_tick(host->ctx, on_tick, NULL, &g_tick);
    if (status != VISE_OK)
        return status;

    *info = (vise_plugin_info_v1){
        sizeof(*info), VISE_ABI_MAJOR, VISE_ABI_MINOR,
        str_view("example-c11"), str_view("0.2.0"), str_view("author")
    };
    g_host = host;
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1 *host)
{
    if (!g_host || host != g_host)
        return;
    host->unregister_tick(host->ctx, g_tick);
    g_host = NULL;
}
```

</details>

---

## Building & Testing

**Windows x64 Requirements:** Visual Studio 2022 (`MSVC 19.44+`), CMake `3.24+`.
**Linux x64 Requirements:** GCC `11+` or Clang `14+` (C++20), CMake `3.24+`.

```powershell
# Windows x64 — Configure the full suite (core, adapters, hosts, vise-menu.asi, Luau, DX12 overlay)
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 `
  -DVISE_BUILD_HOSTS=ON `
  -DVISE_BUILD_PLUGINS=ON `
  -DVISE_BUILD_ADAPTERS=ON `
  -DVISE_BUILD_LUAU_TESTS=ON `
  -DVISE_BUILD_LUAU_PLUGIN=ON `
  -DCMAKE_COMPILE_WARNING_AS_ERROR=ON

# Build and run all 90 offline/ABI/fuzz/unit CTests in Release
cmake --build build --config Release --parallel 4
ctest --test-dir build -C Release --output-on-failure --no-tests=error

# Run repo integrity check, Python validator, profiler & CLI unit suites
python scripts/check-repo-integrity.py
python scripts/validate-luau-scripts.py --strict --check
python scripts/test-validate-luau.py
python scripts/test-luau-prof.py
python scripts/test-vise-manage.py
```

```bash
# Linux x64 — Build native libvise_core.so (LD_PRELOAD), libvise-luau.so, offline hosts, and all Linux + Luau CTests
cmake -S . -B build-linux -DCMAKE_BUILD_TYPE=Release \
  -DVISE_BUILD_HOSTS=ON -DVISE_BUILD_PLUGINS=ON -DVISE_BUILD_ADAPTERS=ON \
  -DVISE_BUILD_LUAU_PLUGIN=ON -DVISE_BUILD_LUAU_TESTS=ON \
  -DCMAKE_COMPILE_WARNING_AS_ERROR=ON
cmake --build build-linux --parallel 4
ctest --test-dir build-linux --output-on-failure --no-tests=error
```

<details>
<summary><strong>Staging on a Runner, CMake Options, Standalone Packaging & SDK Install</strong></summary>

#### Stage VISE into a Compatible Windows x64 Runner Directory

```powershell
# Manifest-tracked, reversible staging (copies xinput1_4.dll, vise_core.dll, profiles, vise-menu.asi, vise-luau.asi, scripts)
powershell -ExecutionPolicy Bypass -File ./scripts/stage-victory-test.ps1 `
  -StageDir "F:\path\to\runner" -BuildDir build -Config Release -IncludeLuau -IncludeMenu

# Cleanly remove only VISE-staged files
powershell -ExecutionPolicy Bypass -File ./scripts/stage-victory-test.ps1 `
  -StageDir "F:\path\to\runner" -Clean
```

#### CMake Options

| Option | Default | Description |
| :--- | :---: | :--- |
| `VISE_BUILD_CORE` | `OFF` | Build static `vise::offline_core` library (and `vise::dx12_overlay` on Windows) |
| `VISE_BUILD_HOSTS` | `OFF` | Build offline test hosts, CTest suite, and Windows DX12 fixture |
| `VISE_BUILD_PLUGINS` | `OFF` | Build native plugins (`hello.asi` and `vise-menu.asi` on Windows) |
| `VISE_BUILD_MENU_PLUGIN` | `ON` (Win) | Build the clean-room `vise-menu.asi` trainer plugin, unit tests, and preview CLI (requires `VISE_BUILD_PLUGINS`) |
| `VISE_BUILD_VFS_PLUGIN` | `ON` | Build the two-layer loose-file VFS & `mods/stream/` plugin (`vise-vfs.asi`, requires `VISE_BUILD_PLUGINS`) |
| `VISE_BUILD_MNK_PLUGIN` | `ON` | Build the universal PC Mouse & Keyboard virtual gamepad plugin (`vise-mnk.asi`, requires `VISE_BUILD_PLUGINS`) |
| `VISE_BUILD_ADAPTERS` | `OFF` | Build Windows `xinput1_4.dll` proxy + `vise_core.dll`, or Linux `libvise_core.so` (`LD_PRELOAD`) |
| `VISE_BUILD_LUAU_PLUGIN` | `OFF` | Build `vise-luau.asi` (Windows) or `libvise-luau.so` (Linux), offline CLI hosts, and CPack ZIP config |
| `VISE_BUILD_LUAU_TESTS` | `OFF` | Enable hash-pinned Luau `0.748` offline test suite on Windows & Linux (requires `VISE_BUILD_HOSTS`) |
| `VISE_ENABLE_IMGUI_OVERLAY` | `ON` (Win) | Build Dear ImGui `v1.91.6` opt-in DX12 overlay renderer into `vise::dx12_overlay` |

#### Package & Verify Distribution Archives

```powershell
# Standalone offline Luau + SDK ZIP (KERNEL32.dll-only binaries)
cpack --config build/CPackConfig.cmake -C Release -B build/dist
./scripts/verify-offline-luau-package.ps1 `
  -Archive build/dist/VISE-Offline-Luau-0.1.0-windows-x64.zip `
  -BuiltPlugin build/plugins/luau/Release/vise-luau.asi `
  -BuiltDemo build/hosts/offline-demo/Release/vise-offline-demo.exe `
  -BuiltSdkHost build/hosts/offline-demo/Release/vise-sdk-host.exe

# Drop-in Windows runner bundle ZIP (includes 6,829-native 1.0.2.1 catalog, vise-menu.asi, and Luau scripts)
powershell -ExecutionPolicy Bypass -File ./scripts/package-runner-bundle.ps1 -BuildDir build -Config Release
```

```bash
# Drop-in Linux runner bundle tarball (libvise_core.so, libvise-luau.so, profiles, scripts)
./scripts/package-linux-bundle.sh --build-dir build-linux
```

#### Header-Only SDK Install (`find_package(VISE 0.1 CONFIG REQUIRED)`)

```powershell
cmake -S . -B build/sdk
cmake --install build/sdk --prefix "C:/path/to/VISE-SDK"
```

</details>

---

## Repository Layout

| Path | Purpose |
| :--- | :--- |
| [`sdk/`](sdk/) | Public C11 ABI `1.1` (`vise.h`), C++20 wrapper (`vise.hpp`), 6,829-native catalog (`vise_natives.hpp`), high-level C++20 SDK (`vise_game.hpp`), Luau LSP types (`sdk/luau/vise.d.luau`), VS Code Modder Kit (`sdk/vscode/`), CMake package config |
| [`core/`](core/) | Static `vise::offline_core` (scanners, inline hook, 128B AVX2 return buffer, `vise.ini`, native registry, Win32 fibers, cross-platform Windows SEH & Linux POSIX fault guard with crash telemetry), opt-in `vise::dx12_overlay`, and `vise_core.dll` |
| [`adapters/`](adapters/) | Windows `xinput1_4.dll` proxy adapter (`adapters/xinput1_4/`) and native Linux `LD_PRELOAD` runtime `libvise_core.so` (`adapters/linux_preload/`) |
| [`plugins/vise-menu/`](plugins/vise-menu/) | Clean-room first-party MIT trainer (`vise-menu.asi`): 6-star wanted, 6-zone body armour, Explosive/Fire Ammo cheats, outgoing One-Hit Kill, Longarm Carry Limit `2..50`, Wallet/Bank/Stash cash, normalized `[0..1]` vehicle health/dirt + Infinite Nitrous/Fuel, Beaufort waves & Flood Leonida, verified `ePedScriptConfigFlags`, 329 vehicles (25 classes), 106 weapons, 27 Leonida landmarks, 59 verified explosions, safe Path A swap, Vehicle Mod Shop, Radio/AnimPostFX, XInput gamepad nav, Live Telemetry HUD, Luau Script Manager |
| [`plugins/luau/`](plugins/luau/) | First-party bounded Luau `0.748` plugin (`vise-luau.asi` `KERNEL32.dll`-only on Windows, `libvise-luau.so` on Linux: `vise.events`, `vise.storage`, `vise.input`, `vise.stats()`, `vise.version()`, `vise.platform()`, `vise.native`, `vise.ui`, `vise.joaat`, debounced hot reload) |
| [`plugins/vise-vfs/`](plugins/vise-vfs/) | Two-layer runtime loose-file VFS & streaming override loader (`vise-vfs.asi`): Layer 1 `mods/<mount>/<path>` virtual mount redirection (`fiDevice::GetDevice`) + Layer 2 `mods/stream/` single-file RAGE9 streaming overrides & brand-new add-on registration (`RawStreamer` / `strPackfileManager`) with zero `.rpf` copying |
| [`plugins/vise-mnk/`](plugins/vise-mnk/) | Universal PC Mouse & Keyboard plugin (`vise-mnk.asi`, enabled by default): dual `SDL3.dll` + `xinput1_4.dll` virtual gamepad bridges across all Windows runners, `X` QTE fix, `LMB`/`RMB` shoot/aim/drive, `F2` Mouse Look Lock, automatic hardware controller priority & `F4` menu suppression, live in-menu tuning (`plugins/vise-mnk.ini`) |
| [`plugins/hello-asi/`](plugins/hello-asi/) | Minimal example native `.asi` plugin |
| [`examples/`](examples/) | Standalone C++20 example mods: [`examples/cpp-native-mod/`](examples/cpp-native-mod/) and [`examples/cpp-telemetry-hud/`](examples/cpp-telemetry-hud/) |
| [`profiles/`](profiles/) | Per-build JSON profiles (`1.0.2.1.json`) and synced 6,829-entry `1.0.2.1` native catalog (`natives.1.0.2.1.json`) |
| [`hosts/`](hosts/) | Offline smoke host, automated 52+ CTest harness, `vise-offline-demo`, `vise-sdk-host`, and standalone DX12 fixture |
| [`scripts/`](scripts/) | `vise-manage.{py,ps1,sh}` CLI (`install`/`doctor`/`diff`/`plugins`/`scripts`/`new-mod`/`lookup`/`validate`), `create-vise-mod.{ps1,sh}` scaffolders, `validate-luau-scripts.py` (49 unit tests), `check-repo-integrity.py`, `profile-diff.py`, `sync-vi-natives.py` / `export-vi-natives-patch.py`, RE extractors (`discover-unnamed-natives*.py`, `dump-ecs-components.py`), portal builder (`build-docs-site.py`), 6 stdlib modules ([`scripts/lib/`](scripts/lib/)), and **27+** strict-validated `.luau` scripts ([`scripts/examples/`](scripts/examples/)) |
| [`site/`](site/) | Interactive GitHub Pages Developer Portal (searchable 6,829-native browser, 648 unnamed native discoveries across 3 passes, 1-click copy snippets, asset/vehicle/weapon/map tables, ECS explorer, CLI/SDK/Luau quickstarts) |
| [`docs/`](docs/) | Getting started, 5-minute modder quickstart, modding guide, CLI docs, release notes, ABI/architecture specs, Linux guide, `ragetools` 100.0% ABI diff report & JSON patch, GTA VI ECS reference ([`docs/architecture/`](docs/architecture/)), 13 deep RE subsystem references + 3-pass unnamed native discovery ([`docs/re-deep/`](docs/re-deep/)), and disassembly shards ([`docs/re-shards/`](docs/re-shards/)) |

## Documentation

### Start Here & Modding Guides

| Role | Guide | What It Covers |
| :--- | :--- | :--- |
| **Players (M&K)** | [PC Mouse & Keyboard Controls](docs/mnk-controls.md) | `vise-mnk.asi` keybinds across all runners, ADS & deadzone tuning, `X` QTE fix, `plugins/vise-mnk.ini` |
| **Asset Modders** | [Runtime VFS & Stream Modding Guide](docs/vfs-modding-guide.md) | `vise-vfs.asi` Layer 1 `mods/<mount>/` overrides & Layer 2 `mods/stream/` single-file streaming |
| **Luau Scripters** | [Luau Modding Cookbook](docs/luau-cookbook.md) | Hot-reload recipes, safe `1.0.2.1` native calls, `menu_bridge` submenus, timers & packaging |
| **C/C++ Plugin Devs** | [C/C++ SDK Quickstart](docs/sdk-quickstart.md) | C11/C++20 ABI `1.1`, `find_package(VISE)`, `vise-sdk-host`, `<vise_game.hpp>` & `vise_menu_ext_v1` |
| **Launcher Authors** | [Launcher & Mod Manager Integration](docs/launcher-integration.md) | `vise-bundle.json`, `Install-VISE.cmd`, `vise-manage.py --json`, and runner folder detection |

- [5-Minute Modder Quickstart](docs/modder-quickstart.md) — Scaffold a mod with `--with-vscode`, reuse `scripts/lib/` via sandboxed `require()`, configure `vise.ini`, and mount custom submenus in `vise-menu`
- [Changelog](CHANGELOG.md) — Complete version history and release timeline
- [Getting Started Guide](docs/getting-started.md) — End-to-end Windows & Linux setup (`vise-manage` or manual drop-in), `vise-menu.asi` keyboard + Xbox gamepad controls, running & validating Luau scripts, and creating your first mod
- [Release Notes (`v0.4.0`)](docs/releases/v0.4.0.md), [(`v0.3.2`)](docs/releases/v0.3.2.md), [(`v0.3.1`)](docs/releases/v0.3.1.md), [(`v0.3.0`)](docs/releases/v0.3.0.md) & [(`v0.2.0`)](docs/releases/v0.2.0.md) — Native GTA VI UI Kit & shared Mods hub, 60–144 FPS Live RGBA8 Canvas & Phone App framework, native `.asi` hot-reload, engine-native Fast Run, and Luau/SDK upgrades
- [Modding Guide](docs/modding-guide.md) — 1-command scaffolders, Luau API (`require`/`menu`/`events`/`storage`/`input`/`stats`/`native`/`ui`), VS Code Modder Kit (`sdk/vscode/`), static validator, C++20 `<vise_game.hpp>` & C11 mods, **GTA VI `1.0.2.1` Modder Gotchas**, `vise.ini`, and crash diagnostics
- [Installer, Diagnostics Doctor & Mod Manager CLI (`vise-manage`)](docs/installer-cli.md) — `install`, `doctor`, `diff`, `plugins`, `scripts`, `mods`, `toggle`, `mnk`, `new-mod`, `lookup`, `validate`, and `--json` automation schemas
- [VISE Menu (`vise-menu.asi`)](plugins/vise-menu/README.md) — Controls, themes, menu tree, and build/test commands
- [Loose-File VFS & Stream Override Loader (`vise-vfs.asi`)](plugins/vise-vfs/README.md) — Layer 1 `mods/<mount>/<path>` mount overrides + Layer 2 `mods/stream/` single-file streaming overrides & add-on assets (zero `.rpf` copying)
- [Luau Mod Starter Pack & Helper Library](scripts/examples/README.md) — [`scripts/lib/`](scripts/lib/) stdlib + all showcase `.luau` mods and hotkeys
- [Native Game UI Reference (`vise_gameui_api_v1` / `vise.gameui`)](docs/ui/README.md) — Native HUD notices, prompts, pictures, alert pages, pause/settings rows, phone wallpaper/apps, and radio wheel integration
- [C++20 Native Mod Template](examples/cpp-native-mod/README.md) — Standalone C++20 `.asi` template with `<vise_game.hpp>` and `<vise_natives.hpp>`
- [C++20 Telemetry HUD Example](examples/cpp-telemetry-hud/README.md) — Standalone zero-ImGui C++20 telemetry HUD with radian->compass math, Leonida regions, and unit tests
- [C++20 Phone Messenger Example](examples/cpp-v032-messenger/README.md) — Standalone C++20 plugin demonstrating `VISE::_ADD_TEXT_MESSAGE` and `vise_menu_ext_v1` integration
- [Linux Compatibility Runner Guide (`LD_PRELOAD`)](docs/linux-runner-guide.md) — Building and running `libvise_core.so` and `libvise-luau.so` on Linux x86_64 (`xmem` / Linux Vesper)

### GTA VI `1.0.2.1` Reverse Engineering & Native Catalogs (13 Deep Binary RE References)
- [GTA VI `1.0.2.1` ECS & Engine Architecture Reference](docs/architecture/gta6-scarlett-ecs-reference.md) — `scrThread` VM (`0x03DE2550`), **494** fixed-domain ECS accessors (159 IDs) + **357** polymorphic accessors (68 global IDs), MM3-64 vs JOAAT32 hashing, async vehicle creation, and inventory/wallet/weapon transactions
- [GTA VI `1.0.2.1` Master ABI Diff Report (`ragetools/vi-natives`)](docs/ragetools-diff-report.md) — **6,829 / 6,829 (100.0%)** disassembly audit across 58 namespaces cataloging **1,051** deduplicated discrepancies (**55** crash/overflow hazards, 119 64-bit hash fixes, 109 NOOP/const stubs, **11/11** `signature-differs` resolved)
- [Machine-Importable `vi-natives` ABI Patch (`ragetools-pr-patches.json`)](docs/ragetools-pr-patches.json) — Deterministic `vise.vi-natives-abi-audit.v1` JSON patch catalog generated by [`scripts/export-vi-natives-patch.py`](scripts/export-vi-natives-patch.py)
- [Binary-Proven Unnamed Native Discovery Reports (648 Total across 3 Passes)](docs/re-deep/discovered-unnamed-natives.md) — **349** Pass 1 (`244 HIGH` + `105 MEDIUM`), **110** [Pass 2](docs/re-deep/discovered-unnamed-natives-pass2.md) (`86 HIGH` + `24 MEDIUM`), and **189** [Pass 3](docs/re-deep/discovered-unnamed-natives-pass3.md) (`97 HIGH` + `92 MEDIUM`), plus the [v0.3 Promotion Triage Bundle](docs/re-deep/promotion-candidates-v0.3.md)
- [Deep RE 1: Ped, 329-Vehicle & Leonida Map Catalog](docs/re-deep/scarlett-1.0.2.1-assets.md) — 329 verified vehicles across 25 classes, `SET_PLAYER_MODEL` dead ring buffer, `PED::_CREATE_PED_OUTFIT`, and exact Leonida bounds (`X ∈ [-10156, +4712], Y ∈ [-8574, +10742]`)
- [Deep RE 2: Player Swap (`Jason <-> Lucia`), `PersChar` & Vehicle Mod Shop](docs/re-deep/player-swap-and-mods-1.0.2.1.md) — Real swap core (`0x01EBA830`), Path A vs Path B, `scriptResourceId = -1` crash trap, and `CVehicleModComponent` offset-heap catalogs
- [Deep RE 3: Explosions, Radio & Weapons/Ammo](docs/re-deep/explosions-radio-weapons-1.0.2.1.md) — 69 `eExplosionTag` entries (59 dual-hash verified), 7-cell `FIRE::ADD_EXPLOSION`, 79 `RadioGenre` entries & JOAAT32 `AUDIO::` radio APIs, and weapon/ammo registries
- [Deep RE 4: Timecycles, AnimPostFX, Interiors / IPLs & Props](docs/re-deep/interiors-props-timecycles-1.0.2.1.md) — 17 timecycle hashes, 39 AnimPostFX stack hashes, all 27 `INTERIOR::` natives, 64-bit `MM3-64` IPLs, and `OBJECT::CREATE_OBJECT` `+0x28` padding slot
- [Deep RE 5: Wanted / Law System, Police Dispatch & Core Sandbox ABIs](docs/re-deep/law-peds-world-1.0.2.1.md) — 6-star wanted cap (`0..6`, `CPedECS_C4A`, `CIncident`), Ped-handle `PLAYER::` wanted ABI, 14-entry `DispatchType` (K9/OnFoot/Plane), `PED::SET_PED_ARMOUR` expiry-timer trap vs 6-zone armour, and lock-free `alignas(16)` ground-Z
- [Deep RE 6: Camera, HUD / Blips / Waypoints & Model / World Streaming](docs/re-deep/cam-hud-streaming-1.0.2.1.md) — 100 audited `CAMERA::`/`MAP::`/`HUD::`/`STREAMING::` natives, radian rotations vs degree FOV `[1..130]`, `SET_CAM_COORD`/`ROT` trailing dirty flags, `HUD::_SET_NEW_WAYPOINT_AT_COORD` unpacked-`f32` trap, and `NEW_LOAD_SCENE_STOP` misnaming
- [Deep RE 7: Vehicle Physics, Handling, Nitrous/Fuel, Doors/Windows & Lights](docs/re-deep/vehicle-physics-controls-1.0.2.1.md) — 90 audited `VEHICLE::` natives, normalized `[0..1]` engine/body/petrol health & dirt level, `SET_VEHICLE_LIGHTS` `1/2` only, multi-tank fuel & `CVehicleECS_C12` nitrous, and 10 extracted `parEnumData` tables (`eVehicleClass` `0..29`)
- [Deep RE 8: Inventory, Weapon Slot Limits, Money/Wallet & Combat Cheats](docs/re-deep/inventory-weapons-combat-1.0.2.1.md) — 97 `INVENTORY::` natives, 2-longarm / 2-shortarm carry caps (`_SET_LONGARM_CARRY_LIMIT` `2..50`), Wallet/Bank/Stash `PATHSET_PLAYER_CURRENCY*` (`MONEY::` removed), native `CPlayerInfo+0x10A` Explosive/Fire Ammo cheats, `SET_AMMO_IN_CLIP` `Guid*` break, and incoming-only `_SET_TOTAL_PED_DAMAGE_MODIFIER`
- [Deep RE 9: Weather, Wind, Wetness, Clock/Time & Water/Ocean Systems](docs/re-deep/weather-time-water-1.0.2.1.md) — 64 `MISC::` weather/wind/wetness natives, unified 7-arg `SET_WEATHER_TYPE`, orphaned `SET_RAIN`, misnamed `SET_WIND_DIRECTION` wetness override, 4-arg `CLOCK::SET_CLOCK_TIME` (2h default day), Beaufort ocean waves (`-1..12`), and Flood Leonida global water height offset
- [Deep RE 10: Ped Config/Combat Flags, Ragdoll/Euphoria & Anim/Scenario Tasks](docs/re-deep/ped-flags-anims-tasks-1.0.2.1.md) — 1,116 `ePedScriptConfigFlags` (`6=Seatbelt`, `51=PreventAutoShuffle`, `209=NoCriticalHits`, `211=DrownsInWater`, `540=InfiniteStamina`), `SET_PED_RESET_FLAG` & `TASK_PLAY_ANIM` removals, `eCombatAttributes` (`163` entries), `JOAAT32` anim dicts, and scenario/task ABI traps
- [RAGE9 `fiDevice` VFS, `RawStreamer` & `strPackfileManager` (`1.0.2.1`)](docs/re-deep/rage9-fidevice-vfs-1.0.2.1.md) — Layer 1 `fiDevice::GetDevice` / 81-slot `fiDeviceLocal` vtable reference + Layer 2 `RawStreamer::sm_Instance`, `fiCollection`, and `strPackfileManager::RegisterStreamingFile` RVAs
- [Wardrobe, Ped Models & Object Spawner (`1.0.2.1`)](docs/re-deep/wardrobe-ped-models-1.0.2.1.md) — Verified 36-native ABI reference, `g_RawPedPool` & `CModelInfo` object/ped enumerators, `COutfitManager` preset/item/kit catalogs, and dead `SET_PLAYER_MODEL` ring-buffer analysis
- [GTA VI Native Catalog Sync (`ragetools/vi-natives`)](docs/ragetools-sync.md) — Sync workflow, confidence tiers, `vise_natives.hpp`, and `vise.d.luau`
- [GTA VI `1.0.2.1` Disassembly-Verified Natives](docs/natives-verified-1.0.2.1.md) — Executive summary and index of all 9 subsystem disassembly shards in [`docs/re-shards/`](docs/re-shards/)

### Framework Internals & Verification
- [Natives & Interface Invocation (`C ABI 1.1`)](docs/natives-abi-1.1.md) — Append-only native & typed interface dispatch spec and JSON native map format
- [Architecture Overview](docs/architecture.md) — Process model, boot sequence, profiles, script-thread hook, and overlay design
- [C ABI Specification](docs/abi.md) — Versioning, calling conventions, entry/shutdown contract, handles, and string views
- [Runner Integration Guide](docs/runner-integration.md) — Drop-in `xinput1_4.dll` layout, mapped-PE boot lifecycle, DX12 host notes, and reversible staging
- [Offline Core Contract](core/README.md) — Session ownership, core internals, fault isolation, DX12 overlay host, and `vise_core.dll` runtime
- [Offline Test Hosts & DX12 Fixture](hosts/README.md) — Running CTest, diagnostic fixtures, overlay/vtable tests, and the DX12 window
- [Luau Plugin & Windows Demo Guide](plugins/luau/README.md) — Quickstart, hot-reload semantics, `WAIT` limits, and external SDK builds
- [Offline Release Checklist](docs/offline-release-checklist.md) — Verification steps for Windows x64 candidate packages
- [Contributing Guide](CONTRIBUTING.md) — Local workflow, coding rules, and pull request checklist

---

## Credits & Legal

- **reditec** ([SparkIV](https://github.com/reditec/SparkIV) & [OpenRage](https://github.com/reditec/openrage), MIT) — Foundational open-source GTA VI `1.0.2.1` native handler research and RVA tables combined with VISE x64 disassembly verification.
- **ragetools** ([vi-natives](https://github.com/ragetools/vi-natives) & [rage.tools](https://rage.tools/#/gta6/natives)) — Canonical GTA VI native naming alignment, namespaces, and confidence metadata synced across all 6,829 binary-verified `1.0.2.1` handlers.
- **ikt32** ([GTAVMenuBase](https://github.com/ikt32/GTAVMenuBase), MIT) — Classic GTA interaction menu layout proportions and UX inspiration for VISE's clean-room [`vise-menu.asi`](plugins/vise-menu/) renderer.
- **ACDevkit** ([Kerosene](https://github.com/ACDevkit/Kerosene) & [ViceHook](https://github.com/ACDevkit/ViceHook), MIT) — TLS task-token async ped spawning patterns informing VISE's crash-free NPC Model Changer.
- **joeplenty** ([menyoo-dx12](https://github.com/joeplenty/menyoo-dx12), MIT) — Live `g_ObjectPool` (`0x0ABBE2E8`) AABB human-scale prop filtering reference for the Object Spawner.
- **shyncf-source** ([gta6-runtime-hashes](https://github.com/shyncf-source/gta6-runtime-hashes)) — Live 1.0.2.1 runtime memory dump of Leonida world POIs/shops, label hashes, and 742 registry-verified NPC scenarios integrated into VISE Menu's World POIs & Scenarios catalogs (with official `en-US` labels resolved from the 1.0.2.1 text table).
- **ApolloVulpez** ([QuicksilverVI](https://github.com/ApolloVulpez/QuicksilverVI), MIT) — Binary-verified `1.0.2.1` physics integrator, contact solver, rotation-undo, collider speed-cap, and anim-timestep hooks powering VISE Menu's engine-native Fast Run.
- **Dear ImGui** ([ocornut/imgui](https://github.com/ocornut/imgui), MIT) and **Luau** ([luau-lang/luau](https://github.com/luau-lang/luau), MIT) — Embedded UI rendering and sandboxed scripting runtimes.
- **Community** — Join the official [VISE Fluxer Server](https://fluxer.gg/qVj9nZUv) for support, showcase scripts, and release updates.
- VISE is built strictly for **offline, single-player use** under the [MIT License](LICENSE). This repository contains no game binaries, assets, dumps, keys, or compatibility layers. You must own a legal copy of the game.

---

## Support Development

VISE is free and open source under the MIT License. If you want to support ongoing development, optional crypto donations are welcome:

- **USDT (BEP-20 / BNB Smart Chain):** `0x27B959eFc6901b918d0Dd203A33DbeE77a98B44F`
