# VISE Installer, Diagnostics Doctor & Mod Manager CLI (`vise-manage`)

`vise-manage` is a zero-dependency Python 3 CLI (`scripts/vise-manage.py` with thin wrappers `scripts/vise-manage.ps1` and `scripts/vise-manage.sh`) for installing VISE, diagnosing runner health and `vise.log`, toggling `.asi`/`.so` plugins and `.luau` scripts, and scaffolding new mods on both **Windows** (`ReVIctory` / `Vesper`) and **Linux** (`xmem` / Linux Vesper).

- **Requirements:** Python `3.8+` (standard library only — zero `pip` packages).
- **Safety Guarantees:**
  - Preserves existing `vise.ini` on update unless `--force-config` is passed.
  - Enforces safe `enable_overlay = false` default on new installs (and `--force-config`).
  - Only writes allowlisted VISE runtime files — **never touches user save files** (`data/`, `saves/`, `*.toml`, runner executables).
  - Strictly rejects path traversal (`..`, absolute paths, drive letters, symlinks) across archives, plugins, and scripts.

---

## Quickstart

### Windows (`ReVIctory` / `Vesper`)

```powershell
# Preview installation without modifying any files
.\scripts\vise-manage.ps1 install --target "F:\gta6\ReVIctory-v0.5.0" --bundle .\VISE-Runner-Bundle-0.1.0-windows-x64.zip --dry-run

# Install or update VISE runtime, profiles, plugins, and default vise.ini
.\scripts\vise-manage.ps1 install --target "F:\gta6\ReVIctory-v0.5.0" --bundle .\VISE-Runner-Bundle-0.1.0-windows-x64.zip

# Run read-only health & vise.log diagnostics
.\scripts\vise-manage.ps1 doctor --target "F:\gta6\ReVIctory-v0.5.0"
```

### Linux (`xmem` / Linux Vesper)

```bash
# Preview installation from a Linux runner tarball
./scripts/vise-manage.sh install --target /opt/xmem --bundle ./VISE-Linux-Runner-Bundle-0.1.0-linux-x64.tar.gz --dry-run

# Install or update libvise_core.so, plugins/*.so, profiles/, and vise.ini
./scripts/vise-manage.sh install --target /opt/xmem --bundle ./VISE-Linux-Runner-Bundle-0.1.0-linux-x64.tar.gz

# Run read-only health & vise.log diagnostics
./scripts/vise-manage.sh doctor --target /opt/xmem

# Launch xmem with LD_PRELOAD
LD_PRELOAD=/opt/xmem/libvise_core.so /opt/xmem/xmem --game /path/to/game_scarlett_master.exe
```

> You can also invoke `python scripts/vise-manage.py ...` (Windows) or `python3 scripts/vise-manage.py ...` (Linux) directly.

---

## Commands

### 1. `install` — Install or Update VISE

```text
vise-manage install --target <runner_dir> [--bundle <dir_or_zip_or_tar.gz>] [--platform auto|windows|linux] [--dry-run] [--force-config] [--json]
```

- `--bundle`: Accepts a release `.zip`, Linux `.tar.gz`, or extracted bundle directory (automatically strips single top-level archive directories). If omitted, auto-discovers a local build or bundle under `build*/dist/`.
- `--platform`: Defaults to `auto` (inferred from target runner files, bundle contents, then host OS).
- `--dry-run`: Prints planned actions (`CREATE`, `UPDATE`, `KEEP`, `UNCHANGED`) without writing to disk.
- `--force-config`: Overwrites an existing `vise.ini` while keeping `enable_overlay = false`. A `vise.ini` that differs from the new one is first copied to `vise.ini.bak-<YYYYmmdd-HHMMSS>`, and the install summary prints its path (`vise_ini_backup` in `--json`).
- On Windows, if an unknown pre-existing `xinput1_4.dll` is detected on a fresh install, it is safely backed up to `xinput1_4.dll.pre-vise.bak`.

### 2. `doctor` — Comprehensive Runner Diagnostics

```text
vise-manage doctor --target <runner_dir> [--platform auto|windows|linux] [--json]
```

Performs read-only checks on `<runner_dir>`:

