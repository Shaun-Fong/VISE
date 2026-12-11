# Runner Integration Guide

This document describes how VISE integrates with a compatible Windows x64 runner process (such as `victory.exe`), how to stage and cleanly remove VISE test files using [`scripts/stage-victory-test.ps1`](../scripts/stage-victory-test.ps1), and the remaining milestones for full live-process hooks.

VISE is MIT-licensed and does not bundle, patch, or modify any runner binaries or title files. All runner observations below are architectural interface facts (PE imports, module mapping, DXGI/D3D12 host lifecycle, and launcher environment).

---

## 1. Runner Binary Location and Drop-In Layout

In a standard runner build tree, `victory.exe` lives under `target/<profile>/`:

- `target/diag/victory.exe` (diagnostics build; default for `scripts/play.ps1`, typically with light DRED enabled)
- `target/release/victory.exe` (optimized release build)

Windows resolves non-`KnownDLL` imports from the **application directory** (the directory containing `victory.exe`) before searching the current working directory or `System32`. VISE therefore stages its drop-in proxy and runtime side-by-side with `victory.exe`:

```text
<StageDir>/                     # e.g. <runner>/target/diag/ or an isolated temp directory
├── victory.exe                 # Runner executable (untouched by VISE)
├── xinput1_4.dll               # VISE proxy adapter -> loads vise_core.dll, forwards to System32
├── vise_core.dll               # VISE runtime core (config, VirtualQuery PE match, plugin host, tick loop)
├── vise.ini                    # Optional runtime config (tick_hz, log_level, enable_luau_watch)
├── vise.log                    # Created at runtime by vise_core.dll
├── .vise-stage-manifest.json   # Written by stage-victory-test.ps1 for reversible -Clean
├── profiles/
│   ├── 1.0.2.1.json            # Title PE identity profile (SizeOfImage + COFF TimeDateStamp)
│   └── natives.example.json    # Optional vise.native_map.v1 native map catalog example (natives*.json)
├── plugins/
│   ├── hello.asi               # Sample native C++ plugin
│   └── vise-luau.asi           # Optional first-party Luau runtime (-IncludeLuau)
└── scripts/
    └── reminder.luau           # Optional starter Luau script (-IncludeLuau)
```

---

## 2. Verified PE Import Analysis (`victory.exe`)

Direct inspection of the PE import directory on `target/diag/victory.exe` confirms:

| DLL | Imported by `victory.exe`? | Imported Symbols / Notes |
| --- | --- | --- |
| `xinput1_4.dll` | **Yes** | `XInputGetState`, `XInputSetState` |
| `dinput8.dll` | **No** | Not imported |
| `version.dll` | **No** | Not imported |
| `dxgi.dll` | **Yes** | `CreateDXGIFactory2` |
| `d3d12.dll` | **Yes** | `D3D12CreateDevice`, `D3D12GetDebugInterface`, `D3D12SerializeVersionedRootSignature` |

Because `xinput1_4.dll` is imported directly by `victory.exe` and is not a Windows `KnownDLL`, dropping VISE's `xinput1_4.dll` (`adapters/xinput1_4/`) next to `victory.exe` reliably loads VISE at process startup.

The proxy lazily loads `%SystemRoot%\System32\xinput1_4.dll` via `InitOnceExecuteOnce` and transparently forwards all seven standard exports (`XInputGetState`, `XInputSetState`, `XInputGetCapabilities`, `XInputEnable`, `XInputGetBatteryInformation`, `XInputGetKeystroke`, `XInputGetAudioDeviceIds`).

---

## 3. Mapped-Image Boot Lifecycle

```text
victory.exe starts
  └─ Windows loader loads <StageDir>\xinput1_4.dll
       └─ DllMain(DLL_PROCESS_ATTACH): DisableThreadLibraryCalls + spawn bootstrap thread
            └─ Bootstrap thread resolves <StageDir> via GetModuleFileNameW
                 └─ LoadLibraryExW(<StageDir>\vise_core.dll) -> vise_core_bootstrap(<StageDir>)
                      ├─ Open <StageDir>\vise.log
                      ├─ Parse optional <StageDir>\vise.ini (defaults if absent)
                      ├─ Load <StageDir>\profiles\*.json (build profiles such as 1.0.2.1.json and natives*.json catalogs)
                      ├─ Poll address space with VirtualQuery until target PE32+ matches
                      ├─ Load <StageDir>\plugins\*.asi in deterministic lexicographical order
                      ├─ If enable_luau_watch & vise-luau.asi loaded: watch <StageDir>\scripts\
                      └─ Run steady-clock tick loop at tick_hz until vise_core_shutdown()
```

