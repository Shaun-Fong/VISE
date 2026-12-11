#!/usr/bin/env bash
set -euo pipefail

usage() {
    cat <<'USAGE'
Usage:
  ./scripts/create-vise-mod.sh --name <ModName> --lang <cpp|c|luau> --out <OutDir> [--author "<Author>"] [--vise-root "<Path>"] [--force]

Options:
  --name <name>         Mod display name (1-64 chars, starts with ASCII letter, [A-Za-z0-9 _-])
  --lang <cpp|c|luau>   Template language (cpp, c, or luau)
  --out <dir>           Output directory for the generated mod project
  --author <author>     Author name embedded in plugin metadata (default: "VISE Modder")
  --vise-root <path>    Path to VISE repository or SDK root (auto-detected if omitted)
  --force               Allow writing into an existing non-empty output directory
  -h, --help            Show this help message
USAGE
}

die() {
    printf 'Error: %s\n' "$1" >&2
    exit 1
}

trim() {
    local s="$1"
    s="${s#"${s%%[![:space:]]*}"}"
    s="${s%"${s##*[![:space:]]}"}"
    printf '%s' "$s"
}

escape_quoted() {
    local s="$1"
    s="${s//\\/\\\\}"
    s="${s//\"/\\\"}"
    printf '%s' "$s"
}

to_cmake_path() {
    local s="$1"
    s="${s//\\//}"
    s="${s//\"/\\\"}"
    s="${s//\$/\\\$}"
    printf '%s' "$s"
}

to_json_path() {
    local s="$1"
    s="${s//\\//}"
    s="${s//\"/\\\"}"
    printf '%s' "$s"
}

to_slug() {
    local raw="$1"
    printf '%s' "$raw" \
        | sed -E \
            -e 's/([a-z0-9])([A-Z])/\1_\2/g' \
            -e 's/([A-Z]+)([A-Z][a-z])/\1_\2/g' \
            -e 's/[[:space:]-]+/_/g' \
            -e 's/_+/_/g' \
            -e 's/^_+//; s/_+$//' \
        | tr '[:upper:]' '[:lower:]'
}

to_cmake_project() {
    local raw="$1"
    printf '%s' "$raw" \
        | sed -E \
            -e 's/[^A-Za-z0-9_]+/_/g' \
            -e 's/_+/_/g' \
            -e 's/^_+//; s/_+$//'
}

resolve_abs_dir() {
    local path="$1"
    if [ -d "$path" ]; then
        (cd -- "$path" && pwd -P)
    else
        local parent base abs_parent
        parent="$(dirname -- "$path")"
        base="$(basename -- "$path")"
        if [ -d "$parent" ]; then
            abs_parent="$(cd -- "$parent" && pwd -P)"
            printf '%s/%s' "${abs_parent%/}" "$base"
        else
            case "$path" in
                /*|[A-Za-z]:/*|[A-Za-z]:\\*)
                    printf '%s' "$path"
                    ;;
                *)
                    printf '%s/%s' "$(pwd -P)" "$path"
                    ;;
            esac
        fi
    fi
}

MOD_NAME=""
LANGUAGE=""
OUT_DIR=""
AUTHOR="VISE Modder"
VISE_ROOT=""
FORCE=0

while [ "$#" -gt 0 ]; do
    case "$1" in
        --name)
            [ "$#" -ge 2 ] || die "Missing value for --name"
            MOD_NAME="$2"
            shift 2
            ;;
        --name=*)
            MOD_NAME="${1#*=}"
            shift
            ;;
        --lang|--language)
            [ "$#" -ge 2 ] || die "Missing value for $1"
            LANGUAGE="$2"
            shift 2
            ;;
        --lang=*|--language=*)
            LANGUAGE="${1#*=}"
            shift
            ;;
        --out|--out-dir)
            [ "$#" -ge 2 ] || die "Missing value for $1"
            OUT_DIR="$2"
            shift 2
            ;;
        --out=*|--out-dir=*)
            OUT_DIR="${1#*=}"
            shift
            ;;
        --author)
            [ "$#" -ge 2 ] || die "Missing value for --author"
            AUTHOR="$2"
            shift 2
            ;;
        --author=*)
            AUTHOR="${1#*=}"
            shift
            ;;
        --vise-root)
            [ "$#" -ge 2 ] || die "Missing value for --vise-root"
            VISE_ROOT="$2"
            shift 2
            ;;
        --vise-root=*)
            VISE_ROOT="${1#*=}"
            shift
            ;;
        --force)
            FORCE=1
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            die "Unknown argument: $1 (use --help for usage)"
            ;;
    esac
done

[ -n "$MOD_NAME" ] || die "Missing required argument: --name"
[ -n "$LANGUAGE" ] || die "Missing required argument: --lang (cpp|c|luau)"
[ -n "$OUT_DIR" ] || die "Missing required argument: --out"

MOD_NAME="$(trim "$MOD_NAME")"
[ -n "$MOD_NAME" ] || die "Invalid --name: mod name must not be empty."

if [[ ! "$MOD_NAME" =~ ^[A-Za-z][A-Za-z0-9\ _-]{0,63}$ ]]; then
    die "Invalid --name '$MOD_NAME': start with an ASCII letter and use 1-64 letters, digits, spaces, '-' or '_'."
fi

SLUG="$(to_slug "$MOD_NAME")"
if [[ ! "$SLUG" =~ ^[a-z][a-z0-9_]{0,63}$ ]]; then
    die "Invalid --name '$MOD_NAME': derived slug '$SLUG' is not a valid plugin identifier."
fi

case "$SLUG" in
    con|prn|aux|nul|com[1-9]|lpt[1-9])
        die "Invalid --name '$MOD_NAME': '$SLUG' is a reserved filename on Windows."
        ;;
esac

PROJECT_NAME="$(to_cmake_project "$MOD_NAME")"
if [[ ! "$PROJECT_NAME" =~ ^[A-Za-z][A-Za-z0-9_]{0,63}$ ]]; then
    PROJECT_NAME="$SLUG"
fi

if [[ "$AUTHOR" == *$'\n'* ]] || printf '%s' "$AUTHOR" | LC_ALL=C grep -q '[[:cntrl:]]'; then
    die "Invalid --author: control characters are not allowed."
fi
AUTHOR="$(trim "$AUTHOR")"
if [ -z "$AUTHOR" ]; then
    AUTHOR="VISE Modder"
fi

LANG_LOWER="$(printf '%s' "$LANGUAGE" | tr '[:upper:]' '[:lower:]')"
case "$LANG_LOWER" in
    cpp|c|luau) ;;
    *) die "Invalid --lang '$LANGUAGE': expected one of cpp, c, luau." ;;
esac

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd -P)"
RESOLVED_VISE_ROOT=""
if [ -n "$VISE_ROOT" ]; then
    if [[ "$VISE_ROOT" == *$'\n'* ]] || printf '%s' "$VISE_ROOT" | LC_ALL=C grep -q '[[:cntrl:]]'; then
        die "Invalid --vise-root: control characters are not allowed."
    fi
    RESOLVED_VISE_ROOT="$(resolve_abs_dir "$VISE_ROOT")"
else
    CANDIDATE_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd -P)"
    if [ -f "${CANDIDATE_ROOT}/sdk/include/vise.h" ]; then
        RESOLVED_VISE_ROOT="$CANDIDATE_ROOT"
    fi
fi

if [ ! -d "$OUT_DIR" ] && { [ -e "$OUT_DIR" ] || [ -L "$OUT_DIR" ]; }; then
    die "Target path '$OUT_DIR' already exists and is not a directory."
fi

if [ -d "$OUT_DIR" ]; then
    if [ "$FORCE" -ne 1 ] && [ -n "$(ls -A -- "$OUT_DIR" 2>/dev/null)" ]; then
        die "Target directory '$OUT_DIR' is not empty. Re-run with --force to overwrite."
    fi
else
    mkdir -p -- "$OUT_DIR"
fi

TARGET_DIR="$(cd -- "$OUT_DIR" && pwd -P)"
MOD_NAME_ESC="$(escape_quoted "$MOD_NAME")"
AUTHOR_ESC="$(escape_quoted "$AUTHOR")"
AUTHOR_C_COMMENT="${AUTHOR//\*\//* /}"
VISE_ROOT_CMAKE=""
VISE_ROOT_JSON=""
if [ -n "$RESOLVED_VISE_ROOT" ]; then
    VISE_ROOT_CMAKE="$(to_cmake_path "$RESOLVED_VISE_ROOT")"
    VISE_ROOT_JSON="$(to_json_path "$RESOLVED_VISE_ROOT")"
fi

CREATED_FILES=()

if [ "$LANG_LOWER" = "cpp" ]; then
    mkdir -p "${TARGET_DIR}/src"

    cat <<EOF > "${TARGET_DIR}/CMakeLists.txt"
cmake_minimum_required(VERSION 3.24)
project(${PROJECT_NAME} LANGUAGES CXX)

set(VISE_ROOT "${VISE_ROOT_CMAKE}" CACHE PATH
    "Path to the VISE repository or extracted SDK root")
set(VISE_SDK_INCLUDE_DIR "" CACHE PATH
    "Optional direct path to VISE sdk/include containing vise.hpp, vise_natives.hpp, and vise_game.hpp")

# Prefer an installed VISE CMake package when CMAKE_PREFIX_PATH is provided;
# fall back to VISE_ROOT/sdk/include (or VISE_SDK_INCLUDE_DIR).
find_package(VISE 0.1 CONFIG QUIET)

if(NOT TARGET vise::sdk_cpp)
    if(VISE_SDK_INCLUDE_DIR STREQUAL "" AND NOT VISE_ROOT STREQUAL "")
        if(EXISTS "\${VISE_ROOT}/sdk/include/vise.hpp"
           AND EXISTS "\${VISE_ROOT}/sdk/include/vise_natives.hpp"
           AND EXISTS "\${VISE_ROOT}/sdk/include/vise_game.hpp")
            set(VISE_SDK_INCLUDE_DIR "\${VISE_ROOT}/sdk/include")
        elseif(EXISTS "\${VISE_ROOT}/include/vise.hpp"
               AND EXISTS "\${VISE_ROOT}/include/vise_natives.hpp"
               AND EXISTS "\${VISE_ROOT}/include/vise_game.hpp")
            set(VISE_SDK_INCLUDE_DIR "\${VISE_ROOT}/include")
        endif()
    endif()

    if(NOT EXISTS "\${VISE_SDK_INCLUDE_DIR}/vise.hpp"
       OR NOT EXISTS "\${VISE_SDK_INCLUDE_DIR}/vise_natives.hpp"
       OR NOT EXISTS "\${VISE_SDK_INCLUDE_DIR}/vise_game.hpp")
        message(FATAL_ERROR
            "Could not locate VISE SDK headers (vise.hpp + vise_natives.hpp + vise_game.hpp). "
            "Pass -DCMAKE_PREFIX_PATH=<sdk-prefix>, -DVISE_ROOT=<vise-root>, "
            "or -DVISE_SDK_INCLUDE_DIR=<path/to/sdk/include>.")
    endif()

    add_library(vise_sdk_local INTERFACE)
    target_include_directories(vise_sdk_local INTERFACE "\${VISE_SDK_INCLUDE_DIR}")
    target_compile_features(vise_sdk_local INTERFACE cxx_std_20)
    add_library(vise::sdk_cpp ALIAS vise_sdk_local)
endif()

if(WIN32)
    set(VISE_PLUGIN_SUFFIX ".asi")
else()
    set(VISE_PLUGIN_SUFFIX ".so")
endif()

add_library(${SLUG} MODULE src/plugin.cpp)
target_link_libraries(${SLUG} PRIVATE vise::sdk_cpp)
if(NOT VISE_ROOT STREQUAL "" AND EXISTS "\${VISE_ROOT}/sdk/include/vise_game.hpp")
    target_include_directories(${SLUG} AFTER PRIVATE "\${VISE_ROOT}/sdk/include")
endif()
target_compile_features(${SLUG} PRIVATE cxx_std_20)
set_target_properties(${SLUG} PROPERTIES
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    CXX_VISIBILITY_PRESET hidden
    PREFIX ""
    SUFFIX "\${VISE_PLUGIN_SUFFIX}"
    LIBRARY_OUTPUT_DIRECTORY "\${CMAKE_CURRENT_BINARY_DIR}/modules"
    RUNTIME_OUTPUT_DIRECTORY "\${CMAKE_CURRENT_BINARY_DIR}/modules"
)

if(MSVC)
    target_compile_options(${SLUG} PRIVATE /W4 /permissive-)
else()
    target_compile_options(${SLUG} PRIVATE -Wall -Wextra -Wpedantic)
endif()
EOF

    cat <<EOF > "${TARGET_DIR}/src/plugin.cpp"
// ${MOD_NAME} - VISE C++20 Native Mod (ABI 1.1)
// Author: ${AUTHOR}
//
// Demonstrates:
//   - ABI 1.1 lifecycle via <vise_game.hpp> (VISE_PLUGIN_ENTRY / VISE_PLUGIN_SHUTDOWN)
//   - High-level GTA VI 1.0.2.1 SDK wrappers:
//       vise::game::NativeInvoker, vise::game::Player, vise::game::World
//   - Wave 2 <vise_game.hpp> helpers ready to use:
//       vise::game::Protagonist (Jason/Lucia PersChar swap)
//       vise::game::Vehicle     (Mod Shop hash-addressed items, e.g. NITROUS_BOOST_BASIC)
//       vise::game::Fire        (7-cell packed-Vec3 ADD_EXPLOSION & renumbered ExplosionTag)
//       vise::game::Audio       (JOAAT32 radio control & RadioGenre helpers)
//       vise::game::Object      (CREATE_OBJECT +0x28 padding & 16B DELETE_OBJECT buffer)
//       vise::game::Graphics    (AnimPostFX & JOAAT32 timecycle modifiers)
//   - Safe offline guard when the host does not expose the "natives" capability
//
// Hotkey (live runtime):
//   F4 : Log current game clock, player coordinates, heading, and vehicle status

#include <vise_game.hpp>

#include <array>
#include <cstdint>
#include <cstdio>
#include <string_view>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

constexpr int kVkF4 = 0x73;

struct ModState {
    vise::Host host{nullptr};
    vise::game::NativeInvoker inv{};
    vise_handle_t tick_handle{};
    bool logged_initial_status = false;
    bool f4_was_down = false;
};

ModState g_state{};

bool is_key_down(int vk) noexcept
{
#ifdef _WIN32
    using GetAsyncKeyStateFn = SHORT(WINAPI*)(int);
    const HMODULE user32 = ::GetModuleHandleW(L"user32.dll");
    if (!user32)
        return false;
    const auto fn =
        reinterpret_cast<GetAsyncKeyStateFn>(::GetProcAddress(user32, "GetAsyncKeyState"));
    return fn != nullptr && (fn(vk) & 0x8000) != 0;
#else
    (void)vk;
    return false;
#endif
}

bool key_just_pressed(int vk, bool& was_down) noexcept
{
    const bool down = is_key_down(vk);
    const bool edge = down && !was_down;
    was_down = down;
    return edge;
}

void log_live_snapshot(const vise::game::NativeInvoker& inv) noexcept
{
    const vise::game::World world(inv);
    const auto player = vise::game::Player::local(inv);

    const auto clock = world.clock_time();
    const auto ped = player.ped();
    const bool has_ped = ped.exists();

    std::array<char, 224> buf{};
    int written = 0;
    if (has_ped) {
        const vise::Vec3 pos = ped.coords();
        const float hdg_deg = ped.heading_deg();
        const bool in_vehicle = player.current_vehicle().exists();
        written = std::snprintf(
            buf.data(), buf.size(),
            "${MOD_NAME_ESC}: clock=%02d:%02d | pos=(%.2f, %.2f, %.2f) | hdg=%.0f deg%s",
            clock.hours, clock.minutes, pos.x, pos.y, pos.z, hdg_deg,
            in_vehicle ? " [vehicle]" : "");
    } else {
        written = std::snprintf(
            buf.data(), buf.size(),
            "${MOD_NAME_ESC}: clock=%02d:%02d | player ped not ready",
            clock.hours, clock.minutes);
    }

    if (written > 0) {
        const auto len = static_cast<std::size_t>(written) < buf.size()
                             ? static_cast<std::size_t>(written)
                             : buf.size() - 1u;
        inv.host().log(VISE_LOG_INFO, std::string_view(buf.data(), len));
    }
}

void VISE_CALL on_tick(void* /*user*/, double dt_seconds)
{
    if (dt_seconds <= 0.0)
        return;

    if (!g_state.inv.ready()) {
        if (!g_state.logged_initial_status) {
            g_state.logged_initial_status = true;
            g_state.host.log(VISE_LOG_INFO,
                             "${MOD_NAME_ESC}: tick active (offline mode, natives unavailable)");
        }
        return;
    }

    if (!g_state.logged_initial_status) {
        g_state.logged_initial_status = true;
        log_live_snapshot(g_state.inv);
    }

    if (key_just_pressed(kVkF4, g_state.f4_was_down))
        log_live_snapshot(g_state.inv);
}

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info)
{
    const vise::Host api(host);
    if (const auto status = api.check(); status != VISE_OK)
        return status;
    if (g_state.host)
        return VISE_ERR_ALREADY_REGISTERED;
    if (!api.has_capability("script_tick"))
        return VISE_ERR_NOT_SUPPORTED;
    if (const auto status = vise::fill_info(info, "${MOD_NAME_ESC}", "0.1.0", "${AUTHOR_ESC}");
        status != VISE_OK) {
        return status;
    }

    vise_handle_t handle{};
    if (const auto status = api.register_tick(&on_tick, nullptr, &handle); status != VISE_OK)
        return status;

    g_state.host = api;
    g_state.inv.bind(api);
    g_state.tick_handle = handle;
    g_state.logged_initial_status = false;
    g_state.f4_was_down = false;

    std::array<char, 160> init_msg{};
    const int written = std::snprintf(
        init_msg.data(), init_msg.size(),
        "${MOD_NAME_ESC}: initialized (catalog %s, %zu natives)",
        vise::natives::kBuild, vise::natives::kNativeCount);
    if (written > 0) {
        const auto len = static_cast<std::size_t>(written) < init_msg.size()
                             ? static_cast<std::size_t>(written)
                             : init_msg.size() - 1u;
        api.log(VISE_LOG_INFO, std::string_view(init_msg.data(), len));
    }
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host)
{
    if (!g_state.host || g_state.host.get() != host)
        return;

    if (vise_handle_valid(g_state.tick_handle) &&
        g_state.host.unregister_tick(g_state.tick_handle) == VISE_OK) {
        g_state.host.log(VISE_LOG_INFO, "${MOD_NAME_ESC}: shutdown complete");
    }

    g_state = ModState{};
}
EOF

    cat <<EOF > "${TARGET_DIR}/README.md"
