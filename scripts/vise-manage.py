#!/usr/bin/env python3
"""VISE One-Command Installer, Diagnostics Doctor & Mod Manager CLI.

Zero-dependency Python 3 standard library tool for installing, diagnosing,
and managing VISE plugins and Luau scripts on Windows (ReVIctory/Vesper)
and Linux (xmem/Linux Vesper).
"""

from __future__ import annotations

import argparse
import difflib
import hashlib
import json
import math
import os
import re
import shutil
import stat
import struct
import subprocess
import sys
import tarfile
import time
import zipfile
import zlib
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Dict, Iterable, List, Optional, Sequence, Tuple

CLI_VERSION = "0.1.0"

DEFAULT_VISE_INI = (
    "[vise]\n"
    "tick_hz = 60\n"
    "poll_interval_ms = 25\n"
    "log_level = info\n"
    "enable_luau_watch = true\n"
    "enable_plugin_watch = false\n"
    "enable_overlay = false\n"
    "profiles_dir = profiles\n"
    "plugins_dir = plugins\n"
    "scripts_dir = scripts\n"
)

DEFAULT_CONFIG: Dict[str, Any] = {
    "tick_hz": 60,
    "poll_interval_ms": 25,
    "log_level": "info",
    "enable_luau_watch": True,
    "enable_plugin_watch": False,
    "enable_overlay": False,
    "stop_game_watchdog": False,
    "profiles_dir": "profiles",
    "plugins_dir": "plugins",
    "scripts_dir": "scripts",
    "max_scripts": 8,
    "max_source_bytes": 256 * 1024,
    "max_storage_bytes": 64 * 1024,
}

VALID_LOG_LEVELS = frozenset({"trace", "debug", "info", "warn", "error"})
LUAU_MAX_SCRIPT_COUNT = 8
LUAU_MAX_SCRIPT_BYTES = 256 * 1024
LUAU_MAX_DIRECTORY_ENTRIES = 64
LUAU_MIN_SCRIPTS = 1
LUAU_MAX_SCRIPTS_UPPER = 64
LUAU_MIN_SOURCE_BYTES = 4 * 1024
LUAU_MAX_SOURCE_BYTES_UPPER = 1024 * 1024
LUAU_MIN_STORAGE_BYTES = 4 * 1024
LUAU_MAX_STORAGE_BYTES_UPPER = 1024 * 1024
LUAU_MAX_MODULE_NAME_BYTES = 128
LUAU_MAX_MODULE_SEGMENT_BYTES = 64
LUAU_MAX_MODULE_DEPTH = 4
LUAU_LIMIT_BOUNDS: Dict[str, Tuple[int, int]] = {
    "max_scripts": (LUAU_MIN_SCRIPTS, LUAU_MAX_SCRIPTS_UPPER),
    "max_source_bytes": (LUAU_MIN_SOURCE_BYTES, LUAU_MAX_SOURCE_BYTES_UPPER),
    "max_storage_bytes": (LUAU_MIN_STORAGE_BYTES, LUAU_MAX_STORAGE_BYTES_UPPER),
}
MAX_CONFIG_BYTES = 256 * 1024
MAX_BUNDLE_FILES = 512
MAX_BUNDLE_ENTRY_BYTES = 128 * 1024 * 1024
MAX_BUNDLE_TOTAL_BYTES = 256 * 1024 * 1024
MAX_BINARY_INSPECT_BYTES = 256 * 1024 * 1024

CORE_INT_BOUNDS: Dict[str, Tuple[int, int]] = {
    "tick_hz": (1, 240),
    "poll_interval_ms": (5, 1000),
}
ALL_KNOWN_INI_KEYS: Tuple[str, ...] = (
    "tick_hz",
    "poll_interval_ms",
    "log_level",
    "enable_luau_watch",
    "enable_plugin_watch",
    "enable_overlay",
    "stop_game_watchdog",
    "profiles_dir",
    "plugins_dir",
    "scripts_dir",
    "max_scripts",
    "max_source_bytes",
    "max_storage_bytes",
)
INI_KEY_ALIAS_HINTS: Dict[str, str] = {
    "tick_rate": "tick_hz",
    "tickrate": "tick_hz",
    "tick_fps": "tick_hz",
    "poll_ms": "poll_interval_ms",
    "poll_interval": "poll_interval_ms",
    "max_script_bytes": "max_source_bytes",
    "max_script_size": "max_source_bytes",
    "script_max_bytes": "max_source_bytes",
    "max_scripts_count": "max_scripts",
    "storage_max_bytes": "max_storage_bytes",
    "overlay": "enable_overlay",
    "luau_watch": "enable_luau_watch",
    "loglevel": "log_level",
}

WINDOWS_RESERVED_NAMES = frozenset(
    {
        "con",
        "prn",
        "aux",
        "nul",
        *(f"com{i}" for i in range(1, 10)),
        *(f"lpt{i}" for i in range(1, 10)),
    }
)

MANIFEST_FILE_NAME = ".vise-manage-manifest.json"
MANIFEST_SCHEMA = "vise.manage-manifest.v1"

PRIMARY_RUNNER_EXES: Tuple[str, ...] = (
    "larp.exe",
    "larpcity.exe",
    "larp-city.exe",
    "larp-dilih.exe",
    "larpslop.exe",
    "dilih.exe",
    "vodka.exe",
    "minixs.exe",
    "jaxe.exe",
    "jaxe-cli.exe",
    "vesper.exe",
    "victory.exe",
    "revictory.exe",
    "foxhound.exe",
    "darner.exe",
    "oceandrive.exe",
    "gimzzy.exe",
    "ditto.exe",
    "xmem.exe",
    "xmem-win.exe",
    "vice.exe",
    "scarlett.exe",
)
RUNNER_EXES: Tuple[str, ...] = PRIMARY_RUNNER_EXES + ("game_scarlett_master.exe",)
LINUX_RUNNER_BINS: Tuple[str, ...] = (
    "xmem",
    "vesper",
    "victory",
    "revictory",
    "larp",
    "larpcity",
    "vodka",
    "minixs",
    "jaxe",
    "dilih",
    "darner",
    "foxhound",
    "oceandrive",
)

# Layer 1 & Layer 2 VFS limits (mirrors plugins/vise-vfs/src/vfs_index.hpp & stream_index.hpp)
VFS_MAX_LOCAL_PATH_BYTES = 250
RSC8_MAGIC = 0x38435352  # Little-endian "RSC8"
STREAM_IGNORED_EXTENSIONS = frozenset({"txt", "md", "ini"})

# Mouse & Keyboard config defaults & clamp bounds (mirrors plugins/vise-mnk/src/mnk_config.hpp)
MNK_DEFAULTS: Dict[str, Any] = {
    "enabled": True,
    "mouse_look_on_start": False,
    "sensitivity": 1.00,
    "aim_sens_mult": 0.60,
    "deadzone_comp": 0.14,
    "mouse_smoothing": 0.35,
    "invert_y": False,
    "walk_scale": 0.45,
    "mouse_wheel_enabled": False,
}
MNK_FLOAT_BOUNDS: Dict[str, Tuple[float, float]] = {
    "sensitivity": (0.10, 5.00),
    "aim_sens_mult": (0.15, 1.50),
    "deadzone_comp": (0.00, 0.35),
    "mouse_smoothing": (0.00, 0.80),
    "walk_scale": (0.20, 0.80),
}

# ---------------------------------------------------------------------------
# Path & Input Validation
# ---------------------------------------------------------------------------


class CliError(Exception):
    """User-facing CLI error."""


def is_safe_relative_subdir(value: str) -> bool:
    """Matches core/src/core_config.cpp is_safe_relative_subdir."""
    if not value:
        return False
    for ch in value:
        code = ord(ch)
        if code < 0x20 or code == 0x7F or ch == ":":
            return False
    if value[0] in ("/", "\\"):
        return False
    parts = re.split(r"[/\\]", value)
    if any(part == ".." for part in parts):
        return False
    p = Path(value)
    if p.is_absolute() or p.anchor:
        return False
    if ".." in p.parts:
        return False
    return True


def normalize_archive_relpath(raw_path: str) -> Optional[str]:
    """Validate and normalize a relative archive path; return None if unsafe."""
    if not raw_path or "\x00" in raw_path:
        return None
    normalized = raw_path.replace("\\", "/")
    # Reject drive letters or absolute paths
    if normalized.startswith("/") or re.match(r"^[A-Za-z]:", normalized):
        return None
    parts = [part for part in normalized.split("/") if part not in ("", ".")]
    if not parts:
        return None
    for part in parts:
        if part == ".." or ":" in part:
            return None
        if any(ord(c) < 0x20 or ord(c) == 0x7F for c in part):
            return None
    return "/".join(parts)


def validate_single_filename(raw_name: str, kind: str) -> str:
    """Strictly validate a plugin or script name (no path traversal or separators)."""
    name = raw_name.strip()
    if not name:
        raise CliError(f"Invalid {kind} name: name must not be empty.")
    if "\x00" in name or any(ord(c) < 0x20 or ord(c) == 0x7F for c in name):
        raise CliError(f"Invalid {kind} name '{raw_name}': control characters are not allowed.")
    if "/" in name or "\\" in name or ":" in name:
        raise CliError(
            f"Invalid {kind} name '{raw_name}': path separators and drive letters are not allowed."
        )
    if name in (".", "..", ".disabled") or ".." in name:
        raise CliError(
            f"Invalid {kind} name '{raw_name}': path traversal segments are not allowed."
        )
    if name.startswith("."):
        raise CliError(f"Invalid {kind} name '{raw_name}': hidden filenames are not allowed.")
    stem = Path(name).stem.lower()
    if name.lower() in WINDOWS_RESERVED_NAMES or stem in WINDOWS_RESERVED_NAMES:
        raise CliError(f"Invalid {kind} name '{raw_name}': reserved filename.")
    return name


def ensure_within_dir(base_dir: Path, candidate: Path) -> Path:
    """Resolve candidate and guarantee it stays strictly inside base_dir."""
    base_resolved = base_dir.resolve()
    cand_resolved = candidate.resolve()
    try:
        cand_resolved.relative_to(base_resolved)
    except ValueError as exc:
        raise CliError(f"Path '{candidate}' escapes managed directory '{base_dir}'.") from exc
    if cand_resolved == base_resolved:
        raise CliError(f"Path '{candidate}' must reference a file inside '{base_dir}'.")
    return cand_resolved


def ensure_safe_write_target(base_dir: Path, candidate: Path) -> Path:
    """Ensure candidate is strictly inside base_dir and traverses no symlinks below base_dir."""
    base_resolved = base_dir.resolve()
    if candidate.is_absolute():
        try:
            rel = candidate.relative_to(base_resolved)
        except ValueError:
            try:
                rel = candidate.relative_to(base_dir)
            except ValueError as exc:
                raise CliError(
                    f"Path '{candidate}' escapes managed directory '{base_dir}'."
                ) from exc
    else:
        rel = candidate

    if not rel.parts or ".." in rel.parts:
        raise CliError(f"Path '{candidate}' must reference a file inside '{base_dir}'.")

    cur = base_resolved
    for part in rel.parts:
        cur = cur / part
        if cur.is_symlink():
            raise CliError(
                f"Refusing to follow symlink inside managed directory: '{cur}'."
            )

    return ensure_within_dir(base_resolved, cur)


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest().lower()


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        while True:
            chunk = fh.read(65536)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest().lower()


# ---------------------------------------------------------------------------
# vise.ini Parser (mirrors core/src/core_config.cpp)
# ---------------------------------------------------------------------------


@dataclass
class ConfigParseResult:
    ok: bool = True
    file_found: bool = False
    config: Dict[str, Any] = field(default_factory=lambda: dict(DEFAULT_CONFIG))
    errors: List[str] = field(default_factory=list)
    error_details: List[Dict[str, Any]] = field(default_factory=list)
    explicit_keys: Dict[str, str] = field(default_factory=dict)
    duplicate_keys: List[Dict[str, Any]] = field(default_factory=list)
    clamped_limits: List[Dict[str, Any]] = field(default_factory=list)
    # Keys under [luau] other than the Luau limits: the core skips them, so they have no effect.
    ignored_luau_keys: List[Dict[str, Any]] = field(default_factory=list)


def _strip_inline_comment(line: str) -> str:
    for idx, ch in enumerate(line):
        if ch in ("#", ";"):
            line = line[:idx]
            break
    return line.strip(" \t\r")


def _suggest_vise_ini_key(raw_key: str) -> Optional[str]:
    lower = raw_key.lower()
    if lower in INI_KEY_ALIAS_HINTS:
        return INI_KEY_ALIAS_HINTS[lower]
    matches = difflib.get_close_matches(lower, ALL_KNOWN_INI_KEYS, n=1, cutoff=0.6)
    return matches[0] if matches else None


def parse_vise_ini_text(text: str) -> ConfigParseResult:
    result = ConfigParseResult(ok=True, file_found=True, config=dict(DEFAULT_CONFIG))

    def _add_error(kind: str, line_no: int, message: str, fix: str, key: Optional[str] = None) -> None:
        result.ok = False
        full_msg = f"line {line_no}: {message}"
        result.errors.append(full_msg)
        result.error_details.append(
            {
                "kind": kind,
                "line": line_no,
                "key": key,
                "message": full_msg,
                "fix": fix,
            }
        )

    if "\x00" in text:
        _add_error(
            "nul_byte",
            1,
            "unexpected NUL byte in config",
            "Save vise.ini as plain UTF-8 text without binary NUL bytes.",
        )
        return result

    if text.startswith("\ufeff"):
        text = text[1:]

    seen_keys: Dict[str, Tuple[int, str]] = {}
    active_section = "vise"  # Keys before any header belong to [vise], as in core_config.cpp.
    lines = text.split("\n")
    for line_no, raw_line in enumerate(lines, start=1):
        line = _strip_inline_comment(raw_line)
        if not line:
            continue

        if line.startswith("["):
            if not line.endswith("]") or len(line) < 2:
                _add_error(
                    "malformed_section",
                    line_no,
                    "malformed section header",
                    "Use a properly closed '[vise]' or '[luau]' section header in vise.ini.",
                )
                continue
            section = line[1:-1].strip(" \t\r")
            if section.lower() in ("vise", "luau"):
                active_section = section.lower()
            else:
                _add_error(
                    "unknown_section",
                    line_no,
                    f"unsupported section '[{section}]'",
                    f"Remove unsupported section '[{section}]'. vise.ini accepts [vise] for core "
                    "settings and [luau] for " + ", ".join(LUAU_LIMIT_BOUNDS) + ".",
                )
            continue

        if "=" not in line:
            _add_error(
                "syntax",
                line_no,
                "expected 'key = value'",
                "Format each entry as 'key = value' or comment it out with '#' or ';'.",
            )
            continue

        raw_key, raw_val = line.split("=", 1)
        raw_key = raw_key.strip(" \t\r")
        value = raw_val.strip(" \t\r")
        if not raw_key:
            _add_error(
                "syntax",
                line_no,
                "empty key name",
                "Provide a valid vise.ini key name before '=' or remove the line.",
            )
            continue
        if not value:
            _add_error(
                "empty_value",
                line_no,
                f"empty value for key '{raw_key}'",
                f"Assign a valid value to '{raw_key}' or remove the line to use the default.",
                key=raw_key.lower(),
            )
            continue

        key = raw_key.lower()
        if active_section == "luau" and key not in LUAU_LIMIT_BOUNDS:
            suggestion = _suggest_vise_ini_key(raw_key)
            result.ignored_luau_keys.append(
                {
                    "key": key,
                    "line": line_no,
                    "value": value,
                    "suggestion": suggestion if suggestion in LUAU_LIMIT_BOUNDS else None,
                    "core_key": key in ALL_KNOWN_INI_KEYS,
                }
            )
            continue

        if key in seen_keys:
            first_line, first_value = seen_keys[key]
            result.duplicate_keys.append(
                {
                    "key": key,
                    "first_line": first_line,
                    "line": line_no,
                    "first_value": first_value,
                    "value": value,
                }
            )
        else:
            seen_keys[key] = (line_no, value)
        result.explicit_keys[key] = value

        if key in CORE_INT_BOUNDS:
            min_v, max_v = CORE_INT_BOUNDS[key]
            if re.fullmatch(r"[+-]?\d+", value):
                parsed_int = int(value)
                if not value.isdigit() or not (min_v <= parsed_int <= max_v):
                    _add_error(
                        "out_of_range",
                        line_no,
                        f"{key}={value} is out of range [{min_v}, {max_v}]",
                        f"Set {key} in vise.ini to an integer between {min_v} and {max_v} (default {DEFAULT_CONFIG[key]}).",
                        key=key,
                    )
                else:
                    result.config[key] = parsed_int
            else:
                _add_error(
                    "invalid_type",
                    line_no,
                    f"invalid integer for {key}: '{value}' (expected integer in [{min_v}, {max_v}])",
                    f"Set {key} in vise.ini to a plain integer between {min_v} and {max_v} (default {DEFAULT_CONFIG[key]}).",
                    key=key,
                )
        elif key == "log_level":
            lower = value.lower()
            if lower not in VALID_LOG_LEVELS:
                _add_error(
                    "invalid_type",
                    line_no,
                    f"invalid log_level '{value}' (must be one of trace, debug, info, warn, error)",
                    "Set log_level in vise.ini to one of: trace, debug, info, warn, error.",
                    key=key,
                )
            else:
                result.config["log_level"] = lower
        elif key in ("enable_luau_watch", "enable_plugin_watch", "enable_overlay", "stop_game_watchdog"):
            lower = value.lower()
            if lower in ("true", "1"):
                result.config[key] = True
            elif lower in ("false", "0"):
                result.config[key] = False
            else:
                _add_error(
                    "invalid_type",
                    line_no,
                    f"invalid boolean for {key}: '{value}' (must be true, false, 1, or 0)",
                    f"Set {key} in vise.ini to true, false, 1, or 0.",
                    key=key,
                )
        elif key in ("profiles_dir", "plugins_dir", "scripts_dir"):
            if not is_safe_relative_subdir(value):
                _add_error(
                    "invalid_path",
                    line_no,
                    f"{key}='{value}' must be a safe relative subdirectory",
                    f"Set {key} to a relative folder inside the runner directory (e.g. '{DEFAULT_CONFIG[key]}').",
                    key=key,
                )
            else:
                result.config[key] = value
        elif key in LUAU_LIMIT_BOUNDS:
            min_v, max_v = LUAU_LIMIT_BOUNDS[key]
            if re.fullmatch(r"[+-]?\d+", value):
                raw_int = int(value)
                if not value.isdigit() or not (min_v <= raw_int <= max_v):
                    _add_error(
                        "out_of_range",
                        line_no,
                        f"{key}={value} is out of range [{min_v}, {max_v}]",
                        f"Set {key} in vise.ini to an integer in [{min_v}, {max_v}] (default {DEFAULT_CONFIG[key]}).",
                        key=key,
                    )
                    if value.isdigit():
                        clamped_val = max(min_v, min(max_v, raw_int))
                        result.config[key] = clamped_val
                        result.clamped_limits.append(
                            {
                                "key": key,
                                "line": line_no,
                                "configured": raw_int,
                                "clamped": clamped_val,
                                "min": min_v,
                                "max": max_v,
                            }
                        )
                else:
                    result.config[key] = raw_int
            else:
                _add_error(
                    "invalid_type",
                    line_no,
                    f"invalid integer for {key}: '{value}' (expected integer in [{min_v}, {max_v}])",
                    f"Set {key} in vise.ini to a plain integer in [{min_v}, {max_v}] (default {DEFAULT_CONFIG[key]}).",
                    key=key,
                )
        else:
            suggestion = _suggest_vise_ini_key(raw_key)
            if suggestion:
                fix_hint = f"Replace unknown key '{raw_key}' with '{suggestion}' in vise.ini."
            else:
                fix_hint = (
                    f"Remove unknown key '{raw_key}' from vise.ini (valid keys: "
                    + ", ".join(ALL_KNOWN_INI_KEYS)
                    + ")."
                )
            _add_error(
                "unknown_key",
                line_no,
                f"unknown key '{raw_key}'",
                fix_hint,
                key=key,
            )

    return result


def load_vise_ini(path: Path) -> ConfigParseResult:
    if not path.exists() and not path.is_symlink():
        return ConfigParseResult(ok=True, file_found=False, config=dict(DEFAULT_CONFIG))
    if path.is_symlink() and not path.exists():
        msg = "vise.ini is a broken symlink"
        return ConfigParseResult(
            ok=False,
            file_found=True,
            config=dict(DEFAULT_CONFIG),
            errors=[msg],
            error_details=[
                {
                    "kind": "broken_symlink",
                    "line": 0,
                    "key": None,
                    "message": msg,
                    "fix": "Remove the broken vise.ini symlink or regenerate it with 'vise-manage install --force-config'.",
                }
            ],
        )
    if not path.is_file():
        msg = "vise.ini path is not a regular file"
        return ConfigParseResult(
            ok=False,
            file_found=True,
            config=dict(DEFAULT_CONFIG),
            errors=[msg],
            error_details=[
                {
                    "kind": "not_regular_file",
                    "line": 0,
                    "key": None,
                    "message": msg,
                    "fix": "Ensure vise.ini is a regular UTF-8 text file.",
                }
            ],
        )
    size = path.stat().st_size
    if size > MAX_CONFIG_BYTES:
        msg = f"vise.ini exceeds maximum allowed size ({MAX_CONFIG_BYTES} bytes)"
        return ConfigParseResult(
            ok=False,
            file_found=True,
            config=dict(DEFAULT_CONFIG),
            errors=[msg],
            error_details=[
                {
                    "kind": "file_size",
                    "line": 0,
                    "key": None,
                    "message": msg,
                    "fix": f"Trim vise.ini below {MAX_CONFIG_BYTES:,} bytes.",
                }
            ],
        )
    raw_bytes = path.read_bytes()
    if b"\x00" in raw_bytes:
        return parse_vise_ini_text("\x00")
    text = raw_bytes.decode("utf-8", errors="replace")
    return parse_vise_ini_text(text)


def enforce_safe_default_vise_ini(raw_bytes: Optional[bytes]) -> bytes:
    """Ensure a newly installed vise.ini is valid and has enable_overlay = false."""
    if raw_bytes is None:
        return DEFAULT_VISE_INI.encode("utf-8")

    text = raw_bytes.decode("utf-8", errors="replace")
    parsed = parse_vise_ini_text(text)
    if not parsed.ok:
        return DEFAULT_VISE_INI.encode("utf-8")

    has_duplicate_overlay = any(d["key"] == "enable_overlay" for d in parsed.duplicate_keys)
    if (
        "enable_overlay" in parsed.explicit_keys
        and parsed.config["enable_overlay"] is False
        and not has_duplicate_overlay
    ):
        normalized = text.replace("\r\n", "\n")
        if not normalized.endswith("\n"):
            normalized += "\n"
        return normalized.encode("utf-8")

    # Rebuild/patch cleanly so a single enable_overlay = false is guaranteed.
    lines = text.replace("\r\n", "\n").splitlines()
    out_lines: List[str] = []
    replaced = False
    for line in lines:
        stripped = _strip_inline_comment(line)
        if "=" in stripped and not stripped.startswith("["):
            k = stripped.split("=", 1)[0].strip().lower()
            if k == "enable_overlay":
                if not replaced:
                    out_lines.append("enable_overlay = false")
                    replaced = True
                continue
        out_lines.append(line)
    if not replaced:
        out_lines.append("enable_overlay = false")
    return ("\n".join(out_lines) + "\n").encode("utf-8")


# ---------------------------------------------------------------------------
# Pure-Python PE64 & ELF64 Binary Inspector
# ---------------------------------------------------------------------------


@dataclass
class BinaryInfo:
    format: str  # "PE64", "ELF64", "UNKNOWN"
    valid: bool
    arch: str
    error: Optional[str] = None
    exports: List[str] = field(default_factory=list)

    @property
    def exports_vise_plugin_init(self) -> bool:
        return "vise_plugin_init" in self.exports

    @property
    def exports_vise_plugin_shutdown(self) -> bool:
        return "vise_plugin_shutdown" in self.exports

    @property
    def exports_vise_luau_watch(self) -> bool:
        return "vise_luau_watch_directory" in self.exports

    @property
    def exports_vise_core_bootstrap(self) -> bool:
        return (
            "vise_core_bootstrap" in self.exports
            or "vise_core_bootstrap_utf8" in self.exports
        )


def _read_c_string(data: bytes, offset: int, max_len: int = 512) -> Optional[str]:
    if offset < 0 or offset >= len(data):
        return None
    end = data.find(b"\x00", offset, min(len(data), offset + max_len))
    if end == -1:
        return None
    return data[offset:end].decode("ascii", errors="replace")


def _rva_to_offset(rva: int, sections: Sequence[Tuple[int, int, int, int]]) -> Optional[int]:
    for virt_addr, virt_size, raw_ptr, raw_size in sections:
        span = max(virt_size, raw_size)
        if virt_addr <= rva < virt_addr + span:
            file_off = raw_ptr + (rva - virt_addr)
            if file_off < raw_ptr + raw_size:
                return file_off
    return None


def inspect_pe64_bytes(data: bytes) -> BinaryInfo:
    if len(data) < 64 or data[:2] != b"MZ":
        return BinaryInfo(format="UNKNOWN", valid=False, arch="unknown", error="missing MZ header")

    e_lfanew = struct.unpack_from("<I", data, 60)[0]
    if e_lfanew < 64 or e_lfanew + 24 > len(data):
        return BinaryInfo(
            format="PE64", valid=False, arch="unknown", error=f"invalid PE offset ({e_lfanew})"
        )
    if data[e_lfanew : e_lfanew + 4] != b"PE\x00\x00":
        return BinaryInfo(format="PE64", valid=False, arch="unknown", error="missing PE signature")

    coff_off = e_lfanew + 4
    machine, num_sections, _, _, _, opt_header_size, _ = struct.unpack_from(
        "<HHIIIHH", data, coff_off
    )
    if machine != 0x8664:
        return BinaryInfo(
            format="PE64",
            valid=False,
            arch=f"0x{machine:04X}",
            error=f"not x86_64 PE image (machine=0x{machine:04X})",
        )

    opt_off = coff_off + 20
    if opt_header_size < 112 or opt_off + opt_header_size > len(data):
        return BinaryInfo(
            format="PE64", valid=False, arch="x86_64", error="truncated PE optional header"
        )

    opt_magic = struct.unpack_from("<H", data, opt_off)[0]
    if opt_magic != 0x020B:
        return BinaryInfo(
            format="PE64",
            valid=False,
            arch="x86_64",
            error=f"not PE32+ image (magic=0x{opt_magic:04X})",
        )

    num_rva_and_sizes = struct.unpack_from("<I", data, opt_off + 108)[0]
    export_rva = 0
    export_size = 0
    if num_rva_and_sizes >= 1 and opt_header_size >= 120:
        export_rva, export_size = struct.unpack_from("<II", data, opt_off + 112)

    sec_off = opt_off + opt_header_size
    sections: List[Tuple[int, int, int, int]] = []
    for i in range(num_sections):
        entry_off = sec_off + i * 40
        if entry_off + 40 > len(data):
            break
        virt_size, virt_addr, raw_size, raw_ptr = struct.unpack_from(
            "<IIII", data, entry_off + 8
        )
        sections.append((virt_addr, virt_size, raw_ptr, raw_size))

    exports: List[str] = []
    if export_rva and export_size:
        exp_off = _rva_to_offset(export_rva, sections)
        if exp_off is not None and exp_off + 40 <= len(data):
            num_names = struct.unpack_from("<I", data, exp_off + 24)[0]
            addr_of_names_rva = struct.unpack_from("<I", data, exp_off + 32)[0]
            names_off = _rva_to_offset(addr_of_names_rva, sections)
            if names_off is not None:
                # Cap iteration defensively against corrupt headers
                limit = min(num_names, 65536)
                for idx in range(limit):
                    ptr_off = names_off + idx * 4
                    if ptr_off + 4 > len(data):
                        break
                    name_rva = struct.unpack_from("<I", data, ptr_off)[0]
                    name_file_off = _rva_to_offset(name_rva, sections)
                    if name_file_off is None:
                        continue
                    sym = _read_c_string(data, name_file_off)
                    if sym:
                        exports.append(sym)

    return BinaryInfo(format="PE64", valid=True, arch="x86_64", exports=exports)


