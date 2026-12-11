# Linux & SteamOS Compatibility Runner Guide (`LD_PRELOAD`)

This guide explains how to build, install, diagnose, and run VISE's native Linux `LD_PRELOAD` runtime adapter (`libvise_core.so`) with Linux/SteamOS x86_64 Xbox Series compatibility runners such as native Linux `xmem` or Linux Vesper.

> **Running a Windows runner under Wine or Proton (e.g., Larp-City, Windows `xmem`, `run.sh` / `wine.sh`)?**
> Do **not** use `LD_PRELOAD=./libvise_core.so` with Wine/Proton. Instead, extract the **Windows VISE bundle** into the runner's `bin/` folder (next to `larp.exe` / `xmem.exe`) and launch with:
> ```bash
> WINEDLLOVERRIDES="xinput1_4=n,b" ./run.sh
> ```
> Under Wine/Proton, `vise-menu.asi` automatically switches to its DX12 overlay backend and opens in-game with **`F4`** (or **`Insert`**).

VISE is MIT-licensed and never patches or redistributes runner binaries or title assets. `libvise_core.so` attaches cleanly at process startup via the dynamic linker, discovers the mapped PE64 title image through `/proc/self/maps`, enumerates embedded `.pdata` native handlers, isolates plugin faults with POSIX signal telemetry, and hosts native ABI 1.1 plugins (`plugins/*.so`) alongside hot-reloadable Luau mods (`scripts/*.luau`).

---

## 1. Architecture Overview (Linux vs Windows)

| Component | Windows (`xinput1_4.dll` + `vise_core.dll`) | Linux / SteamOS (`libvise_core.so` via `LD_PRELOAD`) |
| --- | --- | --- |
| Entry point | `xinput1_4.dll` proxy -> `vise_core_bootstrap` | `__attribute__((constructor))` / `__attribute__((destructor))` |
| Process image discovery | `VirtualQuery` (`MEM_COMMIT` + executable `.text` verification) | `/proc/self/maps` parser (`r-xp` / `rwxp` verification, rejecting `rw-p` heap copies and handling split Wine/Proton segments) |
| Safe memory probing | Isolated SEH (`__try` / `__except`) | `process_vm_readv(getpid(), ...)` + shared POSIX signal guard (`vise::core::invoke_guarded`) |
| Plugin fault isolation & crash telemetry | SEH with `GetModuleHandleExW` / `GetModuleFileNameW` module+RVA telemetry | Chaining POSIX `sigaction` (`SIGSEGV`, `SIGBUS`, `SIGILL`, `SIGFPE`) + `sigsetjmp`/`siglongjmp` with `ucontext_t` IP/access capture and `dladdr` module+RVA telemetry |
| `.pdata` native discovery | `IMAGE_DIRECTORY_ENTRY_EXCEPTION` via `<windows.h>` | Portable C++20 PE64 `.pdata` parser (`linux_pdata_scanner.{hpp,cpp}`) |
| Inline script-thread hook | `VirtualAlloc` + `VirtualProtect` | W^X `mmap` near-RIP trampoline + `mprotect` (`LinuxInlineHook`) |
| Calling convention bridge | Native Win64 ABI | `__attribute__((ms_abi))` <-> System V AMD64 ABI |
| Title TLS thread probe | `__readgsqword(0x58)` -> `slot0 + 0x1454` | `arch_prctl(ARCH_GET_GS)` -> `[gs_base + 0x58][0] + 0x1454` |
| Plugin loading | `LoadLibraryExW` (`plugins/*.asi`) | `dlopen(..., RTLD_NOW \| RTLD_LOCAL)` (`plugins/*.so`) |
| Luau scripting plugin | `plugins/vise-luau.asi` (`scripts/*.luau`) | `plugins/libvise-luau.so` (`scripts/*.luau`) |
| Installer & diagnostics CLI | `scripts/vise-manage.ps1` | `scripts/vise-manage.sh` (`install`, `doctor`, `plugins`, `scripts`, `new-mod`) |

### Boot Lifecycle on Linux