# ${MOD_NAME} (VISE C++20 Native Mod)

Author: **${AUTHOR}**  
Plugin target: \`${SLUG}.asi\` (Windows x64) / \`${SLUG}.so\` (Linux x86_64)  
ABI: **VISE C ABI 1.1** (\`<vise_game.hpp>\` + \`<vise.hpp>\` + \`<vise_natives.hpp>\`)

## What It Includes

- Clean ABI 1.1 plugin entry (\`VISE_PLUGIN_ENTRY\`) and teardown (\`VISE_PLUGIN_SHUTDOWN\`).
- Flagship C++20 high-level GTA VI 1.0.2.1 SDK (\`<vise_game.hpp>\`): \`vise::game::NativeInvoker\`, \`vise::game::Player\`, \`vise::game::World\`, plus Wave 2 helpers (\`Protagonist\`, \`Fire\`, \`Audio\`, \`Object\`, \`Vehicle\` Mod Shop, \`Graphics\`, \`Entity\`, \`Camera\`, and \`Weapon\`).
- Safe offline mode (\`inv.ready()\` guard) so it runs cleanly in \`vise-sdk-host.exe\`.
- Live hotkey (\`F4\`) using dynamic \`user32.dll\` resolution (no static \`user32.dll\` import).
- Terminal asset & hash lookup via \`vise-manage lookup <query>\` (\`--kind native|vehicle|weapon|explosion|radio|mod\`).

## Build

### Windows x64 (Visual Studio / MSVC)

\`\`\`powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DCMAKE_COMPILE_WARNING_AS_ERROR=ON
cmake --build build --config Release
\`\`\`

To build against an installed VISE SDK prefix instead of \`VISE_ROOT\`, pass \`-DCMAKE_PREFIX_PATH=<sdk-prefix>\`.

### Linux x86_64 (\`.so\` for \`libvise_core.so\`)

\`\`\`bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_COMPILE_WARNING_AS_ERROR=ON
cmake --build build
\`\`\`

## Offline Verification

\`\`\`powershell
\$mod = (Resolve-Path -LiteralPath '.\\build\\modules\\Release\\${SLUG}.asi').Path
& 'path\\to\\vise-sdk-host.exe' \$mod
\`\`\`

Confirm exported ABI symbols with \`dumpbin /exports .\\build\\modules\\Release\\${SLUG}.asi\` (\`vise_plugin_init\` and \`vise_plugin_shutdown\`).
EOF

    CREATED_FILES+=("${TARGET_DIR}/CMakeLists.txt" "${TARGET_DIR}/src/plugin.cpp" "${TARGET_DIR}/README.md")

elif [ "$LANG_LOWER" = "c" ]; then
    mkdir -p "${TARGET_DIR}/src"

    cat <<EOF > "${TARGET_DIR}/CMakeLists.txt"
cmake_minimum_required(VERSION 3.24)
project(${PROJECT_NAME} LANGUAGES C)

set(VISE_ROOT "${VISE_ROOT_CMAKE}" CACHE PATH
    "Path to the VISE repository or extracted SDK root")
set(VISE_SDK_INCLUDE_DIR "" CACHE PATH
    "Optional direct path to VISE sdk/include containing vise.h")

# Prefer an installed VISE CMake package when CMAKE_PREFIX_PATH is provided;
# fall back to VISE_ROOT/sdk/include (or VISE_SDK_INCLUDE_DIR).
find_package(VISE 0.1 CONFIG QUIET)

if(NOT TARGET vise::sdk)
    if(VISE_SDK_INCLUDE_DIR STREQUAL "" AND NOT VISE_ROOT STREQUAL "")
        if(EXISTS "\${VISE_ROOT}/sdk/include/vise.h")
            set(VISE_SDK_INCLUDE_DIR "\${VISE_ROOT}/sdk/include")
        elseif(EXISTS "\${VISE_ROOT}/include/vise.h")
            set(VISE_SDK_INCLUDE_DIR "\${VISE_ROOT}/include")
        endif()
    endif()

    if(NOT EXISTS "\${VISE_SDK_INCLUDE_DIR}/vise.h")
        message(FATAL_ERROR
            "Could not locate VISE SDK header (vise.h). "
            "Pass -DCMAKE_PREFIX_PATH=<sdk-prefix>, -DVISE_ROOT=<vise-root>, "
            "or -DVISE_SDK_INCLUDE_DIR=<path/to/sdk/include>.")
    endif()

    add_library(vise_sdk_local INTERFACE)
    target_include_directories(vise_sdk_local INTERFACE "\${VISE_SDK_INCLUDE_DIR}")
    add_library(vise::sdk ALIAS vise_sdk_local)
endif()

if(WIN32)
    set(VISE_PLUGIN_SUFFIX ".asi")
else()
    set(VISE_PLUGIN_SUFFIX ".so")
endif()

add_library(${SLUG} MODULE src/plugin.c)
target_link_libraries(${SLUG} PRIVATE vise::sdk)
target_compile_features(${SLUG} PRIVATE c_std_11)
set_target_properties(${SLUG} PROPERTIES
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF
    C_VISIBILITY_PRESET hidden
    PREFIX ""
    SUFFIX "\${VISE_PLUGIN_SUFFIX}"
    LIBRARY_OUTPUT_DIRECTORY "\${CMAKE_CURRENT_BINARY_DIR}/modules"
    RUNTIME_OUTPUT_DIRECTORY "\${CMAKE_CURRENT_BINARY_DIR}/modules"
)

if(MSVC)
    target_compile_options(${SLUG} PRIVATE /W4)
else()
    target_compile_options(${SLUG} PRIVATE -Wall -Wextra -Wpedantic)
endif()
EOF

    cat <<EOF > "${TARGET_DIR}/src/plugin.c"
/* ${MOD_NAME} - VISE Strict C11 Native Mod (ABI 1.1)
 * Author: ${AUTHOR_C_COMMENT}
 *
 * Demonstrates:
 *   - VISE_PLUGIN_ENTRY / VISE_PLUGIN_SHUTDOWN
 *   - Host ABI validation (vise_host_compatible) and capability queries
 *   - register_tick / unregister_tick, log, and resolve_native_name
 *   - Graceful offline execution when "natives" is unavailable
 */

#include <vise.h>

#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct mod_state {
    const vise_host_api_v1 *host;
    vise_handle_t tick_handle;
    int has_natives;
    int logged_initial_tick;
    uint64_t clock_hours_hash;
} mod_state_t;

static mod_state_t g_state = {NULL, {0u, 0u}, 0, 0, 0u};

static vise_str_view_t make_view(const char *text)
{
    const vise_str_view_t view = {text, strlen(text)};
    return view;
}

static void log_line(const vise_host_api_v1 *host, vise_log_level_t level, const char *text)
{
    if (!host || !host->log || !text)
        return;
    host->log(host->ctx, level, make_view(text));
}

static void VISE_CALL on_tick(void *user, double dt_seconds)
{
    char buf[160];
    int written = 0;

    (void)user;
    if (!g_state.host || dt_seconds <= 0.0)
        return;

    if (g_state.logged_initial_tick)
        return;
    g_state.logged_initial_tick = 1;

    if (!g_state.has_natives) {
        log_line(g_state.host, VISE_LOG_INFO,
                 "${MOD_NAME_ESC}: tick active (offline mode, natives unavailable)");
        return;
    }

    if (g_state.clock_hours_hash != 0u && g_state.host->invoke_native != NULL) {
        vise_native_ctx_v1 call_ctx;
        memset(&call_ctx, 0, sizeof(call_ctx));
        call_ctx.size = (uint32_t)sizeof(call_ctx);
        if (g_state.host->invoke_native(g_state.host->ctx, g_state.clock_hours_hash, &call_ctx) ==
                VISE_OK &&
            call_ctx.return_count >= 1u) {
            const int32_t hour = (int32_t)(uint32_t)call_ctx.returns[0];
            written = snprintf(buf, sizeof(buf),
                               "${MOD_NAME_ESC}: live tick active (clock hour=%02d)", (int)hour);
            if (written > 0)
                log_line(g_state.host, VISE_LOG_INFO, buf);
            return;
        }
    }

    log_line(g_state.host, VISE_LOG_INFO, "${MOD_NAME_ESC}: live tick active");
}

VISE_PLUGIN_ENTRY(const vise_host_api_v1 *host, vise_plugin_info_v1 *info)
{
    int32_t has_tick = 0;
    int32_t has_natives = 0;
    uint64_t resolved_hash = 0u;
    vise_handle_t tick_handle = {0u, 0u};
    vise_status_t status;
    char buf[160];

    if (!vise_host_compatible(host))
        return VISE_ERR_ABI_MISMATCH;
    if (!info || !host->log || !host->query_capability ||
        !host->register_tick || !host->unregister_tick) {
        return VISE_ERR_INVALID_ARG;
    }
    if (g_state.host != NULL)
        return VISE_ERR_ALREADY_REGISTERED;

    if (host->query_capability(host->ctx, make_view("script_tick"), &has_tick) != VISE_OK ||
        !has_tick) {
        return VISE_ERR_NOT_SUPPORTED;
    }

    if (host->query_capability(host->ctx, make_view("natives"), &has_natives) != VISE_OK)
        has_natives = 0;

    if (has_natives && host->resolve_native_name != NULL) {
        if (host->resolve_native_name(host->ctx, make_view("CLOCK::GET_CLOCK_HOURS"),
                                      &resolved_hash) != VISE_OK) {
            resolved_hash = 0u;
        }
    }

    status = host->register_tick(host->ctx, on_tick, NULL, &tick_handle);
    if (status != VISE_OK)
        return status;

    *info = (vise_plugin_info_v1){
        (uint32_t)sizeof(*info),
        VISE_ABI_MAJOR,
        VISE_ABI_MINOR,
        make_view("${MOD_NAME_ESC}"),
        make_view("0.1.0"),
        make_view("${AUTHOR_ESC}")
    };

    g_state.host = host;
    g_state.tick_handle = tick_handle;
    g_state.has_natives = has_natives ? 1 : 0;
    g_state.logged_initial_tick = 0;
    g_state.clock_hours_hash = resolved_hash;

    if (resolved_hash != 0u) {
        if (snprintf(buf, sizeof(buf),
                     "${MOD_NAME_ESC}: initialized (CLOCK::GET_CLOCK_HOURS=0x%016" PRIX64 ")",
                     resolved_hash) > 0) {
            log_line(host, VISE_LOG_INFO, buf);
        }
    } else {
        log_line(host, VISE_LOG_INFO, "${MOD_NAME_ESC}: initialized (C11 ABI 1.1)");
    }

    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1 *host)
{
    if (!g_state.host || host != g_state.host)
        return;

    if (vise_handle_valid(g_state.tick_handle) &&
        host->unregister_tick(host->ctx, g_state.tick_handle) == VISE_OK) {
        log_line(host, VISE_LOG_INFO, "${MOD_NAME_ESC}: shutdown complete");
    }

    g_state.host = NULL;
    g_state.tick_handle.id = 0u;
    g_state.tick_handle.generation = 0u;
    g_state.has_natives = 0;
    g_state.logged_initial_tick = 0;
    g_state.clock_hours_hash = 0u;
}
EOF

    cat <<EOF > "${TARGET_DIR}/README.md"
# ${MOD_NAME} (VISE Strict C11 Native Mod)

Author: **${AUTHOR}**  
Plugin target: \`${SLUG}.asi\` (Windows x64) / \`${SLUG}.so\` (Linux x86_64)  
ABI: **VISE C ABI 1.1** (\`<vise.h>\`)

## What It Includes

- Strict C11 ABI 1.1 plugin using \`VISE_PLUGIN_ENTRY\` and \`VISE_PLUGIN_SHUTDOWN\`.
- Host compatibility handshake (\`vise_host_compatible\`), capability queries, \`register_tick\`, \`log\`, and \`resolve_native_name\`.
- Safe offline behavior when \`"natives"\` is unavailable.

## Build

### Windows x64 (Visual Studio / MSVC)

\`\`\`powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DCMAKE_COMPILE_WARNING_AS_ERROR=ON
cmake --build build --config Release
\`\`\`

To build against an installed VISE SDK prefix instead of \`VISE_ROOT\`, pass \`-DCMAKE_PREFIX_PATH=<sdk-prefix>\`.

### Linux x86_64 (\`.so\` for \`libvise_core.so\`)

\`\`\`bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_COMPILE_WARNING_AS_ERROR=ON
cmake --build build
\`\`\`

## Offline Verification

\`\`\`powershell
\$mod = (Resolve-Path -LiteralPath '.\\build\\modules\\Release\\${SLUG}.asi').Path
& 'path\\to\\vise-sdk-host.exe' \$mod
\`\`\`

Confirm exported ABI symbols with \`dumpbin /exports .\\build\\modules\\Release\\${SLUG}.asi\` (\`vise_plugin_init\` and \`vise_plugin_shutdown\`).
EOF

    CREATED_FILES+=("${TARGET_DIR}/CMakeLists.txt" "${TARGET_DIR}/src/plugin.c" "${TARGET_DIR}/README.md")

else
    mkdir -p "${TARGET_DIR}/.vscode"

    DEFS_PATH="sdk/luau/vise.d.luau"
    if [ -n "$VISE_ROOT_JSON" ]; then
        DEFS_PATH="${VISE_ROOT_JSON%/}/sdk/luau/vise.d.luau"
    fi

    cat <<EOF > "${TARGET_DIR}/${SLUG}.luau"
-- ${MOD_NAME} - VISE Hot-Reloadable Luau Mod
-- Author: ${AUTHOR}
--
-- Features:
--   - Offline-safe guard via vise.native.available()
--   - Persistent settings via vise.storage.get / vise.storage.set
--   - Cross-script event bus via vise.events.on / vise.events.emit
--   - Rising-edge hotkey detection (F4) via vise.input.just_pressed
--   - Screen-space HUD (vise.ui.on_hud) and floating menu (vise.ui.on_menu)
--
-- GTA VI 1.0.2.1 ABI & CLI tips:
--   - Look up verified 1.0.2.1 hashes & IDs offline:
--       vise-manage lookup <query> --kind native|vehicle|weapon|explosion|radio|mod
--   - Validate this script strictly before running:
--       vise-manage validate ${SLUG}.luau --strict
--   - Entity/Ped/Vehicle handles are 16-byte ("h"), model hashes are 64-bit MM3 ("u64"),
--     and GET_ENTITY_HEADING / GET_GAMEPLAY_CAM_ROT return RADIANS.
--
-- Threading rule:
--   Never call vise.native.* inside vise.ui.on_hud or vise.ui.on_menu.
--   Read cached state in UI callbacks and queue action flags for vise.on_tick.

local show_hud: boolean = true
local hud_opacity: number = 0.85
do
    local saved_hud = vise.storage.get("show_hud")
    if type(saved_hud) == "boolean" then
        show_hud = saved_hud
    end
    local saved_opacity = vise.storage.get("hud_opacity")
    if type(saved_opacity) == "number" and saved_opacity >= 0.20 and saved_opacity <= 1.00 then
        hud_opacity = saved_opacity
    end
end

local pending_log_snapshot = false

local ticks = 0
local elapsed_seconds = 0.0
local logged_first_tick = false
local natives_ready = vise.native.available()

local clock_text = "OFFLINE"
local pos_x = 0.0
local pos_y = 0.0
local pos_z = 0.0
local has_coords = false

local function set_hud_visible(visible: boolean)
    show_hud = visible
    vise.storage.set("show_hud", show_hud)
    vise.events.emit("${SLUG}.hud_changed", { visible = show_hud })
end

-- Allow other VISE Luau scripts to toggle this mod's HUD via vise.events.emit("${SLUG}.toggle_hud").
vise.events.on("${SLUG}.toggle_hud", function(payload)
    if type(payload) == "boolean" then
        set_hud_visible(payload)
    else
        set_hud_visible(not show_hud)
    end
end)

vise.log("${MOD_NAME_ESC} loaded (author: ${AUTHOR_ESC}, natives=" .. tostring(natives_ready) .. ")")

local function refresh_live_state()
    if not vise.native.available() then
        return
    end

    local ok_h, hours = pcall(vise.native.call, "CLOCK::GET_CLOCK_HOURS", "->i32")
    local ok_m, minutes = pcall(vise.native.call, "CLOCK::GET_CLOCK_MINUTES", "->i32")
    if ok_h and ok_m then
        clock_text = string.format("%02d:%02d", hours, minutes)
    end

    local ok_ped, ped = pcall(vise.native.call, "PLAYER::GET_PLAYER_PED", "i32->h", 0)
    if ok_ped and vise.native.handle_valid(ped) then
        local ok_pos, x, y, z = pcall(vise.native.call, "ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped, true)
        if ok_pos then
            pos_x = x
            pos_y = y
            pos_z = z
            has_coords = true
        end
    end
end

vise.on_tick(function(dt: number)
    ticks += 1
    elapsed_seconds += dt

    if not logged_first_tick then
        logged_first_tick = true
        if vise.native.available() then
            vise.log("${MOD_NAME_ESC}: tick active (live natives enabled)")
        else
            vise.log("${MOD_NAME_ESC}: tick active (offline mode, natives unavailable)")
        end
    end

    if vise.input.just_pressed("F4") then
        set_hud_visible(not show_hud)
        vise.log("${MOD_NAME_ESC}: HUD " .. (if show_hud then "shown" else "hidden"))
    end

    if not vise.native.available() then
        if pending_log_snapshot then
            pending_log_snapshot = false
            vise.events.emit("${SLUG}.snapshot", { online = false, ticks = ticks, elapsed = elapsed_seconds })
            vise.log(string.format("${MOD_NAME_ESC}: offline snapshot (ticks=%d, time=%.2fs)", ticks, elapsed_seconds))
        end
        return
    end

    refresh_live_state()

    if pending_log_snapshot then
        pending_log_snapshot = false
        vise.events.emit("${SLUG}.snapshot", {
            online = true,
            clock = clock_text,
            x = pos_x,
            y = pos_y,
            z = pos_z,
        })
        if has_coords then
            vise.log(string.format("${MOD_NAME_ESC}: clock=%s pos=(%.2f, %.2f, %.2f)", clock_text, pos_x, pos_y, pos_z))
        else
            vise.log("${MOD_NAME_ESC}: clock=" .. clock_text .. " (player ped not ready)")
        end
    end
end)

vise.ui.on_menu(function()
    vise.ui.window("${MOD_NAME_ESC}", function()
        vise.ui.text("Clock: " .. clock_text)
        vise.ui.text(string.format("Coords: %.2f, %.2f, %.2f", pos_x, pos_y, pos_z))
        vise.ui.separator()

        local next_hud, hud_changed = vise.ui.checkbox("Show HUD (F4)", show_hud)
        if hud_changed then
            set_hud_visible(next_hud)
        end

        local next_opacity, opacity_changed = vise.ui.slider_float("HUD Opacity", hud_opacity, 0.20, 1.00)
        if opacity_changed then
            hud_opacity = next_opacity
            vise.storage.set("hud_opacity", hud_opacity)
        end

        if vise.ui.button("Log Snapshot") then
            pending_log_snapshot = true
        end
    end, {
        x = 48,
        y = 48,
        w = 300,
        h = 185,
        bg = { 0.08, 0.06, 0.14, 0.92 },
    })
end)

vise.ui.on_hud(function()
    if not show_hud then
        return
    end

    local x = 24
    local y = 24
    local w = 250
    local h = 68

    vise.ui.draw_rect(x, y, w, h, 0.08, 0.06, 0.14, hud_opacity, 8.0)
    vise.ui.draw_rect(x, y, 4, h, 0.95, 0.30, 0.68, 0.95, 2.0)
    vise.ui.draw_line(x + 12, y + 24, x + w - 12, y + 24, 0.32, 0.85, 0.98, 0.45, 1.0)
    vise.ui.draw_text(x + 14, y + 6, "${MOD_NAME_ESC}  " .. clock_text, 0.98, 0.62, 0.86, 1.0)
    vise.ui.draw_text(
        x + 14,
        y + 32,
        string.format("X %.1f  Y %.1f  Z %.1f", pos_x, pos_y, pos_z),
        0.94,
        0.96,
        1.00,
        1.0
    )
end)
EOF

    cat <<'EOF' > "${TARGET_DIR}/.luaurc"
{
  "languageMode": "strict",
  "lint": {
    "*": true
  }
}
EOF

    cat <<EOF > "${TARGET_DIR}/.vscode/settings.json"
{
  "files.associations": {
    "*.luau": "luau"
  },
  "luau-lsp.platform.type": "standard",
  "luau-lsp.types.definitionFiles": [
    "${DEFS_PATH}"
  ],
  "luau-lsp.types.disabledGlobals": [
    "os",
    "coroutine",
    "utf8",
    "debug",
    "print"
  ],
  "luau-lsp.diagnostics.workspace": true,
  "luau-lsp.diagnostics.strictDatamodelTypes": true,
  "luau-lsp.diagnostics.includeDependents": true,
  "luau-lsp.completion.enabled": true,
  "luau-lsp.completion.autocompleteEnd": true,
  "luau-lsp.completion.suggestImports": false,
  "luau-lsp.hover.enabled": true,
  "luau-lsp.hover.showTableKinds": true,
  "luau-lsp.hover.strictDatamodelTypes": true,
  "luau-lsp.inlayHints.functionReturnTypes": true,
  "luau-lsp.inlayHints.parameterNames": "literals"
}
EOF

    cat <<EOF > "${TARGET_DIR}/README.md"
# ${MOD_NAME} (VISE Luau Mod)

Author: **${AUTHOR}**  
Entry script: \`${SLUG}.luau\`

## Features

- Offline-safe execution (\`vise.native.available()\` guard) so it hot-reloads cleanly in \`vise-offline-demo.exe --watch\`.
- Persistent per-script JSON settings (\`vise.storage.get\` / \`vise.storage.set\`) and cross-script pub/sub (\`vise.events.on\` / \`vise.events.emit\`).
- Rising-edge hotkey toggle (\`F4\`) via \`vise.input.just_pressed("F4")\`.
- Floating overlay menu (\`vise.ui.on_menu\`) and screen-space HUD (\`vise.ui.on_hud\`).
- Pre-configured VS Code IntelliSense for [\`luau-lsp\`](https://marketplace.visualstudio.com/items?itemName=JohnnyMorganz.luau-lsp) in \`.vscode/settings.json\` and \`.luaurc\`.

## Live Watch Loop (Offline Verification)

\`\`\`powershell
& 'path\\to\\vise-offline-demo.exe' --watch '.'
\`\`\`

Press **Enter** at the \`watch>\` prompt to advance host ticks (\`500 ms\` per press), edit \`${SLUG}.luau\` to test live hot reload, and type \`quit\` to exit cleanly.

## Static Validation & Offline Lookup

\`\`\`bash
python3 path/to/scripts/vise-manage.py validate ./${SLUG}.luau --strict
python3 path/to/scripts/vise-manage.py lookup rocket --kind explosion
\`\`\`
EOF

    CREATED_FILES+=("${TARGET_DIR}/${SLUG}.luau" "${TARGET_DIR}/.luaurc" "${TARGET_DIR}/.vscode/settings.json" "${TARGET_DIR}/README.md")
fi

printf "Created VISE %s mod '%s' (%s) in: %s\n" "$LANG_LOWER" "$MOD_NAME" "$SLUG" "$TARGET_DIR"
for f in "${CREATED_FILES[@]}"; do
    printf '  - %s\n' "$f"
done
