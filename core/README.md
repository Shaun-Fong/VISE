# Offline core

Build with `VISE_BUILD_CORE=ON` and link `vise::offline_core` to use the static
C++ library. `VISE_BUILD_HOSTS=ON` also enables it. The library supplies the
existing VISE 1.0 C ABI through a separate host table for each plugin session.

Give each loaded, trusted plugin a `Core::Plugin` that outlives its callbacks.
The caller supplies the entry function and owns the module. The core and its
sessions belong to a single host thread. Drive lifecycle and dispatch from
that thread, wait for dispatch to return, and stop a session before unloading
its module. Keep the core and any log context alive through session
destruction. Entry points, callbacks and log sinks must return normally.

The core has 16 shared tick slots. Each session can register a given callback
and user pointer pair once. Exhaustion returns `VISE_ERR_OUT_OF_MEMORY`.
Unregister accepts only a current handle from the calling session. A freed
slot advances its generation on reuse. Rejected registrations clear a
supplied output handle.

Each dispatch forwards the caller's delta in registration order. A callback
removed during dispatch is skipped if it has yet to run. A callback added
during dispatch starts on the next tick. Dispatch during initialization, shutdown, or
from another dispatch returns `VISE_ERR_UNAVAILABLE`.

Failed init and incompatible plugin metadata roll back that session's
registrations. `Core::Plugin::start_diagnostic()` records the reason, reported
ABI values, and any captured `vise::core::FaultReport` from the most recent
`start()` attempt without retaining borrowed plugin pointers. Stop clears the
session's callbacks and borrowed metadata views. The optional shutdown export
runs before callback cleanup. When a callback requests its own session stop
through the host, the core finishes shutdown after that callback returns and
skips that session's remaining callbacks. Keep the session and loaded module
alive until dispatch returns. A stopped session can start again.

All four plugin entry boundaries (`start()`, tick `dispatch()`, UI
`dispatch_ui()`, and `shutdown`) execute through `vise::core::invoke_guarded`.
On Windows, an unhandled OS exception in a plugin is contained without taking
down the host or peer plugins: `Core::Plugin::last_fault()` and
`Core::Plugin::faulted()` record the `FaultReport`, `start()` reports
`Core::StartFailure::plugin_faulted` and rolls back callbacks, and a faulting
tick or UI callback quarantines the faulting session (clearing its callbacks
without invoking shutdown) while peer plugins continue running.

The offline host always provides `script_tick` and leaves UI registration
disabled by default. Constructing `Core` with `enable_overlay = true` enables
the opt-in `overlay` capability with 16 shared UI slots (copying tab names up
to 64 bytes), supporting `register_ui`, `unregister_ui`, and
`Core::dispatch_ui()` with the same ordering, cleanup, and deferred-stop rules
as tick dispatch.

## Core internals (`vise::core`)

`vise::offline_core` also provides standalone, dependency-free C++20 utilities:

- **Pattern scanner** (`<vise/pattern_scanner.hpp>`): parses bounded byte
  signatures up to 256 bytes (hex bytes with `?` / `??` wildcards), scans
  read-only byte spans (`scan_pattern`, `scan_all_patterns` with overlap
  support), and resolves signed 32-bit x64 RIP-relative displacements
  (`resolve_rip_relative`) with bounds and overflow checks.
- **Profile parser and PE identity matcher** (`<vise/profile.hpp>`): parses
  and validates `vise.profile.v1` JSON documents (`parse_profile_json`,
  `load_profile_file`) using a bounded built-in JSON parser, extracts machine,
  `TimeDateStamp`, and `SizeOfImage` from PE32/PE32+ image headers
  (`inspect_pe_header`), and compares binary identity against a profile
  (`match_profile`) while keeping identity verification separate from runtime
  integration status.
- **Process image scanner** (`<vise/process_scanner.hpp>`): locates mapped
  PE32/PE32+ images in the current process (`find_mapped_pe_for_profile`) by
  walking committed readable virtual memory regions on Windows with isolated
  SEH header reads and matching `SizeOfImage` and `TimeDateStamp` against a
  parsed profile (returns `std::nullopt` on non-Windows).
- **Runtime configuration parser** (`<vise/core_config.hpp>`): parses optional
  `vise.ini` files (`parse_core_config`, `load_core_config_file`) with bounded
  ranges for `tick_hz` (`[1, 240]`) and `poll_interval_ms` (`[5, 1000]`),
  `log_level`, `enable_luau_watch`, `enable_overlay`, the debug-only
  `stop_game_watchdog` (see `<vise/game_watchdog.hpp>`), and safe relative
  subdirectory names
  (`profiles_dir`, `plugins_dir`, `scripts_dir`) rejecting path traversal and
  absolute paths.
- **Native & interface dispatch registry** (`<vise/native_registry.hpp>`):
  provides case-insensitive ASCII `joaat` hashing, allocation-free
  `NativeCallContext` (16 args, 4 returns, exact IEEE-754 `f32` bit-casting),
  `NativeRegistry` supporting both 64-bit hash natives and typed
  `InterfaceMethodKey` virtual slots, and a zero-dependency
  `parse_native_map_json` loader (`vise.native_map.v1`). See
  [`docs/natives-abi-1.1.md`](../docs/natives-abi-1.1.md).