```text
LD_PRELOAD=./libvise_core.so ./xmem ...
  └─ ld-linux-x86-64.so.2 runs vise_linux_preload_init() constructor
       ├─ Resolves VISE root directory (VISE_ROOT_DIR or dladdr() directory of libvise_core.so)
       ├─ Opens <root>/vise.log and parses optional <root>/vise.ini
       ├─ Loads <root>/profiles/*.json (build profiles + natives*.json catalogs)
       └─ Spawns background bootstrap thread:
            ├─ Polls /proc/self/maps until target PE64 image matches
            │    (SizeOfImage, COFF TimeDateStamp, executable code region, script_tick prologue)
            ├─ Verifies named native RVAs and discovers all ~6,805 .pdata natives
            ├─ Attaches ABI 1.1 NativeRegistry ({ args, result, arg_count, pad } via ms_abi)
            ├─ Loads <root>/plugins/*.so in lexicographical order via dlopen
            │    (every plugin init/tick/UI/shutdown callback runs inside POSIX signal isolation)
            ├─ Discovers optional vise_luau_watch_directory via dlsym and watches <root>/scripts/
            ├─ Installs script-thread inline detour at RVA 0x03DE2550 (or steady-clock fallback)
            └─ Cleanly drains, unhooks, dlcloses plugins, and flushes vise.log in destructor
```

### POSIX Plugin Fault Isolation & `dladdr` Telemetry

`libvise_core.so` and `vise::offline::Core` share a single nested POSIX signal guard (`vise::core::invoke_guarded`) covering `SIGSEGV`, `SIGBUS`, `SIGILL`, and `SIGFPE`:

- **Clean runner signal chaining:** Signals raised outside a VISE-guarded callback chain directly to any previously installed runner or Wine/Proton signal handler.
- **Actionable crash diagnostics:** When a `.so` plugin faults during `vise_plugin_init`, a tick callback, a UI callback, or `vise_plugin_shutdown`, VISE captures the faulting instruction pointer (`REG_RIP`) and access-violation direction (read/write/DEP from `REG_ERR`), resolves the faulting shared object and RVA via `dladdr`, logs a single-line summary to `vise.log` (for example `EXCEPTION_ACCESS_VIOLATION (0xC0000005) reading 0x0000000000000000 at my_plugin.so+0x12A0 (ip=0x...)`), and quarantines the faulting plugin while keeping the runner and other plugins alive.
- **Nested native trampoline safety:** Native calls made from inside a plugin tick run inside a nested guard frame so a faulting native handler cleanly returns `VISE_ERR_INTERNAL` without corrupting outer plugin frames.

---

## 2. Directory Layout

Place `libvise_core.so` alongside your VISE runtime assets (or point `VISE_ROOT_DIR` at the folder):

```text
<vise-root>/
├── libvise_core.so             # Native Linux LD_PRELOAD core runtime
├── vise.ini                    # Optional runtime config (tick_hz, log_level, poll_interval_ms, enable_luau_watch, scripts_dir)
├── vise.log                    # Created at runtime by libvise_core.so
├── profiles/
│   ├── 1.0.2.1.json            # Title PE64 identity + 0x03DE2550 script_tick hook descriptor
│   └── natives.1.0.2.1.json    # Optional named native catalog (natives*.json)
├── plugins/
│   ├── libvise-luau.so         # First-party Luau hot-reload scripting plugin (optional)
│   └── my_plugin.so            # Native Linux VISE ABI 1.1 plugins exporting vise_plugin_init
└── scripts/
    └── my_mod.luau             # Hot-reloadable Luau scripts watched automatically by libvise-luau.so
```

---

## 3. Building on Linux

### Prerequisites

- Linux x86_64 with GCC 11+ or Clang 14+ (C++20 required)
- CMake 3.24+ and Ninja (or Make)

### Configure & Build

```bash
cmake -S . -B build-linux \
  -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DVISE_BUILD_CORE=ON \
  -DVISE_BUILD_ADAPTERS=ON \
  -DVISE_BUILD_HOSTS=ON \
  -DVISE_BUILD_PLUGINS=OFF \
  -DVISE_BUILD_LUAU_PLUGIN=ON \
  -DVISE_BUILD_LUAU_TESTS=ON \
  -DCMAKE_COMPILE_WARNING_AS_ERROR=ON

cmake --build build-linux
ctest --test-dir build-linux --output-on-failure
```

