[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$Name,

    [Parameter(Mandatory = $true)]
    [ValidateSet('cpp', 'c', 'luau')]
    [string]$Language,

    [Parameter(Mandatory = $true)]
    [string]$OutDir,

    [string]$Author = 'VISE Modder',

    [string]$ViseRoot = '',

    [switch]$Force
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

function Resolve-FullPathFromCwd {
    param([Parameter(Mandatory = $true)][string]$PathValue)

    if ([System.IO.Path]::IsPathRooted($PathValue)) {
        return [System.IO.Path]::GetFullPath($PathValue)
    }

    $cwd = $ExecutionContext.SessionState.Path.CurrentFileSystemLocation.Path
    return [System.IO.Path]::GetFullPath((Join-Path $cwd $PathValue))
}

function ConvertTo-Slug {
    param([Parameter(Mandatory = $true)][string]$RawName)

    $step1 = [regex]::Replace($RawName, '([a-z0-9])([A-Z])', '$1_$2')
    $step2 = [regex]::Replace($step1, '([A-Z]+)([A-Z][a-z])', '$1_$2')
    $step3 = [regex]::Replace($step2, '[\s-]+', '_')
    $step4 = [regex]::Replace($step3, '_+', '_')
    return $step4.Trim('_').ToLowerInvariant()
}

function ConvertTo-CMakeProjectName {
    param([Parameter(Mandatory = $true)][string]$RawName)

    $sanitized = [regex]::Replace($RawName, '[^A-Za-z0-9_]+', '_')
    $sanitized = [regex]::Replace($sanitized, '_+', '_').Trim('_')
    return $sanitized
}

function ConvertTo-EscapedString {
    param([Parameter(Mandatory = $true)][string]$Value)

    return $Value.Replace('\', '\\').Replace('"', '\"')
}

function ConvertTo-CMakePath {
    param([Parameter(Mandatory = $true)][string]$PathValue)

    return $PathValue.Replace('\', '/').Replace('"', '\"')
}

function Write-Utf8File {
    param(
        [Parameter(Mandatory = $true)][string]$Path,
        [Parameter(Mandatory = $true)][string]$Content
    )

    $parent = Split-Path -Parent $Path
    if (-not [string]::IsNullOrEmpty($parent) -and -not (Test-Path -LiteralPath $parent)) {
        [void][System.IO.Directory]::CreateDirectory($parent)
    }

    $normalized = $Content.Replace("`r`n", "`n")
    if (-not $normalized.EndsWith("`n")) {
        $normalized = $normalized + "`n"
    }
    $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
    [System.IO.File]::WriteAllText($Path, $normalized, $utf8NoBom)
}

# Validate mod name and derive safe identifiers
$modName = $Name.Trim()
if ([string]::IsNullOrWhiteSpace($modName)) {
    throw "Invalid -Name: mod name must not be empty."
}
if ($modName -cnotmatch '^[A-Za-z][A-Za-z0-9 _-]{0,63}$') {
    throw "Invalid -Name '$Name': start with an ASCII letter and use 1-64 letters, digits, spaces, '-' or '_'."
}

$slug = ConvertTo-Slug -RawName $modName
if ($slug -cnotmatch '^[a-z][a-z0-9_]{0,63}$') {
    throw "Invalid -Name '$Name': derived slug '$slug' is not a valid plugin identifier."
}

$reservedNames = @('con', 'prn', 'aux', 'nul', 'com1', 'com2', 'com3', 'com4', 'com5', 'com6', 'com7', 'com8', 'com9', 'lpt1', 'lpt2', 'lpt3', 'lpt4', 'lpt5', 'lpt6', 'lpt7', 'lpt8', 'lpt9')
if ($reservedNames -contains $slug) {
    throw "Invalid -Name '$Name': '$slug' is a reserved filename on Windows."
}

$projectName = ConvertTo-CMakeProjectName -RawName $modName
if ($projectName -cnotmatch '^[A-Za-z][A-Za-z0-9_]{0,63}$') {
    $projectName = $slug
}

$authorValue = $Author.Trim()
if ([string]::IsNullOrWhiteSpace($authorValue)) {
    $authorValue = 'VISE Modder'
}
if ($authorValue -match '[\x00-\x1F\x7F]') {
    throw "Invalid -Author: control characters are not allowed."
}

$lang = $Language.ToLowerInvariant()

# Resolve VISE root
$resolvedViseRoot = ''
if (-not [string]::IsNullOrWhiteSpace($ViseRoot)) {
    $resolvedViseRoot = Resolve-FullPathFromCwd -PathValue $ViseRoot
} else {
    $candidateRoot = Split-Path -Parent $PSScriptRoot
    $candidateHeader = Join-Path (Join-Path (Join-Path $candidateRoot 'sdk') 'include') 'vise.h'
    if (Test-Path -LiteralPath $candidateHeader -PathType Leaf) {
        $resolvedViseRoot = [System.IO.Path]::GetFullPath($candidateRoot)
    }
}

# Validate target directory
$targetDir = Resolve-FullPathFromCwd -PathValue $OutDir
if (Test-Path -LiteralPath $targetDir -PathType Leaf) {
    throw "Target path '$targetDir' already exists as a file."
}
if (Test-Path -LiteralPath $targetDir -PathType Container) {
    $existing = @(Get-ChildItem -LiteralPath $targetDir -Force)
    if ($existing.Count -gt 0 -and -not $Force) {
        throw "Target directory '$targetDir' is not empty. Re-run with -Force to overwrite."
    }
} else {
    [void][System.IO.Directory]::CreateDirectory($targetDir)
}

$modNameEsc = ConvertTo-EscapedString -Value $modName
$authorEsc = ConvertTo-EscapedString -Value $authorValue
$viseRootCMake = if ([string]::IsNullOrEmpty($resolvedViseRoot)) { '' } else { ConvertTo-CMakePath -PathValue $resolvedViseRoot }

$createdFiles = New-Object System.Collections.Generic.List[string]

if ($lang -eq 'cpp') {
    $cmakeContent = @"
cmake_minimum_required(VERSION 3.24)
project($projectName LANGUAGES CXX)

set(VISE_ROOT "$viseRootCMake" CACHE PATH
    "Path to the VISE repository or extracted SDK root")
set(VISE_SDK_INCLUDE_DIR "" CACHE PATH
    "Optional direct path to VISE sdk/include containing vise.hpp, vise_natives.hpp, and vise_game.hpp")

# Prefer an installed VISE CMake package when CMAKE_PREFIX_PATH is provided;
# fall back to VISE_ROOT/sdk/include (or VISE_SDK_INCLUDE_DIR).
find_package(VISE 0.1 CONFIG QUIET)

if(NOT TARGET vise::sdk_cpp)
    if(VISE_SDK_INCLUDE_DIR STREQUAL "" AND NOT VISE_ROOT STREQUAL "")
        if(EXISTS "`${VISE_ROOT}/sdk/include/vise.hpp"
           AND EXISTS "`${VISE_ROOT}/sdk/include/vise_natives.hpp"
           AND EXISTS "`${VISE_ROOT}/sdk/include/vise_game.hpp")
            set(VISE_SDK_INCLUDE_DIR "`${VISE_ROOT}/sdk/include")
        elseif(EXISTS "`${VISE_ROOT}/include/vise.hpp"
               AND EXISTS "`${VISE_ROOT}/include/vise_natives.hpp"
               AND EXISTS "`${VISE_ROOT}/include/vise_game.hpp")
            set(VISE_SDK_INCLUDE_DIR "`${VISE_ROOT}/include")
        endif()
    endif()

    if(NOT EXISTS "`${VISE_SDK_INCLUDE_DIR}/vise.hpp"
       OR NOT EXISTS "`${VISE_SDK_INCLUDE_DIR}/vise_natives.hpp"
       OR NOT EXISTS "`${VISE_SDK_INCLUDE_DIR}/vise_game.hpp")
        message(FATAL_ERROR
            "Could not locate VISE SDK headers (vise.hpp + vise_natives.hpp + vise_game.hpp). "
            "Pass -DCMAKE_PREFIX_PATH=<sdk-prefix>, -DVISE_ROOT=<vise-root>, "
            "or -DVISE_SDK_INCLUDE_DIR=<path/to/sdk/include>.")
    endif()

    add_library(vise_sdk_local INTERFACE)
    target_include_directories(vise_sdk_local INTERFACE "`${VISE_SDK_INCLUDE_DIR}")
    target_compile_features(vise_sdk_local INTERFACE cxx_std_20)
    add_library(vise::sdk_cpp ALIAS vise_sdk_local)
endif()

if(WIN32)
    set(VISE_PLUGIN_SUFFIX ".asi")
else()
    set(VISE_PLUGIN_SUFFIX ".so")
endif()

add_library($slug MODULE src/plugin.cpp)
target_link_libraries($slug PRIVATE vise::sdk_cpp)
if(NOT VISE_ROOT STREQUAL "" AND EXISTS "`${VISE_ROOT}/sdk/include/vise_game.hpp")
    target_include_directories($slug AFTER PRIVATE "`${VISE_ROOT}/sdk/include")
endif()
target_compile_features($slug PRIVATE cxx_std_20)
set_target_properties($slug PROPERTIES
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    CXX_VISIBILITY_PRESET hidden
    PREFIX ""
    SUFFIX "`${VISE_PLUGIN_SUFFIX}"
    LIBRARY_OUTPUT_DIRECTORY "`${CMAKE_CURRENT_BINARY_DIR}/modules"
    RUNTIME_OUTPUT_DIRECTORY "`${CMAKE_CURRENT_BINARY_DIR}/modules"
)

if(MSVC)
    target_compile_options($slug PRIVATE /W4 /permissive-)
else()
    target_compile_options($slug PRIVATE -Wall -Wextra -Wpedantic)
endif()
"@

    $cppContent = @"
// $modName - VISE C++20 Native Mod (ABI 1.1)
// Author: $authorValue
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
            "${modNameEsc}: clock=%02d:%02d | pos=(%.2f, %.2f, %.2f) | hdg=%.0f deg%s",
            clock.hours, clock.minutes, pos.x, pos.y, pos.z, hdg_deg,
            in_vehicle ? " [vehicle]" : "");
    } else {
        written = std::snprintf(
            buf.data(), buf.size(),
            "${modNameEsc}: clock=%02d:%02d | player ped not ready",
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
                             "${modNameEsc}: tick active (offline mode, natives unavailable)");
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
    if (const auto status = vise::fill_info(info, "$modNameEsc", "0.1.0", "$authorEsc");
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
        "${modNameEsc}: initialized (catalog %s, %zu natives)",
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
        g_state.host.log(VISE_LOG_INFO, "${modNameEsc}: shutdown complete");
    }

    g_state = ModState{};
}
"@

    $readmeContent = @"
# $modName (VISE C++20 Native Mod)

Author: **$authorValue**  
Plugin target: ``$slug.asi`` (Windows x64) / ``$slug.so`` (Linux x86_64)  
ABI: **VISE C ABI 1.1** (``<vise_game.hpp>`` + ``<vise.hpp>`` + ``<vise_natives.hpp>``)

## What It Includes

- Clean ABI 1.1 plugin entry (``VISE_PLUGIN_ENTRY``) and teardown (``VISE_PLUGIN_SHUTDOWN``).
- Flagship C++20 high-level GTA VI 1.0.2.1 SDK (``<vise_game.hpp>``): ``vise::game::NativeInvoker``, ``vise::game::Player``, ``vise::game::World``, plus Wave 2 helpers (``Protagonist``, ``Fire``, ``Audio``, ``Object``, ``Vehicle`` Mod Shop, ``Graphics``, ``Entity``, ``Camera``, and ``Weapon``).
- Safe offline mode (``inv.ready()`` guard) so it runs cleanly in ``vise-sdk-host.exe``.
- Live hotkey (``F4``) using dynamic ``user32.dll`` resolution (no static ``user32.dll`` import).
- Terminal asset & hash lookup via ``vise-manage lookup <query>`` (``--kind native|vehicle|weapon|explosion|radio|mod``).

## Build

### Windows x64 (Visual Studio / MSVC)

``````powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DCMAKE_COMPILE_WARNING_AS_ERROR=ON
cmake --build build --config Release
``````

To build against an installed VISE SDK prefix instead of ``VISE_ROOT``, pass ``-DCMAKE_PREFIX_PATH=<sdk-prefix>``.

### Linux x86_64 (``.so`` for ``libvise_core.so``)

``````bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_COMPILE_WARNING_AS_ERROR=ON
cmake --build build
``````

## Offline Verification

``````powershell
`$mod = (Resolve-Path -LiteralPath '.\build\modules\Release\$slug.asi').Path
& 'path\to\vise-sdk-host.exe' `$mod
``````

Confirm exported ABI symbols with ``dumpbin /exports .\build\modules\Release\$slug.asi`` (``vise_plugin_init`` and ``vise_plugin_shutdown``).
"@

    $p1 = Join-Path $targetDir 'CMakeLists.txt'
    $p2 = Join-Path (Join-Path $targetDir 'src') 'plugin.cpp'
    $p3 = Join-Path $targetDir 'README.md'
    Write-Utf8File -Path $p1 -Content $cmakeContent
    Write-Utf8File -Path $p2 -Content $cppContent
    Write-Utf8File -Path $p3 -Content $readmeContent
    $createdFiles.Add($p1)
    $createdFiles.Add($p2)
    $createdFiles.Add($p3)
} elseif ($lang -eq 'c') {
    $cmakeContent = @"
cmake_minimum_required(VERSION 3.24)
project($projectName LANGUAGES C)

set(VISE_ROOT "$viseRootCMake" CACHE PATH
    "Path to the VISE repository or extracted SDK root")
set(VISE_SDK_INCLUDE_DIR "" CACHE PATH
    "Optional direct path to VISE sdk/include containing vise.h")

# Prefer an installed VISE CMake package when CMAKE_PREFIX_PATH is provided;
# fall back to VISE_ROOT/sdk/include (or VISE_SDK_INCLUDE_DIR).
find_package(VISE 0.1 CONFIG QUIET)

if(NOT TARGET vise::sdk)
    if(VISE_SDK_INCLUDE_DIR STREQUAL "" AND NOT VISE_ROOT STREQUAL "")
        if(EXISTS "`${VISE_ROOT}/sdk/include/vise.h")
            set(VISE_SDK_INCLUDE_DIR "`${VISE_ROOT}/sdk/include")
        elseif(EXISTS "`${VISE_ROOT}/include/vise.h")
            set(VISE_SDK_INCLUDE_DIR "`${VISE_ROOT}/include")
        endif()
    endif()

    if(NOT EXISTS "`${VISE_SDK_INCLUDE_DIR}/vise.h")
        message(FATAL_ERROR
            "Could not locate VISE SDK header (vise.h). "
            "Pass -DCMAKE_PREFIX_PATH=<sdk-prefix>, -DVISE_ROOT=<vise-root>, "
            "or -DVISE_SDK_INCLUDE_DIR=<path/to/sdk/include>.")
    endif()

    add_library(vise_sdk_local INTERFACE)
    target_include_directories(vise_sdk_local INTERFACE "`${VISE_SDK_INCLUDE_DIR}")
    add_library(vise::sdk ALIAS vise_sdk_local)
endif()

if(WIN32)
    set(VISE_PLUGIN_SUFFIX ".asi")
else()
    set(VISE_PLUGIN_SUFFIX ".so")
endif()

add_library($slug MODULE src/plugin.c)
target_link_libraries($slug PRIVATE vise::sdk)
target_compile_features($slug PRIVATE c_std_11)
set_target_properties($slug PROPERTIES
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF
    C_VISIBILITY_PRESET hidden
    PREFIX ""
    SUFFIX "`${VISE_PLUGIN_SUFFIX}"
    LIBRARY_OUTPUT_DIRECTORY "`${CMAKE_CURRENT_BINARY_DIR}/modules"
    RUNTIME_OUTPUT_DIRECTORY "`${CMAKE_CURRENT_BINARY_DIR}/modules"
)

if(MSVC)
    target_compile_options($slug PRIVATE /W4)
else()
    target_compile_options($slug PRIVATE -Wall -Wextra -Wpedantic)
endif()
"@

    $cContent = @"
/* $modName - VISE Strict C11 Native Mod (ABI 1.1)
 * Author: $authorValue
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
                 "${modNameEsc}: tick active (offline mode, natives unavailable)");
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
                               "${modNameEsc}: live tick active (clock hour=%02d)", (int)hour);
            if (written > 0)
                log_line(g_state.host, VISE_LOG_INFO, buf);
            return;
        }
    }

    log_line(g_state.host, VISE_LOG_INFO, "${modNameEsc}: live tick active");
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
        make_view("$modNameEsc"),
        make_view("0.1.0"),
        make_view("$authorEsc")
    };

    g_state.host = host;
    g_state.tick_handle = tick_handle;
    g_state.has_natives = has_natives ? 1 : 0;
    g_state.logged_initial_tick = 0;
    g_state.clock_hours_hash = resolved_hash;

    if (resolved_hash != 0u) {
        if (snprintf(buf, sizeof(buf),
                     "${modNameEsc}: initialized (CLOCK::GET_CLOCK_HOURS=0x%016" PRIX64 ")",
                     resolved_hash) > 0) {
            log_line(host, VISE_LOG_INFO, buf);
        }
    } else {
        log_line(host, VISE_LOG_INFO, "${modNameEsc}: initialized (C11 ABI 1.1)");
    }

    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1 *host)
{
    if (!g_state.host || host != g_state.host)
        return;

    if (vise_handle_valid(g_state.tick_handle) &&
        host->unregister_tick(host->ctx, g_state.tick_handle) == VISE_OK) {
        log_line(host, VISE_LOG_INFO, "${modNameEsc}: shutdown complete");
    }

    g_state.host = NULL;
    g_state.tick_handle.id = 0u;
    g_state.tick_handle.generation = 0u;
    g_state.has_natives = 0;
    g_state.logged_initial_tick = 0;
    g_state.clock_hours_hash = 0u;
}
"@

    $readmeContent = @"
# $modName (VISE Strict C11 Native Mod)

Author: **$authorValue**  
Plugin target: ``$slug.asi`` (Windows x64) / ``$slug.so`` (Linux x86_64)  
ABI: **VISE C ABI 1.1** (``<vise.h>``)

## What It Includes

- Strict C11 ABI 1.1 plugin using ``VISE_PLUGIN_ENTRY`` and ``VISE_PLUGIN_SHUTDOWN``.
- Host compatibility handshake (``vise_host_compatible``), capability queries, ``register_tick``, ``log``, and ``resolve_native_name``.
- Safe offline behavior when ``"natives"`` is unavailable.

## Build

### Windows x64 (Visual Studio / MSVC)

``````powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DCMAKE_COMPILE_WARNING_AS_ERROR=ON
cmake --build build --config Release
``````

To build against an installed VISE SDK prefix instead of ``VISE_ROOT``, pass ``-DCMAKE_PREFIX_PATH=<sdk-prefix>``.

### Linux x86_64 (``.so`` for ``libvise_core.so``)

``````bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_COMPILE_WARNING_AS_ERROR=ON
cmake --build build
``````

## Offline Verification

``````powershell
`$mod = (Resolve-Path -LiteralPath '.\build\modules\Release\$slug.asi').Path
& 'path\to\vise-sdk-host.exe' `$mod
``````

Confirm exported ABI symbols with ``dumpbin /exports .\build\modules\Release\$slug.asi`` (``vise_plugin_init`` and ``vise_plugin_shutdown``).
"@

    $p1 = Join-Path $targetDir 'CMakeLists.txt'
    $p2 = Join-Path (Join-Path $targetDir 'src') 'plugin.c'
    $p3 = Join-Path $targetDir 'README.md'
    Write-Utf8File -Path $p1 -Content $cmakeContent
    Write-Utf8File -Path $p2 -Content $cContent
    Write-Utf8File -Path $p3 -Content $readmeContent
    $createdFiles.Add($p1)
    $createdFiles.Add($p2)
    $createdFiles.Add($p3)
} else {
    # Luau template
    $defsPath = 'sdk/luau/vise.d.luau'
    if (-not [string]::IsNullOrEmpty($resolvedViseRoot)) {
        $defsCandidate = Join-Path (Join-Path (Join-Path $resolvedViseRoot 'sdk') 'luau') 'vise.d.luau'
        if (Test-Path -LiteralPath $defsCandidate -PathType Leaf) {
            $defsPath = ConvertTo-CMakePath -PathValue $defsCandidate
        } else {
            $defsPath = (ConvertTo-CMakePath -PathValue $resolvedViseRoot).TrimEnd('/') + '/sdk/luau/vise.d.luau'
        }
    }

    $luauContent = @"
-- $modName - VISE Hot-Reloadable Luau Mod
-- Author: $authorValue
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
--       vise-manage validate ${slug}.luau --strict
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
    vise.events.emit("${slug}.hud_changed", { visible = show_hud })
end

-- Allow other VISE Luau scripts to toggle this mod's HUD via vise.events.emit("${slug}.toggle_hud").
vise.events.on("${slug}.toggle_hud", function(payload)
    if type(payload) == "boolean" then
        set_hud_visible(payload)
    else
        set_hud_visible(not show_hud)
    end
end)

vise.log("$modNameEsc loaded (author: $authorEsc, natives=" .. tostring(natives_ready) .. ")")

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
            vise.log("${modNameEsc}: tick active (live natives enabled)")
        else
            vise.log("${modNameEsc}: tick active (offline mode, natives unavailable)")
        end
    end

    if vise.input.just_pressed("F4") then
        set_hud_visible(not show_hud)
        vise.log("${modNameEsc}: HUD " .. (if show_hud then "shown" else "hidden"))
    end

    if not vise.native.available() then
        if pending_log_snapshot then
            pending_log_snapshot = false
            vise.events.emit("${slug}.snapshot", { online = false, ticks = ticks, elapsed = elapsed_seconds })
            vise.log(string.format("${modNameEsc}: offline snapshot (ticks=%d, time=%.2fs)", ticks, elapsed_seconds))
        end
        return
    end

    refresh_live_state()

    if pending_log_snapshot then
        pending_log_snapshot = false
        vise.events.emit("${slug}.snapshot", {
            online = true,
            clock = clock_text,
            x = pos_x,
            y = pos_y,
            z = pos_z,
        })
        if has_coords then
            vise.log(string.format("${modNameEsc}: clock=%s pos=(%.2f, %.2f, %.2f)", clock_text, pos_x, pos_y, pos_z))
        else
            vise.log("${modNameEsc}: clock=" .. clock_text .. " (player ped not ready)")
        end
    end
end)

vise.ui.on_menu(function()
    vise.ui.window("$modNameEsc", function()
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
    vise.ui.draw_text(x + 14, y + 6, "$modNameEsc  " .. clock_text, 0.98, 0.62, 0.86, 1.0)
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
"@

    $luaurcContent = @"
{
  "languageMode": "strict",
  "lint": {
    "*": true
  }
}
"@

    $vscodeSettingsContent = @"
{
  "files.associations": {
    "*.luau": "luau"
  },
  "luau-lsp.platform.type": "standard",
  "luau-lsp.types.definitionFiles": [
    "$defsPath"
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
"@

    $readmeContent = @"
# $modName (VISE Luau Mod)

Author: **$authorValue**  
Entry script: ``$slug.luau``

## Features

- Offline-safe execution (``vise.native.available()`` guard) so it hot-reloads cleanly in ``vise-offline-demo.exe --watch``.
- Persistent per-script JSON settings (``vise.storage.get`` / ``vise.storage.set``) and cross-script pub/sub (``vise.events.on`` / ``vise.events.emit``).
- Rising-edge hotkey toggle (``F4``) via ``vise.input.just_pressed("F4")``.
- Floating overlay menu (``vise.ui.on_menu``) and screen-space HUD (``vise.ui.on_hud``).
- Pre-configured VS Code IntelliSense for [``luau-lsp``](https://marketplace.visualstudio.com/items?itemName=JohnnyMorganz.luau-lsp) in ``.vscode/settings.json`` and ``.luaurc``.

## Live Watch Loop (Offline Verification)

``````powershell
& 'path\to\vise-offline-demo.exe' --watch '.'
``````

Press **Enter** at the ``watch>`` prompt to advance host ticks (``500 ms`` per press), edit ``$slug.luau`` to test live hot reload, and type ``quit`` to exit cleanly.

## Static Validation & Offline Lookup

``````powershell
python path\to\scripts\vise-manage.py validate .\$slug.luau --strict
python path\to\scripts\vise-manage.py lookup rocket --kind explosion
``````
"@

    $p1 = Join-Path $targetDir "$slug.luau"
    $p2 = Join-Path $targetDir '.luaurc'
    $p3 = Join-Path (Join-Path $targetDir '.vscode') 'settings.json'
    $p4 = Join-Path $targetDir 'README.md'
    Write-Utf8File -Path $p1 -Content $luauContent
    Write-Utf8File -Path $p2 -Content $luaurcContent
    Write-Utf8File -Path $p3 -Content $vscodeSettingsContent
    Write-Utf8File -Path $p4 -Content $readmeContent
    $createdFiles.Add($p1)
    $createdFiles.Add($p2)
    $createdFiles.Add($p3)
    $createdFiles.Add($p4)
}

Write-Output "Created VISE $lang mod '$modName' ($slug) in: $targetDir"
foreach ($f in $createdFiles) {
    Write-Output "  - $f"
}