def inspect_elf64_bytes(data: bytes) -> BinaryInfo:
    if len(data) < 64 or data[:4] != b"\x7fELF":
        return BinaryInfo(
            format="UNKNOWN", valid=False, arch="unknown", error="missing ELF magic"
        )

    ei_class = data[4]
    ei_data = data[5]
    if ei_class != 2:
        return BinaryInfo(
            format="ELF64", valid=False, arch="unknown", error=f"not ELF64 (class={ei_class})"
        )
    if ei_data != 1:
        return BinaryInfo(
            format="ELF64",
            valid=False,
            arch="unknown",
            error=f"not little-endian ELF64 (data={ei_data})",
        )

    e_type, e_machine = struct.unpack_from("<HH", data, 16)
    if e_machine != 62:  # EM_X86_64
        return BinaryInfo(
            format="ELF64",
            valid=False,
            arch=f"machine={e_machine}",
            error=f"not x86_64 ELF64 (e_machine={e_machine})",
        )
    if e_type != 3:  # ET_DYN
        return BinaryInfo(
            format="ELF64",
            valid=False,
            arch="x86_64",
            error=f"not ELF shared object (e_type={e_type}, expected ET_DYN=3)",
        )

    e_phoff, e_shoff = struct.unpack_from("<QQ", data, 32)
    e_phentsize, e_phnum, e_shentsize, e_shnum = struct.unpack_from("<HHHH", data, 54)

    exports: List[str] = []

    # Primary path: parse SHT_DYNSYM (11) section headers
    if e_shoff and e_shnum and e_shentsize >= 64:
        shdrs: List[Tuple[int, int, int, int, int]] = []
        for idx in range(min(e_shnum, 4096)):
            off = e_shoff + idx * e_shentsize
            if off + 64 > len(data):
                break
            sh_type = struct.unpack_from("<I", data, off + 4)[0]
            sh_offset, sh_size = struct.unpack_from("<QQ", data, off + 24)
            sh_link = struct.unpack_from("<I", data, off + 40)[0]
            sh_entsize = struct.unpack_from("<Q", data, off + 56)[0]
            shdrs.append((sh_type, sh_offset, sh_size, sh_link, sh_entsize))

        for sh_type, sh_offset, sh_size, sh_link, sh_entsize in shdrs:
            if sh_type != 11:  # SHT_DYNSYM
                continue
            if sh_link >= len(shdrs):
                continue
            _, str_off, str_size, _, _ = shdrs[sh_link]
            if str_off + str_size > len(data):
                continue
            strtab = data[str_off : str_off + str_size]
            entsize = sh_entsize if sh_entsize >= 24 else 24
            count = min(sh_size // entsize, 65536)
            for s_idx in range(count):
                sym_off = sh_offset + s_idx * entsize
                if sym_off + 24 > len(data):
                    break
                st_name, st_info, _, st_shndx = struct.unpack_from("<IBBH", data, sym_off)
                st_bind = st_info >> 4
                # Defined global (1) or weak (2) symbol
                if st_shndx == 0 or st_bind not in (1, 2):
                    continue
                sym = _read_c_string(strtab, st_name)
                if sym:
                    exports.append(sym)

    # Fallback path: if section headers stripped, walk PT_DYNAMIC
    if not exports and e_phoff and e_phnum and e_phentsize >= 56:
        loads: List[Tuple[int, int, int]] = []  # (p_vaddr, p_offset, p_filesz)
        dyn_off = None
        dyn_size = 0
        for idx in range(min(e_phnum, 1024)):
            off = e_phoff + idx * e_phentsize
            if off + 56 > len(data):
                break
            p_type = struct.unpack_from("<I", data, off)[0]
            p_offset, p_vaddr, _, p_filesz = struct.unpack_from("<QQQQ", data, off + 8)
            if p_type == 1:  # PT_LOAD
                loads.append((p_vaddr, p_offset, p_filesz))
            elif p_type == 2:  # PT_DYNAMIC
                dyn_off = p_offset
                dyn_size = p_filesz

        def vaddr_to_off(vaddr: int) -> Optional[int]:
            for pv, po, pfs in loads:
                if pv <= vaddr < pv + pfs:
                    return po + (vaddr - pv)
            return None

        if dyn_off is not None and dyn_off + dyn_size <= len(data):
            dt_strtab = None
            dt_symtab = None
            dt_strsz = None
            dt_syment = 24
            dt_hash = None
            for off in range(dyn_off, dyn_off + dyn_size - 15, 16):
                d_tag, d_val = struct.unpack_from("<qQ", data, off)
                if d_tag == 0:
                    break
                if d_tag == 5:  # DT_STRTAB
                    dt_strtab = d_val
                elif d_tag == 6:  # DT_SYMTAB
                    dt_symtab = d_val
                elif d_tag == 10:  # DT_STRSZ
                    dt_strsz = d_val
                elif d_tag == 11:  # DT_SYMENT
                    dt_syment = d_val or 24
                elif d_tag == 4:  # DT_HASH
                    dt_hash = d_val

            if dt_strtab is not None and dt_symtab is not None and dt_strsz:
                str_off = vaddr_to_off(dt_strtab)
                sym_off = vaddr_to_off(dt_symtab)
                if str_off is not None and sym_off is not None and str_off + dt_strsz <= len(data):
                    strtab = data[str_off : str_off + dt_strsz]
                    nchain = 0
                    if dt_hash is not None:
                        h_off = vaddr_to_off(dt_hash)
                        if h_off is not None and h_off + 8 <= len(data):
                            _, nchain = struct.unpack_from("<II", data, h_off)
                    if nchain == 0 and str_off > sym_off:
                        nchain = (str_off - sym_off) // dt_syment
                    for s_idx in range(min(nchain, 65536)):
                        cur = sym_off + s_idx * dt_syment
                        if cur + 24 > len(data):
                            break
                        st_name, st_info, _, st_shndx = struct.unpack_from("<IBBH", data, cur)
                        st_bind = st_info >> 4
                        if st_shndx == 0 or st_bind not in (1, 2):
                            continue
                        sym = _read_c_string(strtab, st_name)
                        if sym:
                            exports.append(sym)

    return BinaryInfo(format="ELF64", valid=True, arch="x86_64", exports=exports)


def inspect_binary_file(path: Path) -> BinaryInfo:
    try:
        st = path.stat()
        if st.st_size > MAX_BINARY_INSPECT_BYTES:
            return BinaryInfo(
                format="UNKNOWN",
                valid=False,
                arch="unknown",
                error=f"binary exceeds maximum inspection size ({MAX_BINARY_INSPECT_BYTES} bytes)",
            )
        data = path.read_bytes()
    except OSError as exc:
        return BinaryInfo(format="UNKNOWN", valid=False, arch="unknown", error=str(exc))

    if len(data) == 0:
        return BinaryInfo(
            format="EMPTY",
            valid=False,
            arch="unknown",
            error="zero-byte binary file",
        )
    if data[:2] == b"MZ":
        return inspect_pe64_bytes(data)
    if data[:4] == b"\x7fELF":
        return inspect_elf64_bytes(data)
    return BinaryInfo(
        format="UNKNOWN",
        valid=False,
        arch="unknown",
        error="unrecognized binary magic (expected PE64 'MZ' or ELF64 '\\x7fELF')",
    )


# ---------------------------------------------------------------------------
# Platform Detection
# ---------------------------------------------------------------------------


def detect_platform(
    requested: str,
    target_dir: Optional[Path] = None,
    bundle_paths: Optional[Iterable[str]] = None,
) -> str:
    if requested in ("windows", "linux"):
        return requested

    if target_dir is not None and target_dir.is_dir():
        win_hints = (
            (target_dir / "vise_core.dll").is_file()
            or (target_dir / "xinput1_4.dll").is_file()
            or (target_dir / "xinput1_4.dll.off").is_file()
            or (target_dir / "victory.exe").is_file()
            or any(target_dir.glob("*.exe"))
            or any((target_dir / "plugins").glob("*.asi"))
        )
        linux_hints = (
            (target_dir / "libvise_core.so").is_file()
            or (target_dir / "xmem").is_file()
            or any((target_dir / "plugins").glob("*.so"))
        )
        if win_hints and not linux_hints:
            return "windows"
        if linux_hints and not win_hints:
            return "linux"

    if bundle_paths is not None:
        paths = list(bundle_paths)
        has_win = any(
            p.lower() in ("vise_core.dll", "xinput1_4.dll") or p.lower().endswith(".asi")
            for p in paths
        )
        has_linux = any(
            p == "libvise_core.so" or p.endswith(".so")
            for p in paths
        )
        if has_win and not has_linux:
            return "windows"
        if has_linux and not has_win:
            return "linux"

    return "windows" if os.name == "nt" else "linux"


# ---------------------------------------------------------------------------
# vise.log Parser & Actionable Fix Recommendations
# ---------------------------------------------------------------------------

RE_BOOTSTRAP = re.compile(
    r"^(?:\[INFO\]\s+)?(?:vise_core|libvise_core\.so)\s+bootstrap started;\s+root=(.+)$"
)
RE_MATCHED_IMAGE = re.compile(
    r"matched target image(?:\s+via\s+/proc/self/maps)?:\s*"
    r"build='([^']+)'\s+executable='([^']+)'\s+base=(0x[0-9A-Fa-f]+)"
    r"(?:\s+image_size=(\d+))?(?:\s+coff_timestamp=(0x[0-9A-Fa-f]+))?"
)
RE_NATIVE_VERIFY = re.compile(
    r"live native handler verification:\s*verified=(\d+),\s*skipped=(\d+)"
)
RE_NATIVE_DISCOVERY = re.compile(
    r"live native discovery complete:\s*named=(\d+),\s*pdata_total=(\d+),\s*total_registered=(\d+)"
)
RE_NATIVE_REGISTRY = re.compile(r"native registry attached to core\s*\(count=(\d+)\)")
RE_LOADED_PLUGIN = re.compile(r"loaded plugin\s+'([^']+)'")
RE_PLUGIN_SUMMARY = re.compile(
    r"plugin directory load complete:\s*loaded=(\d+),\s*failed=(\d+)"
)
RE_LUAU_WATCH_ACTIVE = re.compile(r"luau directory watch active:\s*'([^']+)'")
RE_LUAU_WATCH_SKIPPED = re.compile(r"luau directory watch skipped;\s*(.+)")
RE_HOOK_INSTALLED = re.compile(
    r"script-thread inline hook installed at\s+(0x[0-9A-Fa-f]+)\s*"
    r"\(rva=(0x[0-9A-Fa-f]+),\s*patch_len=(\d+)\)"
)
RE_HOOK_SKIPPED = re.compile(r"script-thread inline hook skipped\s*\((.+)\)")
RE_HOOK_UNINSTALLED = re.compile(r"script-thread inline hook uninstalled")
RE_OVERLAY_STATUS = re.compile(r"DX12 ImGui overlay\s+(.+)")


def suggest_fix_for_log_line(level: str, message: str) -> str:
    low = message.lower()
    if "vise.ini" in low or "config" in low:
        return "Check vise.ini syntax/keys or regenerate a clean config with 'vise-manage install --force-config'."
    if "script-thread inline hook skipped" in low:
        return (
            "Verify runner W^X/SELinux permissions and ensure nothing else patched RVA 0x03DE2550; "
            "VISE fell back to its worker tick loop."
        )
    if "luau directory watch skipped" in low:
        return "Create the scripts/ directory as a regular folder (not a symlink) and ensure enable_luau_watch = true."
    if "profile" in low or "native map" in low:
        return "Verify profiles/1.0.2.1.json and profiles/natives.1.0.2.1.json or reinstall profiles via 'vise-manage install'."
    if "vise_plugin_init" in low or "abi" in low or "plugin" in low or "failed to load" in low:
        return (
            "Rebuild the failing plugin against VISE C ABI 1.1 or temporarily disable it with "
            "'vise-manage plugins disable <name> --target <runner_dir>'."
        )
    if "1.0.2.1" in low:
        return "Verify profiles/1.0.2.1.json and profiles/natives.1.0.2.1.json or reinstall profiles via 'vise-manage install'."
    if "vise_linux_skip_tls_check" in low:
        return "Unset VISE_LINUX_SKIP_TLS_CHECK unless your Linux runner uses a non-standard %gs TLS layout."
    if "overlay" in low or "dx12" in low:
        return "Set enable_overlay = false in vise.ini to disable the opt-in DX12 ImGui overlay."
    if level == "ERROR":
        return "Inspect vise.log around this error and verify installed core binaries, plugins, and profiles."
    return "Review this warning in vise.log to confirm it is expected for your runner setup."


def parse_vise_log(path: Path) -> Dict[str, Any]:
    info: Dict[str, Any] = {
        "exists": path.is_file(),
        "path": str(path),
        "line_count": 0,
        "bootstrap_root": None,
        "matched_image": None,
        "verified_natives": None,
        "skipped_natives": None,
        "pdata_natives": None,
        "total_registered_natives": None,
        "loaded_plugins": [],
        "plugin_load_counts": None,
        "luau_watch": {"status": "not_observed", "path": None, "detail": None},
        "script_thread_hook": {
            "status": "not_observed",
            "address": None,
            "rva": None,
            "patch_len": None,
            "detail": None,
        },
        "overlay_status": None,
        "warnings": [],
        "errors": [],
    }
    if not path.is_file():
        return info

    text = path.read_text(encoding="utf-8", errors="replace")
    lines = text.splitlines()
    info["line_count"] = len(lines)

    for idx, raw_line in enumerate(lines, start=1):
        line = raw_line.strip()
        if not line:
            continue

        level = "INFO"
        body = line
        m_lvl = re.match(r"^\[(TRACE|DEBUG|INFO|WARN|ERROR)\]\s*(.*)$", line)
        if m_lvl:
            level = m_lvl.group(1)
            body = m_lvl.group(2)

        if level == "ERROR":
            info["errors"].append(
                {
                    "line": idx,
                    "message": body,
                    "fix": suggest_fix_for_log_line("ERROR", body),
                }
            )
        elif level == "WARN":
            info["warnings"].append(
                {
                    "line": idx,
                    "message": body,
                    "fix": suggest_fix_for_log_line("WARN", body),
                }
            )

        m = RE_BOOTSTRAP.match(line)
        if m:
            info["bootstrap_root"] = m.group(1).strip()
            continue

        m = RE_MATCHED_IMAGE.search(body)
        if m:
            info["matched_image"] = {
                "build": m.group(1),
                "executable": m.group(2),
                "base": m.group(3),
                "image_size": int(m.group(4)) if m.group(4) else None,
                "coff_timestamp": m.group(5),
            }
            continue

        m = RE_NATIVE_VERIFY.search(body)
        if m:
            info["verified_natives"] = int(m.group(1))
            info["skipped_natives"] = int(m.group(2))
            continue

        m = RE_NATIVE_DISCOVERY.search(body)
        if m:
            info["pdata_natives"] = int(m.group(2))
            info["total_registered_natives"] = int(m.group(3))
            if info["verified_natives"] is None:
                info["verified_natives"] = int(m.group(1))
            continue

        m = RE_NATIVE_REGISTRY.search(body)
        if m and info["total_registered_natives"] is None:
            info["total_registered_natives"] = int(m.group(1))
            continue

        m = RE_LOADED_PLUGIN.search(body)
        if m:
            plugin_name = m.group(1)
            if plugin_name not in info["loaded_plugins"]:
                info["loaded_plugins"].append(plugin_name)
            continue

        m = RE_PLUGIN_SUMMARY.search(body)
        if m:
            info["plugin_load_counts"] = {
                "loaded": int(m.group(1)),
                "failed": int(m.group(2)),
            }
            continue

        m = RE_LUAU_WATCH_ACTIVE.search(body)
        if m:
            info["luau_watch"] = {"status": "active", "path": m.group(1), "detail": None}
            continue

        m = RE_LUAU_WATCH_SKIPPED.search(body)
        if m:
            info["luau_watch"] = {"status": "skipped", "path": None, "detail": m.group(1)}
            continue

        m = RE_HOOK_INSTALLED.search(body)
        if m:
            info["script_thread_hook"] = {
                "status": "installed",
                "address": m.group(1),
                "rva": m.group(2),
                "patch_len": int(m.group(3)),
                "detail": None,
            }
            continue

        m = RE_HOOK_SKIPPED.search(body)
        if m:
            info["script_thread_hook"] = {
                "status": "skipped",
                "address": None,
                "rva": None,
                "patch_len": None,
                "detail": m.group(1),
            }
            continue

        if RE_HOOK_UNINSTALLED.search(body):
            if info["script_thread_hook"]["status"] == "not_observed":
                info["script_thread_hook"]["status"] = "uninstalled"
            else:
                info["script_thread_hook"]["detail"] = "cleanly uninstalled on exit"
            continue

        m = RE_OVERLAY_STATUS.search(body)
        if m:
            info["overlay_status"] = m.group(1)

    return info


LOG_TAIL_BYTES = 64 * 1024
RE_LOG_RUNTIME_FAULT = re.compile(r"\[ERROR\]|\b(?:SEH|fault(?:ed|s)?|exception|unhandled)\b", re.IGNORECASE)


def scan_vise_log_runtime_faults(path: Path) -> Dict[str, Any]:
    """Tail-scan vise.log for runtime fault lines. Missing logs are non-fatal."""
    info: Dict[str, Any] = {
        "exists": path.is_file(),
        "path": str(path),
        "scanned_bytes": 0,
        "fault_count": 0,
        "last_snippet": None,
    }
    if not path.is_file():
        return info
    try:
        size = path.stat().st_size
        with path.open("rb") as fh:
            if size > LOG_TAIL_BYTES:
                fh.seek(size - LOG_TAIL_BYTES)
            raw = fh.read(LOG_TAIL_BYTES)
        if size > LOG_TAIL_BYTES:
            nl = raw.find(b"\n")
            if nl != -1:
                raw = raw[nl + 1 :]
        info["scanned_bytes"] = len(raw)
        text = raw.decode("utf-8", errors="replace")
    except OSError as exc:
        info["error"] = str(exc)
        return info

    last: Optional[str] = None
    count = 0
    for raw_line in text.splitlines():
        line = raw_line.strip()
        if line and RE_LOG_RUNTIME_FAULT.search(line):
            count += 1
            last = line
    info["fault_count"] = count
    if last is not None and len(last) > 180:
        last = last[:177] + "..."
    info["last_snippet"] = last
    return info


# ---------------------------------------------------------------------------
# Bundle Loading (Directory, ZIP, TAR.GZ) & Safe Installer
# ---------------------------------------------------------------------------


def _strip_single_top_dir(entries: Dict[str, bytes]) -> Dict[str, bytes]:
    """Strip a single wrapper folder like 'VISE-Runner-Bundle-0.1.0-windows-x64/' if present."""
    if not entries:
        return entries
    first_segments = {rel.split("/", 1)[0] for rel in entries}
    if len(first_segments) == 1 and all("/" in rel for rel in entries):
        top = next(iter(first_segments))
        if top.lower() not in ("plugins", "profiles", "scripts", "licenses"):
            prefix = top + "/"
            return {rel[len(prefix) :]: data for rel, data in entries.items()}
    return entries


def _read_bounded_stream(
    stream: Any,
    max_entry_bytes: int,
    remaining_total_bytes: int,
    entry_label: str,
) -> bytes:
    limit = min(max_entry_bytes, remaining_total_bytes)
    chunks: List[bytes] = []
    read_total = 0
    while True:
        chunk = stream.read(min(65536, limit - read_total + 1))
        if not chunk:
            break
        read_total += len(chunk)
        if read_total > max_entry_bytes:
            raise CliError(
                f"Bundle entry '{entry_label}' exceeds maximum allowed size ({max_entry_bytes} bytes)."
            )
        if read_total > remaining_total_bytes:
            raise CliError(
                f"Bundle total uncompressed size exceeds maximum allowed limit ({MAX_BUNDLE_TOTAL_BYTES} bytes)."
            )
        chunks.append(chunk)
    return b"".join(chunks)


def _record_bundle_entry(
    entries: Dict[str, bytes],
    seen_lower: Dict[str, str],
    rel: str,
    payload: bytes,
    source_label: str,
) -> None:
    if len(entries) >= MAX_BUNDLE_FILES:
        raise CliError(
            f"{source_label} exceeds maximum allowed file count ({MAX_BUNDLE_FILES})."
        )
    low = rel.lower()
    if low in seen_lower:
        raise CliError(
            f"Duplicate or case-colliding entry in {source_label}: "
            f"'{rel}' conflicts with '{seen_lower[low]}'."
        )
    seen_lower[low] = rel
    entries[rel] = payload


def load_bundle_from_zip(zip_path: Path) -> Dict[str, bytes]:
    entries: Dict[str, bytes] = {}
    seen_lower: Dict[str, str] = {}
    total_bytes = 0
    try:
        with zipfile.ZipFile(zip_path, "r") as zf:
            for info in zf.infolist():
                if info.is_dir():
                    continue
                # Reject symlinks and special Unix file types stored in ZIP external_attr
                unix_mode = (info.external_attr >> 16) & 0xFFFF
                if stat.S_ISLNK(unix_mode):
                    raise CliError(f"Unsafe symlink entry in ZIP archive: '{info.filename}'")
                if (
                    stat.S_ISFIFO(unix_mode)
                    or stat.S_ISCHR(unix_mode)
                    or stat.S_ISBLK(unix_mode)
                    or stat.S_ISSOCK(unix_mode)
                ):
                    raise CliError(f"Unsafe special file entry in ZIP archive: '{info.filename}'")
                rel = normalize_archive_relpath(info.filename)
                if rel is None:
                    raise CliError(
                        f"Unsafe path traversal or absolute entry in ZIP archive: '{info.filename}'"
                    )
                if info.file_size > MAX_BUNDLE_ENTRY_BYTES:
                    raise CliError(
                        f"Bundle entry '{info.filename}' exceeds maximum allowed size ({MAX_BUNDLE_ENTRY_BYTES} bytes)."
                    )
                with zf.open(info, "r") as fh:
                    payload = _read_bounded_stream(
                        fh,
                        MAX_BUNDLE_ENTRY_BYTES,
                        MAX_BUNDLE_TOTAL_BYTES - total_bytes,
                        info.filename,
                    )
                total_bytes += len(payload)
                _record_bundle_entry(entries, seen_lower, rel, payload, "ZIP archive")
    except CliError:
        raise
    except (zipfile.BadZipFile, zipfile.LargeZipFile, zlib.error, EOFError, OSError) as exc:
        raise CliError(f"Failed to read ZIP bundle '{zip_path}': {exc}") from exc
    return _strip_single_top_dir(entries)


def load_bundle_from_tar(tar_path: Path) -> Dict[str, bytes]:
    entries: Dict[str, bytes] = {}
    seen_lower: Dict[str, str] = {}
    total_bytes = 0
    try:
        with tarfile.open(tar_path, "r:*") as tf:
            for member in tf.getmembers():
                if member.isdir():
                    continue
                if member.issym() or member.islnk():
                    raise CliError(f"Unsafe link entry in tar archive: '{member.name}'")
                if member.isdev() or member.isfifo() or member.ischr() or member.isblk():
                    raise CliError(f"Unsafe special file entry in tar archive: '{member.name}'")
                if not member.isfile():
                    continue
                rel = normalize_archive_relpath(member.name)
                if rel is None:
                    raise CliError(
                        f"Unsafe path traversal or absolute entry in tar archive: '{member.name}'"
                    )
                if member.size > MAX_BUNDLE_ENTRY_BYTES:
                    raise CliError(
                        f"Bundle entry '{member.name}' exceeds maximum allowed size ({MAX_BUNDLE_ENTRY_BYTES} bytes)."
                    )
                fh = tf.extractfile(member)
                if fh is None:
                    continue
                with fh:
                    payload = _read_bounded_stream(
                        fh,
                        MAX_BUNDLE_ENTRY_BYTES,
                        MAX_BUNDLE_TOTAL_BYTES - total_bytes,
                        member.name,
                    )
                total_bytes += len(payload)
                _record_bundle_entry(entries, seen_lower, rel, payload, "tar archive")
    except CliError:
        raise
    except (tarfile.TarError, EOFError, OSError) as exc:
        raise CliError(f"Failed to read tar bundle '{tar_path}': {exc}") from exc
    return _strip_single_top_dir(entries)


def load_bundle_from_dir(dir_path: Path) -> Dict[str, bytes]:
    entries: Dict[str, bytes] = {}
    seen_lower: Dict[str, str] = {}
    total_bytes = 0
    root = dir_path.resolve()
    try:
        for item in sorted(root.rglob("*")):
            if item.is_symlink():
                raise CliError(f"Refusing to read symlink from bundle directory: '{item}'")
            if not item.is_file():
                continue
            rel = item.relative_to(root).as_posix()
            norm = normalize_archive_relpath(rel)
            if norm is None:
                raise CliError(f"Unsafe path in bundle directory: '{rel}'")
            size = item.stat().st_size
            if size > MAX_BUNDLE_ENTRY_BYTES:
                raise CliError(
                    f"Bundle entry '{rel}' exceeds maximum allowed size ({MAX_BUNDLE_ENTRY_BYTES} bytes)."
                )
            if total_bytes + size > MAX_BUNDLE_TOTAL_BYTES:
                raise CliError(
                    f"Bundle total uncompressed size exceeds maximum allowed limit ({MAX_BUNDLE_TOTAL_BYTES} bytes)."
                )
            payload = item.read_bytes()
            total_bytes += len(payload)
            _record_bundle_entry(entries, seen_lower, norm, payload, "bundle directory")
    except CliError:
        raise
    except OSError as exc:
        raise CliError(f"Failed to read bundle directory '{dir_path}': {exc}") from exc
    return _strip_single_top_dir(entries)


def discover_default_bundle(platform: str) -> Dict[str, bytes]:
    """Auto-discover a built bundle or repo build tree when --bundle is omitted."""
    repo_root = Path(__file__).resolve().parent.parent
    entries: Dict[str, bytes] = {}

    # 1. Prefer packaged runner bundle archive if present under build*/dist/
    dist_patterns = (
        ["VISE-Runner-Bundle-*-windows-x64.zip"]
        if platform == "windows"
        else ["VISE-Linux-Runner-Bundle-*-linux-x64.tar.gz"]
    )
    for build_candidate in ("build", "build/luau-x64", "build-linux", "build-release"):
        dist_dir = repo_root / build_candidate / "dist"
        if not dist_dir.is_dir():
            continue
        for pat in dist_patterns:
            matches = sorted(dist_dir.glob(pat))
            if matches:
                archive = matches[-1]
                if archive.suffix == ".zip":
                    return load_bundle_from_zip(archive)
                return load_bundle_from_tar(archive)

    # 2. Otherwise assemble from build tree + repo profiles/
    if platform == "windows":
        search_roots = [
            repo_root / "build",
            repo_root / "build" / "luau-x64",
            repo_root / "build-release",
        ]
        for bdir in search_roots:
            for cfg in ("Release", "Debug"):
                core_dll = bdir / "core" / cfg / "vise_core.dll"
                if not core_dll.is_file():
                    continue
                entries["vise_core.dll"] = core_dll.read_bytes()
                proxy_dll = bdir / "adapters" / "xinput1_4" / cfg / "xinput1_4.dll"
                if proxy_dll.is_file():
                    entries["xinput1_4.dll"] = proxy_dll.read_bytes()
                for plugin_rel, sub in (
                    ("plugins/vise-menu.asi", Path("plugins/vise-menu") / cfg / "vise-menu.asi"),
                    ("plugins/vise-vfs.asi", Path("plugins/vise-vfs") / cfg / "vise-vfs.asi"),
                    ("plugins/vise-mnk.asi", Path("plugins/vise-mnk") / cfg / "vise-mnk.asi"),
                    ("plugins/vise-luau.asi", Path("plugins/luau") / cfg / "vise-luau.asi"),
                    ("plugins/hello.asi", Path("plugins/hello-asi") / cfg / "hello.asi"),
                ):
                    p = bdir / sub
                    if p.is_file():
                        entries[plugin_rel] = p.read_bytes()
                break
            if "vise_core.dll" in entries:
                break
    else:
        for bdir in (repo_root / "build-linux", repo_root / "build"):
            core_so = bdir / "adapters" / "linux_preload" / "libvise_core.so"
            if not core_so.is_file():
                continue
            entries["libvise_core.so"] = core_so.read_bytes()
            luau_so = bdir / "plugins" / "luau" / "libvise-luau.so"
            if luau_so.is_file():
                entries["plugins/libvise-luau.so"] = luau_so.read_bytes()
            for cand in (
                bdir / "plugins" / "hello-asi" / "hello.so",
                bdir / "plugins" / "hello-asi" / "libhello.so",
            ):
                if cand.is_file():
                    entries["plugins/hello.so"] = cand.read_bytes()
                    break
            break

    # Always pull profiles from repo if present
    profiles_dir = repo_root / "profiles"
    if profiles_dir.is_dir():
        for prof_name in ("1.0.2.1.json", "natives.1.0.2.1.json"):
            p = profiles_dir / prof_name
            if p.is_file():
                entries[f"profiles/{prof_name}"] = p.read_bytes()

    if not entries:
        raise CliError(
            "No --bundle provided and no local VISE build or runner bundle archive was found. "
            "Pass --bundle <dir_or_zip_or_tar.gz>."
        )
    return entries


def load_bundle_entries(bundle_arg: Optional[str], platform_hint: str) -> Dict[str, bytes]:
    if not bundle_arg:
        return discover_default_bundle(platform_hint)

    bundle_path = Path(bundle_arg)
    if not bundle_path.exists():
        raise CliError(f"Bundle path does not exist: '{bundle_path}'")
    if bundle_path.is_dir():
        return load_bundle_from_dir(bundle_path)
    low_name = bundle_path.name.lower()
    if low_name.endswith(".zip"):
        return load_bundle_from_zip(bundle_path)
    if low_name.endswith((".tar.gz", ".tgz", ".tar", ".tar.xz", ".tar.bz2")):
        return load_bundle_from_tar(bundle_path)
    raise CliError(
        f"Unsupported bundle format '{bundle_path}'. Expected a directory, .zip, or .tar.gz archive."
    )


def _is_installable_vise_file(rel: str, platform: str) -> bool:
    """Strict allowlist of VISE runtime files so install NEVER touches user save files or runner binaries."""
    low = rel.lower()
    if low in ("vise.ini", "vise-bundle.json"):
        return True
    if platform == "windows":
        if low in ("vise_core.dll", "xinput1_4.dll"):
            return True
        if low.startswith("plugins/") and rel.count("/") == 1 and low.endswith(".asi"):
            return True
    else:
        if rel == "libvise_core.so":
            return True
        if rel.startswith("plugins/") and rel.count("/") == 1 and rel.endswith(".so"):
            return True

    if low.startswith("profiles/") and rel.count("/") == 1 and low.endswith(".json"):
        return True
    if low.startswith("scripts/") and low.endswith(".luau") and "/.disabled/" not in low:
        return True
    return False


def _vise_ini_backup(target_dir: Path, data: Optional[bytes] = None) -> Path:
    """First free vise.ini.bak-<YYYYmmdd-HHMMSS>[-N]; with data, also creates it holding data.

    Creation is exclusive ("xb"), so a backup another install made first is never replaced:
    a name that turns out to be taken moves on to the next -N.
    """
    base = target_dir / f"vise.ini.bak-{time.strftime('%Y%m%d-%H%M%S')}"
    candidate = base
    counter = 2
    while True:
        if not (candidate.exists() or candidate.is_symlink()):
            if data is None:
                return candidate
            try:
                with open(candidate, "xb") as fh:
                    fh.write(data)
                return candidate
            except FileExistsError:
                pass
        candidate = base.with_name(f"{base.name}-{counter}")
        counter += 1


def cmd_install(args: argparse.Namespace) -> int:
    target_dir = Path(args.target).resolve()
    if target_dir.exists() and not target_dir.is_dir():
        raise CliError(f"Target path exists and is not a directory: '{target_dir}'")

    raw_entries = load_bundle_entries(args.bundle, detect_platform(args.platform, target_dir))
    platform = detect_platform(args.platform, target_dir, raw_entries.keys())

    # Filter bundle strictly through VISE allowlist (never touch saves or unrelated files)
    selected: Dict[str, bytes] = {}
    skipped_unrecognized: List[str] = []
    canonical_root_names = (
        {"vise.ini", "vise-bundle.json", "vise_core.dll", "xinput1_4.dll"}
        if platform == "windows"
        else {"vise.ini", "vise-bundle.json"}
    )
    for rel, payload in sorted(raw_entries.items()):
        if _is_installable_vise_file(rel, platform):
            dest_rel = rel.lower() if rel.lower() in canonical_root_names else rel
            selected[dest_rel] = payload
        else:
            skipped_unrecognized.append(rel)

    core_name = "vise_core.dll" if platform == "windows" else "libvise_core.so"
    if core_name not in selected:
        raise CliError(
            f"Bundle does not contain required {platform} core runtime '{core_name}'. "
            f"Check --platform ({platform}) or --bundle."
        )

    # Validate binary headers on core and plugins before writing anything
    for rel, payload in selected.items():
        low = rel.lower()
        if platform == "windows" and (low in ("vise_core.dll", "xinput1_4.dll") or low.endswith(".asi")):
            binfo = inspect_pe64_bytes(payload)
            if not binfo.valid:
                raise CliError(f"Bundle binary '{rel}' failed PE64 validation: {binfo.error}")
        elif platform == "linux" and (rel == "libvise_core.so" or rel.endswith(".so")):
            binfo = inspect_elf64_bytes(payload)
            if not binfo.valid:
                raise CliError(f"Bundle binary '{rel}' failed ELF64 validation: {binfo.error}")

    # Prepare vise.ini with safe enable_overlay=false default (case-insensitive)
    ini_dest = ensure_safe_write_target(target_dir, target_dir / "vise.ini")
    bundle_ini_bytes: Optional[bytes] = None
    for ini_key in [k for k in list(selected) if k.lower() == "vise.ini"]:
        raw_ini = selected.pop(ini_key)
        if ini_key == "vise.ini" or bundle_ini_bytes is None:
            bundle_ini_bytes = raw_ini
    safe_ini_bytes = enforce_safe_default_vise_ini(bundle_ini_bytes)

    actions: List[Dict[str, str]] = []
    ini_backup: Optional[Path] = None
    ini_backup_bytes: Optional[bytes] = None
    ini_backup_action: Dict[str, str] = {}
    if not target_dir.exists():
        actions.append({"action": "mkdir", "path": "."})

    # Respect existing vise.ini unless --force-config
    if ini_dest.is_file() and not args.force_config:
        actions.append(
            {
                "action": "keep",
                "path": "vise.ini",
                "detail": "existing vise.ini preserved (use --force-config to overwrite)",
            }
        )
    else:
        act = "update" if ini_dest.is_file() else "create"
        # ini_dest already passed ensure_safe_write_target: it is inside target_dir and not a symlink.
        current_ini = ini_dest.read_bytes() if ini_dest.is_file() else None
        if current_ini is not None and current_ini != safe_ini_bytes:
            ini_backup_bytes = current_ini
            ini_backup = _vise_ini_backup(target_dir)  # planned name; the real one is set on write
            ini_backup_action = {
                "action": "backup",
                "path": "vise.ini",
                "detail": f"existing vise.ini -> {ini_backup.name}",
            }
            actions.append(ini_backup_action)
        actions.append(
            {
                "action": act,
                "path": "vise.ini",
                "detail": "enable_overlay=false default enforced",
            }
        )
        selected["vise.ini"] = safe_ini_bytes

    # Guard pre-existing non-VISE xinput1_4.dll on fresh Windows installs
    backup_xinput = False
    if platform == "windows" and "xinput1_4.dll" in selected:
        dest_xinput = target_dir / "xinput1_4.dll"
        has_vise_markers = (
            (target_dir / "vise_core.dll").is_file()
            or (target_dir / MANIFEST_FILE_NAME).is_file()
            or (target_dir / ".vise-stage-manifest.json").is_file()
        )
        if dest_xinput.is_file() and not has_vise_markers:
            if sha256_file(dest_xinput) != sha256_bytes(selected["xinput1_4.dll"]):
                backup_xinput = True
                actions.append(
                    {
                        "action": "backup",
                        "path": "xinput1_4.dll",
                        "detail": "pre-existing non-VISE xinput1_4.dll -> xinput1_4.dll.pre-vise.bak",
                    }
                )

    for rel, payload in sorted(selected.items()):
        if rel == "vise.ini":
            continue
        dest = ensure_safe_write_target(target_dir, target_dir / rel)
        if dest.is_file():
            if sha256_file(dest) == sha256_bytes(payload):
                actions.append({"action": "unchanged", "path": rel, "detail": "already up to date"})
            else:
                actions.append({"action": "update", "path": rel, "detail": f"{len(payload)} bytes"})
        else:
            actions.append({"action": "create", "path": rel, "detail": f"{len(payload)} bytes"})

    # Validate backup, manifest, and standard subdir paths before any filesystem mutation (also catches in --dry-run)
    if backup_xinput:
        bak_path = ensure_safe_write_target(target_dir, target_dir / "xinput1_4.dll.pre-vise.bak")
    else:
        bak_path = target_dir / "xinput1_4.dll.pre-vise.bak"
    manifest_path = ensure_safe_write_target(target_dir, target_dir / MANIFEST_FILE_NAME)
    standard_subdirs = [
        ensure_safe_write_target(target_dir, target_dir / sub)
        for sub in ("plugins", "profiles", "scripts")
    ]

    if not args.dry_run:
        target_dir.mkdir(parents=True, exist_ok=True)
        if backup_xinput:
            if not bak_path.exists():
                shutil.copy2(target_dir / "xinput1_4.dll", bak_path)
        if ini_backup_bytes is not None:
            ini_backup = _vise_ini_backup(target_dir, ini_backup_bytes)
            ini_backup_action["detail"] = f"existing vise.ini -> {ini_backup.name}"

        manifest_files: List[Dict[str, str]] = []
        for rel, payload in sorted(selected.items()):
            dest = ensure_safe_write_target(target_dir, target_dir / rel)
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(payload)
            if platform == "linux" and (rel == "libvise_core.so" or rel.endswith(".so")):
                try:
                    os.chmod(dest, 0o755)
                except OSError:
                    pass
            manifest_files.append({"path": rel, "sha256": sha256_bytes(payload)})

        # Ensure standard VISE subdirectories exist
        for sub_path in standard_subdirs:
            sub_path.mkdir(parents=True, exist_ok=True)

        manifest = {
            "schema": MANIFEST_SCHEMA,
            "platform": platform,
            "files": manifest_files,
        }
        manifest_path.write_text(
            json.dumps(manifest, indent=2) + "\n", encoding="utf-8"
        )

    result = {
        "schema": "vise.install.v1",
        "target": str(target_dir),
        "platform": platform,
        "dry_run": bool(args.dry_run),
        "actions": actions,
        "skipped_non_runtime_entries": skipped_unrecognized,
        "vise_ini_backup": str(ini_backup) if ini_backup is not None else None,
    }

    if args.json:
        print(json.dumps(result, indent=2))
    else:
        prefix = "[dry-run] " if args.dry_run else ""
        print(f"{prefix}VISE install ({platform}) -> {target_dir}")
        for act in actions:
            tag = act["action"].upper().ljust(9)
            detail = f" ({act['detail']})" if act.get("detail") else ""
            print(f"  [{tag}] {act['path']}{detail}")
        if args.dry_run:
            print("Dry run complete: no files were modified.")
        else:
            if ini_backup is not None:
                print(f"Previous vise.ini saved to {ini_backup}")
            print("Install complete. Run 'vise-manage doctor --target ...' to verify.")
            if platform == "linux":
                print(
                    f"Linux launch hint: LD_PRELOAD={target_dir / 'libvise_core.so'} ./xmem ..."
                )
    return 0


# ---------------------------------------------------------------------------
# Runner Directory Resolution, Bundle Manifest, Mods Scanner & Doctor
# ---------------------------------------------------------------------------


def _find_runner_executables(directory: Path, *, primary_only: bool = False) -> List[str]:
    """Return known Windows/Linux runner executables present directly inside directory."""
    if not directory.is_dir():
        return []
    win_targets = PRIMARY_RUNNER_EXES if primary_only else RUNNER_EXES
    win_lookup = {name.lower(): name for name in win_targets}
    linux_lookup = {name: name for name in LINUX_RUNNER_BINS}
    found: List[str] = []
    seen: set[str] = set()
    try:
        entries = sorted(directory.iterdir(), key=lambda p: p.name.lower())
    except OSError:
        return []
    for entry in entries:
        if not entry.is_file():
            continue
        low = entry.name.lower()
        if low in win_lookup and low not in seen:
            found.append(entry.name)
            seen.add(low)
        elif not primary_only and entry.name in linux_lookup and entry.name not in seen:
            found.append(entry.name)
            seen.add(entry.name)
    return found


def resolve_runner_dir(raw_path: str) -> Tuple[Path, Path, bool, List[str]]:
    """Resolve runner directory with automatic subfolder redirect matching Install-VISE.cmd.

    Returns (resolved_dir, requested_dir, redirected, runner_executables).
    """
    requested_dir = Path(raw_path).resolve()
    if not requested_dir.is_dir():
        raise CliError(f"Target runner directory does not exist: '{requested_dir}'")

    direct_primary = _find_runner_executables(requested_dir, primary_only=True)
    if direct_primary:
        return requested_dir, requested_dir, False, direct_primary

    # Auto-redirect <root> -> <root>/bin, <root>/<fork>/bin, <root>/target/release, <root>/target/diag
    # when a primary runner executable (e.g. larp.exe, vodka.exe, minixs.exe, jaxe.exe, vesper.exe, victory.exe) lives there.
    for rel_sub in (
        ("bin",),
        ("larp", "bin"),
        ("vodka", "bin"),
        ("minixs", "bin"),
        ("jaxe", "bin"),
        ("dilih", "bin"),
        ("target", "release"),
        ("target", "diag"),
    ):
        candidate = requested_dir.joinpath(*rel_sub)
        if candidate.is_dir():
            sub_exes = _find_runner_executables(candidate, primary_only=True)
            if sub_exes:
                return candidate.resolve(), requested_dir, True, sub_exes

    fallback_exes = _find_runner_executables(requested_dir, primary_only=False)
    return requested_dir, requested_dir, False, fallback_exes


def _extract_runner_dir_arg(args: argparse.Namespace) -> str:
    """Support both positional <runner_dir> and legacy --target <runner_dir>."""
    pos = getattr(args, "runner_dir", None)
    opt = getattr(args, "target_opt", None)
    if pos and opt:
        if Path(pos).resolve() != Path(opt).resolve():
            raise CliError("Specify either positional <runner_dir> or --target, not both.")
        return pos
    chosen = pos or opt
    if not chosen:
        raise CliError("Missing runner directory. Pass <runner_dir> or --target <dir>.")
    return chosen


def _validate_bundle_manifest_json(path: Path) -> Dict[str, Any]:
    """Read and validate vise-bundle.json (schema vise.bundle_manifest.v1)."""
    info: Dict[str, Any] = {
        "path": str(path),
        "present": path.is_file(),
        "valid": False,
        "schema": None,
        "version": None,
        "platform": None,
        "target_build": None,
        "abi": None,
        "entry_proxy": None,
        "core_library": None,
        "bundled_plugins": [],
        "preserved_user_files": [],
        "error": None,
    }
    if not info["present"]:
        return info

    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        info["error"] = f"Failed to parse vise-bundle.json: {exc}"
        return info

    if not isinstance(data, dict):
        info["error"] = "vise-bundle.json root must be a JSON object."
        return info

    info["schema"] = data.get("schema")
    info["version"] = data.get("version")
    info["platform"] = data.get("platform")
    info["target_build"] = data.get("target_build")
    info["abi"] = data.get("abi")
    info["entry_proxy"] = data.get("entry_proxy")
    info["core_library"] = data.get("core_library")
    if isinstance(data.get("bundled_plugins"), list):
        info["bundled_plugins"] = [str(p) for p in data["bundled_plugins"]]
    if isinstance(data.get("preserved_user_files"), list):
        info["preserved_user_files"] = [str(p) for p in data["preserved_user_files"]]

    errors: List[str] = []
    if info["schema"] != "vise.bundle_manifest.v1":
        errors.append(
            f"unexpected schema '{info['schema']}' (expected 'vise.bundle_manifest.v1')"
        )
    for req_key in ("version", "target_build", "abi"):
        val = info[req_key]
        if not isinstance(val, str) or not val.strip():
            errors.append(f"missing or empty '{req_key}'")

    if errors:
        info["error"] = "; ".join(errors)
        return info

    info["valid"] = True
    return info


def _is_ignored_stream_file(name: str) -> bool:
    """Matches plugins/vise-vfs/src/stream_index.hpp is_ignored_stream_file."""
    dot = name.rfind(".")
    if dot > 0 and dot + 1 < len(name):
        ext = name[dot + 1 :].lower()
        return ext in STREAM_IGNORED_EXTENSIONS
    return name.lower() == "readme"


def _scan_mods(target_dir: Path) -> Dict[str, Any]:
    """Scan mods/ Layer 1 loose overrides and mods/stream/ Layer 2 streaming assets."""
    mods_dir = target_dir / "mods"
    stream_dir = mods_dir / "stream"
    exists = mods_dir.is_dir() and not mods_dir.is_symlink()

    layer1: List[Dict[str, Any]] = []
    layer2: List[Dict[str, Any]] = []
    mounts_set: set[str] = set()
    layer1_bytes = 0
    layer2_bytes = 0
    layer1_long_paths = 0
    layer2_long_paths = 0
    layer2_rsc8_valid = 0
    layer2_non_rsc8 = 0
    skipped_stream_ignored = 0

    def _walk_layer1(current: Path, mount_raw: str, rel_subparts: List[str]) -> None:
        nonlocal layer1_bytes, layer1_long_paths
        try:
            entries = sorted(current.iterdir(), key=lambda p: p.name.lower())
        except OSError:
            return
        for entry in entries:
            is_sym = entry.is_symlink()
            if entry.is_dir() and not is_sym:
                _walk_layer1(entry, mount_raw, rel_subparts + [entry.name])
                continue
            if not is_sym and not entry.is_file():
                continue
            subparts = rel_subparts + [entry.name]
            mount_low = mount_raw.lower()
            vfs_path = f"{mount_low}:/" + "/".join(p.lower() for p in subparts)
            rel_posix = "/".join([mount_raw] + subparts)
            local_str = str(entry)
            path_bytes = len(local_str.encode("utf-8", errors="replace"))
            too_long = path_bytes > VFS_MAX_LOCAL_PATH_BYTES
            size_bytes = 0
            if not is_sym:
                try:
                    size_bytes = entry.stat().st_size
                except OSError:
                    size_bytes = 0
            layer1_bytes += size_bytes
            if too_long:
                layer1_long_paths += 1
            mounts_set.add(mount_low)
            layer1.append(
                {
                    "vfs_path": vfs_path,
                    "mount": mount_low,
                    "rel_path": rel_posix,
                    "local_path": local_str,
                    "size_bytes": size_bytes,
                    "path_bytes": path_bytes,
                    "path_ok": (not too_long) and (not is_sym),
                    "path_too_long": too_long,
                    "is_symlink": is_sym,
                }
            )

    def _walk_layer2(current: Path, rel_parts: List[str]) -> None:
        nonlocal layer2_bytes, layer2_long_paths, layer2_rsc8_valid, layer2_non_rsc8, skipped_stream_ignored
        try:
            entries = sorted(current.iterdir(), key=lambda p: p.name.lower())
        except OSError:
            return
        for entry in entries:
            is_sym = entry.is_symlink()
            if entry.is_dir() and not is_sym:
                _walk_layer2(entry, rel_parts + [entry.name])
                continue
            if not is_sym and not entry.is_file():
                continue
            if _is_ignored_stream_file(entry.name):
                skipped_stream_ignored += 1
                continue
            rel_posix = "/".join(rel_parts + [entry.name])
            dot = entry.name.rfind(".")
            if dot > 0 and dot + 1 < len(entry.name):
                stem = entry.name[:dot].lower()
                ext = entry.name[dot + 1 :].lower()
            else:
                stem = entry.name.lower()
                ext = ""
            local_str = str(entry)
            path_bytes = len(local_str.encode("utf-8", errors="replace"))
            too_long = path_bytes > VFS_MAX_LOCAL_PATH_BYTES
            size_bytes = 0
            is_rsc8 = False
            magic_hex: Optional[str] = None
            if not is_sym:
                try:
                    size_bytes = entry.stat().st_size
                    with entry.open("rb") as fh:
                        hdr = fh.read(4)
                    if len(hdr) == 4:
                        magic_u32 = struct.unpack_from("<I", hdr, 0)[0]
                        magic_hex = f"0x{magic_u32:08X}"
                        is_rsc8 = magic_u32 == RSC8_MAGIC
                except OSError:
                    size_bytes = 0
            layer2_bytes += size_bytes
            if too_long:
                layer2_long_paths += 1
            if is_rsc8:
                layer2_rsc8_valid += 1
            else:
                layer2_non_rsc8 += 1
            layer2.append(
                {
                    "rel_path": rel_posix,
                    "name": entry.name,
                    "stem": stem,
                    "ext": ext,
                    "local_path": local_str,
                    "size_bytes": size_bytes,
                    "path_bytes": path_bytes,
                    "path_ok": (not too_long) and (not is_sym),
                    "path_too_long": too_long,
                    "is_rsc8": is_rsc8,
                    "magic_hex": magic_hex,
                    "is_symlink": is_sym,
                }
            )

    if exists:
        try:
            top_entries = sorted(mods_dir.iterdir(), key=lambda p: p.name.lower())
        except OSError:
            top_entries = []
        for top in top_entries:
            if top.is_symlink() or not top.is_dir():
                continue
            if top.name.lower() == "stream":
                continue
            _walk_layer1(top, top.name, [])

        if stream_dir.is_dir() and not stream_dir.is_symlink():
            _walk_layer2(stream_dir, [])

    return {
        "mods_dir": str(mods_dir),
        "stream_dir": str(stream_dir),
        "exists": exists,
        "stream_exists": stream_dir.is_dir() and not stream_dir.is_symlink(),
        "layer1_count": len(layer1),
        "layer1_mounts": sorted(mounts_set),
        "layer1_bytes": layer1_bytes,
        "layer1_long_paths": layer1_long_paths,
        "layer2_count": len(layer2),
        "layer2_bytes": layer2_bytes,
        "layer2_rsc8_valid": layer2_rsc8_valid,
        "layer2_non_rsc8": layer2_non_rsc8,
        "layer2_long_paths": layer2_long_paths,
        "skipped_stream_ignored": skipped_stream_ignored,
        "total_files": len(layer1) + len(layer2),
        "total_bytes": layer1_bytes + layer2_bytes,
        "layer1": layer1,
        "layer2": layer2,
    }


def _validate_profile_json(path: Path) -> Tuple[bool, Dict[str, Any], Optional[str]]:
    if not path.is_file():
        return False, {}, f"Missing build profile '{path.name}'."
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        return False, {}, f"Failed to parse '{path.name}': {exc}"

    if not isinstance(data, dict):
        return False, {}, f"'{path.name}' root must be a JSON object."
    if data.get("schema") != "vise.profile.v1":
        return (
            False,
            data,
            f"'{path.name}' has unexpected schema '{data.get('schema')}' (expected 'vise.profile.v1').",
        )
    missing = [k for k in ("build", "executable", "pe_image_size", "coff_timestamp") if k not in data]
    if missing:
        return False, data, f"'{path.name}' missing required key(s): {', '.join(missing)}."
    hook = (data.get("hooks") or {}).get("script_tick")
    if not isinstance(hook, dict) or not hook.get("rva") or not hook.get("prologue"):
        return False, data, f"'{path.name}' missing valid hooks.script_tick descriptor."
    return True, data, None


def _validate_natives_json(path: Path) -> Tuple[bool, Dict[str, Any], Optional[str]]:
    if not path.is_file():
        return False, {}, f"Missing native catalog '{path.name}'."
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        return False, {}, f"Failed to parse '{path.name}': {exc}"

    if not isinstance(data, dict):
        return False, {}, f"'{path.name}' root must be a JSON object."
    if data.get("schema") != "vise.native_map.v1":
        return (
            False,
            {},
            f"'{path.name}' has unexpected schema '{data.get('schema')}' (expected 'vise.native_map.v1').",
        )
    natives = data.get("natives")
    if not isinstance(natives, list) or len(natives) == 0:
        return False, {}, f"'{path.name}' has empty or invalid 'natives' array."

    malformed = 0
    for entry in natives:
        if (
            not isinstance(entry, dict)
            or not isinstance(entry.get("hash"), str)
            or not isinstance(entry.get("name"), str)
            or not isinstance(entry.get("rva"), str)
        ):
            malformed += 1
    if malformed > 0:
        return False, {"count": len(natives)}, f"'{path.name}' has {malformed} malformed native entry/entries."

    summary = {
        "schema": data.get("schema"),
        "build": data.get("build"),
        "count": len(natives),
    }
    return True, summary, None


def _scan_plugins(plugins_dir: Path) -> List[Dict[str, Any]]:
    results: List[Dict[str, Any]] = []
    pairs = [(plugins_dir, "enabled"), (plugins_dir / ".disabled", "disabled")]
    for directory, state in pairs:
        if not directory.is_dir():
            continue
        for entry in sorted(directory.iterdir(), key=lambda p: p.name.lower()):
            if not entry.is_file():
                continue
            ext = entry.suffix.lower()
            if ext not in (".asi", ".so"):
                continue
            binfo = inspect_binary_file(entry)
            results.append(
                {
                    "name": entry.name,
                    "state": state,
                    "path": str(entry),
                    "size_bytes": entry.stat().st_size,
                    "format": binfo.format,
                    "arch": binfo.arch,
                    "valid_binary": binfo.valid,
                    "binary_error": binfo.error,
                    "exports_vise_plugin_init": binfo.exports_vise_plugin_init,
                    "exports_vise_plugin_shutdown": binfo.exports_vise_plugin_shutdown,
                    "exports_vise_luau_watch": binfo.exports_vise_luau_watch,
                }
            )
    return results


def _inspect_plugins_layout(plugins_dir: Path) -> Dict[str, Any]:
    """Inspect plugins/ and plugins/.disabled/ for basename collisions, broken symlinks, and zero-byte binaries."""
    info: Dict[str, Any] = {
        "broken_symlinks": [],
        "zero_byte_plugins": [],
        "basename_conflicts": [],
        "enabled_disabled_conflicts": [],
    }
    if not plugins_dir.is_dir():
        return info

    enabled_by_stem: Dict[str, List[Path]] = {}
    enabled_by_lower_name: Dict[str, Path] = {}
    pairs = [(plugins_dir, "enabled"), (plugins_dir / ".disabled", "disabled")]

    for directory, state in pairs:
        if not directory.is_dir():
            continue
        try:
            entries = sorted(directory.iterdir(), key=lambda p: p.name.lower())
        except OSError:
            continue
        for entry in entries:
            is_sym = entry.is_symlink()
            if is_sym and not entry.exists():
                try:
                    link_target = os.readlink(entry)
                except OSError:
                    link_target = "<unreadable>"
                info["broken_symlinks"].append(
                    {
                        "name": entry.name,
                        "path": str(entry),
                        "target": link_target,
                        "state": state,
                    }
                )
                continue
            if not entry.is_file():
                continue
            ext = entry.suffix.lower()
            if ext not in (".asi", ".so"):
                continue
            try:
                size_bytes = entry.stat().st_size
            except OSError:
                size_bytes = 0
            if size_bytes == 0:
                info["zero_byte_plugins"].append(
                    {
                        "name": entry.name,
                        "path": str(entry),
                        "state": state,
                    }
                )
            if state == "enabled":
                enabled_by_stem.setdefault(entry.stem.lower(), []).append(entry)
                enabled_by_lower_name[entry.name.lower()] = entry
            else:
                if entry.name.lower() in enabled_by_lower_name:
                    info["enabled_disabled_conflicts"].append(
                        {
                            "name": entry.name,
                            "enabled_path": str(enabled_by_lower_name[entry.name.lower()]),
                            "disabled_path": str(entry),
                        }
                    )

    for stem_lower, group in sorted(enabled_by_stem.items()):
        if len(group) < 2:
            continue
        ext_counts: Dict[str, int] = {}
        for item in group:
            e = item.suffix.lower()
            ext_counts[e] = ext_counts.get(e, 0) + 1
        same_extension = any(cnt >= 2 for cnt in ext_counts.values())
        info["basename_conflicts"].append(
            {
                "stem": stem_lower,
                "names": [item.name for item in group],
                "paths": [str(item) for item in group],
                "same_extension": same_extension,
                "severity": "error" if same_extension else "warn",
            }
        )

    return info


def _extract_luau_require_calls(raw_bytes: bytes) -> List[Tuple[int, str]]:
    """Extract string-literal require(...) targets from Luau source, ignoring comments."""
    if b"\x00" in raw_bytes:
        return []
    try:
        text = raw_bytes.decode("utf-8")
    except UnicodeDecodeError:
        return []
    if text.startswith("\ufeff"):
        text = text[1:]

    # Strip comments while preserving newlines so line numbers stay exact.
    out_chars: List[str] = []
    n = len(text)
    i = 0
    while i < n:
        ch = text[i]
        if ch == "-" and i + 1 < n and text[i + 1] == "-":
            long_open = _match_long_bracket_open(text, i + 2)
            if long_open is not None:
                eq_count, body_start = long_open
                close_tok = "]" + ("=" * eq_count) + "]"
                close_pos = text.find(close_tok, body_start)
                if close_pos == -1:
                    out_chars.append("\n" * text[i:].count("\n"))
                    break
                seg = text[i : close_pos + len(close_tok)]
                out_chars.append("\n" * seg.count("\n"))
                i = close_pos + len(close_tok)
                continue
            nl = text.find("\n", i + 2)
            if nl == -1:
                break
            out_chars.append(" ")
            i = nl
            continue
        if ch == "[":
            long_open = _match_long_bracket_open(text, i)
            if long_open is not None:
                eq_count, body_start = long_open
                close_tok = "]" + ("=" * eq_count) + "]"
                close_pos = text.find(close_tok, body_start)
                if close_pos == -1:
                    out_chars.append(text[i:])
                    break
                out_chars.append(text[i : close_pos + len(close_tok)])
                i = close_pos + len(close_tok)
                continue
        if ch in ('"', "'"):
            quote = ch
            start_i = i
            i += 1
            while i < n:
                c = text[i]
                if c == "\\":
                    i += 2
                    continue
                if c == "\n":
                    break
                if c == quote:
                    i += 1
                    break
                i += 1
            out_chars.append(text[start_i:i])
            continue
        out_chars.append(ch)
        i += 1

    stripped = "".join(out_chars)
    calls: List[Tuple[int, str]] = []
    pattern = re.compile(
        r"""(?<!\.)\brequire\s*(?:\(\s*["']([^"'\n]*)["']\s*\)|["']([^"'\n]*)["'])"""
    )
    for match in pattern.finditer(stripped):
        target = match.group(1) if match.group(1) is not None else match.group(2)
        line_no = stripped.count("\n", 0, match.start()) + 1
        calls.append((line_no, target))
    return calls


def _validate_luau_require_target(scripts_dir: Path, target: str) -> Optional[Dict[str, str]]:
    """Validate a Luau require() module name and check its resolution under scripts/lib/<target>.luau.

    Mirrors plugins/luau/src/luau_config.cpp resolve_module_path().
    Returns None when valid and resolvable, otherwise a dict with 'reason' and 'fix'.
    """
    if not target:
        return {
            "reason": "empty module name",
            "fix": "Pass a non-empty module name inside scripts/lib/ to require().",
        }
    if len(target.encode("utf-8", errors="replace")) > LUAU_MAX_MODULE_NAME_BYTES:
        return {
            "reason": f"module name exceeds {LUAU_MAX_MODULE_NAME_BYTES}-byte limit",
            "fix": f"Shorten the require() module name below {LUAU_MAX_MODULE_NAME_BYTES} UTF-8 bytes.",
        }
    if (
        "\x00" in target
        or "\\" in target
        or ":" in target
        or target.startswith("/")
        or target.endswith("/")
    ):
        return {
            "reason": "unsafe module path rejected by vise-luau require() sandbox",
            "fix": "Use a relative '/'-separated module name inside scripts/lib/ (no '..', '\\', ':', or leading/trailing '/').",
        }

    segments = target.split("/")
    if len(segments) > LUAU_MAX_MODULE_DEPTH:
        return {
            "reason": f"module nesting depth ({len(segments)}) exceeds limit of {LUAU_MAX_MODULE_DEPTH}",
            "fix": f"Flatten the module path under scripts/lib/ to at most {LUAU_MAX_MODULE_DEPTH} segments.",
        }
    for seg in segments:
        if not _is_valid_luau_module_segment(seg):
            return {
                "reason": f"invalid module path segment '{seg}'",
                "fix": "Use only ASCII letters, digits, '_', '-', '.' (no '..', leading/trailing '.', or Windows reserved names).",
            }

    lib_dir = scripts_dir / "lib"
    if lib_dir.is_symlink():
        return {
            "reason": "scripts/lib/ is a symlink (rejected by vise-luau require() sandbox)",
            "fix": "Replace scripts/lib/ with a regular directory.",
        }
    if not lib_dir.is_dir():
        return {
            "reason": f"missing module 'scripts/lib/{target}.luau' (scripts/lib/ directory does not exist)",
            "fix": f"Create 'scripts/lib/{target}.luau' or fix the require('{target}') target.",
        }

    current = lib_dir
    for seg in segments[:-1]:
        current = current / seg
        if current.is_symlink():
            return {
                "reason": f"module directory '{current.relative_to(scripts_dir).as_posix()}' is a symlink (rejected by sandbox)",
                "fix": "Replace symlinked subdirectories under scripts/lib/ with regular directories.",
            }
        if not current.is_dir():
            return {
                "reason": f"missing module 'scripts/lib/{target}.luau'",
                "fix": f"Create 'scripts/lib/{target}.luau' or fix the require('{target}') target.",
            }

    mod_path = current / f"{segments[-1]}.luau"
    if mod_path.is_symlink():
        return {
            "reason": f"module 'scripts/lib/{target}.luau' is a symlink (rejected by vise-luau require() sandbox)",
            "fix": f"Replace symlink 'scripts/lib/{target}.luau' with a regular .luau file.",
        }
    if not mod_path.is_file():
        return {
            "reason": f"missing module 'scripts/lib/{target}.luau'",
            "fix": f"Create 'scripts/lib/{target}.luau' or update require('{target}') to an existing module.",
        }
    return None


def _scan_scripts(scripts_dir: Path, max_source_bytes: int = LUAU_MAX_SCRIPT_BYTES) -> List[Dict[str, Any]]:
    results: List[Dict[str, Any]] = []
    pairs = [(scripts_dir, "enabled"), (scripts_dir / ".disabled", "disabled")]
    for directory, state in pairs:
        if not directory.is_dir():
            continue
        for entry in sorted(directory.iterdir(), key=lambda p: p.name.lower()):
            if entry.suffix.lower() != ".luau":
                continue
            is_sym = entry.is_symlink()
            broken_sym = is_sym and not entry.exists()
            if not is_sym and not entry.is_file():
                continue
            if broken_sym:
                size = 0
                broken_requires: List[Dict[str, Any]] = []
            else:
                try:
                    size = entry.stat().st_size
                except OSError:
                    size = 0
                broken_requires = []
                if state == "enabled" and not is_sym:
                    try:
                        raw = entry.read_bytes()
                    except OSError:
                        raw = b""
                    for req_line, req_target in _extract_luau_require_calls(raw):
                        issue = _validate_luau_require_target(scripts_dir, req_target)
                        if issue is not None:
                            broken_requires.append(
                                {
                                    "line": req_line,
                                    "target": req_target,
                                    "reason": issue["reason"],
                                    "fix": issue["fix"],
                                }
                            )
            results.append(
                {
                    "name": entry.name,
                    "state": state,
                    "path": str(entry),
                    "size_bytes": size,
                    "over_size_limit": size > max_source_bytes,
                    "is_symlink": is_sym,
                    "broken_symlink": broken_sym,
                    "broken_requires": broken_requires,
                }
            )
    return results


def _is_valid_luau_module_segment(segment: str) -> bool:
    """Matches plugins/luau/src/luau_config.cpp is_valid_module_segment."""
    if not segment or len(segment) > LUAU_MAX_MODULE_SEGMENT_BYTES:
        return False
    if segment.startswith(".") or segment.endswith(".") or ".." in segment:
        return False
    for ch in segment:
        if not (ch.isascii() and (ch.isalnum() or ch in "_-.")):
            return False
    base = segment.split(".", 1)[0].lower()
    if base in WINDOWS_RESERVED_NAMES:
        return False
    return True


def _match_long_bracket_open(text: str, pos: int) -> Optional[Tuple[int, int]]:
    """If text[pos:] begins with `[=*[`, return (eq_count, end_index_after_open)."""
    n = len(text)
    if pos >= n or text[pos] != "[":
        return None
    idx = pos + 1
    while idx < n and text[idx] == "=":
        idx += 1
    if idx < n and text[idx] == "[":
        return (idx - pos - 1, idx + 1)
    return None


def _check_luau_module_syntax_and_safety(raw_bytes: bytes) -> Tuple[List[str], List[str]]:
    """Lightweight zero-dependency Luau syntax and sandbox safety check for scripts/lib/*.luau."""
    syntax_errors: List[str] = []
    safety_warnings: List[str] = []

    if b"\x00" in raw_bytes:
        syntax_errors.append("contains embedded NUL byte")
        return syntax_errors, safety_warnings

    try:
        text = raw_bytes.decode("utf-8")
    except UnicodeDecodeError as exc:
        syntax_errors.append(f"invalid UTF-8 encoding: {exc}")
        return syntax_errors, safety_warnings

    if text.startswith("\ufeff"):
        text = text[1:]

    if not text.strip():
        safety_warnings.append("module is empty")
        return syntax_errors, safety_warnings

    n = len(text)
    i = 0
    line = 1
    stack: List[Tuple[str, int]] = []
    matching_close = {"(": ")", "[": "]", "{": "}"}
    code_chars: List[str] = []
    no_comment_chars: List[str] = []

    while i < n:
        ch = text[i]
        if ch == "\n":
            line += 1
            code_chars.append("\n")
            no_comment_chars.append("\n")
            i += 1
            continue

        # Comments: -- or --[=*[ ... ]=*]
        if ch == "-" and i + 1 < n and text[i + 1] == "-":
            long_open = _match_long_bracket_open(text, i + 2)
            if long_open is not None:
                eq_count, body_start = long_open
                close_tok = "]" + ("=" * eq_count) + "]"
                close_pos = text.find(close_tok, body_start)
                if close_pos == -1:
                    syntax_errors.append(f"unterminated long comment starting at line {line}")
                    break
                segment = text[i : close_pos + len(close_tok)]
                line += segment.count("\n")
                code_chars.append(" ")
                no_comment_chars.append(" ")
                i = close_pos + len(close_tok)
                continue
            # Single-line comment
            nl = text.find("\n", i + 2)
            if nl == -1:
                break
            code_chars.append(" ")
            no_comment_chars.append(" ")
            i = nl
            continue

        # Long string literal: [=*[ ... ]=*]
        if ch == "[":
            long_open = _match_long_bracket_open(text, i)
            if long_open is not None:
                eq_count, body_start = long_open
                close_tok = "]" + ("=" * eq_count) + "]"
                close_pos = text.find(close_tok, body_start)
                if close_pos == -1:
                    syntax_errors.append(f"unterminated long string starting at line {line}")
                    break
                segment = text[i : close_pos + len(close_tok)]
                line += segment.count("\n")
                code_chars.append(" ")
                no_comment_chars.append(segment)
                i = close_pos + len(close_tok)
                continue

        # Quoted strings: "..." or '...'
        if ch in ('"', "'"):
            quote = ch
            start_line = line
            start_i = i
            i += 1
            closed = False
            while i < n:
                c = text[i]
                if c == "\\":
                    if i + 1 < n:
                        if text[i + 1] == "\n":
                            line += 1
                        i += 2
                        continue
                    i += 1
                    continue
                if c == "\n":
                    syntax_errors.append(f"unterminated string literal at line {start_line}")
                    break
                if c == quote:
                    closed = True
                    i += 1
                    break
                i += 1
            if not closed and not syntax_errors:
                syntax_errors.append(f"unterminated string literal at line {start_line}")
            code_chars.append(" ")
            no_comment_chars.append(text[start_i:i])
            continue

        # Luau interpolated strings: `...{expr}...`
        if ch == "`":
            start_line = line
            start_i = i
            i += 1
            interp_depth = 0
            closed = False
            while i < n:
                c = text[i]
                if c == "\n":
                    line += 1
                if c == "\\":
                    if i + 1 < n:
                        if text[i + 1] == "\n":
                            line += 1
                        i += 2
                        continue
                    i += 1
                    continue
                if interp_depth == 0:
                    if c == "`":
                        closed = True
                        i += 1
                        break
                    if c == "{":
                        interp_depth = 1
                else:
                    if c == "{":
                        interp_depth += 1
                    elif c == "}":
                        interp_depth -= 1
                i += 1
            if not closed:
                syntax_errors.append(f"unterminated interpolated string starting at line {start_line}")
            code_chars.append(" ")
            no_comment_chars.append(text[start_i:i])
            continue

        # Delimiter balance
        if ch in matching_close:
            stack.append((ch, line))
        elif ch in (")", "]", "}"):
            if not stack:
                syntax_errors.append(f"unmatched '{ch}' at line {line}")
            else:
                open_ch, open_line = stack.pop()
                if matching_close[open_ch] != ch:
                    syntax_errors.append(
                        f"mismatched delimiter '{open_ch}' (line {open_line}) closed by '{ch}' (line {line})"
                    )

        code_chars.append(ch)
        no_comment_chars.append(ch)
        i += 1

    if stack and not syntax_errors:
        open_ch, open_line = stack[-1]
        syntax_errors.append(f"unclosed '{open_ch}' opened at line {open_line}")

    code_only = "".join(code_chars)
    no_comments = "".join(no_comment_chars)

    if not re.search(r"\breturn\b", code_only):
        safety_warnings.append("module has no 'return' statement; require() expects a returned value")

    for req_match in re.finditer(r"""\brequire\s*\(\s*["']([^"']+)["']\s*\)""", no_comments):
        target = req_match.group(1)
        if (
            ".." in target
            or "\\" in target
            or ":" in target
            or target.startswith("/")
            or target.endswith("/")
        ):
            safety_warnings.append(
                f"unsafe require('{target}') target will be rejected by vise-luau module sandbox"
            )

    forbidden_hits = sorted(
        set(re.findall(r"\b(?:io\.[A-Za-z_][A-Za-z0-9_]*|os\.execute|loadstring|dofile|loadfile)\b", code_only))
    )
    if forbidden_hits:
        safety_warnings.append(
            f"uses sandbox-restricted Lua API(s): {', '.join(forbidden_hits)}"
        )

    return syntax_errors, safety_warnings


def _scan_lib_modules(
    scripts_dir: Path, max_source_bytes: int
) -> Tuple[Dict[str, Any], List[Dict[str, Any]]]:
    """Scan scripts/lib/**/*.luau shared modules for count, size, path safety, and syntax."""
    lib_dir = scripts_dir / "lib"
    is_lib_symlink = lib_dir.is_symlink()
    exists = lib_dir.exists() or is_lib_symlink
    lib_info: Dict[str, Any] = {
        "path": str(lib_dir),
        "exists": exists and lib_dir.is_dir() and not is_lib_symlink,
        "is_symlink": is_lib_symlink,
        "count": 0,
        "max_source_bytes": max_source_bytes,
    }
    if not lib_info["exists"]:
        return lib_info, []

    modules: List[Dict[str, Any]] = []

    def _walk(current: Path, rel_parts: List[str]) -> None:
        try:
            entries = sorted(current.iterdir(), key=lambda p: p.name.lower())
        except OSError:
            return
        for entry in entries:
            entry_is_symlink = entry.is_symlink()
            if entry.is_dir() and not entry_is_symlink:
                _walk(entry, rel_parts + [entry.name])
                continue
            if entry.suffix.lower() != ".luau":
                continue
            if not entry_is_symlink and not entry.is_file():
                continue

            rel_posix = "/".join(rel_parts + [entry.name])
            stem_parts = rel_parts + [entry.stem]
            module_name = "/".join(stem_parts)

            path_valid = True
            path_error: Optional[str] = None
            if len(module_name.encode("utf-8", errors="replace")) > LUAU_MAX_MODULE_NAME_BYTES:
                path_valid = False
                path_error = f"module name '{module_name}' exceeds {LUAU_MAX_MODULE_NAME_BYTES}-byte limit"
            elif len(stem_parts) > LUAU_MAX_MODULE_DEPTH:
                path_valid = False
                path_error = f"module nesting depth ({len(stem_parts)}) exceeds limit of {LUAU_MAX_MODULE_DEPTH}"
            else:
                for seg in stem_parts:
                    if not _is_valid_luau_module_segment(seg):
                        path_valid = False
                        path_error = f"invalid module path segment '{seg}'"
                        break

            size_bytes = 0
            syntax_errors: List[str] = []
            safety_warnings: List[str] = []
            if entry_is_symlink:
                safety_warnings.append("symlink rejected by vise-luau require() sandbox")
            else:
                try:
                    raw = entry.read_bytes()
                    size_bytes = len(raw)
                    syntax_errors, safety_warnings = _check_luau_module_syntax_and_safety(raw)
                except OSError as exc:
                    syntax_errors.append(f"failed to read module: {exc}")

            modules.append(
                {
                    "name": entry.name,
                    "module_name": module_name,
                    "rel_path": rel_posix,
                    "path": str(entry),
                    "size_bytes": size_bytes,
                    "max_source_bytes": max_source_bytes,
                    "over_size_limit": size_bytes > max_source_bytes,
                    "is_symlink": entry_is_symlink,
                    "path_valid": path_valid,
                    "path_error": path_error,
                    "syntax_ok": len(syntax_errors) == 0,
                    "syntax_errors": syntax_errors,
                    "safety_warnings": safety_warnings,
                }
            )

    _walk(lib_dir, [])
    lib_info["count"] = len(modules)
    return lib_info, modules


def cmd_doctor(args: argparse.Namespace) -> int:
    raw_target = _extract_runner_dir_arg(args)
    target_dir, requested_dir, redirected, runner_exes = resolve_runner_dir(raw_target)

    platform = detect_platform(args.platform, target_dir)
    checks: List[Dict[str, Any]] = []

    def add_check(
        check_id: str,
        status: str,
        message: str,
        fix: Optional[str] = None,
        path: Optional[str] = None,
    ) -> None:
        item: Dict[str, Any] = {
            "id": check_id,
            "status": status,
            "severity": status,
            "message": message,
        }
        if path:
            item["path"] = path
        if fix:
            item["fix"] = fix
        checks.append(item)

    # 0. Runner folder & executable detection
    if redirected:
        add_check(
            "runner.redirect",
            "ok",
            f"Auto-redirected '{requested_dir}' -> '{target_dir}' (runner exe in subfolder)",
        )
    if runner_exes:
        add_check(
            "runner.executable",
            "ok",
            f"Runner executable detected: {', '.join(runner_exes)}",
        )
    else:
        add_check(
            "runner.executable",
            "ok",
            "No known runner executable found in target directory (isolated/staged folder)",
        )

    # 1. Core runtime binaries & VISE proxy state
    runtime_binaries: Dict[str, Any] = {}
    proxy_state = "n/a"
    if platform == "windows":
        proxy_path = target_dir / "xinput1_4.dll"
        proxy_off_path = target_dir / "xinput1_4.dll.off"
        if proxy_path.is_file():
            proxy_state = "active"
            pinfo = inspect_binary_file(proxy_path)
            runtime_binaries["xinput1_4.dll"] = {
                "exists": True,
                "disabled": False,
                "state": "active",
                "format": pinfo.format,
                "valid": pinfo.valid,
                "error": pinfo.error,
            }
            if pinfo.valid and pinfo.format == "PE64":
                add_check("core.xinput_proxy", "ok", "xinput1_4.dll active (valid PE64 x86_64)")
            else:
                add_check(
                    "core.xinput_proxy",
                    "error",
                    f"xinput1_4.dll invalid: {pinfo.error or pinfo.format}",
                    "Reinstall VISE Windows runner bundle via 'vise-manage install'.",
                )
            if proxy_off_path.is_file():
                add_check(
                    "core.xinput_proxy_conflict",
                    "warn",
                    "Both xinput1_4.dll and xinput1_4.dll.off exist in the runner directory",
                    "Remove the stale copy so 'vise-manage toggle' can switch cleanly.",
                )
        elif proxy_off_path.is_file():
            proxy_state = "disabled"
            pinfo = inspect_binary_file(proxy_off_path)
            runtime_binaries["xinput1_4.dll"] = {
                "exists": False,
                "disabled": True,
                "state": "disabled",
                "off_path": str(proxy_off_path),
                "format": pinfo.format,
                "valid": pinfo.valid,
                "error": pinfo.error,
            }
            if pinfo.valid and pinfo.format == "PE64":
                add_check(
                    "core.xinput_proxy",
                    "warn",
                    "VISE proxy is disabled (xinput1_4.dll.off present; valid PE64 x86_64)",
                    f"Run 'vise-manage toggle \"{target_dir}\" --on' to re-enable VISE.",
                )
            else:
                add_check(
                    "core.xinput_proxy",
                    "error",
                    f"xinput1_4.dll.off invalid: {pinfo.error or pinfo.format}",
                    "Reinstall VISE Windows runner bundle via 'vise-manage install'.",
                )
        else:
            proxy_state = "missing"
            runtime_binaries["xinput1_4.dll"] = {
                "exists": False,
                "disabled": False,
                "state": "missing",
            }
            add_check(
                "core.xinput_proxy",
                "error",
                "Missing xinput1_4.dll proxy loader",
                "Install VISE Windows runner bundle via 'vise-manage install --target <runner_dir>'.",
            )

        core_path = target_dir / "vise_core.dll"
        if core_path.is_file():
            cinfo = inspect_binary_file(core_path)
            runtime_binaries["vise_core.dll"] = {
                "exists": True,
                "format": cinfo.format,
                "valid": cinfo.valid,
                "exports_bootstrap": cinfo.exports_vise_core_bootstrap,
                "error": cinfo.error,
            }
            if cinfo.valid and cinfo.format == "PE64" and cinfo.exports_vise_core_bootstrap:
                add_check(
                    "core.runtime",
                    "ok",
                    "vise_core.dll present (valid PE64 x86_64, exports vise_core_bootstrap)",
                )
            elif cinfo.valid and cinfo.format == "PE64":
                add_check(
                    "core.runtime",
                    "warn",
                    "vise_core.dll is valid PE64 but missing vise_core_bootstrap export",
                    "Reinstall vise_core.dll from an official VISE build.",
                )
            else:
                add_check(
                    "core.runtime",
                    "error",
                    f"vise_core.dll invalid: {cinfo.error or cinfo.format}",
                    "Reinstall VISE Windows runner bundle via 'vise-manage install'.",
                )
        else:
            runtime_binaries["vise_core.dll"] = {"exists": False}
            add_check(
                "core.runtime",
                "error",
                "Missing vise_core.dll core runtime",
                "Install VISE Windows runner bundle via 'vise-manage install --target <runner_dir>'.",
            )
    else:
        core_path = target_dir / "libvise_core.so"
        if core_path.is_file():
            cinfo = inspect_binary_file(core_path)
            runtime_binaries["libvise_core.so"] = {
                "exists": True,
                "format": cinfo.format,
                "valid": cinfo.valid,
                "exports_bootstrap": cinfo.exports_vise_core_bootstrap,
                "error": cinfo.error,
            }
            if cinfo.valid and cinfo.format == "ELF64":
                add_check(
                    "core.runtime",
                    "ok",
                    "libvise_core.so present (valid ELF64 x86_64 shared object)",
                )
            else:
                add_check(
                    "core.runtime",
                    "error",
                    f"libvise_core.so invalid: {cinfo.error or cinfo.format}",
                    "Reinstall VISE Linux runner bundle via 'vise-manage install --platform linux'.",
                )
        else:
            runtime_binaries["libvise_core.so"] = {"exists": False}
            add_check(
                "core.runtime",
                "error",
                "Missing libvise_core.so Linux LD_PRELOAD runtime",
                "Install VISE Linux runner bundle via 'vise-manage install --platform linux --target <runner_dir>'.",
            )

    # 1b. Bundle metadata manifest (vise-bundle.json)
    bundle_info = _validate_bundle_manifest_json(target_dir / "vise-bundle.json")
    if bundle_info["present"]:
        if bundle_info["valid"]:
            add_check(
                "bundle.manifest",
                "ok",
                (
                    f"vise-bundle.json valid (version={bundle_info['version']}, "
                    f"target_build={bundle_info['target_build']}, abi={bundle_info['abi']})"
                ),
            )
        else:
            add_check(
                "bundle.manifest",
                "warn",
                f"vise-bundle.json invalid: {bundle_info['error']}",
                "Reinstall VISE from an official release bundle to refresh vise-bundle.json.",
            )

    # 2. vise.ini
    ini_path = target_dir / "vise.ini"
    cfg_result = load_vise_ini(ini_path)
    if not cfg_result.file_found:
        add_check(
            "config.vise_ini",
            "ok",
            "vise.ini not present (runtime will use built-in defaults; enable_overlay=false)",
            path=str(ini_path),
        )
    elif cfg_result.ok:
        add_check(
            "config.vise_ini",
            "ok",
            (
                f"vise.ini valid (tick_hz={cfg_result.config['tick_hz']}, "
                f"log_level={cfg_result.config['log_level']}, "
                f"enable_luau_watch={str(cfg_result.config['enable_luau_watch']).lower()}, "
                f"enable_plugin_watch={str(cfg_result.config['enable_plugin_watch']).lower()}, "
                f"enable_overlay={str(cfg_result.config['enable_overlay']).lower()})"
            ),
            path=str(ini_path),
        )
        if any(k in cfg_result.explicit_keys for k in LUAU_LIMIT_BOUNDS):
            add_check(
                "config.luau_limits",
                "ok",
                (
                    f"Luau limits valid (max_scripts={cfg_result.config['max_scripts']}, "
                    f"max_source_bytes={cfg_result.config['max_source_bytes']}, "
                    f"max_storage_bytes={cfg_result.config['max_storage_bytes']})"
                ),
                path=str(ini_path),
            )
        if cfg_result.config["enable_overlay"]:
            add_check(
                "config.overlay_opt_in",
                "warn",
                "enable_overlay=true is enabled in vise.ini (opt-in DX12 overlay)",
                "Set enable_overlay = false if you only use vise-menu.asi or hit DX12 swapchain issues.",
                path=str(ini_path),
            )
        if cfg_result.config["stop_game_watchdog"]:
            add_check(
                "config.game_watchdog_stopped",
                "warn",
                "stop_game_watchdog=true in vise.ini: the game no longer ends itself after 30 s "
                "without progress, so a real hang lasts until the game is closed",
                "Set stop_game_watchdog = false when you are not debugging a plugin.",
            )
    else:
        if cfg_result.error_details:
            for detail in cfg_result.error_details:
                add_check(
                    "config.vise_ini",
                    "error",
                    f"vise.ini error: {detail['message']}",
                    detail["fix"],
                    path=str(ini_path),
                )
        else:
            for err in cfg_result.errors:
                add_check(
                    "config.vise_ini",
                    "error",
                    f"vise.ini error: {err}",
                    "Fix the invalid line in vise.ini or run 'vise-manage install --force-config'.",
                    path=str(ini_path),
                )

    for dup in cfg_result.duplicate_keys:
        add_check(
            f"config.vise_ini.duplicate_key.{dup['key']}",
            "warn",
            (
                f"vise.ini duplicate key '{dup['key']}' on line {dup['line']} "
                f"(overrides line {dup['first_line']}: '{dup['first_value']}' -> '{dup['value']}')"
            ),
            f"Remove the duplicate '{dup['key']}' entry in vise.ini and keep a single definition.",
            path=str(ini_path),
        )

    for ignored in cfg_result.ignored_luau_keys:
        if ignored["core_key"]:
            fix = f"Move '{ignored['key']}' under [vise]; [luau] only takes {', '.join(LUAU_LIMIT_BOUNDS)}."
        elif ignored["suggestion"]:
            fix = f"Replace '{ignored['key']}' with '{ignored['suggestion']}' under [luau]."
        else:
            fix = f"Remove '{ignored['key']}'; [luau] only takes {', '.join(LUAU_LIMIT_BOUNDS)}."
        add_check(
            f"config.vise_ini.ignored_luau_key.{ignored['key']}",
            "warn",
            f"vise.ini key '{ignored['key']}' on line {ignored['line']} is under [luau], so VISE ignores it",
            fix,
            path=str(ini_path),
        )

    for clamped in cfg_result.clamped_limits:
        add_check(
            f"config.luau_limit_clamped.{clamped['key']}",
            "warn",
            (
                f"vise.ini {clamped['key']}={clamped['configured']} is outside "
                f"[{clamped['min']}, {clamped['max']}] and will be clamped to "
                f"{clamped['clamped']} by vise-luau"
            ),
            f"Set {clamped['key']} in vise.ini to an integer in [{clamped['min']}, {clamped['max']}].",
            path=str(ini_path),
        )

    cfg = cfg_result.config
    profiles_dir = target_dir / cfg["profiles_dir"]
    plugins_dir = target_dir / cfg["plugins_dir"]
    scripts_dir = target_dir / cfg["scripts_dir"]

    # 3. Profiles integrity
    profile_path = profiles_dir / "1.0.2.1.json"
    natives_path = profiles_dir / "natives.1.0.2.1.json"
    prof_ok, prof_data, prof_err = _validate_profile_json(profile_path)
    nat_ok, nat_data, nat_err = _validate_natives_json(natives_path)

    if prof_ok:
        hook_rva = prof_data["hooks"]["script_tick"]["rva"]
        add_check(
            "profiles.build",
            "ok",
            f"profiles/1.0.2.1.json valid (exe={prof_data['executable']}, script_tick={hook_rva})",
        )
    else:
        add_check(
            "profiles.build",
            "error",
            prof_err or "Invalid profiles/1.0.2.1.json",
            "Reinstall profiles/1.0.2.1.json via 'vise-manage install'.",
        )

    if profile_path.is_file():
        try:
            parsed_profile = json.loads(profile_path.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError):
            parsed_profile = None
        if isinstance(parsed_profile, dict):
            hooks = parsed_profile.get("hooks")
            script_context = hooks.get("script_context") if isinstance(hooks, dict) else None
            has_script_context = isinstance(script_context, dict) and (
                bool(script_context.get("rva"))
                or (isinstance(script_context.get("locate"), list) and len(script_context["locate"]) > 0)
            )
            if has_script_context:
                add_check(
                    "profiles.script_context",
                    "ok",
                    "profiles/1.0.2.1.json includes hooks.script_context",
                )
            else:
                add_check(
                    "profiles.script_context",
                    "warn",
                    (
                        "profiles/1.0.2.1.json is missing hooks.script_context "
                        "(profile looks like a pre-v0.3.1 release)"
                    ),
                    "Re-run Install-VISE.cmd to install the v0.3.1 script-context crash guard.",
                )

    if nat_ok:
        nat_count = nat_data["count"]
        add_check(
            "profiles.natives",
            "ok",
            f"profiles/natives.1.0.2.1.json valid ({nat_count:,} native entries)",
        )
        if nat_count < 1000:
            add_check(
                "profiles.natives_count",
                "warn",
                f"profiles/natives.1.0.2.1.json contains only {nat_count} entries (expected ~6,829)",
                "Update profiles/natives.1.0.2.1.json from the latest VISE release.",
            )
    else:
        add_check(
            "profiles.natives",
            "error",
            nat_err or "Invalid profiles/natives.1.0.2.1.json",
            "Reinstall profiles/natives.1.0.2.1.json via 'vise-manage install'.",
        )

    # 4. Plugins inventory, conflict/layout & PE64/ELF64 + vise_plugin_init checks
    plugins = _scan_plugins(plugins_dir)
    plugins_layout = _inspect_plugins_layout(plugins_dir)
    expected_format = "PE64" if platform == "windows" else "ELF64"
    expected_ext = ".asi" if platform == "windows" else ".so"
    enabled_plugins = [p for p in plugins if p["state"] == "enabled"]
    disabled_plugins = [p for p in plugins if p["state"] == "disabled"]
    has_enabled_luau_plugin = False

    if not plugins_dir.is_dir():
        add_check(
            "plugins.dir",
            "warn",
            f"Plugins directory '{cfg['plugins_dir']}' does not exist",
            f"Create '{plugins_dir}' or run 'vise-manage install'.",
            path=str(plugins_dir),
        )
    else:
        for bsym in plugins_layout["broken_symlinks"]:
            if bsym["state"] == "enabled":
                add_check(
                    f"plugins.broken_symlink.{bsym['name']}",
                    "error",
                    f"Broken symlink in plugins/: '{bsym['name']}' -> '{bsym['target']}'",
                    f"Remove the broken symlink '{bsym['path']}' or point it to a valid {expected_ext} plugin binary.",
                    path=bsym["path"],
                )
            else:
                add_check(
                    f"plugins.broken_symlink.disabled.{bsym['name']}",
                    "warn",
                    f"Broken symlink in plugins/.disabled/: '{bsym['name']}' -> '{bsym['target']}'",
                    f"Remove the stale broken symlink '{bsym['path']}'.",
                    path=bsym["path"],
                )

        for conflict in plugins_layout["basename_conflicts"]:
            add_check(
                f"plugins.conflict.basename.{conflict['stem']}",
                conflict["severity"],
                (
                    f"Colliding plugin basenames in plugins/ for '{conflict['stem']}': "
                    + ", ".join(conflict["names"])
                ),
                (
                    f"Remove or disable duplicate plugin binaries so only one '{conflict['stem']}' "
                    "plugin remains active in plugins/."
                ),
                path=str(plugins_dir),
            )

        for ed_conflict in plugins_layout["enabled_disabled_conflicts"]:
            add_check(
                f"plugins.conflict.enabled_disabled.{ed_conflict['name'].lower()}",
                "warn",
                f"Plugin '{ed_conflict['name']}' exists in both plugins/ and plugins/.disabled/",
                f"Remove the stale copy '{ed_conflict['disabled_path']}' so 'vise-manage plugins enable/disable' works cleanly.",
                path=ed_conflict["disabled_path"],
            )

        for p in enabled_plugins:
            if p["exports_vise_luau_watch"]:
                has_enabled_luau_plugin = True
            if p["size_bytes"] == 0:
                add_check(
                    f"plugins.zero_byte.{p['name']}",
                    "error",
                    f"Plugin '{p['name']}' is a 0-byte empty binary",
                    f"Remove the empty file or reinstall '{p['name']}' from a valid VISE/mod build.",
                    path=p["path"],
                )
            elif not p["name"].lower().endswith(expected_ext):
                add_check(
                    f"plugin.{p['name']}",
                    "warn",
                    f"Plugin '{p['name']}' does not match {platform} extension '{expected_ext}'",
                    f"Disable or replace with a {platform} ({expected_ext}) build.",
                    path=p["path"],
                )
            elif not p["valid_binary"] or p["format"] != expected_format:
                add_check(
                    f"plugin.{p['name']}",
                    "error",
                    f"Plugin '{p['name']}' is not a valid {expected_format} binary ({p['binary_error'] or p['format']})",
                    f"Rebuild or disable with 'vise-manage plugins disable {p['name']} --target {target_dir}'.",
                    path=p["path"],
                )
            elif not p["exports_vise_plugin_init"]:
                add_check(
                    f"plugin.{p['name']}",
                    "warn",
                    f"Plugin '{p['name']}' is valid {expected_format} without 'vise_plugin_init', so VISE keeps it loaded as a plain module but does not call it",
                    f"Nothing to do for a plain ASI. A VISE plugin needs VISE_PLUGIN_ENTRY / vise_plugin_init; disable it with 'vise-manage plugins disable {p['name']} --target {target_dir}'.",
                    path=p["path"],
                )
            else:
                add_check(
                    f"plugin.{p['name']}",
                    "ok",
                    f"Plugin '{p['name']}' valid ({p['format']} {p['arch']}, exports vise_plugin_init)",
                    path=p["path"],
                )

        for p in disabled_plugins:
            if p["size_bytes"] == 0:
                add_check(
                    f"plugins.zero_byte.disabled.{p['name']}",
                    "warn",
                    f"Disabled plugin '{p['name']}' in plugins/.disabled/ is a 0-byte empty file",
                    f"Remove the empty file '{p['path']}' so it is not accidentally re-enabled.",
                    path=p["path"],
                )

        if not enabled_plugins:
            add_check(
                "plugins.inventory",
                "ok",
                f"No active plugins installed ({len(disabled_plugins)} disabled)",
                path=str(plugins_dir),
            )

    # 5. Luau scripts inventory & health checks (using effective limits from vise.ini)
    effective_max_scripts = int(cfg["max_scripts"])
    effective_max_source_bytes = int(cfg["max_source_bytes"])
    effective_directory_limit = max(LUAU_MAX_DIRECTORY_ENTRIES, effective_max_scripts * 4)

    if scripts_dir.is_symlink():
        add_check(
            "scripts.dir_symlink",
            "error",
            f"Scripts directory '{cfg['scripts_dir']}' is a symlink; DirectoryWatch rejects symlinked script directories",
            f"Replace '{scripts_dir}' with a regular directory containing .luau scripts.",
            path=str(scripts_dir),
        )

    scripts = _scan_scripts(scripts_dir, max_source_bytes=effective_max_source_bytes)
    enabled_scripts = [s for s in scripts if s["state"] == "enabled"]
    regular_enabled_scripts = [s for s in enabled_scripts if not s.get("is_symlink")]
    disabled_scripts = [s for s in scripts if s["state"] == "disabled"]

    if enabled_scripts:
        add_check(
            "scripts.inventory",
            "ok",
            f"Found {len(enabled_scripts)} active Luau script(s), {len(disabled_scripts)} disabled",
            path=str(scripts_dir),
        )
        if not has_enabled_luau_plugin:
            expected_luau = "vise-luau.asi" if platform == "windows" else "libvise-luau.so"
            add_check(
                "scripts.luau_plugin",
                "warn",
                f"Active Luau scripts found, but no enabled Luau plugin ({expected_luau}) exporting vise_luau_watch_directory",
                f"Install or enable {expected_luau} so scripts/*.luau will execute.",
                path=str(plugins_dir),
            )
        if not cfg["enable_luau_watch"]:
            add_check(
                "scripts.luau_watch_disabled",
                "warn",
                "Active Luau scripts found, but enable_luau_watch=false in vise.ini",
                "Set enable_luau_watch = true in vise.ini to run scripts automatically.",
                path=str(ini_path),
            )
        if len(regular_enabled_scripts) > effective_max_scripts:
            add_check(
                "scripts.count_limit",
                "warn",
                f"{len(regular_enabled_scripts)} active Luau scripts exceed the watcher limit of {effective_max_scripts}",
                "Disable unused scripts with 'vise-manage scripts disable <name> --target <runner_dir>' or raise max_scripts in vise.ini.",
                path=str(scripts_dir),
            )
        for s in enabled_scripts:
            if s.get("broken_symlink"):
                add_check(
                    f"script.{s['name']}.symlink",
                    "error",
                    f"Script '{s['name']}' is a broken symlink (rejected by DirectoryWatch)",
                    f"Remove the broken symlink '{s['path']}' or replace it with a regular .luau file.",
                    path=s["path"],
                )
                continue
            if s.get("is_symlink"):
                add_check(
                    f"script.{s['name']}.symlink",
                    "warn",
                    f"Script '{s['name']}' is a symlink; DirectoryWatch skips symlinked .luau scripts",
                    f"Replace the symlink '{s['path']}' with a regular .luau file inside scripts/.",
                    path=s["path"],
                )
            if s["over_size_limit"]:
                add_check(
                    f"script.{s['name']}",
                    "warn",
                    (
                        f"Script '{s['name']}' ({s['size_bytes']} bytes) exceeds configured "
                        f"max_source_bytes ({effective_max_source_bytes} bytes)"
                    ),
                    (
                        f"Trim script size below {effective_max_source_bytes:,} bytes, split shared code into "
                        "scripts/lib/, or raise max_source_bytes in vise.ini."
                    ),
                    path=s["path"],
                )
            broken_reqs = s.get("broken_requires") or []
            if broken_reqs:
                summary_parts = [
                    f"line {r['line']}: require('{r['target']}') ({r['reason']})"
                    for r in broken_reqs[:5]
                ]
                extra = f" (+{len(broken_reqs) - 5} more)" if len(broken_reqs) > 5 else ""
                add_check(
                    f"script.{s['name']}.require",
                    "error",
                    (
                        f"Script '{s['name']}' has {len(broken_reqs)} broken require() target(s): "
                        + "; ".join(summary_parts)
                        + extra
                    ),
                    broken_reqs[0]["fix"],
                    path=s["path"],
                )
    else:
        add_check(
            "scripts.inventory",
            "ok",
            f"No active Luau scripts ({len(disabled_scripts)} disabled)",
            path=str(scripts_dir),
        )

    legacy_demos: List[str] = []
    if (scripts_dir / "reminder.luau").is_file():
        legacy_demos.append(f"{cfg['scripts_dir']}/reminder.luau")
    if (plugins_dir / "hello.asi").is_file():
        legacy_demos.append(f"{cfg['plugins_dir']}/hello.asi")
    if legacy_demos:
        add_check(
            "runtime.legacy_demos",
            "warn",
            (
                "Legacy starter demo(s) present: "
                + ", ".join(legacy_demos)
                + ". These can cause periodic log flushing/stutter or unnecessary noise."
            ),
            (
                "Disable them with 'vise-manage scripts disable reminder' / "
                "'vise-manage plugins disable hello', or 'vise-manage toggle', "
                "or move them out of the runner directory."
            ),
        )
    else:
        add_check(
            "runtime.legacy_demos",
            "ok",
            "No legacy starter demos (scripts/reminder.luau, plugins/hello.asi)",
        )

    if scripts_dir.is_dir():
        try:
            direct_script_entries = sum(1 for _ in scripts_dir.iterdir())
        except OSError:
            direct_script_entries = 0
        if direct_script_entries > effective_directory_limit:
            add_check(
                "scripts.directory_limit",
                "warn",
                (
                    f"scripts/ contains {direct_script_entries} direct entries, exceeding "
                    f"DirectoryWatch's directory_limit of {effective_directory_limit}"
                ),
                "Remove or move excess files/subdirectories out of scripts/ so DirectoryWatch can monitor all scripts.",
            )

    # 5a. Shared Luau library modules (scripts/lib/*.luau)
    lib_dir_info, lib_modules = _scan_lib_modules(scripts_dir, effective_max_source_bytes)
    if lib_dir_info["is_symlink"]:
        add_check(
            "scripts.lib_symlink",
            "warn",
            "scripts/lib/ is a symlink; vise-luau rejects symlinked require() module directories",
            "Replace scripts/lib/ with a regular directory containing .luau modules.",
        )
    elif lib_dir_info["exists"]:
        add_check(
            "scripts.lib_modules",
            "ok",
            (
                f"Found {len(lib_modules)} shared Luau module(s) in scripts/lib/ "
                f"(max_source_bytes={effective_max_source_bytes})"
            ),
        )
        for mod in lib_modules:
            mod_id = mod["module_name"]
            if mod["is_symlink"]:
                add_check(
                    f"lib_module.{mod_id}.symlink",
                    "warn",
                    f"Shared module 'scripts/lib/{mod['rel_path']}' is a symlink (rejected by vise-luau)",
                    "Replace the symlink with a regular .luau file inside scripts/lib/.",
                )
            if not mod["path_valid"]:
                add_check(
                    f"lib_module.{mod_id}.path",
                    "warn",
                    f"Shared module 'scripts/lib/{mod['rel_path']}' has invalid require() path: {mod['path_error']}",
                    "Rename the module using ASCII letters, digits, '_', '-', '.' (max depth 4).",
                )
            if mod["over_size_limit"]:
                add_check(
                    f"lib_module.{mod_id}.size",
                    "warn",
                    (
                        f"Shared module 'scripts/lib/{mod['rel_path']}' ({mod['size_bytes']} bytes) "
                        f"exceeds configured max_source_bytes ({effective_max_source_bytes} bytes)"
                    ),
                    (
                        f"Trim module below {effective_max_source_bytes:,} bytes or raise "
                        "max_source_bytes in vise.ini (up to 1048576)."
                    ),
                )
            if not mod["syntax_ok"]:
                add_check(
                    f"lib_module.{mod_id}.syntax",
                    "error",
                    (
                        f"Shared module 'scripts/lib/{mod['rel_path']}' syntax/encoding error: "
                        + "; ".join(mod["syntax_errors"])
                    ),
                    f"Fix syntax or UTF-8 encoding errors in 'scripts/lib/{mod['rel_path']}'.",
                )
            for sw in mod["safety_warnings"]:
                if mod["is_symlink"] and "symlink" in sw:
                    continue
                add_check(
                    f"lib_module.{mod_id}.safety",
                    "warn",
                    f"Shared module 'scripts/lib/{mod['rel_path']}' safety warning: {sw}",
                    f"Review 'scripts/lib/{mod['rel_path']}' for sandbox compatibility.",
                )

    # 5b. Install manifest SHA-256 verification (when present)
    manifest_path = target_dir / MANIFEST_FILE_NAME
    manifest_info: Dict[str, Any] = {
        "present": manifest_path.is_file(),
        "checked": 0,
        "modified": [],
        "missing": [],
    }
    if manifest_path.is_file():
        try:
            manifest_data = json.loads(manifest_path.read_text(encoding="utf-8"))
            if not isinstance(manifest_data, dict) or not isinstance(manifest_data.get("files"), list):
                raise ValueError("missing 'files' list")
        except (OSError, json.JSONDecodeError, ValueError) as exc:
            manifest_info["error"] = str(exc)
            add_check(
                "manifest.integrity",
                "warn",
                f"{MANIFEST_FILE_NAME} is unreadable or malformed: {exc}",
                "Re-run 'vise-manage install' to regenerate the install manifest.",
            )
        else:
            missing_files: List[str] = []
            modified_files: List[str] = []
            checked_files = 0
            for entry in manifest_data["files"]:
                if not isinstance(entry, dict):
                    continue
                rel = entry.get("path")
                expected_sha = entry.get("sha256")
                if not isinstance(rel, str) or not isinstance(expected_sha, str):
                    continue
                norm_rel = normalize_archive_relpath(rel)
                if not norm_rel:
                    modified_files.append(rel)
                    continue
                checked_files += 1
                try:
                    file_path = ensure_within_dir(target_dir, target_dir / norm_rel)
                except CliError:
                    modified_files.append(rel)
                    continue
                if not file_path.is_file():
                    if norm_rel.lower() == "xinput1_4.dll" and (target_dir / "xinput1_4.dll.off").is_file():
                        off_path = target_dir / "xinput1_4.dll.off"
                        if sha256_file(off_path).lower() != expected_sha.lower():
                            modified_files.append(norm_rel)
                    else:
                        missing_files.append(norm_rel)
                elif sha256_file(file_path).lower() != expected_sha.lower():
                    modified_files.append(norm_rel)
            manifest_info["checked"] = checked_files
            manifest_info["missing"] = missing_files
            manifest_info["modified"] = modified_files
            if missing_files:
                add_check(
                    "manifest.missing",
                    "warn",
                    f"Install manifest reports {len(missing_files)} missing file(s): {', '.join(missing_files)}",
                    "Re-run 'vise-manage install' to restore missing files.",
                )
            if modified_files:
                add_check(
                    "manifest.modified",
                    "warn",
                    f"Install manifest reports {len(modified_files)} modified file(s): {', '.join(modified_files)}",
                    "Verify intentional edits or re-run 'vise-manage install' to restore original files.",
                )
            if not missing_files and not modified_files:
                add_check(
                    "manifest.integrity",
                    "ok",
                    f"Install manifest verified ({checked_files} file(s) match SHA-256)",
                )

    # 5c. mods/ Layer 1 loose overrides & mods/stream/ Layer 2 streaming assets
    mods_info = _scan_mods(target_dir)
    if mods_info["exists"]:
        add_check(
            "mods.inventory",
            "ok",
            (
                f"mods/ inventory: {mods_info['layer1_count']} Layer 1 override(s), "
                f"{mods_info['layer2_count']} Layer 2 stream asset(s) "
                f"({mods_info['layer2_rsc8_valid']} RSC8 valid)"
            ),
        )
        if mods_info["layer2_non_rsc8"] > 0:
            bad_names = [a["rel_path"] for a in mods_info["layer2"] if not a["is_rsc8"]][:5]
            extra = (
                f" (+{mods_info['layer2_non_rsc8'] - len(bad_names)} more)"
                if mods_info["layer2_non_rsc8"] > len(bad_names)
                else ""
            )
            add_check(
                "mods.stream_rsc8",
                "warn",
                (
                    f"{mods_info['layer2_non_rsc8']} Layer 2 asset(s) in mods/stream/ lack "
                    f"RSC8 magic (0x38435352): {', '.join(bad_names)}{extra}"
                ),
                "Verify non-RSC8 files in mods/stream/ are valid RAGE9 streaming resources or move loose data into mods/<mount>/.",
            )
        total_long = mods_info["layer1_long_paths"] + mods_info["layer2_long_paths"]
        if total_long > 0:
            add_check(
                "mods.path_length",
                "warn",
                (
                    f"{total_long} mod file(s) exceed RAGE's {VFS_MAX_LOCAL_PATH_BYTES}-byte local path limit "
                    f"(Layer 1={mods_info['layer1_long_paths']}, Layer 2={mods_info['layer2_long_paths']})"
                ),
                "Move the runner folder closer to drive root or shorten mod filenames below 250 UTF-8 bytes.",
            )

    # 5d. Plugin user configs (plugins/vise-mnk.ini & plugins/vise-menu-settings.json, when present)
    plugin_configs = _inspect_plugin_user_configs(plugins_dir)
    mnk_cfg_info = plugin_configs["vise_mnk_ini"]
    if mnk_cfg_info["exists"]:
        if mnk_cfg_info["errors"]:
            for err in mnk_cfg_info["errors"]:
                add_check(
                    "config.vise_mnk_ini",
                    "error",
                    f"plugins/vise-mnk.ini error: {err}",
                    "Fix plugins/vise-mnk.ini or reset it with 'vise-manage mnk --target <runner_dir> --enable'.",
                )
        else:
            vals = mnk_cfg_info["values"]
            add_check(
                "config.vise_mnk_ini",
                "ok",
                (
                    f"plugins/vise-mnk.ini valid (enabled={str(vals['enabled']).lower()}, "
                    f"sens={vals['sensitivity']:.2f}, aim={vals['aim_sens_mult']:.2f}, "
                    f"deadzone={vals['deadzone_comp']:.2f})"
                ),
            )
        for clamped in mnk_cfg_info["clamped"]:
            add_check(
                f"config.vise_mnk_ini.clamped.{clamped['key']}",
                "warn",
                (
                    f"plugins/vise-mnk.ini {clamped['key']}={clamped['configured']} is outside "
                    f"[{clamped['min']:.2f}, {clamped['max']:.2f}] and will be clamped to "
                    f"{clamped['clamped']:.2f}"
                ),
                f"Set {clamped['key']} in plugins/vise-mnk.ini within [{clamped['min']:.2f}, {clamped['max']:.2f}] or via 'vise-manage mnk'.",
            )
        for warn_msg in mnk_cfg_info["warnings"]:
            add_check(
                "config.vise_mnk_ini.warn",
                "warn",
                f"plugins/vise-mnk.ini: {warn_msg}",
                "Remove unknown or malformed lines from plugins/vise-mnk.ini or rewrite it via 'vise-manage mnk'.",
            )

    menu_cfg_info = plugin_configs["vise_menu_settings_json"]
    if menu_cfg_info["exists"]:
        if menu_cfg_info["ok"]:
            add_check(
                "config.vise_menu_settings",
                "ok",
                "plugins/vise-menu-settings.json valid (JSON object)",
            )
        else:
            add_check(
                "config.vise_menu_settings",
                "warn",
                f"plugins/vise-menu-settings.json invalid: {menu_cfg_info['error']}",
                "Back up and remove plugins/vise-menu-settings.json so vise-menu.asi regenerates clean defaults.",
            )

    # 6. vise.log analysis
    log_path = target_dir / "vise.log"
    log_info = parse_vise_log(log_path)
    log_faults = scan_vise_log_runtime_faults(log_path)
    log_info["runtime_faults"] = log_faults
    if not log_info["exists"]:
        add_check(
            "log.presence",
            "ok",
            "No vise.log yet (launch the runner once to capture live runtime diagnostics)",
        )
        add_check(
            "log.runtime_health",
            "ok",
            "No vise.log yet (game not launched yet)",
        )
    else:
        if log_info["matched_image"]:
            mi = log_info["matched_image"]
            add_check(
                "log.matched_image",
                "ok",
                f"Matched {mi['executable']} ({mi['build']}) at base {mi['base']}",
            )
        else:
            add_check(
                "log.matched_image",
                "warn",
                "vise.log has no matched target image (runner may have stayed in WAITING_FOR_IMAGE)",
                "Verify profiles/1.0.2.1.json matches your title build and the runner mapped game_scarlett_master.exe.",
            )

        if log_info["verified_natives"] is not None:
            skipped = log_info["skipped_natives"] or 0
            add_check(
                "log.natives",
                "ok",
                f"Live natives verified: {log_info['verified_natives']} verified, {skipped} skipped",
            )

        hook_st = log_info["script_thread_hook"]
        if hook_st["status"] == "installed":
            add_check(
                "log.script_hook",
                "ok",
                f"Script-thread inline hook installed at {hook_st['address']} (rva={hook_st['rva']}, len={hook_st['patch_len']})",
            )
        elif hook_st["status"] == "skipped":
            add_check(
                "log.script_hook",
                "warn",
                f"Script-thread inline hook skipped ({hook_st['detail']})",
                "Check runner W^X/SELinux settings or conflicting hooks at 0x03DE2550.",
            )

        if log_info["plugin_load_counts"] and log_info["plugin_load_counts"]["failed"] > 0:
            failed_n = log_info["plugin_load_counts"]["failed"]
            add_check(
                "log.plugin_failures",
                "error",
                f"vise.log reports {failed_n} plugin load failure(s)",
                "Check the [ERROR] lines in vise.log and disable or rebuild failing plugins.",
            )

        for w in log_info["warnings"]:
            add_check("log.warn", "warn", f"vise.log:{w['line']}: {w['message']}", w["fix"])
        for e in log_info["errors"]:
            add_check("log.error", "error", f"vise.log:{e['line']}: {e['message']}", e["fix"])

        fault_count = int(log_faults.get("fault_count") or 0)
        if fault_count == 0:
            add_check(
                "log.runtime_health",
                "ok",
                "vise.log tail shows no runtime faults",
            )
        else:
            snippet = log_faults.get("last_snippet") or ""
            add_check(
                "log.runtime_health",
                "warn",
                f"vise.log tail has {fault_count} runtime fault line(s); last: {snippet}",
                "Review recent [ERROR], SEH, fault, exception, or unhandled lines in vise.log.",
            )

    error_count = sum(1 for c in checks if c["status"] == "error")
    warn_count = sum(1 for c in checks if c["status"] == "warn")
    ok_count = sum(1 for c in checks if c["status"] == "ok")
    overall = "unhealthy" if error_count > 0 else ("warnings" if warn_count > 0 else "healthy")

    report = {
        "schema": "vise.doctor.v1",
        "target": str(target_dir),
        "requested_target": str(requested_dir),
        "redirected": redirected,
        "platform": platform,
        "status": overall,
        "summary": {"ok": ok_count, "warnings": warn_count, "errors": error_count},
        "runner": {
            "executables": runner_exes,
            "present": bool(runner_exes),
            "redirected": redirected,
        },
        "proxy_state": proxy_state,
        "bundle": bundle_info,
        "runtime_binaries": runtime_binaries,
        "config": {
            "path": str(ini_path),
            "exists": cfg_result.file_found,
            "ok": cfg_result.ok,
            "values": cfg_result.config,
            "errors": cfg_result.errors,
            "duplicate_keys": cfg_result.duplicate_keys,
            "clamped_limits": cfg_result.clamped_limits,
            "ignored_luau_keys": cfg_result.ignored_luau_keys,
        },
        "profiles": {
            "dir": str(profiles_dir),
            "build_profile_ok": prof_ok,
            "build_profile": prof_data if prof_ok else None,
            "natives_catalog_ok": nat_ok,
            "natives_catalog": nat_data if nat_ok else None,
        },
        "plugins": plugins,
        "plugins_layout": plugins_layout,
        "scripts": scripts,
        "lib_dir": lib_dir_info,
        "lib_modules": lib_modules,
        "mods": mods_info,
        "plugin_configs": plugin_configs,
        "manifest": manifest_info,
        "log": log_info,
        "checks": checks,
    }

    if args.json:
        print(json.dumps(report, indent=2))
    else:
        print(f"VISE Doctor ({platform}) - {target_dir}")
        print(f"Status: {overall.upper()} ({ok_count} ok, {warn_count} warning(s), {error_count} error(s))")
        print()
        for chk in checks:
            tag = {"ok": "OK  ", "warn": "WARN", "error": "ERR "}[chk["status"]]
            print(f"  [{tag}] {chk['message']}")
            if chk.get("fix"):
                print(f"         Fix: {chk['fix']}")

        if log_info["exists"]:
            print()
            print("Runtime Log Summary (vise.log):")
            if log_info["matched_image"]:
                mi = log_info["matched_image"]
                print(f"  Image Base     : {mi['base']} ({mi['executable']} {mi['build']})")
            if log_info["verified_natives"] is not None:
                print(
                    f"  Verified Native: {log_info['verified_natives']} "
                    f"(skipped={log_info['skipped_natives']}, registered={log_info['total_registered_natives']})"
                )
            if log_info["loaded_plugins"]:
                print(f"  Loaded Plugins : {', '.join(log_info['loaded_plugins'])}")
            hook_st = log_info["script_thread_hook"]
            print(
                f"  Script Hook    : {hook_st['status']}"
                + (f" @ {hook_st['address']}" if hook_st.get("address") else "")
            )
            if log_info["luau_watch"]["status"] != "not_observed":
                lw = log_info["luau_watch"]
                print(f"  Luau Watch     : {lw['status']}" + (f" ({lw['path']})" if lw.get("path") else ""))

    return 1 if error_count > 0 else 0


# ---------------------------------------------------------------------------
# Plugins & Scripts Enable / Disable / List
# ---------------------------------------------------------------------------


def _resolve_managed_dirs(target_dir: Path, key: str, default_subdir: str) -> Tuple[Path, Path]:
    if not target_dir.is_dir():
        raise CliError(f"Target runner directory does not exist: '{target_dir}'")
    cfg = load_vise_ini(target_dir / "vise.ini").config
    rel = cfg.get(key, default_subdir)
    if not is_safe_relative_subdir(rel):
        rel = default_subdir
    active_dir = ensure_within_dir(target_dir, target_dir / rel)
    disabled_dir = active_dir / ".disabled"
    return active_dir, disabled_dir


def _find_item_in_dir(
    directory: Path, validated_name: str, extensions: Sequence[str], kind: str
) -> Path:
    if directory.is_symlink():
        raise CliError(f"Refusing to operate on symlinked {kind} directory: '{directory}'")
    if not directory.is_dir():
        raise CliError(f"Directory does not exist: '{directory}'")

    allowed_exts = tuple(ext.lower() for ext in extensions)

    def _has_allowed_ext(name: str) -> bool:
        low = name.lower()
        return any(low.endswith(ext) for ext in allowed_exts)

    direct = directory / validated_name
    if direct.is_symlink():
        raise CliError(f"Refusing to move symlinked {kind}: '{direct}'")
    if direct.is_file():
        if not _has_allowed_ext(direct.name):
            ext_list = ", ".join(allowed_exts)
            raise CliError(
                f"Refusing to move non-{kind} file '{direct.name}' (expected extension: {ext_list})."
            )
        return ensure_safe_write_target(directory, direct)

    # Case-insensitive exact match or extension-completed match
    candidates: List[Path] = []
    lower_target = validated_name.lower()
    possible_names = {lower_target} if _has_allowed_ext(lower_target) else set()
    if not _has_allowed_ext(lower_target):
        for ext in allowed_exts:
            possible_names.add(lower_target + ext)

    for entry in sorted(directory.iterdir(), key=lambda p: p.name.lower()):
        if entry.name.lower() in possible_names:
            if entry.is_symlink():
                raise CliError(f"Refusing to move symlinked {kind}: '{entry}'")
            if entry.is_file():
                candidates.append(entry)

    if len(candidates) == 1:
        return ensure_safe_write_target(directory, candidates[0])
    if len(candidates) > 1:
        names = ", ".join(c.name for c in candidates)
        raise CliError(
            f"Ambiguous {kind} name '{validated_name}': matches {names}. Specify the full filename."
        )
    raise CliError(f"{kind.capitalize()} '{validated_name}' not found in '{directory}'.")


def _toggle_item(
    src_dir: Path,
    dst_dir: Path,
    raw_name: str,
    extensions: Sequence[str],
    kind: str,
    action_label: str,
    force: bool = False,
) -> Dict[str, str]:
    safe_name = validate_single_filename(raw_name, kind)
    if src_dir.is_symlink():
        raise CliError(f"Refusing to operate on symlinked {kind} directory: '{src_dir}'")
    if dst_dir.is_symlink():
        raise CliError(f"Refusing to operate on symlinked {kind} directory: '{dst_dir}'")
    try:
        src_file = _find_item_in_dir(src_dir, safe_name, extensions, kind)
    except CliError as src_err:
        err_msg = str(src_err)
        if (
            not err_msg.startswith(("Ambiguous ", "Refusing "))
            and dst_dir.is_dir()
            and not dst_dir.is_symlink()
        ):
            try:
                existing_dst = _find_item_in_dir(dst_dir, safe_name, extensions, kind)
            except CliError:
                existing_dst = None
            if existing_dst is not None:
                raise CliError(
                    f"{kind.capitalize()} '{existing_dst.name}' is already {action_label} ('{existing_dst}')."
                ) from None
        raise src_err
    dst_dir.mkdir(parents=True, exist_ok=True)
    dst_file = ensure_safe_write_target(dst_dir, dst_dir / src_file.name)

    if dst_file.exists() and not force:
        raise CliError(
            f"Destination '{dst_file}' already exists. Re-run with --force to replace it."
        )

    shutil.move(str(src_file), str(dst_file))
    return {
        "name": src_file.name,
        "action": action_label,
        "from": str(src_file),
        "to": str(dst_file),
    }


def cmd_plugins(args: argparse.Namespace) -> int:
    target_dir = Path(args.target).resolve()
    plugins_dir, disabled_dir = _resolve_managed_dirs(target_dir, "plugins_dir", "plugins")

    if args.action == "list":
        items = _scan_plugins(plugins_dir)
        payload = {
            "schema": "vise.plugins.v1",
            "target": str(target_dir),
            "plugins_dir": str(plugins_dir),
            "plugins": items,
        }
        if args.json:
            print(json.dumps(payload, indent=2))
        else:
            print(f"VISE Plugins - {plugins_dir}")
            if not items:
                print("  (no plugins found)")
            for p in items:
                state = "ENABLED " if p["state"] == "enabled" else "DISABLED"
                abi = "ABI-OK" if p["exports_vise_plugin_init"] else "NO-INIT"
                print(
                    f"  [{state}] {p['name']} ({p['format']} {p['arch']}, {abi}, {p['size_bytes']} bytes)"
                )
        return 0

    if not args.name:
        raise CliError(f"'plugins {args.action}' requires a plugin <name>.")

    if args.action == "disable":
        res = _toggle_item(
            plugins_dir,
            disabled_dir,
            args.name,
            (".asi", ".so"),
            "plugin",
            "disabled",
            force=args.force,
        )
    elif args.action == "enable":
        res = _toggle_item(
            disabled_dir,
            plugins_dir,
            args.name,
            (".asi", ".so"),
            "plugin",
            "enabled",
            force=args.force,
        )
    else:
        raise CliError(f"Unknown plugins action '{args.action}'.")

    if args.json:
        print(json.dumps(res, indent=2))
    else:
        print(f"Plugin '{res['name']}' {res['action']}: {res['to']}")
    return 0


def cmd_scripts(args: argparse.Namespace) -> int:
    target_dir = Path(args.target).resolve()
    scripts_dir, disabled_dir = _resolve_managed_dirs(target_dir, "scripts_dir", "scripts")

    if args.action == "list":
        items = _scan_scripts(scripts_dir)
        payload = {
            "schema": "vise.scripts.v1",
            "target": str(target_dir),
            "scripts_dir": str(scripts_dir),
            "scripts": items,
        }
        if args.json:
            print(json.dumps(payload, indent=2))
        else:
            print(f"VISE Luau Scripts - {scripts_dir}")
            if not items:
                print("  (no .luau scripts found)")
            for s in items:
                state = "ENABLED " if s["state"] == "enabled" else "DISABLED"
                warn = " [over the size limit]" if s["over_size_limit"] else ""
                print(f"  [{state}] {s['name']} ({s['size_bytes']} bytes){warn}")
        return 0

    if not args.name:
        raise CliError(f"'scripts {args.action}' requires a script <name>.")

    if args.action == "disable":
        res = _toggle_item(
            scripts_dir,
            disabled_dir,
            args.name,
            (".luau",),
            "script",
            "disabled",
            force=args.force,
        )
    elif args.action == "enable":
        res = _toggle_item(
            disabled_dir,
            scripts_dir,
            args.name,
            (".luau",),
            "script",
            "enabled",
            force=args.force,
        )
    else:
        raise CliError(f"Unknown scripts action '{args.action}'.")

    if args.json:
        print(json.dumps(res, indent=2))
    else:
        print(f"Script '{res['name']}' {res['action']}: {res['to']}")
    return 0


# ---------------------------------------------------------------------------
# Offline Terminal Lookup (1.0.2.1 Binary-Verified Datasets)
# ---------------------------------------------------------------------------

LOOKUP_KINDS = ("all", "native", "vehicle", "weapon", "explosion", "radio", "mod", "protagonist", "landmark")

_LOOKUP_KIND_ORDER: Dict[str, int] = {
    "native": 0,
    "vehicle": 1,
    "weapon": 2,
    "explosion": 3,
    "radio": 4,
    "mod": 5,
    "protagonist": 6,
    "landmark": 7,
}

_KNOWN_NATIVE_ABI_NOTES: Dict[str, str] = {
    "0X895CEAF912BFC7FF": "DEAD write-only queue in 1.0.2.1; use PERSCHAR swap",
    "0X91D0AAF83DCF226A": "Returns RADIANS (not degrees) in 1.0.2.1",
    "0XA7D6A859FDAD2D4A": "Returns RADIANS (not degrees) in 1.0.2.1",
    "0XA0A1CFBB9A79C349": "Always pass scriptResourceId=0 (-1 crashes on bit 30)",
}


def discover_repo_root(repo_arg: Optional[str] = None) -> Path:
    """Resolve the VISE repository root containing profiles/ and docs/re-deep/."""
    if repo_arg:
        repo_path = Path(repo_arg).resolve()
        if not repo_path.is_dir():
            raise CliError(f"Repository path does not exist or is not a directory: '{repo_path}'")
        return repo_path

    candidates = [
        Path(__file__).resolve().parent.parent,
        Path.cwd().resolve(),
    ]
    for cand in candidates:
        if (cand / "profiles" / "natives.1.0.2.1.json").is_file() or (
            cand / "docs" / "re-deep"
        ).is_dir():
            return cand
    return candidates[0]


def _normalize_hex_str(raw: str) -> str:
    s = raw.strip().lower()
    if s.startswith("0x"):
        s = s[2:]
    return s.lstrip("0") or "0"


def _parse_hex_query(query: str) -> Optional[str]:
    s = query.strip().lower()
    if s.startswith("0x"):
        body = s[2:]
        if body and all(ch in "0123456789abcdef" for ch in body):
            return body.lstrip("0") or "0"
        return None
    if len(s) in (8, 16) and all(ch in "0123456789abcdef" for ch in s):
        return s.lstrip("0") or "0"
    return None


def _compact_note(text: str, limit: int = 120) -> str:
    clean = " ".join(text.split())
    if len(clean) <= limit:
        return clean
    return clean[: limit - 3].rstrip() + "..."


def _score_lookup_candidate(
    query_low: str,
    query_hex: Optional[str],
    *,
    name: str,
    hashes: Sequence[str],
    exact_ids: Sequence[str] = (),
    primary_fields: Sequence[str] = (),
    secondary_fields: Sequence[str] = (),
) -> Optional[int]:
    """Return a match tier (0=best .. 4=broadest) or None if no match."""
    name_low = name.lower()
    short_name_low = name_low.split("::", 1)[1] if "::" in name_low else name_low

    # Tier 0: Exact match on hash, canonical/short name, or explicit numeric ID
    if query_hex is not None:
        for h in hashes:
            if h and _normalize_hex_str(h) == query_hex:
                return 0
    if query_low == name_low or query_low == short_name_low:
        return 0
    for eid in exact_ids:
        if eid and query_low == eid.lower():
            return 0
    if name_low.startswith("exp_tag_") and query_low == name_low[8:]:
        return 0
    if name_low.startswith("radio_genre_") and query_low == name_low[12:]:
        return 0
    if name_low.startswith("weapon_") and query_low == name_low[7:]:
        return 0

    # Tier 1: Prefix match on name, short name, or stripped enum prefix
    if (
        name_low.startswith(query_low)
        or short_name_low.startswith(query_low)
        or (name_low.startswith("exp_tag_") and name_low[8:].startswith(query_low))
        or (name_low.startswith("radio_genre_") and name_low[12:].startswith(query_low))
        or (name_low.startswith("weapon_") and name_low[7:].startswith(query_low))
    ):
        return 1
    for pf in primary_fields:
        if pf and pf.lower() == query_low:
            return 1

    # Tier 2: Underscore/space token match in name or primary fields
    tokens = [t for t in re.split(r"[^a-z0-9]+", name_low) if t]
    if query_low in tokens:
        return 2
    for pf in primary_fields:
        if not pf:
            continue
        p_low = pf.lower()
        if p_low.startswith(query_low) or query_low in [
            t for t in re.split(r"[^a-z0-9]+", p_low) if t
        ]:
            return 2

    # Tier 3: Substring match in name, hashes, or primary fields
    if query_low in name_low:
        return 3
    if query_hex is not None:
        for h in hashes:
            if h and query_hex in _normalize_hex_str(h):
                return 3
    for pf in primary_fields:
        if pf and query_low in pf.lower():
            return 3

    # Tier 4: Substring match in secondary metadata/notes
    for sf in secondary_fields:
        if sf and query_low in sf.lower():
            return 4

    return None


def _load_json_optional(
    path: Path,
    rel_label: str,
    loaded: List[str],
    missing: List[str],
) -> Optional[Dict[str, Any]]:
    if not path.is_file():
        missing.append(rel_label)
        return None
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise CliError(f"Failed to parse dataset '{path}': {exc}") from exc
    if not isinstance(data, dict):
        raise CliError(f"Dataset '{path}' root must be a JSON object.")
    loaded.append(rel_label)
    return data


def perform_lookup(
    query: str,
    *,
    kind: str = "all",
    limit: int = 25,
    repo_root: Optional[Path] = None,
) -> Dict[str, Any]:
    """Search VISE's offline binary-verified 1.0.2.1 datasets."""
    clean_query = query.strip()
    if not clean_query:
        raise CliError("Lookup query must not be empty.")
    if kind not in LOOKUP_KINDS:
        raise CliError(f"Invalid --kind '{kind}'. Expected one of: {', '.join(LOOKUP_KINDS)}.")
    if limit < 1:
        raise CliError("--limit must be a positive integer (>= 1).")

    root = repo_root if repo_root is not None else discover_repo_root()
    q_low = clean_query.lower()
    q_hex = _parse_hex_query(clean_query)

    datasets_loaded: List[str] = []
    datasets_missing: List[str] = []
    scored: List[Tuple[Tuple[int, int, int, str], Dict[str, Any]]] = []
    native_names: List[str] = []

    def add_match(tier: int, entry: Dict[str, Any]) -> None:
        sort_key = (
            tier,
            _LOOKUP_KIND_ORDER.get(str(entry["kind"]), 99),
            len(str(entry["name"])),
            str(entry["name"]).lower(),
        )
        scored.append((sort_key, entry))

    # 1. Natives: profiles/natives.1.0.2.1.json + docs/re-deep/discovered-unnamed-natives.json
    #    (+ optional ABI audit enrichment from docs/ragetools-pr-patches.json)
    if kind in ("all", "native"):
        natives_data = _load_json_optional(
            root / "profiles" / "natives.1.0.2.1.json",
            "profiles/natives.1.0.2.1.json",
            datasets_loaded,
            datasets_missing,
        )
        disc_data = _load_json_optional(
            root / "docs" / "re-deep" / "discovered-unnamed-natives.json",
            "docs/re-deep/discovered-unnamed-natives.json",
            datasets_loaded,
            datasets_missing,
        )
        patches_path = root / "docs" / "ragetools-pr-patches.json"
        patches_by_hash: Dict[str, Dict[str, Any]] = {}
        if patches_path.is_file():
            try:
                pdata = json.loads(patches_path.read_text(encoding="utf-8"))
                for patch in pdata.get("patches", []):
                    ph = str(patch.get("hash", "")).strip().upper()
                    if ph:
                        patches_by_hash[ph] = patch
                datasets_loaded.append("docs/ragetools-pr-patches.json")
            except (OSError, json.JSONDecodeError):
                pass

        disc_by_hash: Dict[str, Dict[str, Any]] = {}
        if disc_data:
            for item in disc_data.get("discoveries", []):
                dh = str(item.get("hash", "")).strip().upper()
                if dh:
                    disc_by_hash[dh] = item

        seen_native_hashes: Dict[str, bool] = {}

        def evaluate_native(
            h_raw: str,
            name: str,
            rva: str,
            source: str,
            disc_item: Optional[Dict[str, Any]],
        ) -> None:
            h_upper = h_raw.upper()
            patch = patches_by_hash.get(h_upper)
            ns = name.split("::", 1)[0] if "::" in name else (
                str(disc_item.get("namespace", "")) if disc_item else ""
            )

            primary: List[str] = [ns, rva]
            secondary: List[str] = []
            notes_parts: List[str] = []

            if rva:
                notes_parts.append(f"RVA {rva}")

            if disc_item:
                prop = str(disc_item.get("proposed_name", "")).strip()
                orig = str(disc_item.get("original_handlers_name", "")).strip()
                prior = str(disc_item.get("prior_vi_name", "")).strip()
                abi_sig = str(disc_item.get("abi_sig", "")).strip()
                conf = str(disc_item.get("confidence", "")).strip()
                if prop and prop != name:
                    primary.append(prop)
                    notes_parts.append(f"proposed={prop}")
                if orig:
                    primary.append(orig)
                if prior and prior != name:
                    secondary.append(prior)
                if abi_sig:
                    notes_parts.append(f"sig={abi_sig}")
                    secondary.append(abi_sig)
                if conf:
                    notes_parts.append(f"discovered:{conf}")
                for ev in disc_item.get("evidence_strings") or []:
                    secondary.append(str(ev))

            if patch:
                vsig = str(patch.get("verified_x64_sig", "")).strip()
                sev = str(patch.get("severity", "")).strip()
                cats = [str(c) for c in (patch.get("categories") or [])]
                if vsig:
                    notes_parts.append(f"x64={vsig}")
                    secondary.append(vsig)
                if sev == "critical_crash_hazard":
                    notes_parts.append("CRASH-HAZARD")
                elif "noop_or_const_stub" in cats:
                    notes_parts.append("NOOP/STUB")
                elif "u64_width_mismatch" in cats:
                    notes_parts.append("u64-arg")
                pnote = str(patch.get("note", "")).strip()
                if pnote:
                    secondary.append(pnote)

            known_note = _KNOWN_NATIVE_ABI_NOTES.get(h_upper)
            if known_note:
                notes_parts.append(known_note)
                secondary.append(known_note)

            tier = _score_lookup_candidate(
                q_low,
                q_hex,
                name=name,
                hashes=[h_raw],
                primary_fields=primary,
                secondary_fields=secondary,
            )
            if tier is None:
                return

            entry: Dict[str, Any] = {
                "kind": "native",
                "name": name,
                "hash": h_raw,
                "id_or_class": ns or "-",
                "rva": rva,
                "abi_notes": "; ".join(notes_parts) if notes_parts else "-",
                "source": source,
            }
            if disc_item:
                entry["discovered_unnamed"] = True
                entry["confidence"] = disc_item.get("confidence")
                if disc_item.get("abi_sig"):
                    entry["abi_sig"] = disc_item["abi_sig"]
                if disc_item.get("proposed_name"):
                    entry["proposed_name"] = disc_item["proposed_name"]
                if disc_item.get("original_handlers_name"):
                    entry["original_handlers_name"] = disc_item["original_handlers_name"]
            if patch:
                if patch.get("verified_x64_sig"):
                    entry["verified_x64_sig"] = patch["verified_x64_sig"]
                if patch.get("severity"):
                    entry["abi_severity"] = patch["severity"]
                if patch.get("categories"):
                    entry["abi_categories"] = list(patch["categories"])
            add_match(tier, entry)

        if natives_data:
            for n in natives_data.get("natives", []):
                h_raw = str(n.get("hash", "")).strip()
                name = str(n.get("name", "")).strip()
                rva = str(n.get("rva", "")).strip()
                if not h_raw or not name:
                    continue
                h_upper = h_raw.upper()
                seen_native_hashes[h_upper] = True
                native_names.append(name)
                disc_item = disc_by_hash.get(h_upper)
                src = (
                    "profiles/natives.1.0.2.1.json+discovered-unnamed-natives.json"
                    if disc_item
                    else "profiles/natives.1.0.2.1.json"
                )
                evaluate_native(h_raw, name, rva, src, disc_item)

        if disc_data:
            for item in disc_data.get("discoveries", []):
                h_raw = str(item.get("hash", "")).strip()
                if not h_raw or h_raw.upper() in seen_native_hashes:
                    continue
                name = str(
                    item.get("proposed_name")
                    or item.get("original_handlers_name")
                    or h_raw
                ).strip()
                rva = str(item.get("rva", "")).strip()
                evaluate_native(
                    h_raw,
                    name,
                    rva,
                    "docs/re-deep/discovered-unnamed-natives.json",
                    item,
                )

    # 2. Vehicles & Landmarks: docs/re-deep/scarlett-1.0.2.1-assets.json
    if kind in ("all", "vehicle", "landmark"):
        assets_data = _load_json_optional(
            root / "docs" / "re-deep" / "scarlett-1.0.2.1-assets.json",
            "docs/re-deep/scarlett-1.0.2.1-assets.json",
            datasets_loaded,
            datasets_missing,
        )
        if assets_data:
            veh_sec = (assets_data.get("vehicles") or {}) if kind in ("all", "vehicle") else {}
            for v in veh_sec.get("catalog", []):
                model = str(v.get("model", "")).strip()
                mm3 = str(v.get("mm3_lo64", "")).strip()
                joaat = str(v.get("joaat32", "")).strip()
                disp = str(v.get("display_name", "")).strip()
                cat = str(v.get("category", "")).strip()
                gxt = str(v.get("gxt_label", "")).strip()
                verified = bool(v.get("binary_verified", False))
                tier = _score_lookup_candidate(
                    q_low,
                    q_hex,
                    name=model,
                    hashes=[mm3, joaat],
                    primary_fields=[disp, cat, gxt],
                )
                if tier is not None:
                    v_tag = "binary-verified" if verified else "catalog"
                    notes = f"{disp} ({v_tag}); MM3_lo64 u64 model hash"
                    if joaat:
                        notes += f"; joaat32={joaat}"
                    add_match(
                        tier,
                        {
                            "kind": "vehicle",
                            "name": model,
                            "hash": mm3,
                            "id_or_class": cat or "-",
                            "display_name": disp,
                            "category": cat,
                            "mm3_lo64": mm3,
                            "joaat32": joaat,
                            "binary_verified": verified,
                            "abi_notes": notes,
                            "source": "docs/re-deep/scarlett-1.0.2.1-assets.json",
                        },
                    )

            for v in veh_sec.get("binary_only_extra_vehicle_hashes", []):
                model = str(v.get("model", "")).strip()
                mm3 = str(v.get("mm3_lo64", "")).strip()
                vnotes = str(v.get("notes", "")).strip()
                tier = _score_lookup_candidate(
                    q_low,
                    q_hex,
                    name=model,
                    hashes=[mm3],
                    secondary_fields=[vnotes],
                )
                if tier is not None:
                    add_match(
                        tier,
                        {
                            "kind": "vehicle",
                            "name": model,
                            "hash": mm3,
                            "id_or_class": "binary_only_extra",
                            "mm3_lo64": mm3,
                            "binary_verified": True,
                            "abi_notes": f"MM3_lo64 u64; {_compact_note(vnotes, 90)}"
                            if vnotes
                            else "MM3_lo64 u64 (binary-only extra)",
                            "source": "docs/re-deep/scarlett-1.0.2.1-assets.json",
                        },
                    )

            # Landmarks included in `all` and `landmark` queries
            if kind in ("all", "landmark"):
                coords_sec = assets_data.get("leonida_map_coordinates") or {}
                for lm in coords_sec.get("binary_verified_coordinates", []):
                    lm_id = str(lm.get("id", "")).strip()
                    region = str(lm.get("region", "")).strip()
                    x = lm.get("x")
                    y = lm.get("y")
                    z = lm.get("z")
                    safe_z = lm.get("safe_teleport_z", z)
                    proof = str(lm.get("proof", "")).strip()
                    tier = _score_lookup_candidate(
                        q_low,
                        q_hex,
                        name=lm_id,
                        hashes=[],
                        primary_fields=[region, str(lm.get("kind", ""))],
                        secondary_fields=[proof],
                    )
                    if tier is not None:
                        coord_str = f"({x:.1f}, {y:.1f}, {z:.1f})" if isinstance(x, (int, float)) else "-"
                        add_match(
                            tier,
                            {
                                "kind": "landmark",
                                "name": lm_id,
                                "hash": str(lm.get("rdata_rva", "-")),
                                "id_or_class": region or "leonida",
                                "coords": {"x": x, "y": y, "z": z, "safe_teleport_z": safe_z},
                                "abi_notes": f"pos={coord_str} safe_z={safe_z}",
                                "source": "docs/re-deep/scarlett-1.0.2.1-assets.json",
                            },
                        )

                for anc in coords_sec.get("live_gameplay_reference_anchors", []):
                    aname = str(anc.get("name", "")).strip()
                    x = anc.get("x")
                    y = anc.get("y")
                    z = anc.get("z")
                    tier = _score_lookup_candidate(
                        q_low,
                        q_hex,
                        name=aname,
                        hashes=[],
                        primary_fields=["leonida", "anchor"],
                        secondary_fields=[str(anc.get("source", ""))],
                    )
                    if tier is not None:
                        coord_str = f"({x:.2f}, {y:.2f}, {z:.2f})" if isinstance(x, (int, float)) else "-"
                        add_match(
                            tier,
                            {
                                "kind": "landmark",
                                "name": aname,
                                "hash": "-",
                                "id_or_class": "live_anchor",
                                "coords": {"x": x, "y": y, "z": z},
                                "abi_notes": f"live-verified pos={coord_str}",
                                "source": "docs/re-deep/scarlett-1.0.2.1-assets.json",
                            },
                        )

    # 3. Explosions, Radio Genres & Weapons: docs/re-deep/explosions-radio-weapons-1.0.2.1.json
    if kind in ("all", "explosion", "radio", "weapon"):
        erw_data = _load_json_optional(
            root / "docs" / "re-deep" / "explosions-radio-weapons-1.0.2.1.json",
            "docs/re-deep/explosions-radio-weapons-1.0.2.1.json",
            datasets_loaded,
            datasets_missing,
        )
        if erw_data:
            if kind in ("all", "explosion"):
                exp_sec = erw_data.get("explosions") or {}
                for tag in exp_sec.get("tags", []):
                    tid = tag.get("id")
                    tname = str(tag.get("name") or f"EXP_TAG_#{tid}").strip()
                    jl = str(tag.get("joaat32_lower", "")).strip()
                    jcs = str(tag.get("joaat32_case_sensitive", "")).strip()
                    status = str(tag.get("status", "")).strip()
                    tier = _score_lookup_candidate(
                        q_low,
                        q_hex,
                        name=tname,
                        hashes=[jl, jcs],
                        exact_ids=[str(tid)],
                        primary_fields=["eExplosionTag", status],
                    )
                    if tier is not None:
                        add_match(
                            tier,
                            {
                                "kind": "explosion",
                                "name": tname,
                                "hash": jl or jcs or "-",
                                "id_or_class": f"id={tid}",
                                "id": tid,
                                "joaat32_lower": jl,
                                "joaat32_case_sensitive": jcs,
                                "status": status,
                                "abi_notes": (
                                    f"eExplosionTag={tid} ({status}); "
                                    "FIRE::ADD_EXPLOSION takes 7-cell packed Vec3"
                                ),
                                "source": "docs/re-deep/explosions-radio-weapons-1.0.2.1.json",
                            },
                        )

            if kind in ("all", "radio"):
                radio_sec = erw_data.get("radio") or {}
                genre_enum = radio_sec.get("radio_genre_enum") or {}
                for g in genre_enum.get("entries", []):
                    idx = g.get("index")
                    gname = str(g.get("name") or f"RadioGenre_{idx}").strip()
                    jl = str(g.get("joaat32_lower", "")).strip()
                    jcs = str(g.get("joaat32_case_sensitive", "")).strip()
                    status = str(g.get("status", "")).strip()
                    tier = _score_lookup_candidate(
                        q_low,
                        q_hex,
                        name=gname,
                        hashes=[jl, jcs],
                        exact_ids=[str(idx)],
                        primary_fields=["RadioGenre", status],
                    )
                    if tier is not None:
                        add_match(
                            tier,
                            {
                                "kind": "radio",
                                "name": gname,
                                "hash": jl or jcs or "-",
                                "id_or_class": f"genre[{idx}]",
                                "index": idx,
                                "joaat32_lower": jl,
                                "joaat32_case_sensitive": jcs,
                                "status": status,
                                "abi_notes": f"RadioGenre[{idx}] ({status}); JOAAT32 u32",
                                "source": "docs/re-deep/explosions-radio-weapons-1.0.2.1.json",
                            },
                        )

                for st in radio_sec.get("binary_verified_station_identifiers", []):
                    sname = str(st.get("name", "")).strip()
                    jl = str(st.get("joaat32_lower", "")).strip()
                    proof = str(st.get("proof", "")).strip()
                    tier = _score_lookup_candidate(
                        q_low,
                        q_hex,
                        name=sname,
                        hashes=[jl] if ".." not in jl else [],
                        primary_fields=["radio_station"],
                        secondary_fields=[proof],
                    )
                    if tier is not None:
                        add_match(
                            tier,
                            {
                                "kind": "radio",
                                "name": sname,
                                "hash": jl or "-",
                                "id_or_class": "station_id",
                                "abi_notes": f"JOAAT32 u32; {_compact_note(proof, 90)}",
                                "source": "docs/re-deep/explosions-radio-weapons-1.0.2.1.json",
                            },
                        )

            if kind in ("all", "weapon"):
                weap_sec = erw_data.get("weapons_and_ammo") or {}
                for w in weap_sec.get("binary_verified_weapon_hashes", []):
                    wname = str(w.get("name", "")).strip()
                    jl = str(w.get("joaat32_lower", "")).strip()
                    fn_rva = str(w.get("example_fn_rva", "")).strip()
                    tier = _score_lookup_candidate(
                        q_low,
                        q_hex,
                        name=wname,
                        hashes=[jl],
                        primary_fields=["weapon_hash", fn_rva],
                        secondary_fields=[str(w.get("example_disasm", ""))],
                    )
                    if tier is not None:
                        add_match(
                            tier,
                            {
                                "kind": "weapon",
                                "name": wname,
                                "hash": jl,
                                "id_or_class": "weapon_hash",
                                "joaat32_lower": jl,
                                "abi_notes": f"JOAAT32 u32 weapon hash (verified @ {fn_rva})",
                                "source": "docs/re-deep/explosions-radio-weapons-1.0.2.1.json",
                            },
                        )

                for wg in weap_sec.get("binary_verified_weapon_groups", []):
                    gname = str(wg.get("name", "")).strip()
                    jl = str(wg.get("joaat32_lower", "")).strip()
                    sw_idx = wg.get("switch_index_0x0049F170")
                    tier = _score_lookup_candidate(
                        q_low,
                        q_hex,
                        name=gname,
                        hashes=[jl],
                        primary_fields=["weapon_group"],
                    )
                    if tier is not None:
                        add_match(
                            tier,
                            {
                                "kind": "weapon",
                                "name": gname,
                                "hash": jl,
                                "id_or_class": "weapon_group",
                                "joaat32_lower": jl,
                                "abi_notes": f"JOAAT32 u32 weapon group (switch_idx={sw_idx})",
                                "source": "docs/re-deep/explosions-radio-weapons-1.0.2.1.json",
                            },
                        )

                for enum_name, enum_obj in (weap_sec.get("enums") or {}).items():
                    if not isinstance(enum_obj, dict):
                        continue
                    for item in enum_obj.get("entries", []):
                        ename = str(item.get("name", "")).strip()
                        val = item.get("value")
                        ehash = str(
                            item.get("joaat32_lower")
                            or item.get("joaat32_case_sensitive")
                            or ""
                        ).strip()
                        tier = _score_lookup_candidate(
                            q_low,
                            q_hex,
                            name=ename,
                            hashes=[ehash],
                            exact_ids=[str(val)] if val is not None else (),
                            primary_fields=[enum_name],
                        )
                        if tier is not None:
                            add_match(
                                tier,
                                {
                                    "kind": "weapon",
                                    "name": ename,
                                    "hash": ehash or "-",
                                    "id_or_class": f"{enum_name}={val}",
                                    "value": val,
                                    "abi_notes": f"{enum_name} value={val}",
                                    "source": "docs/re-deep/explosions-radio-weapons-1.0.2.1.json",
                                },
                            )

    # 4. Vehicle Mod Slots/Parts & Protagonist PersChar Hashes:
    #    docs/re-deep/player-swap-and-mods-1.0.2.1.json
    if kind in ("all", "mod", "protagonist"):
        pm_data = _load_json_optional(
            root / "docs" / "re-deep" / "player-swap-and-mods-1.0.2.1.json",
            "docs/re-deep/player-swap-and-mods-1.0.2.1.json",
            datasets_loaded,
            datasets_missing,
        )
        if pm_data:
            vm_sec = (pm_data.get("vehicle_mod_system") or {}) if kind in ("all", "mod") else {}
            for slot in vm_sec.get("binary_verified_mod_slots_and_categories", []):
                sname = str(slot.get("name", "")).strip()
                shash = str(slot.get("hash", "")).strip()
                tier = _score_lookup_candidate(
                    q_low,
                    q_hex,
                    name=sname,
                    hashes=[shash],
                    primary_fields=["mod_slot", "vehicle_mod"],
                )
                if tier is not None:
                    add_match(
                        tier,
                        {
                            "kind": "mod",
                            "name": sname,
                            "hash": shash,
                            "id_or_class": "mod_slot",
                            "abi_notes": "Vehicle mod slot/category (JOAAT32 u32; hash-addressed Mod Shop)",
                            "source": "docs/re-deep/player-swap-and-mods-1.0.2.1.json",
                        },
                    )

            for part in vm_sec.get("binary_verified_mod_parts", []):
                pname = str(part.get("name", "")).strip()
                phash = str(part.get("hash", "")).strip()
                pslot = str(part.get("slot", "")).strip()
                proofs = [str(p) for p in (part.get("proof") or [])]
                tier = _score_lookup_candidate(
                    q_low,
                    q_hex,
                    name=pname,
                    hashes=[phash],
                    primary_fields=["mod_part", pslot],
                    secondary_fields=proofs,
                )
                if tier is not None:
                    add_match(
                        tier,
                        {
                            "kind": "mod",
                            "name": pname,
                            "hash": phash,
                            "id_or_class": f"slot:{pslot}" if pslot else "mod_part",
                            "slot": pslot,
                            "abi_notes": f"Vehicle mod shop item (slot={pslot or 'unknown'}, JOAAT32 u32)",
                            "source": "docs/re-deep/player-swap-and-mods-1.0.2.1.json",
                        },
                    )

            ps_sec = pm_data.get("player_swap_and_perschar") or {}
            for prot in ps_sec.get("protagonists", []):
                pname = str(prot.get("name", "")).strip()
                short = str(prot.get("short_name", "")).strip()
                pchash = str(prot.get("perschar_hash", "")).strip()
                short_j = str(prot.get("short_name_joaat32", "")).strip()
                slot_id = str(prot.get("story_slot_id", "")).strip()
                mm3 = str(prot.get("mm3_lo64", "")).strip()
                tier = _score_lookup_candidate(
                    q_low,
                    q_hex,
                    name=pname,
                    hashes=[pchash, short_j, slot_id, mm3],
                    primary_fields=[short, "protagonist", "perschar"],
                )
                if tier is not None:
                    add_match(
                        tier,
                        {
                            "kind": "protagonist",
                            "name": pname,
                            "hash": pchash,
                            "id_or_class": f"perschar ({slot_id})",
                            "short_name": short,
                            "perschar_hash": pchash,
                            "short_name_joaat32": short_j,
                            "story_slot_id": slot_id,
                            "mm3_lo64": mm3,
                            "abi_notes": (
                                f"MM3_lo64={mm3}; swap via _CHANGE_PLAYER_PERSCHAR_ASYNC(hash, 0)"
                            ),
                            "source": "docs/re-deep/player-swap-and-mods-1.0.2.1.json",
                        },
                    )

    if not datasets_loaded:
        raise CliError(
            f"No VISE 1.0.2.1 lookup datasets found under '{root}'. "
            "Run from the VISE repository root or pass --repo <path>."
        )

    scored.sort(key=lambda pair: pair[0])
    total_matches = len(scored)
    results = [item for _, item in scored[:limit]]
    suggestions = _suggest_native_names(clean_query, native_names) if total_matches == 0 else []

    return {
        "schema": "vise.lookup.v1",
        "build": "1.0.2.1",
        "repo_root": str(root),
        "query": clean_query,
        "kind": kind,
        "limit": limit,
        "total_matches": total_matches,
        "returned": len(results),
        "datasets_loaded": datasets_loaded,
        "datasets_missing": datasets_missing,
        "results": results,
        "suggestions": suggestions,
    }


def _suggest_native_names(query: str, native_names: Sequence[str], limit: int = 5) -> List[str]:
    """Closest catalog names for a query that matched nothing, with or without NAMESPACE::."""
    by_lower: Dict[str, str] = {}
    for full in native_names:
        by_lower.setdefault(full.lower(), full)
        by_lower.setdefault(full.split("::", 1)[-1].lower(), full)
    suggestions: List[str] = []
    for close in difflib.get_close_matches(query.lower(), list(by_lower), n=limit * 2, cutoff=0.75):
        full = by_lower[close]
        if full not in suggestions:
            suggestions.append(full)
    return suggestions[:limit]


def _format_lookup_table(payload: Dict[str, Any]) -> str:
    results = payload["results"]
    header = (
        f"VISE Lookup ({payload['build']}) - query='{payload['query']}' "
        f"kind={payload['kind']} ({payload['returned']} of {payload['total_matches']} match(es))"
    )
    if not results:
        if payload.get("suggestions"):
            return header + "\n  No matches found. Did you mean: " + ", ".join(payload["suggestions"]) + "?"
        return header + "\n  No matches found."

    rows: List[Tuple[str, str, str, str, str]] = []
    for item in results:
        rows.append(
            (
                str(item.get("kind", "-")),
                str(item.get("name", "-")),
                str(item.get("hash", "-")),
                str(item.get("id_or_class", "-")),
                _compact_note(str(item.get("abi_notes", "-")), 96),
            )
        )

    cols = ("KIND", "NAME", "HASH", "ID / CLASS", "ABI / NOTES")
    widths = [
        max(len(cols[i]), max(len(r[i]) for r in rows))
        for i in range(4)
    ]
    # Cap overly wide NAME / ID columns so table remains readable in terminals
    widths[1] = min(widths[1], 46)
    widths[3] = min(widths[3], 24)

    def fmt_row(vals: Tuple[str, str, str, str, str]) -> str:
        parts = []
        for idx in range(4):
            cell = vals[idx]
            if len(cell) > widths[idx]:
                cell = cell[: widths[idx] - 3] + "..."
            parts.append(cell.ljust(widths[idx]))
        parts.append(vals[4])
        return "  ".join(parts)

    lines = [
        header,
        "",
        fmt_row(cols),
        "  ".join("-" * w for w in widths) + "  " + ("-" * 11),
    ]
    for r in rows:
        lines.append(fmt_row(r))

    if payload["total_matches"] > payload["returned"]:
        lines.append(
            f"\nShowing top {payload['returned']} of {payload['total_matches']} matches "
            "(pass --limit N to show more)."
        )
    return "\n".join(lines)


def cmd_lookup(args: argparse.Namespace) -> int:
    repo_root = discover_repo_root(args.repo)
    payload = perform_lookup(
        args.query,
        kind=args.kind,
        limit=args.limit,
        repo_root=repo_root,
    )
    if args.json:
        print(json.dumps(payload, indent=2))
    else:
        print(_format_lookup_table(payload))
    return 0


# ---------------------------------------------------------------------------
# validate Subcommand (delegates to scripts/validate-luau-scripts.py)
# ---------------------------------------------------------------------------


def cmd_validate(args: argparse.Namespace) -> int:
    scripts_root = Path(__file__).resolve().parent
    validator = scripts_root / "validate-luau-scripts.py"
    if not validator.is_file():
        msg = (
            f"Luau validator script not found: '{validator}'. "
            "Ensure scripts/validate-luau-scripts.py is present."
        )
        if args.json:
            print(json.dumps({"error": msg}, indent=2))
            return 2
        raise CliError(msg)

    cmd = [sys.executable, "-B", str(validator)]
    if args.paths:
        cmd.extend(args.paths)
    if args.repo:
        repo_root = discover_repo_root(args.repo)
        cmd.extend(["--natives", str(repo_root / "profiles" / "natives.1.0.2.1.json")])
        cmd.extend(["--patches", str(repo_root / "docs" / "ragetools-pr-patches.json")])
    if args.strict:
        cmd.append("--strict")
    if args.check:
        cmd.append("--check")
    if args.max_source_bytes is not None:
        cmd.extend(["--max-source-bytes", str(args.max_source_bytes)])
    if args.json:
        cmd.append("--json")

    proc = subprocess.run(cmd, check=False)
    return int(proc.returncode)


# ---------------------------------------------------------------------------
# diff Subcommand (delegates to scripts/profile-diff.py)
# ---------------------------------------------------------------------------


def cmd_diff(args: argparse.Namespace) -> int:
    scripts_root = Path(__file__).resolve().parent
    diff_tool = scripts_root / "profile-diff.py"
    if not diff_tool.is_file():
        raise CliError(
            f"Profile diff script not found: '{diff_tool}'. "
            "Ensure scripts/profile-diff.py is present."
        )

    old_path = Path(args.old_profile)
    new_path = Path(args.new_profile)
    if not old_path.is_file():
        raise CliError(f"Old profile file not found: '{old_path}'")
    if not new_path.is_file():
        raise CliError(f"New profile file not found: '{new_path}'")

    cmd = [
        sys.executable,
        "-B",
        str(diff_tool),
        str(old_path),
        str(new_path),
        "--format",
        "json" if args.json else "markdown",
    ]
    if args.fail_on_breaking:
        cmd.append("--fail-on-breaking")
    if args.markdown_out:
        cmd.extend(["--markdown-out", args.markdown_out])
    if args.json_out:
        cmd.extend(["--json-out", args.json_out])

    if args.json:
        proc = subprocess.run(cmd, capture_output=True, text=True, check=False)
        if proc.returncode == 1 and not proc.stdout.strip():
            err_msg = proc.stderr.strip() or "profile-diff failed"
            print(json.dumps({"error": err_msg}, indent=2))
            return 1
        if proc.stdout:
            sys.stdout.write(proc.stdout)
        if proc.stderr:
            sys.stderr.write(proc.stderr)
        return int(proc.returncode)

    proc = subprocess.run(cmd, check=False)
    return int(proc.returncode)


# ---------------------------------------------------------------------------
# new-mod Subcommand (delegates to create-vise-mod.ps1 / create-vise-mod.sh)
# ---------------------------------------------------------------------------


def _install_vscode_kit(out_dir: Path, vise_root: Optional[str]) -> List[str]:
    """Copy the VISE VS Code Modder Kit from sdk/vscode/ into <out_dir>/.vscode/."""
    candidates: List[Path] = []
    if vise_root:
        candidates.append(Path(vise_root) / "sdk" / "vscode")
    candidates.append(Path(__file__).resolve().parent.parent / "sdk" / "vscode")

    kit_src: Optional[Path] = None
    for cand in candidates:
        if cand.is_dir():
            kit_src = cand
            break
    if kit_src is None:
        raise CliError("VS Code Modder Kit directory 'sdk/vscode' not found.")

    resolved_root = kit_src.parent.parent.resolve()
    is_standalone_mod = out_dir.resolve() != resolved_root
    vise_root_posix = resolved_root.as_posix().rstrip("/")

    vscode_dir = out_dir / ".vscode"
    vscode_dir.mkdir(parents=True, exist_ok=True)

    copied: List[str] = []
    for filename in (
        "vise.ini.schema.json",
        "vise-luau.code-snippets",
        "vise-cpp.code-snippets",
    ):
        src_file = kit_src / filename
        if src_file.is_file():
            dst_file = vscode_dir / filename
            shutil.copy2(src_file, dst_file)
            copied.append(str(dst_file))

    tasks_src = kit_src / "tasks.json"
    if tasks_src.is_file():
        tasks_dst = vscode_dir / "tasks.json"
        if is_standalone_mod:
            tasks_doc = json.loads(tasks_src.read_text(encoding="utf-8"))
            for task in tasks_doc.get("tasks", []):
                if not isinstance(task, dict):
                    continue
                for key in ("command",):
                    val = task.get(key)
                    if isinstance(val, str) and val.startswith("${workspaceFolder}/build/"):
                        task[key] = f"{vise_root_posix}/{val[len('${workspaceFolder}/'):]}"
                for plat in ("windows", "linux", "osx"):
                    plat_cfg = task.get(plat)
                    if isinstance(plat_cfg, dict):
                        cmd_val = plat_cfg.get("command")
                        if isinstance(cmd_val, str) and cmd_val.startswith("${workspaceFolder}/build/"):
                            plat_cfg["command"] = f"{vise_root_posix}/{cmd_val[len('${workspaceFolder}/'):]}"
                args_list = task.get("args")
                if isinstance(args_list, list):
                    rewritten: List[Any] = []
                    for arg in args_list:
                        if arg == "${workspaceFolder}/scripts/vise-manage.py":
                            rewritten.append(f"{vise_root_posix}/scripts/vise-manage.py")
                        elif arg == "${workspaceFolder}/scripts":
                            rewritten.append("${workspaceFolder}")
                        else:
                            rewritten.append(arg)
                    task["args"] = rewritten
            tasks_dst.write_text(json.dumps(tasks_doc, indent=2) + "\n", encoding="utf-8")
        else:
            shutil.copy2(tasks_src, tasks_dst)
        copied.append(str(tasks_dst))

    recommended_settings = kit_src / "settings.recommended.json"
    target_settings = vscode_dir / "settings.json"
    if recommended_settings.is_file() and not target_settings.exists():
        if is_standalone_mod:
            settings_doc = json.loads(recommended_settings.read_text(encoding="utf-8"))
            defs = settings_doc.get("luau-lsp.types.definitionFiles")
            if isinstance(defs, list):
                settings_doc["luau-lsp.types.definitionFiles"] = [
                    f"{vise_root_posix}/sdk/luau/vise.d.luau" if item == "sdk/luau/vise.d.luau" else item
                    for item in defs
                ]
            target_settings.write_text(json.dumps(settings_doc, indent=2) + "\n", encoding="utf-8")
        else:
            shutil.copy2(recommended_settings, target_settings)
        copied.append(str(target_settings))

    return copied


def cmd_new_mod(args: argparse.Namespace) -> int:
    scripts_root = Path(__file__).resolve().parent
    ps1 = scripts_root / "create-vise-mod.ps1"
    sh = scripts_root / "create-vise-mod.sh"

    if os.name == "nt":
        if not ps1.is_file():
            raise CliError(f"Mod scaffolder not found: '{ps1}'")
        shell = shutil.which("pwsh") or shutil.which("powershell")
        if not shell:
            raise CliError("Neither 'pwsh' nor 'powershell' was found on PATH.")
        cmd = [
            shell,
            "-NoProfile",
            "-ExecutionPolicy",
            "Bypass",
            "-File",
            str(ps1),
            "-Name",
            args.name,
            "-Language",
            args.template,
            "-OutDir",
            args.out,
        ]
        if args.author:
            cmd.extend(["-Author", args.author])
        if args.vise_root:
            cmd.extend(["-ViseRoot", args.vise_root])
        if args.force:
            cmd.append("-Force")
    else:
        if not sh.is_file():
            raise CliError(f"Mod scaffolder not found: '{sh}'")
        bash = shutil.which("bash")
        if not bash:
            raise CliError("'bash' was not found on PATH.")
        cmd = [
            bash,
            str(sh),
            "--name",
            args.name,
            "--lang",
            args.template,
            "--out",
            args.out,
        ]
        if args.author:
            cmd.extend(["--author", args.author])
        if args.vise_root:
            cmd.extend(["--vise-root", args.vise_root])
        if args.force:
            cmd.append("--force")

    proc = subprocess.run(cmd, check=False)
    rc = int(proc.returncode)
    if rc == 0 and getattr(args, "with_vscode", False):
        copied = _install_vscode_kit(Path(args.out), args.vise_root)
        print(f"Installed VS Code Modder Kit ({len(copied)} file(s)) into '{Path(args.out) / '.vscode'}'.")
    return rc


# ---------------------------------------------------------------------------
# mods Subcommand (Layer 1 Loose Overrides & Layer 2 Streaming Assets)
# ---------------------------------------------------------------------------


def _format_size_human(size_bytes: int) -> str:
    if size_bytes < 1024:
        return f"{size_bytes} B"
    if size_bytes < 1024 * 1024:
        return f"{size_bytes / 1024.0:.1f} KiB"
    return f"{size_bytes / (1024.0 * 1024.0):.2f} MiB"


def cmd_mods(args: argparse.Namespace) -> int:
    raw_target = _extract_runner_dir_arg(args)
    target_dir, requested_dir, redirected, _ = resolve_runner_dir(raw_target)
    mods_info = _scan_mods(target_dir)

    payload: Dict[str, Any] = {
        "schema": "vise.mods.v1",
        "target": str(target_dir),
        "requested_target": str(requested_dir),
        "redirected": redirected,
        "mods_dir": mods_info["mods_dir"],
        "stream_dir": mods_info["stream_dir"],
        "exists": mods_info["exists"],
        "summary": {
            "layer1_count": mods_info["layer1_count"],
            "layer1_mounts": mods_info["layer1_mounts"],
            "layer1_bytes": mods_info["layer1_bytes"],
            "layer1_long_paths": mods_info["layer1_long_paths"],
            "layer2_count": mods_info["layer2_count"],
            "layer2_bytes": mods_info["layer2_bytes"],
            "layer2_rsc8_valid": mods_info["layer2_rsc8_valid"],
            "layer2_non_rsc8": mods_info["layer2_non_rsc8"],
            "layer2_long_paths": mods_info["layer2_long_paths"],
            "skipped_stream_ignored": mods_info["skipped_stream_ignored"],
            "total_files": mods_info["total_files"],
            "total_bytes": mods_info["total_bytes"],
        },
        "layer1": mods_info["layer1"],
        "layer2": mods_info["layer2"],
    }

    if args.json:
        print(json.dumps(payload, indent=2))
    else:
        print(f"VISE Mods Inventory - {target_dir}")
        if redirected:
            print(f"  (Auto-redirected from {requested_dir})")
        if not mods_info["exists"]:
            print("  mods/ directory not found (0 Layer 1 overrides, 0 Layer 2 stream assets).")
            return 0

        print()
        print(
            f"Layer 1 Loose Overrides ({mods_info['layer1_count']} file(s), "
            f"{_format_size_human(mods_info['layer1_bytes'])}):"
        )
        if not mods_info["layer1"]:
            print("  (none)")
        for item in mods_info["layer1"]:
            flags: List[str] = []
            if item["path_too_long"]:
                flags.append(f"PATH>{VFS_MAX_LOCAL_PATH_BYTES}B ({item['path_bytes']}B)")
            if item["is_symlink"]:
                flags.append("SYMLINK")
            flag_str = f" [{' | '.join(flags)}]" if flags else ""
            print(
                f"  {item['vfs_path']}  ({item['rel_path']}, {_format_size_human(item['size_bytes'])}){flag_str}"
            )

        print()
        print(
            f"Layer 2 Streaming Assets - mods/stream/ ({mods_info['layer2_count']} file(s), "
            f"{mods_info['layer2_rsc8_valid']} RSC8 valid, {mods_info['layer2_non_rsc8']} non-RSC8, "
            f"{_format_size_human(mods_info['layer2_bytes'])}):"
        )
        if not mods_info["layer2"]:
            print("  (none)")
        for item in mods_info["layer2"]:
            rsc_tag = "RSC8" if item["is_rsc8"] else f"NON-RSC8:{item['magic_hex'] or 'SHORT'}"
            flags = [rsc_tag]
            if item["path_too_long"]:
                flags.append(f"PATH>{VFS_MAX_LOCAL_PATH_BYTES}B ({item['path_bytes']}B)")
            if item["is_symlink"]:
                flags.append("SYMLINK")
            print(
                f"  {item['rel_path']}  ({_format_size_human(item['size_bytes'])}, {', '.join(flags)})"
            )

    return 0


# ---------------------------------------------------------------------------
# toggle Subcommand (xinput1_4.dll <-> xinput1_4.dll.off)
# ---------------------------------------------------------------------------


def cmd_toggle(args: argparse.Namespace) -> int:
    raw_target = _extract_runner_dir_arg(args)
    target_dir, requested_dir, redirected, _ = resolve_runner_dir(raw_target)

    active_path = target_dir / "xinput1_4.dll"
    off_path = target_dir / "xinput1_4.dll.off"
    core_path = target_dir / "vise_core.dll"

    has_active = active_path.is_file()
    has_off = off_path.is_file()
    has_core = core_path.is_file()

    def _current_state() -> str:
        if has_active and has_off:
            return "conflict"
        if has_active:
            return "on" if has_core else "non_vise"
        if has_off:
            return "off"
        return "missing"

    if args.status:
        state = _current_state()
        payload: Dict[str, Any] = {
            "schema": "vise.toggle.v1",
            "action": "status",
            "target": str(target_dir),
            "requested_target": str(requested_dir),
            "redirected": redirected,
            "state": state,
            "changed": False,
            "active_proxy_exists": has_active,
            "disabled_proxy_exists": has_off,
            "vise_core_exists": has_core,
        }
        if args.json:
            print(json.dumps(payload, indent=2))
        else:
            labels = {
                "on": "ON (xinput1_4.dll active)",
                "off": "OFF (xinput1_4.dll.off disabled)",
                "non_vise": "NON-VISE (xinput1_4.dll present without vise_core.dll)",
                "conflict": "CONFLICT (both xinput1_4.dll and xinput1_4.dll.off exist)",
                "missing": "MISSING (no xinput1_4.dll or xinput1_4.dll.off found)",
            }
            print(f"VISE Proxy Status ({target_dir}): {labels[state]}")
        return 0

    if args.off or args.on:
        for proxy_candidate in (active_path, off_path, core_path):
            if proxy_candidate.is_symlink():
                raise CliError(
                    f"Refusing to toggle symlinked proxy or core file: '{proxy_candidate}'."
                )

    if args.off:
        if not has_core:
            raise CliError(
                "Refusing to toggle xinput1_4.dll because vise_core.dll is absent "
                "(xinput1_4.dll may belong to another tool or runner)."
            )
        if has_active and has_off:
            raise CliError(
                "Both xinput1_4.dll and xinput1_4.dll.off exist; resolve the conflict manually before toggling off."
            )
        if has_off and not has_active:
            payload = {
                "schema": "vise.toggle.v1",
                "action": "off",
                "target": str(target_dir),
                "requested_target": str(requested_dir),
                "redirected": redirected,
                "state": "off",
                "changed": False,
                "active_proxy_exists": False,
                "disabled_proxy_exists": True,
                "vise_core_exists": True,
            }
            if args.json:
                print(json.dumps(payload, indent=2))
            else:
                print(f"VISE is already OFF ({off_path}).")
            return 0
        if not has_active:
            raise CliError(f"No xinput1_4.dll found in '{target_dir}' to disable.")

        active_path.rename(off_path)
        payload = {
            "schema": "vise.toggle.v1",
            "action": "off",
            "target": str(target_dir),
            "requested_target": str(requested_dir),
            "redirected": redirected,
            "state": "off",
            "changed": True,
            "from": str(active_path),
            "to": str(off_path),
            "active_proxy_exists": False,
            "disabled_proxy_exists": True,
            "vise_core_exists": True,
        }
        if args.json:
            print(json.dumps(payload, indent=2))
        else:
            print(f"VISE toggled OFF: {active_path.name} -> {off_path.name} ({target_dir})")
        return 0

    if args.on:
        if not has_core:
            raise CliError(
                "Refusing to enable VISE proxy because vise_core.dll is absent "
                "(will not clobber or activate without a VISE installation)."
            )
        if has_active and has_off:
            raise CliError(
                "Refusing to clobber existing xinput1_4.dll while xinput1_4.dll.off is also present; "
                "back up or remove xinput1_4.dll first."
            )
        if has_active and not has_off:
            payload = {
                "schema": "vise.toggle.v1",
                "action": "on",
                "target": str(target_dir),
                "requested_target": str(requested_dir),
                "redirected": redirected,
                "state": "on",
                "changed": False,
                "active_proxy_exists": True,
                "disabled_proxy_exists": False,
                "vise_core_exists": True,
            }
            if args.json:
                print(json.dumps(payload, indent=2))
            else:
                print(f"VISE is already ON ({active_path}).")
            return 0
        if not has_off:
            raise CliError(f"No xinput1_4.dll.off found in '{target_dir}' to enable.")

        off_path.rename(active_path)
        payload = {
            "schema": "vise.toggle.v1",
            "action": "on",
            "target": str(target_dir),
            "requested_target": str(requested_dir),
            "redirected": redirected,
            "state": "on",
            "changed": True,
            "from": str(off_path),
            "to": str(active_path),
            "active_proxy_exists": True,
            "disabled_proxy_exists": False,
            "vise_core_exists": True,
        }
        if args.json:
            print(json.dumps(payload, indent=2))
        else:
            print(f"VISE toggled ON: {off_path.name} -> {active_path.name} ({target_dir})")
        return 0

    raise CliError("Specify one of --on, --off, or --status.")


# ---------------------------------------------------------------------------
# mnk Subcommand (plugins/vise-mnk.ini reader & writer)
# ---------------------------------------------------------------------------


def _inspect_plugin_user_configs(plugins_dir: Path) -> Dict[str, Any]:
    """Validate optional plugins/vise-mnk.ini and plugins/vise-menu-settings.json if present."""
    mnk_path = plugins_dir / "vise-mnk.ini"
    mnk_info: Dict[str, Any] = {
        "path": str(mnk_path),
        "exists": mnk_path.is_file(),
        "ok": True,
        "values": dict(MNK_DEFAULTS),
        "errors": [],
        "warnings": [],
        "clamped": [],
    }
    if mnk_path.is_file():
        try:
            raw_text = mnk_path.read_text(encoding="utf-8")
        except (OSError, UnicodeDecodeError) as exc:
            mnk_info["ok"] = False
            mnk_info["errors"].append(f"could not read UTF-8 text: {exc}")
        else:
            if raw_text.startswith("\ufeff"):
                raw_text = raw_text[1:]
            cfg = dict(MNK_DEFAULTS)
            bool_keys = {
                "enabled": "enabled",
                "mouse_look_on_start": "mouse_look_on_start",
                "invert_y": "invert_y",
                "mouse_wheel_enabled": "mouse_wheel_enabled",
                "wheel_dpad": "mouse_wheel_enabled",
            }
            float_keys = {
                "sensitivity": "sensitivity",
                "aim_sens_mult": "aim_sens_mult",
                "aim_sensitivity": "aim_sens_mult",
                "deadzone_comp": "deadzone_comp",
                "mouse_smoothing": "mouse_smoothing",
                "walk_scale": "walk_scale",
            }
            for lineno, raw_line in enumerate(raw_text.splitlines(), start=1):
                line = _strip_inline_comment(raw_line)
                if not line:
                    continue
                if line.startswith("[") and line.endswith("]"):
                    continue
                if "=" not in line:
                    mnk_info["warnings"].append(f"line {lineno}: missing '=' separator")
                    continue
                raw_k, raw_v = line.split("=", 1)
                key = raw_k.strip().lower()
                val = raw_v.strip()
                if not key:
                    mnk_info["warnings"].append(f"line {lineno}: empty key")
                    continue
                if key in bool_keys:
                    low_v = val.lower()
                    if low_v in ("1", "true", "yes", "on"):
                        cfg[bool_keys[key]] = True
                    elif low_v in ("0", "false", "no", "off"):
                        cfg[bool_keys[key]] = False
                    else:
                        mnk_info["ok"] = False
                        mnk_info["errors"].append(
                            f"line {lineno}: invalid boolean '{val}' for '{key}'"
                        )
                elif key in float_keys:
                    norm_key = float_keys[key]
                    try:
                        parsed_f = float(val)
                    except ValueError:
                        mnk_info["ok"] = False
                        mnk_info["errors"].append(
                            f"line {lineno}: invalid number '{val}' for '{key}'"
                        )
                        continue
                    if not math.isfinite(parsed_f):
                        mnk_info["ok"] = False
                        mnk_info["errors"].append(
                            f"line {lineno}: non-finite number '{val}' for '{key}'"
                        )
                        continue
                    min_v, max_v = MNK_FLOAT_BOUNDS[norm_key]
                    clamped_f = round(max(min_v, min(max_v, parsed_f)), 2)
                    cfg[norm_key] = clamped_f
                    if parsed_f < min_v or parsed_f > max_v:
                        mnk_info["clamped"].append(
                            {
                                "key": norm_key,
                                "configured": parsed_f,
                                "clamped": clamped_f,
                                "min": min_v,
                                "max": max_v,
                            }
                        )
                else:
                    mnk_info["warnings"].append(f"line {lineno}: unknown key '{key}'")
            mnk_info["values"] = cfg

    menu_path = plugins_dir / "vise-menu-settings.json"
    menu_info: Dict[str, Any] = {
        "path": str(menu_path),
        "exists": menu_path.is_file(),
        "ok": True,
        "error": None,
    }
    if menu_path.is_file():
        try:
            data = json.loads(menu_path.read_text(encoding="utf-8"))
        except (OSError, UnicodeDecodeError, json.JSONDecodeError) as exc:
            menu_info["ok"] = False
            menu_info["error"] = str(exc)
        else:
            if not isinstance(data, dict):
                menu_info["ok"] = False
                menu_info["error"] = "expected top-level JSON object"

    return {
        "vise_mnk_ini": mnk_info,
        "vise_menu_settings_json": menu_info,
    }


def _parse_mnk_bool(raw: str, *, flag_name: Optional[str] = None, fallback: Optional[bool] = None) -> bool:
    low = raw.strip().lower()
    if low in ("1", "true", "yes", "on"):
        return True
    if low in ("0", "false", "no", "off"):
        return False
    if fallback is not None:
        return fallback
    label = f" for {flag_name}" if flag_name else ""
    raise CliError(f"Invalid boolean value '{raw}'{label}: expected true or false.")


def _clamp_mnk_float(key: str, val: float) -> Tuple[float, bool]:
    min_v, max_v = MNK_FLOAT_BOUNDS[key]
    if not math.isfinite(val):
        raise CliError(f"Invalid non-finite float value for '{key}'.")
    clamped = max(min_v, min(max_v, val))
    return round(clamped, 2), (clamped != val)


def _parse_mnk_ini_text(text: str) -> Dict[str, Any]:
    """Parse plugins/vise-mnk.ini matching plugins/vise-mnk/src/mnk_config.hpp."""
    if text.startswith("\ufeff"):
        text = text[1:]
    cfg = dict(MNK_DEFAULTS)
    for raw_line in text.splitlines():
        line = _strip_inline_comment(raw_line)
        if not line or line.startswith("[") or "=" not in line:
            continue
        raw_k, raw_v = line.split("=", 1)
        key = raw_k.strip().lower()
        val = raw_v.strip()
        if not key or not val:
            continue

        if key == "enabled":
            cfg["enabled"] = _parse_mnk_bool(val, fallback=cfg["enabled"])
        elif key == "mouse_look_on_start":
            cfg["mouse_look_on_start"] = _parse_mnk_bool(val, fallback=cfg["mouse_look_on_start"])
        elif key == "invert_y":
            cfg["invert_y"] = _parse_mnk_bool(val, fallback=cfg["invert_y"])
        elif key in ("mouse_wheel_enabled", "wheel_dpad"):
            cfg["mouse_wheel_enabled"] = _parse_mnk_bool(val, fallback=cfg["mouse_wheel_enabled"])
        elif key in ("sensitivity", "aim_sens_mult", "aim_sensitivity", "deadzone_comp", "mouse_smoothing", "walk_scale"):
            norm_key = "aim_sens_mult" if key == "aim_sensitivity" else key
            try:
                parsed_f = float(val)
            except ValueError:
                continue
            if math.isfinite(parsed_f):
                min_v, max_v = MNK_FLOAT_BOUNDS[norm_key]
                cfg[norm_key] = round(max(min_v, min(max_v, parsed_f)), 2)
    return cfg


def _serialize_mnk_ini(cfg: Dict[str, Any]) -> str:
    """Serialize plugins/vise-mnk.ini matching plugins/vise-mnk/src/mnk_config.hpp."""
    clamped_cfg = dict(cfg)
    for key, (min_v, max_v) in MNK_FLOAT_BOUNDS.items():
        val = float(clamped_cfg.get(key, MNK_DEFAULTS[key]))
        if not math.isfinite(val):
            val = float(MNK_DEFAULTS[key])
        clamped_cfg[key] = max(min_v, min(max_v, val))

    lines = [
        "# VISE Universal PC Mouse & Keyboard Plugin (vise-mnk.asi)",
        "[vise-mnk]",
        f"enabled = {'1' if clamped_cfg['enabled'] else '0'}",
        f"mouse_look_on_start = {'1' if clamped_cfg['mouse_look_on_start'] else '0'}",
        f"sensitivity = {clamped_cfg['sensitivity']:.2f}",
        f"aim_sens_mult = {clamped_cfg['aim_sens_mult']:.2f}",
        f"deadzone_comp = {clamped_cfg['deadzone_comp']:.2f}",
        f"mouse_smoothing = {clamped_cfg['mouse_smoothing']:.2f}",
        f"invert_y = {'1' if clamped_cfg['invert_y'] else '0'}",
        f"walk_scale = {clamped_cfg['walk_scale']:.2f}",
        f"mouse_wheel_enabled = {'1' if clamped_cfg['mouse_wheel_enabled'] else '0'}",
    ]
    return "\n".join(lines) + "\n"


def cmd_mnk(args: argparse.Namespace) -> int:
    raw_target = _extract_runner_dir_arg(args)
    target_dir, requested_dir, redirected, _ = resolve_runner_dir(raw_target)
    plugins_dir, _ = _resolve_managed_dirs(target_dir, "plugins_dir", "plugins")
    ini_path = ensure_safe_write_target(plugins_dir, plugins_dir / "vise-mnk.ini")

    file_exists = ini_path.is_file()
    if file_exists:
        cfg = _parse_mnk_ini_text(ini_path.read_text(encoding="utf-8", errors="replace"))
    else:
        cfg = dict(MNK_DEFAULTS)

    clamped_notes: List[Dict[str, Any]] = []
    updated = False

    if args.enable:
        cfg["enabled"] = True
        updated = True
    elif args.disable:
        cfg["enabled"] = False
        updated = True

    float_flag_map = (
        ("sens", "sensitivity"),
        ("aim_sens", "aim_sens_mult"),
        ("deadzone", "deadzone_comp"),
        ("smoothing", "mouse_smoothing"),
        ("walk_scale", "walk_scale"),
    )
    for attr_name, cfg_key in float_flag_map:
        raw_val = getattr(args, attr_name, None)
        if raw_val is not None:
            clamped_val, was_clamped = _clamp_mnk_float(cfg_key, float(raw_val))
            cfg[cfg_key] = clamped_val
            updated = True
            if was_clamped:
                min_v, max_v = MNK_FLOAT_BOUNDS[cfg_key]
                clamped_notes.append(
                    {
                        "key": cfg_key,
                        "requested": float(raw_val),
                        "clamped": clamped_val,
                        "min": min_v,
                        "max": max_v,
                    }
                )

    if args.invert_y is not None:
        cfg["invert_y"] = _parse_mnk_bool(args.invert_y, flag_name="--invert-y")
        updated = True
    if args.mouse_look_on_start is not None:
        cfg["mouse_look_on_start"] = _parse_mnk_bool(
            args.mouse_look_on_start, flag_name="--mouse-look-on-start"
        )
        updated = True
    if args.mouse_wheel is not None:
        cfg["mouse_wheel_enabled"] = _parse_mnk_bool(
            args.mouse_wheel, flag_name="--mouse-wheel"
        )
        updated = True

    if updated:
        ini_path.parent.mkdir(parents=True, exist_ok=True)
        ini_path.write_text(_serialize_mnk_ini(cfg), encoding="utf-8")
        file_exists = True

    payload: Dict[str, Any] = {
        "schema": "vise.mnk.v1",
        "target": str(target_dir),
        "requested_target": str(requested_dir),
        "redirected": redirected,
        "config_path": str(ini_path),
        "file_exists": file_exists,
        "updated": updated,
        "config": cfg,
        "clamped": clamped_notes,
        "bounds": {k: {"min": v[0], "max": v[1]} for k, v in MNK_FLOAT_BOUNDS.items()},
    }

    if args.json:
        print(json.dumps(payload, indent=2))
    else:
        status_note = "updated" if updated else ("loaded" if file_exists else "defaults (file not yet created)")
        print(f"VISE Mouse & Keyboard Config ({status_note}) - {ini_path}")
        print(f"  enabled             : {'true' if cfg['enabled'] else 'false'}")
        print(f"  sensitivity         : {cfg['sensitivity']:.2f}  [0.10..5.00]")
        print(f"  aim_sens_mult       : {cfg['aim_sens_mult']:.2f}  [0.15..1.50]")
        print(f"  deadzone_comp       : {cfg['deadzone_comp']:.2f}  [0.00..0.35]")
        print(f"  mouse_smoothing     : {cfg['mouse_smoothing']:.2f}  [0.00..0.80]")
        print(f"  invert_y            : {'true' if cfg['invert_y'] else 'false'}")
        print(f"  walk_scale          : {cfg['walk_scale']:.2f}  [0.20..0.80]")
        print(f"  mouse_look_on_start : {'true' if cfg['mouse_look_on_start'] else 'false'}")
        print(f"  mouse_wheel_enabled : {'true' if cfg['mouse_wheel_enabled'] else 'false'}")
        for note in clamped_notes:
            print(
                f"  [CLAMPED] {note['key']}: requested {note['requested']} -> "
                f"{note['clamped']:.2f} (valid range [{note['min']:.2f}, {note['max']:.2f}])"
            )

    return 0


# ---------------------------------------------------------------------------
# CLI Argument Parser
# ---------------------------------------------------------------------------


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="vise-manage",
        description="VISE One-Command Installer, Diagnostics Doctor & Mod Manager CLI.",
    )
    parser.add_argument("--version", action="version", version=f"vise-manage {CLI_VERSION}")
    sub = parser.add_subparsers(dest="command", required=True)

    # install
    p_install = sub.add_parser(
        "install",
        help="Install or update VISE runtime, profiles, plugins, and config into a runner directory.",
    )
    p_install.add_argument("--target", required=True, help="Target runner directory (e.g. ReVIctory or xmem dir).")
    p_install.add_argument(
        "--bundle",
        default=None,
        help="Path to VISE runner bundle directory, .zip, or .tar.gz (auto-discovered if omitted).",
    )
    p_install.add_argument(
        "--platform",
        choices=("auto", "windows", "linux"),
        default="auto",
        help="Target platform (default: auto).",
    )
    p_install.add_argument(
        "--dry-run",
        action="store_true",
        help="Preview planned file operations without modifying the filesystem.",
    )
    p_install.add_argument(
        "--force-config",
        action="store_true",
        help="Overwrite existing vise.ini (still enforces safe enable_overlay=false default).",
    )
    p_install.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_install.set_defaults(func=cmd_install)

    # doctor
    p_doctor = sub.add_parser(
        "doctor",
        help="Run comprehensive health checks on a VISE runner installation and vise.log.",
    )
    p_doctor.add_argument(
        "runner_dir",
        nargs="?",
        default=None,
        help="Target runner directory to inspect (auto-redirects <root> -> <root>/bin when applicable).",
    )
    p_doctor.add_argument(
        "--target",
        dest="target_opt",
        default=None,
        help="Target runner directory to inspect (alias for positional runner_dir).",
    )
    p_doctor.add_argument(
        "--platform",
        choices=("auto", "windows", "linux"),
        default="auto",
        help="Runner platform (default: auto).",
    )
    p_doctor.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_doctor.set_defaults(func=cmd_doctor)

    # mods
    p_mods = sub.add_parser(
        "mods",
        help="List Layer 1 loose overrides (mods/<mount>/) and Layer 2 streaming assets (mods/stream/).",
    )
    p_mods.add_argument(
        "runner_dir",
        nargs="?",
        default=None,
        help="Target runner directory (auto-redirects <root> -> <root>/bin when applicable).",
    )
    p_mods.add_argument(
        "--target",
        dest="target_opt",
        default=None,
        help="Target runner directory (alias for positional runner_dir).",
    )
    p_mods.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_mods.set_defaults(func=cmd_mods)

    # toggle
    p_toggle = sub.add_parser(
        "toggle",
        help="Cleanly enable, disable, or inspect the VISE proxy (xinput1_4.dll <-> xinput1_4.dll.off).",
    )
    p_toggle.add_argument(
        "runner_dir",
        nargs="?",
        default=None,
        help="Target runner directory (auto-redirects <root> -> <root>/bin when applicable).",
    )
    p_toggle.add_argument(
        "--target",
        dest="target_opt",
        default=None,
        help="Target runner directory (alias for positional runner_dir).",
    )
    toggle_grp = p_toggle.add_mutually_exclusive_group(required=True)
    toggle_grp.add_argument("--on", action="store_true", help="Enable VISE proxy (xinput1_4.dll.off -> xinput1_4.dll).")
    toggle_grp.add_argument("--off", action="store_true", help="Disable VISE proxy (xinput1_4.dll -> xinput1_4.dll.off).")
    toggle_grp.add_argument("--status", action="store_true", help="Inspect current VISE proxy toggle state.")
    p_toggle.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_toggle.set_defaults(func=cmd_toggle)

    # mnk
    p_mnk = sub.add_parser(
        "mnk",
        help="Read or update plugins/vise-mnk.ini for the PC Mouse & Keyboard plugin.",
    )
    p_mnk.add_argument(
        "runner_dir",
        nargs="?",
        default=None,
        help="Target runner directory (auto-redirects <root> -> <root>/bin when applicable).",
    )
    p_mnk.add_argument(
        "--target",
        dest="target_opt",
        default=None,
        help="Target runner directory (alias for positional runner_dir).",
    )
    mnk_en_grp = p_mnk.add_mutually_exclusive_group(required=False)
    mnk_en_grp.add_argument("--enable", action="store_true", help="Enable vise-mnk plugin (enabled = 1).")
    mnk_en_grp.add_argument("--disable", action="store_true", help="Disable vise-mnk plugin (enabled = 0).")
    p_mnk.add_argument("--sens", type=float, default=None, help="Camera sensitivity [0.10..5.00].")
    p_mnk.add_argument("--aim-sens", dest="aim_sens", type=float, default=None, help="Aim sensitivity multiplier [0.15..1.50].")
    p_mnk.add_argument("--deadzone", type=float, default=None, help="Deadzone compensation [0.00..0.35].")
    p_mnk.add_argument("--invert-y", dest="invert_y", default=None, help="Invert mouse Y axis (true|false).")
    p_mnk.add_argument("--smoothing", type=float, default=None, help="Mouse smoothing [0.00..0.80].")
    p_mnk.add_argument("--walk-scale", dest="walk_scale", type=float, default=None, help="Walk stick scale [0.20..0.80].")
    p_mnk.add_argument("--mouse-look-on-start", dest="mouse_look_on_start", default=None, help="Start with mouse look enabled (true|false).")
    p_mnk.add_argument("--mouse-wheel", dest="mouse_wheel", default=None, help="Enable mouse wheel D-pad mapping (true|false).")
    p_mnk.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_mnk.set_defaults(func=cmd_mnk)

    # plugins
    p_plugins = sub.add_parser(
        "plugins",
        help="List, enable, or disable native VISE plugins (.asi / .so).",
    )
    p_plugins.add_argument("action", choices=("list", "enable", "disable"), help="Plugin action.")
    p_plugins.add_argument("name", nargs="?", default=None, help="Plugin filename or stem (for enable/disable).")
    p_plugins.add_argument("--target", required=True, help="Target runner directory.")
    p_plugins.add_argument("--force", action="store_true", help="Overwrite if destination already exists.")
    p_plugins.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_plugins.set_defaults(func=cmd_plugins)

    # scripts
    p_scripts = sub.add_parser(
        "scripts",
        help="List, enable, or disable Luau scripts (.luau).",
    )
    p_scripts.add_argument("action", choices=("list", "enable", "disable"), help="Script action.")
    p_scripts.add_argument("name", nargs="?", default=None, help="Script filename or stem (for enable/disable).")
    p_scripts.add_argument("--target", required=True, help="Target runner directory.")
    p_scripts.add_argument("--force", action="store_true", help="Overwrite if destination already exists.")
    p_scripts.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_scripts.set_defaults(func=cmd_scripts)

    # new-mod
    p_new = sub.add_parser(
        "new-mod",
        help="Scaffold a new C++20, C11, or Luau VISE mod project.",
    )
    p_new.add_argument("name", help="Mod display name (e.g. MyCoolMod).")
    p_new.add_argument(
        "--template",
        "--lang",
        dest="template",
        choices=("cpp", "c", "luau"),
        required=True,
        help="Mod template language.",
    )
    p_new.add_argument("--out", "--out-dir", dest="out", required=True, help="Output directory.")
    p_new.add_argument("--author", default=None, help="Author name embedded in plugin metadata.")
    p_new.add_argument("--vise-root", default=None, help="Optional path to VISE repository or SDK root.")
    p_new.add_argument(
        "--with-vscode",
        action="store_true",
        help="Copy the VISE VS Code Modder Kit (tasks, vise.ini schema, snippets, settings) into .vscode/.",
    )
    p_new.add_argument("--force", action="store_true", help="Allow writing into a non-empty directory.")
    p_new.set_defaults(func=cmd_new_mod)

    # lookup
    p_lookup = sub.add_parser(
        "lookup",
        help="Instant offline search across VISE 1.0.2.1 natives, vehicles, weapons, explosions, radio, and mods.",
    )
    p_lookup.add_argument(
        "query",
        help="Search term, native name, numeric ID, or 0x... hash.",
    )
    p_lookup.add_argument(
        "--kind",
        choices=LOOKUP_KINDS,
        default="all",
        help="Filter dataset category (default: all).",
    )
    p_lookup.add_argument(
        "--limit",
        type=int,
        default=25,
        help="Maximum number of results to display (default: 25).",
    )
    p_lookup.add_argument(
        "--repo",
        default=None,
        help="Path to VISE repository root (auto-discovered if omitted).",
    )
    p_lookup.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_lookup.set_defaults(func=cmd_lookup)

    # validate
    p_validate = sub.add_parser(
        "validate",
        help="Validate .luau mod script(s) or a scripts/ folder against 1.0.2.1 native & ABI profiles.",
    )
    p_validate.add_argument(
        "paths",
        nargs="*",
        default=None,
        help="One or more .luau files or directories to validate (default: scripts/).",
    )
    p_validate.add_argument(
        "--strict",
        action="store_true",
        help="Treat warnings as validation failures (exit code 1).",
    )
    p_validate.add_argument(
        "--check",
        action="store_true",
        help="Concise CI check mode.",
    )
    p_validate.add_argument(
        "--repo",
        default=None,
        help="Optional path to VISE repository root for native & ABI profiles.",
    )
    p_validate.add_argument(
        "--max-source-bytes",
        type=int,
        default=None,
        metavar="N",
        help="Source size limit to check against: the max_source_bytes value from vise.ini (default: 262144).",
    )
    p_validate.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_validate.set_defaults(func=cmd_validate)

    # diff
    p_diff = sub.add_parser(
        "diff",
        help="Diff two GTA VI build profiles or native-map profiles (delegates to scripts/profile-diff.py).",
    )
    p_diff.add_argument("old_profile", help="Baseline/old profile JSON path.")
    p_diff.add_argument("new_profile", help="Candidate/new profile JSON path.")
    p_diff.add_argument(
        "--fail-on-breaking",
        action="store_true",
        help="Exit with code 2 if any breaking ABI or profile changes are detected.",
    )
    p_diff.add_argument(
        "--markdown-out",
        default=None,
        help="Optional path to also write a Markdown diff report.",
    )
    p_diff.add_argument(
        "--json-out",
        default=None,
        help="Optional path to also write a JSON diff report.",
    )
    p_diff.add_argument("--json", action="store_true", help="Output machine-readable JSON.")
    p_diff.set_defaults(func=cmd_diff)

    return parser


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return int(args.func(args))
    except CliError as exc:
        if getattr(args, "json", False):
            print(json.dumps({"error": str(exc)}))
        else:
            print(f"Error: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