### Why `VirtualQuery` + `profiles/1.0.2.1.json` Is Used

`xinput1_4.dll` loads at runner startup, before the runner maps `game_scarlett_master.exe` into memory. Furthermore, the mapped title image does not appear under the module filename `game_scarlett_master.exe`:

1. **Prepared module mapping (`MEM_IMAGE`)**: `victory.exe` prepares a cached copy of the title PE (setting `IMAGE_FILE_DLL`, zeroing the entry point and checksum, neutralizing the import directory for HLE binding, and deferring TLS callbacks) under a content-hashed `.dll` filename and loads it via `LoadLibraryExW`. The PE header's `SizeOfImage` (`184995840`) and COFF `TimeDateStamp` (`0x6AF783D4`) remain intact.
2. **Manual mapping (`MEM_PRIVATE`)**: Alternative runners and VISE's own synthetic boot tests (`vise_adapter_boot_tests`) map PE32+ images directly into `VirtualAlloc` allocations that never appear in the PEB loaded-module list.

Because `GetModuleHandleW(L"game_scarlett_master.exe")` fails under both approaches, `vise_core.dll` (`core/src/process_scanner.cpp`) walks all `MEM_COMMIT`, readable, non-guard virtual memory regions via `VirtualQuery` (matching both `MEM_IMAGE` and `MEM_PRIVATE` mappings), copies up to the first 4096 header bytes inside an isolated SEH helper (`try_copy_pe_header_bytes`) so concurrent unmaps cannot fault, and verifies `(SizeOfImage, TimeDateStamp)` against `profiles/1.0.2.1.json`.

---

## 4. Runner Environment, Working Directory, and Exception Handlers

Architectural review of the runner launcher and exception handling confirms no conflicts with VISE's proxy design:

- **Working directory independence**: Runner launch scripts (such as `scripts/play.ps1`) set the process working directory to the runner repository root so `victory.toml` is found there, while executing `target/<profile>/victory.exe`. VISE is unaffected because `xinput1_4.dll` resolves its own module directory with `GetModuleFileNameW` and passes that path as `root_dir` to `vise_core_bootstrap`. `vise.ini`, `profiles/`, `plugins/`, `scripts/`, and `vise.log` all resolve relative to `<StageDir>`.
- **Environment variables**: Launch wrappers clear and set `VICTORY_*` tuning variables (keeping path variables such as `VICTORY_CONFIG`, `VICTORY_GAME_DIR`, `VICTORY_CACHE_DIR`, `VICTORY_DATA_DIR`, and `VICTORY_FIDELITYFX_DIR`). VISE does not consume `VICTORY_*` variables; runtime behavior is configured through `<StageDir>\vise.ini`.
- **Exception and crash handlers**: The runner registers a Vectored Exception Handler (used both for crash diagnostics and for emulating AMD Zen 2-only instructions on non-AMD CPUs) and an unhandled-exception filter. Because VISE's `VirtualQuery` scanner filters to committed, readable, non-guard pages before inspecting `MZ` headers, routine polling raises no exceptions and does not trigger the runner's crash reporter. Inside `vise::offline::Core`, plugin `init`, `tick`, `ui`, and `shutdown` boundaries are also wrapped with SEH fault containment (`vise::core::invoke_guarded`) so a faulting `.asi` plugin is logged and quarantined without crashing peer plugins or the host.
- **Process termination safety**: In `xinput1_4.dll`'s `DllMain(DLL_PROCESS_DETACH)`, if `lpv_reserved != nullptr` (process termination), the adapter returns immediately without joining threads or calling `FreeLibrary`, preventing loader-lock deadlocks during runner exit.

---

## 5. Host D3D12 Swap Chain Architecture (Overlay Design Notes)

Observation of the runner's host GPU layer establishes how presentation works in the host process:

