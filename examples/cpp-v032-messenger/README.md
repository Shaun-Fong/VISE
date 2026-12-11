# VISE `v0.3.2` C++20 Phone Messenger & Native Hint Example (`cpp_v032_messenger`)

An offline-testable **C++20** reference plugin demonstrating VISE `v0.3.2`'s built-in synthetic natives over the pure C11 public ABI (`<vise.h>` / `<vise.hpp>`):

- **`VISE::_ADD_TEXT_MESSAGE`** (`0x5649534554584D31`): Deliver a phone text message to its thread or start a brand-new conversation in the Messages app.
- **`VISE::_SET_TEXT_LABEL`** (`0x5649534554584C31`) & **`VISE::_CLEAR_TEXT_LABEL`** (`0x5649534554584C30`): Override localized message text before delivery, roll back automatically if delivery is refused, and restore all tracked labels on clear/shutdown.
- **`VISE::_SHOW_HINT`** (`0x56495345484E5431`) & **`HUD::_CLEAR_MESSAGE_REQUEST`**: Display and cleanly dismiss native GTA VI type-7 HUD hint boxes with UTF-8 boundary-safe 255-byte sanitization and `[0..60] s` duration clamping.
- **Offline Mock-Host CTest Suite**: Exercises both `MessengerClient` and the full `vise_plugin_init` / `on_tick` / `vise_plugin_shutdown` ABI 1.1 lifecycle in-process without a game binary.

## Hotkeys (Live Runtime)

| Key | Action |
| :--- | :--- |
| `F6` | Set custom label text + deliver phone text message (`VISE::_ADD_TEXT_MESSAGE`) and post a confirmation hint |
| `F7` | Display a native GTA VI type-7 HUD hint box (`VISE::_SHOW_HINT`) |
| `F8` | Dismiss the active HUD hint and restore all custom text labels |

## Build & Test

```bash
cmake -S examples/cpp-v032-messenger -B build/cpp-v032-messenger \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_COMPILE_WARNING_AS_ERROR=ON
cmake --build build/cpp-v032-messenger -j
ctest --test-dir build/cpp-v032-messenger --output-on-failure
```