1. **Core binaries:** Verifies PE64 (`xinput1_4.dll`, `vise_core.dll` + `vise_core_bootstrap`) on Windows or ELF64 (`libvise_core.so`) on Linux.
2. **Configuration (`vise.ini`):** Validates sections, keys, integer ranges (`tick_hz`, `poll_interval_ms`), `log_level`, booleans, and relative directory paths using the same rules as `core/src/core_config.cpp`.
3. **Profiles:** Validates `profiles/1.0.2.1.json` (`vise.profile.v1` + `hooks.script_tick`) and `profiles/natives.1.0.2.1.json` (`vise.native_map.v1` + entry count).
4. **Plugins (`plugins/` & `plugins/.disabled/`):** Inspects PE64/ELF64 headers and dynamic export tables in pure Python to confirm each active `.asi`/`.so` exports `vise_plugin_init`.
5. **Luau scripts (`scripts/` & `scripts/.disabled/`):** Inventories `.luau` scripts, checks the 8-script / 256 KiB watcher limits, and verifies an enabled Luau plugin (`vise-luau.asi` / `libvise-luau.so`) when scripts are active.
6. **Runtime log (`vise.log`):** Extracts matched image base, verified native count, loaded plugins, Luau directory watch state, script-thread inline hook status (`0x03DE2550`), and every `[WARN]`/`[ERROR]` line paired with actionable fixes.

Exits `0` when healthy (or warnings-only) and `1` if any error is detected.

### 3. `plugins` — Manage Native Plugins (`.asi` / `.so`)

```powershell
# List enabled and disabled plugins (with binary format & ABI export check)
.\scripts\vise-manage.ps1 plugins list --target "F:\gta6\ReVIctory-v0.5.0"

# Disable a plugin (moves plugins/hello.asi -> plugins/.disabled/hello.asi)
.\scripts\vise-manage.ps1 plugins disable hello --target "F:\gta6\ReVIctory-v0.5.0"

# Re-enable a plugin (moves plugins/.disabled/hello.asi -> plugins/hello.asi)
.\scripts\vise-manage.ps1 plugins enable hello.asi --target "F:\gta6\ReVIctory-v0.5.0"
```

### 4. `scripts` — Manage Luau Scripts (`.luau`)

```bash
# List active and disabled .luau scripts
./scripts/vise-manage.sh scripts list --target /opt/xmem

# Disable a script (moves scripts/vise_trainer.luau -> scripts/.disabled/vise_trainer.luau)
./scripts/vise-manage.sh scripts disable vise_trainer --target /opt/xmem

# Re-enable a script
./scripts/vise-manage.sh scripts enable vise_trainer --target /opt/xmem
```

### 5. `new-mod` — Scaffold a New Mod

Delegates to `scripts/create-vise-mod.ps1` (Windows) or `scripts/create-vise-mod.sh` (Linux):

```powershell
# Scaffold a C++20, C11, or Luau mod
.\scripts\vise-manage.ps1 new-mod MyCoolMod --template cpp --out .\my-cool-mod --author "YourName"
.\scripts\vise-manage.ps1 new-mod MyHud --template luau --out .\my-hud --author "YourName"
```

Generated C++20 templates reference `<vise_game.hpp>` Wave 2 helpers (`Protagonist`, `Vehicle` Mod Shop, `Fire`, `Audio`, `Object`, `Graphics`), and generated Luau templates use `vise.events`, `vise.storage`, and `vise.input` while passing strict static validation out of the box.

### 6. `lookup` — Offline 1.0.2.1 Terminal Lookup

```text
vise-manage lookup <query> [--kind all|native|vehicle|weapon|explosion|radio|mod] [--limit N] [--repo <path>] [--json]
```

Searches VISE's binary-verified GTA VI `1.0.2.1` datasets completely offline:
- `profiles/natives.1.0.2.1.json` (6,829 natives by name, namespace, or `0x...` hash, enriched with `docs/ragetools-pr-patches.json` ABI notes)
- `docs/re-deep/discovered-unnamed-natives.json` (349 newly discovered unnamed natives with ABI signatures and proof confidence)
- `docs/re-deep/scarlett-1.0.2.1-assets.json` (329 vehicles across 25 classes + Leonida map landmarks)
- `docs/re-deep/explosions-radio-weapons-1.0.2.1.json` (69 `eExplosionTag` entries, 79 `RadioGenre` entries, weapon hashes/groups/enums)
- `docs/re-deep/player-swap-and-mods-1.0.2.1.json` (30 vehicle mod slots/parts + Jason/Lucia `PersChar` hashes)