Artifacts produced:
- `build-linux/adapters/linux_preload/libvise_core.so` — the `LD_PRELOAD` runtime shared library
- `build-linux/plugins/luau/libvise-luau.so` — the native Linux first-party Luau scripting plugin (`vise_plugin_init`, `vise_luau_watch_directory`, etc.)
- `build-linux/adapters/linux_preload/vise_linux_portability_tests` — CTest unit suite (`vise.adapter.linux_portability`) verifying `/proc/self/maps` parsing, `rw-p` heap rejection, PE64 `.pdata` scanning, GTA VI short/near `js` hash extraction, and near-RIP detour encoding
- `build-linux/hosts/test-host/luau/vise_offline_luau` — CTest suite (`vise.offline.luau_*`) verifying Luau sandboxing, coroutine `WAIT()` scheduling, hot-reload directory watching, ABI 1.1 native marshaling, and UI bridge lifecycle

> **Note:** The portable library (`vise_linux_preload_portable`) and `vise.adapter.linux_portability` test suite also build and run on Windows x64 so regressions are caught on both platforms.

### Packaging the Linux Runner Bundle

To package a self-contained drop-in tarball from your Linux Release build directory, run `scripts/package-linux-bundle.sh`:

```bash
./scripts/package-linux-bundle.sh --build-dir build-linux --out-dir build-linux/dist
```

This creates `build-linux/dist/VISE-Linux-Runner-Bundle-<version>-linux-x64.tar.gz` containing `libvise_core.so`, `plugins/libvise-luau.so`, `plugins/hello.so` (if `hello-asi` was built with `-DVISE_BUILD_PLUGINS=ON`), `profiles/1.0.2.1.json`, `profiles/natives.1.0.2.1.json`, `scripts/lib/vise_helpers.luau`, `scripts/examples/*.luau`, a default `vise.ini`, this guide as `README.md`, `LICENSE`, and `SHA256SUMS.txt`.

Optional flags:
- `--version <ver>` — override the version embedded in the archive filename (defaults to `CMakeLists.txt`; a leading `v` is stripped).
- `--no-luau` — omit `plugins/libvise-luau.so`.
- `--no-hello` — omit optional `plugins/hello.so` even if built.

The packager verifies ELF64 x86-64 shared-object headers via `readelf`/`file`, checks the extracted archive inventory, and validates `SHA256SUMS.txt` and the final archive SHA-256 before finishing. To verify an extracted bundle on a target machine:

```bash
tar -xzf VISE-Linux-Runner-Bundle-0.1.0-linux-x64.tar.gz
cd VISE-Linux-Runner-Bundle-0.1.0-linux-x64
sha256sum -c SHA256SUMS.txt
```

---

## 4. Installing, Diagnosing & Launching (`scripts/vise-manage.sh` & `LD_PRELOAD`)

### One-Command Installer & Diagnostics Doctor (`scripts/vise-manage.sh`)

VISE ships a zero-dependency POSIX shell + Python 3 CLI (`scripts/vise-manage.sh`, forwarding to `scripts/vise-manage.py`) for installing bundles, verifying Linux/SteamOS runner layouts, and managing `.so` plugins and `.luau` scripts:

```bash
# Install a packaged Linux runner bundle into your xmem / Linux Vesper directory
./scripts/vise-manage.sh install \
  --target /opt/vise-runner \
  --bundle build-linux/dist/VISE-Linux-Runner-Bundle-0.1.0-linux-x64.tar.gz \
  --platform linux

# Run full installation & vise.log health checks
./scripts/vise-manage.sh doctor --target /opt/vise-runner --platform linux

# List, enable, or disable native plugins (.so) and Luau scripts (.luau)
./scripts/vise-manage.sh plugins list --target /opt/vise-runner
./scripts/vise-manage.sh scripts list --target /opt/vise-runner
./scripts/vise-manage.sh scripts disable vise_trainer --target /opt/vise-runner
./scripts/vise-manage.sh scripts enable protagonist_switcher --target /opt/vise-runner

# Scaffold a new Luau, C++20, or C11 mod
./scripts/vise-manage.sh new-mod MyMod --template luau --out ./MyMod
```