- The runner maintains a single host `ID3D12Device` and direct `ID3D12CommandQueue` while exposing stubbed console DXGI interfaces to the title.
- The presentation swap chain is created lazily on the host side via `CreateDXGIFactory2` -> `IDXGIFactory2::CreateSwapChainForHwnd` (bound to that host direct command queue and presentation `HWND`) -> `IDXGISwapChain3`, configured with `BufferCount = 2`, `DXGI_USAGE_RENDER_TARGET_OUTPUT`, and `DXGI_SWAP_EFFECT_FLIP_DISCARD`.
- Presentation calls `IDXGISwapChain3::Present`, and size changes call `IDXGISwapChain::ResizeBuffers`.
- Diagnostic builds may enable light DRED (`VICTORY_D3D12_DRED=light`) or the D3D12 debug layer (`VICTORY_D3D12_DEBUG`), so any live overlay pass must leave every back buffer cleanly transitioned back to `D3D12_RESOURCE_STATE_PRESENT` and release all back-buffer references before `ResizeBuffers`.

These properties align directly with `vise::core::Dx12OverlayHost`:

- Attaching takes `(IDXGISwapChain3*, ID3D12CommandQueue*)` — the exact objects paired in `CreateSwapChainForHwnd`.
- Resizing follows `before_resize()` -> original `ResizeBuffers` -> `after_resize()`.
- Live compositing renders with `clear_target = false` onto the current back buffer before delegating to the original `Present`.

---

## 6. Staging, Verification, and Reversible Cleanup

Use [`scripts/stage-victory-test.ps1`](../scripts/stage-victory-test.ps1) to stage VISE into either an isolated temporary directory or a runner build output directory (for example `target/diag` or `target/release`).

### Prerequisites

Build VISE for Windows x64 first (for example `build/luau-x64` in `Release` or `Debug` configuration) so the adapter, core DLL, and plugins exist under the chosen `-BuildDir`.

### 6.1 Preview With `-DryRun`

```powershell
.\scripts\stage-victory-test.ps1 `
    -StageDir "C:\path\to\runner\target\diag" `
    -BuildDir "build/luau-x64" `
    -Config Release `
    -IncludeLuau `
    -DryRun
```

### 6.2 Stage Core + Sample Plugin (With Optional Luau Runtime)

```powershell
# Core + profiles/1.0.2.1.json + plugins/hello.asi + vise.ini
.\scripts\stage-victory-test.ps1 `
    -StageDir "C:\path\to\runner\target\diag" `
    -BuildDir "build/luau-x64" `
    -Config Release

# Same, plus plugins/vise-luau.asi and scripts/reminder.luau
.\scripts\stage-victory-test.ps1 `
    -StageDir "C:\path\to\runner\target\diag" `
    -BuildDir "build/luau-x64" `
    -Config Release `
    -IncludeLuau
```

Safety guarantees enforced by `stage-victory-test.ps1`:

- **Pre-flight artifact check**: Verifies every required source binary and data file exists before writing anything to `-StageDir`.
- **`xinput1_4.dll` overwrite guard**: If `<StageDir>\xinput1_4.dll` already exists on disk, staging refuses to overwrite it unless `.vise-stage-manifest.json` is present and its recorded SHA-256 matches the on-disk file.
- **Manifest tracking**: Writes `.vise-stage-manifest.json` (UTF-8 without BOM) recording every staged relative path, its SHA-256 hash, and the VISE subdirectories created.
- **Default `vise.ini`**: Writes UTF-8 (no BOM) defaults:

```ini
[vise]
tick_hz = 60
log_level = info
enable_luau_watch = true
```

### 6.3 Expected `vise.log` Verification

After launching the runner (or a compatible test host that maps a PE matching `profiles/1.0.2.1.json`), inspect `<StageDir>\vise.log`. A healthy boot + tick session logs:

```text
[INFO] vise_core bootstrap started; root=<StageDir>
[INFO] loaded profile build='1.0.2.1' executable='game_scarlett_master.exe' image_size=184995840 coff_timestamp=0x6AF783D4 from '1.0.2.1.json'
[INFO] matched target image: build='1.0.2.1' executable='game_scarlett_master.exe' base=0x... image_size=184995840 coff_timestamp=0x6AF783D4
[INFO] hello-asi loaded
[INFO] loaded plugin 'hello-asi'
[INFO] plugin directory load complete: loaded=1, failed=0, plain=0
[INFO] hello-asi tick
```