- **Cooperative fiber scheduler** (`<vise/fiber_scheduler.hpp>`):
  `KERNEL32.dll`-only Win32 fiber scheduler (`FiberScheduler`, up to 16
  generation-handled fibers, host-time `yield_ms(ms)` up to 60,000 ms,
  deterministic registration-order execution, safe self-cancel, and pre-existing
  host fiber preservation; returns `VISE_ERR_NOT_SUPPORTED` on non-Windows).
- **SEH fault guard** (`<vise/fault_guard.hpp>`): `KERNEL32.dll`-only
  structured exception boundary (`invoke_guarded`, `FaultReport`,
  `fault_code_name`, `format_fault_report`) isolating unhandled OS faults while
  passing debugger exceptions (`EXCEPTION_BREAKPOINT`, `EXCEPTION_SINGLE_STEP`)
  through and resolving faulting module base, RVA, and UTF-8 basename (direct
  call with `faulted = false` on non-Windows).

## Windows DirectX 12 overlay host (`vise::dx12_overlay`)

On Windows, `core/CMakeLists.txt` builds a separate static library
`vise_dx12_overlay` (`vise::dx12_overlay`, linking `vise::offline_core`,
`d3d12`, `dxgi`, and `user32`) so packaged CLI binaries (`vise-offline-demo.exe`,
`vise-sdk-host.exe`, `vise-luau.asi`) remain `KERNEL32.dll`-only:

- **Overlay host** (`<vise/dx12_overlay_host.hpp>`): `vise::core::Dx12OverlayHost`
  attaches to any `(IDXGISwapChain3*, ID3D12CommandQueue*)`, manages RTVs,
  per-backbuffer command allocators, resource barriers (`PRESENT` <->
  `RENDER_TARGET`), GPU fence synchronization, live `ResizeBuffers` teardown and
  re-acquisition (`before_resize()` / `after_resize()`), and compositing frames
  (`render_frame(..., clear_target = false)`).
- **Vtable hook layer** (`<vise/vtable_hook.hpp>`): `vise::core::VtableHook`
  (atomic `VirtualProtect` + `InterlockedExchangePointer` single-slot patching)
  and `vise::core::Dx12SwapChainHook` hooking `IDXGISwapChain::Present` (slot 8)
  and `IDXGISwapChain::ResizeBuffers` (slot 13) with `SRWLOCK` +
  `CONDITION_VARIABLE` in-flight detour draining.
- **DX12 vtable discovery** (`<vise/dx12_hook_discovery.hpp>`):
  `vise::core::probe_dx12_vtables(bool prefer_warp = false)` probes runtime COM
  vtable entry points for `IDXGISwapChain::Present` (slot 8),
  `IDXGISwapChain::ResizeBuffers` (slot 13), and
  `ID3D12CommandQueue::ExecuteCommandLists` (slot 10) via a temporary hidden
  Win32 window and DX12/DXGI objects, releasing all temporary resources before
  returning.

## Windows core runtime DLL (`vise_core.dll`)

On Windows with `VISE_BUILD_ADAPTERS=ON` (or `VISE_BUILD_HOSTS=ON` and
`VISE_BUILD_PLUGINS=ON`), CMake builds `vise_core_dll` (`vise_core.dll`) with
the C runtime API declared in `<vise/core_runtime.h>`:

- `vise_core_bootstrap(const wchar_t* root_dir)`: idempotently opens
  `<root_dir>\vise.log`, parses optional `<root_dir>\vise.ini`, loads build
  profiles (`<root_dir>\<profiles_dir>\*.json`) and `vise.native_map.v1`
  native map catalogs (`natives*.json`, such as `profiles/natives.example.json`),
  and starts a background worker thread polling `find_mapped_pe_for_profile` at
  `poll_interval_ms` until a loaded profile matches a mapped PE image. It then
  loads `<root_dir>\<plugins_dir>\*.asi` via `vise::offline::PluginManager`,
  optionally binds `vise_luau_watch_directory` to `<root_dir>\<scripts_dir>`
  when `enable_luau_watch` is enabled and `vise-luau.asi` is loaded, and drives
  a steady-clock tick loop at `tick_hz` (clamping elapsed deltas to
  `[0.001, 0.25]` seconds).
- `vise_core_get_status(vise_core_status_info_t* out_status)`: lock-free
  snapshot of runtime state (`VISE_CORE_STOPPED`,
  `VISE_CORE_WAITING_FOR_IMAGE`, `VISE_CORE_ACTIVE`, `VISE_CORE_FAILED`),
  loaded/failed plugin counts, matched image base address, dispatched
  `tick_count`, and `luau_watch_active` flag (backwards-compatible with both
  legacy 24-byte V1 callers and full 40-byte callers).
- `vise_core_shutdown(void)`: wakes the tick loop immediately outside the OS
  loader lock, logs total dispatched ticks, unloads plugins on the worker
  thread, joins it cleanly, resets runtime counters, and closes `vise.log`.
  It removes the game hooks, but a core that matched a game image stays loaded
  until the process exits, because game threads may still be inside them.

`vise_core.dll` and `vise_dx12_overlay` are not installed into the offline Luau
CPack package.