Add `--dry-run` on `install` to preview file changes, or `--json` on any command for machine-readable output.

### Launching With `LD_PRELOAD`

Run the compatibility runner with `LD_PRELOAD` pointing to `libvise_core.so`:

```bash
LD_PRELOAD=./libvise_core.so ./xmem --game /path/to/game_scarlett_master.exe
```

If `libvise_core.so` is located outside the current directory or you keep `profiles/` and `plugins/` in a separate directory, pass an absolute path and `VISE_ROOT_DIR`:

```bash
VISE_ROOT_DIR=/opt/vise \
LD_PRELOAD=/opt/vise/libvise_core.so \
./xmem --game /path/to/game_scarlett_master.exe
```

On **SteamOS / Steam Deck**, set the runner's Launch Options in Steam Properties to pass `VISE_ROOT_DIR` and `LD_PRELOAD` directly to the runner command:

```text
VISE_ROOT_DIR=/home/deck/vise LD_PRELOAD=/home/deck/vise/libvise_core.so %command%
```

### Environment Variables

| Variable | Default | Purpose |
| --- | --- | --- |
| `VISE_ROOT_DIR` | Directory of `libvise_core.so` (via `dladdr`) | Root directory for `vise.ini`, `vise.log`, `profiles/`, `plugins/`, and `scripts/` |
| `VISE_LINUX_DISABLE` | unset (`0`) | Set to `1` to keep `libvise_core.so` dormant (useful when wrapping shell launchers that spawn helper processes before `xmem`) |
| `VISE_LINUX_SKIP_TLS_CHECK` | unset (`0`) | Set to `1` to bypass the `ARCH_GET_GS` / TEB `[gs:0x58][0]+0x1454` script-thread probe on experimental runners with custom TLS layouts |

---

## 5. Running Hot-Reloadable Luau Scripts (`scripts/*.luau`)

You can write and hot-reload `.luau` mods natively on Linux/SteamOS without compiling C++ plugins. The repository includes **18 verified example scripts** in `scripts/examples/` (plus reusable helpers in `scripts/lib/vise_helpers.luau`) built against VISE C ABI 1.1 and the binary-verified GTA VI `1.0.2.1` native catalog:

- **Developer & Protagonist tools:** `native_inspector.luau` (live entity/coordinate bookmarker, 64-bit model & protagonist telemetry, `"inspector:snapshot"` / `"inspector:dump"` events) and `protagonist_switcher.luau` (safe synchronous Path A `Jason <-> Lucia` swap via 5-arg `PLAYER::_CHANGE_PLAYER_TO_PED` with zero TLS crash risk).
- **Gameplay & world sandboxes:** `vise_trainer.luau`, `freecam.luau`, `world_director.luau`, `leonida_tour.luau`, `storm_director.luau`, `gravity_sandbox.luau`, `stunt_vehicle_plus.luau`, `vehicle_sandbox.luau`, `super_powers.luau`, `chaos_guns.luau`, `ped_companions.luau`, and `session_logger_hud.luau`.
- **Minimal & HUD references:** `custom_hud_example.luau`, `heartbeat.luau`, `state_machine.luau`, and `hello.lua`.

See [`scripts/examples/README.md`](../scripts/examples/README.md) for the full hotkey matrix and offline testing guide.

1. Copy `build-linux/plugins/luau/libvise-luau.so` into `<vise-root>/plugins/libvise-luau.so`.
2. Create `<vise-root>/scripts/` and copy one or more `.luau` files into it (for example `scripts/examples/native_inspector.luau`, `scripts/examples/protagonist_switcher.luau`, or `scripts/examples/vise_trainer.luau`).
3. Ensure `enable_luau_watch` is enabled in `<vise-root>/vise.ini` (it defaults to `true`, and `scripts_dir` defaults to `scripts`):

```ini
[vise]
enable_luau_watch = true
scripts_dir = scripts
```

