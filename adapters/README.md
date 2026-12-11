# adapters

Thin Windows shims that bring `vise_core.dll` into the target process.

## Primary verified proxy: `xinput1_4.dll`

PE import inspection of the target runner (`victory.exe`) confirmed that it imports `xinput1_4.dll` (`XInputGetState` and `XInputSetState`), and does not import `dinput8.dll` or `version.dll`.

`adapters/xinput1_4` builds `xinput1_4.dll` (CMake target `vise_adapter_xinput1_4`) with the exact 7 named exports and ordinals of System32 `xinput1_4.dll`:

- `XInputGetState` `@2`
- `XInputSetState` `@3`
- `XInputGetCapabilities` `@4`
- `XInputEnable` `@5`
- `XInputGetBatteryInformation` `@7`
- `XInputGetKeystroke` `@8`
- `XInputGetAudioDeviceIds` `@10`

Each export lazily initializes System32 `xinput1_4.dll` via `InitOnceExecuteOnce` using an explicit `GetSystemDirectoryW` path (avoiding recursive self-loading) and forwards directly to the real function.

## `DllMain` safety and `vise_core.dll` bootstrap

- On `DLL_PROCESS_ATTACH`, `DllMain` only stores the module handle, calls `DisableThreadLibraryCalls`, takes a reference to the proxy for the bootstrap thread (`GetModuleHandleExW`), and starts that thread with `CreateThread`. It never loads modules, touches CRT locks, or loads plugins inside `DllMain`.
- The bootstrap thread releases its reference with `FreeLibraryAndExitThread` once `vise_core_bootstrap` has returned. A host that calls `FreeLibrary` on the proxy during boot therefore does not unmap it: the boot finishes first, then the proxy unloads and leaves the running core loaded.
- The bootstrap thread resolves the adapter's directory via `GetModuleFileNameW`, loads `<adapter_dir>\vise_core.dll` with `LoadLibraryExW(..., LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32)`, and calls `vise_core_bootstrap(adapter_dir)`.
- On `DLL_PROCESS_DETACH`:
  - When `lpvReserved != nullptr` (process termination), the proxy exits immediately without waiting on threads or calling `FreeLibrary` under the loader lock.
  - When `lpvReserved == nullptr` (explicit `FreeLibrary`, such as in tests), callers should invoke `vise_core_shutdown()` before unloading `xinput1_4.dll` so `vise_core`'s worker thread unloads plugins and joins outside the loader lock. Once `vise_core` reports `VISE_CORE_STOPPED`, the proxy frees `vise_core.dll` and System32 `xinput1_4.dll`.
- Once the core has matched a game image it pins itself, so `vise_core.dll` stays mapped until the process exits even after `vise_core_shutdown()` and `FreeLibrary`: game threads can still be returning through its hooks. `vise_core_bootstrap()` can start it again.