When staged with `-IncludeLuau`, `vise.log` additionally shows `vise-luau` loading, watching `<StageDir>\scripts`, loading `reminder.luau`, and emitting reminder ticks:

```text
[INFO] loaded plugin 'vise-luau'
[INFO] Reminder ready: Desk check every 1000 ms of host time
[INFO] Desk check: reminder 1
```

On a clean host shutdown, `vise.log` ends with:

```text
[INFO] unloading plugins
[INFO] vise_core worker stopped
[INFO] vise_core shutdown complete
```

### 6.4 Reversible Cleanup With `-Clean`

```powershell
# Preview cleanup
.\scripts\stage-victory-test.ps1 `
    -StageDir "C:\path\to\runner\target\diag" `
    -Clean `
    -DryRun

# Remove ONLY VISE-staged files listed in .vise-stage-manifest.json and empty VISE folders
.\scripts\stage-victory-test.ps1 `
    -StageDir "C:\path\to\runner\target\diag" `
    -Clean
```

`-Clean` verifies SHA-256 hashes against `.vise-stage-manifest.json` before removing files, refuses to touch any runner or game files, removes `profiles/`, `plugins/`, and `scripts/` only when empty, and removes `.vise-stage-manifest.json` once clean. Runtime-generated `vise.log` is intentionally left intact for post-run inspection and can be deleted manually when no longer needed.

### 6.5 Packaging a Standalone Runner Bundle ZIP

To produce a self-contained drop-in runner bundle archive (separate from the 19-file offline Luau SDK CPack ZIP), run [`scripts/package-runner-bundle.ps1`](../scripts/package-runner-bundle.ps1):

```powershell
.\scripts\package-runner-bundle.ps1 `
    -BuildDir "build/luau-x64" `
    -Config Release `
    -OutDir "build/luau-x64/dist" `
    -IncludeLuau
```

This creates `build/luau-x64/dist/VISE-Runner-Bundle-0.1.0-windows-x64.zip` containing `xinput1_4.dll`, `vise_core.dll`, `profiles/1.0.2.1.json`, `profiles/natives.example.json`, `plugins/hello.asi`, optional `plugins/vise-luau.asi` + `scripts/reminder.luau`, default `vise.ini`, `README.md`, `licenses/`, and `SHA256SUMS.txt` after verifying x64 PE32+ headers on every packaged binary.

---

## 7. Roadmap for Final Live-Process Milestones

With drop-in adapter boot, `VirtualQuery` mapped-PE matching, `vise.ini` configuration, steady-clock ticking, Luau directory auto-watch, the offline native registry, and the `Dx12OverlayHost` library in place, three focused live-process milestones remain:

1. **Live Script-Thread Tick Hook vs. Host Tick Driver**
   - Today `vise_core.dll` drives plugin `register_tick` callbacks from its own steady-clock worker thread (`tick_hz` in `vise.ini`). This is safe for standalone and Luau scripts that do not touch title-owned thread-local state.
   - Next step: resolve the title's main script/frame tick entry point via profile-driven byte patterns (`core/include/vise/pattern_scanner.hpp` + `profiles/*.json`) and dispatch engine-touching tick callbacks on the title's script thread with real frame `dt_seconds`, retaining the host tick driver as a fallback when no tick hook is active.
2. **`ABI 1.1` Native and Interface Invocation**
   - Expose `vise::core::NativeRegistry` (`joaat` hash lookup, typed `InterfaceMethodKey` virtual-slot dispatch, and profile-loaded JSON native-map catalogs) over an append-only `ABI 1.1` capability (`query_capability("natives")`, `invoke_native`, `invoke_interface`) and bind it into `vise-luau.asi`. See [`docs/natives-abi-1.1.md`](natives-abi-1.1.md) for the specification.
3. **Live DX12 `Present` / `ResizeBuffers` Hook Connecting `Dx12OverlayHost`**
   - Hook host DXGI/D3D12 presentation (`CreateSwapChainForHwnd`, `IDXGISwapChain3::Present`, and `IDXGISwapChain::ResizeBuffers`) inside `vise_core.dll` (kept isolated from the `KERNEL32.dll`-only offline/packaged binaries) to attach `Dx12OverlayHost` to the runner's live swap chain and direct command queue, enable `query_capability("overlay")`, composite registered `register_ui` callbacks with `clear_target = false`, and route Win32 window input cleanly.