When `libvise_core.so` matches the title image and loads `plugins/*.so`, it automatically probes loaded plugins with `dlsym(..., "vise_luau_watch_directory")` and binds `<vise-root>/<scripts_dir>` to `libvise-luau.so`. Confirm it in `vise.log`:

```text
[INFO] loaded plugin 'libvise-luau.so'
[INFO] luau directory watch active: '/opt/vise/scripts'
```

### Hot-Reload & Linux Notes

- **Live edits:** Save changes to any direct regular `.luau` file in `<vise-root>/scripts/` while `xmem` is running. `libvise-luau.so` polls the directory on the host tick and commits changes once two consecutive snapshots (250 ms apart) match.
- **Fault tolerance:** Syntax errors, init errors, and execution/memory budget violations reject the edit and keep the previous working VM running.
- **Linux input API:** `vise.input.is_key_down(vk)` safely returns `false` on Linux without linking X11 or Win32 libraries. Use `vise.on_tick`, `WAIT(ms)`, `vise.log`, `vise.joaat`, `vise.native.call`, and `vise.native.interface_call` identically to Windows.
- **Directory constraints:** `<vise-root>/scripts` must be a regular directory (not a symlink) containing direct regular `.luau` files (up to 8 scripts, 256 KiB each).

---

## 6. Writing Linux `.so` Plugins

Linux plugins use the exact same VISE ABI 1.1 header (`<vise.h>` / `<vise.hpp>`) as Windows `.asi` plugins:

```cpp
#include <vise.hpp>

static vise_handle_t g_tick{};

static void VISE_CALL on_tick(void*, double)
{
    // Call ABI 1.1 natives via host->invoke_native(...)
}

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info)
{
    if (!vise_host_compatible(host))
        return VISE_ERR_ABI_MISMATCH;

    info->size = sizeof(*info);
    info->abi_major = VISE_ABI_MAJOR;
    info->abi_minor = VISE_ABI_MINOR;
    info->name = vise::view("example-linux");
    info->version = vise::view("0.1.0");
    info->author = vise::view("VISE");

    return host->register_tick(host->ctx, &on_tick, nullptr, &g_tick);
}
```

Compile as a standard position-independent shared object:

```bash
g++ -std=c++20 -O2 -shared -fPIC -I sdk/include my_plugin.cpp -o plugins/my_plugin.so
```

---

## 7. Troubleshooting

- **`vise.log` stays in `WAITING_FOR_IMAGE`:**
  Check that `profiles/1.0.2.1.json` is present under `<root>/profiles/` and that the runner has mapped `game_scarlett_master.exe` with executable (`r-xp` or `rwxp`) permissions on its code section. `proc_maps_parser` intentionally ignores non-executable `rw-p` staging/heap buffers.
- **Script-thread hook logs `script-thread inline hook skipped`:**
  Verify the runner does not enforce strict SELinux/W^X denial on `mprotect(PROT_READ|PROT_WRITE|PROT_EXEC)` or patch the `0x03DE2550` prologue before VISE attaches. VISE automatically falls back to its worker tick loop when the hook is skipped.
- **Native calls return `unavailable` (`VISE_ERR_UNAVAILABLE`):**
  Native calls must execute on the title's script thread (inside your tick callback when the `0x03DE2550` detour is active). If your runner emulates Xbox TLS without setting `%gs` via `arch_prctl(ARCH_SET_GS)`, test with `VISE_LINUX_SKIP_TLS_CHECK=1`.
- **Plugin crashes or quarantines in `vise.log`:**
  Look for `plugin init faulted:` / `plugin tick faulted:` lines containing the `dladdr`-resolved `module+0xRVA` and faulting `ip=0x...` address (mapped from `SIGSEGV`/`SIGBUS`/`SIGILL`/`SIGFPE`). You can symbolize the RVA with `addr2line -e plugins/<name>.so 0x<RVA>` or run `./scripts/vise-manage.sh doctor --target <root> --platform linux` to inspect recent log errors.
- **Child processes spawned by wrapper scripts:**
  If you invoke `xmem` through a shell script, apply `LD_PRELOAD` directly on the `exec ./xmem` command rather than exporting it globally so intermediate utilities (`bash`, `python`, etc.) do not load `libvise_core.so`.
