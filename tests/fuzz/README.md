# VISE Adversarial Parser & API Fuzz / Property-Testing Suite

Zero-dependency C++20 adversarial fuzzing and invariant-checking suites covering VISE's untrusted-input parsers, guarded memory readers, Luau marshaling, overlay font/image asset validation, and plugin configs (offline single-player only).

## `vise_parser_fuzz_tests` (11 targets, 12,100 default mutations)

1. `core/src/core_config.cpp` — `vise::core::parse_core_config`
2. `core/src/pattern_scanner.cpp` — `parse_pattern`, `scan_pattern`, `scan_all_patterns`, `resolve_rip_relative`
3. `core/src/code_locator.cpp` — `check_locator`, `locate_code`, `executable_code_ranges`
4. `core/src/profile.cpp` — `parse_profile_json`, `is_json_schema_document`, `inspect_pe_header`
5. `core/src/native_registry.cpp` — `parse_native_map_json`
6. `plugins/vise-vfs/src/vfs_config.hpp` — `vise_vfs::parse_config_text`
7. `plugins/vise-vfs/src/vfs_index.hpp` — `normalize_vfs_path` (including idempotence), `relative_disk_path_to_vfs_key`
8. `plugins/vise-menu/src/menu_settings.hpp` — `MenuSettingsStore::parse_json`, `is_safe_settings_path`
9. `plugins/vise-menu/src/vehicle_favorites.hpp` — `VehicleFavoritesStore::parse_json` / `serialize_json`
10. `plugins/vise-menu/src/saved_locations.hpp` — `SavedLocationStore::parse_json` / `serialize_json`
11. `plugins/vise-mnk/src/mnk_config.hpp` — `parse_config_text` / `serialize_mnk_config` round-trip

## `vise_luau_font_fuzz_tests` (8 targets, 12,800 default mutations)

1. `plugins/luau/src/guarded_read.cpp` — `vise::luau::read_c_string` (unmapped, low/high VA, `PROT_NONE` guard-page boundary)
2. `plugins/luau/src/guarded_read.cpp` — `vise::luau::read_bytes` (arbitrary addresses/sizes, overflow & `PROT_NONE` guard pages)
3. `plugins/luau/src/native_marshal.hpp` — `vise::luau::parse_signature` (slot bounds, `str`/`buf` invariants)
4. `plugins/luau/src/native_marshal.hpp` — `parse_u64_string`, `parse_i64_string`, `parse_hex_u64`, `format_hex_u64` round-trip
5. `core/include/vise/overlay_asset_validation.hpp` — `inspect_sfnt_font_header`, `normalize_font_size_px`, `validate_font_file_size`
6. `core/include/vise/overlay_asset_validation.hpp` — `validate_image_copy_footprint`, `has_allowed_extension`
7. `core/include/vise/overlay_asset_validation.hpp` — `resolve_contained_asset_path` (traversal, NUL, drive/UNC, symlink escape)
8. `plugins/vise-mnk/src/mnk_config.hpp` — `detect_native_mnk_runner_reason`, `should_auto_standby_for_native_runner`, explicit `enabled` flag

## Running in CTest (Deterministic Smoke Mode)

```bash
cmake -S . -B build -G Ninja \
  -DVISE_BUILD_HOSTS=ON \
  -DCMAKE_COMPILE_WARNING_AS_ERROR=ON \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer -O1 -g" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined"

cmake --build build --target vise_parser_fuzz_tests vise_luau_font_fuzz_tests
ctest --test-dir build -R "fuzz_smoke" --output-on-failure
```

You can override the seed or iteration count directly:

```bash
./build/tests/fuzz/vise_parser_fuzz_tests --seed 0x12345678 --iterations 100000
./build/tests/fuzz/vise_luau_font_fuzz_tests --seed 0x12345678 --iterations 100000
```

## Running with libFuzzer (Clang)

```bash
cmake -S . -B build-fuzz -G Ninja \
  -DCMAKE_C_COMPILER=clang \
  -DCMAKE_CXX_COMPILER=clang++ \
  -DVISE_BUILD_HOSTS=ON \
  -DVISE_LIBFUZZER=ON \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer -O1 -g"

cmake --build build-fuzz --target vise_parser_fuzz_tests vise_luau_font_fuzz_tests
./build-fuzz/tests/fuzz/vise_luau_font_fuzz_tests -max_total_time=60
```