```powershell
# Look up an explosion tag ID (e.g. EXP_TAG_ROCKET = 38, EXP_TAG_FLASHBANG = 53)
.\scripts\vise-manage.ps1 lookup rocket --kind explosion

# Look up a vehicle mod shop item or Jason/Lucia PersChar hash
.\scripts\vise-manage.ps1 lookup NITROUS_BOOST_BASIC --kind mod
.\scripts\vise-manage.ps1 lookup jason --kind mod

# Look up a native by name or 64-bit hash (including discovered unnamed natives)
.\scripts\vise-manage.ps1 lookup GET_PLAYER_PED --kind native
.\scripts\vise-manage.ps1 lookup 0xF03D6B0B7AB5351B --kind native

# Look up a vehicle MM3_lo64 model hash or RadioGenre entry as JSON
./scripts/vise-manage.sh lookup comet --kind vehicle --json
./scripts/vise-manage.sh lookup hiphop --kind radio --limit 10
```

### 7. `validate` — Static Luau Script Validator

```text
vise-manage validate [paths...] [--strict] [--check] [--repo <path>] [--max-source-bytes <n>] [--json]
```

Delegates to `scripts/validate-luau-scripts.py` to statically verify `.luau` scripts (defaulting to `scripts/`) against `profiles/natives.1.0.2.1.json` and `docs/ragetools-pr-patches.json` (catching unknown native names/hashes, NOOP stubs, crash hazards, `u64` width mismatches, and radian-vs-degree pitfalls):

```powershell
# Validate all scripts in scripts/ in strict CI mode
.\scripts\vise-manage.ps1 validate scripts/ --strict --check

# Validate a single mod script with JSON output
./scripts/vise-manage.sh validate ./my-hud/my_hud.luau --strict --json
```

`--max-source-bytes <n>` is passed on to the validator: give it the `max_source_bytes` value from your `vise.ini` when that differs from the 256 KiB default.

Exits `0` on pass, `1` on validation errors (or warnings under `--strict`), and `2` if a path or validator file is missing.

---

## Automation & GUI Frontend Integration (`--json`)

Pass `--json` to `doctor`, `plugins list`, `scripts list`, `install`, `lookup`, or `validate` for stable machine-readable output:

```powershell
.\scripts\vise-manage.ps1 doctor --target "F:\gta6\ReVIctory-v0.5.0" --json
.\scripts\vise-manage.ps1 plugins list --target "F:\gta6\ReVIctory-v0.5.0" --json
.\scripts\vise-manage.ps1 scripts list --target "F:\gta6\ReVIctory-v0.5.0" --json
.\scripts\vise-manage.ps1 lookup rocket --kind explosion --json
.\scripts\vise-manage.ps1 validate scripts/ --strict --json
```

JSON schemas emitted:
- `vise.doctor.v1` — overall `status` (`healthy` | `warnings` | `unhealthy`), `summary`, `runtime_binaries`, `config`, `profiles`, `plugins`, `scripts`, `log`, and `checks`.
- `vise.plugins.v1` — plugin inventory with `state`, `format`, `valid_binary`, and `exports_vise_plugin_init`.
- `vise.scripts.v1` — script inventory with `state`, `size_bytes`, and `over_size_limit`.
- `vise.install.v1` — planned or applied install actions, `dry_run` flag and `vise_ini_backup` (path or `null`).
- `vise.lookup.v1` — offline dataset search matches (`results`, `total_matches`, `returned`, `datasets_loaded`) and, when nothing matched, close native names in `suggestions`.
- `vise.luau-validator.v1` — Luau static validation `passed`, `summary`, `files`, and `diagnostics`.

---

## Running the Test Suite

```bash
python scripts/test-vise-manage.py
```

The `unittest` suite runs completely offline in isolated temporary directories and validates PE64/ELF64 export inspection, `install` (dry-run, ZIP, `.tar.gz`, directory, `vise.ini` preservation, save-file safety), `doctor` (healthy, broken config/profiles/plugins, `vise.log` warnings/errors, `--json`), `plugins`/`scripts` enable/disable/list, `new-mod` delegation & strict Luau template validation, `lookup`, `validate`, and path-traversal rejection.
