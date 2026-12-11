#!/usr/bin/env python3
"""Sync VISE's GTA VI 1.0.2.1 native catalog with ragetools/vi-natives.

Cross-references every entry in ragetools/vi-natives (vi-natives.json) against
verified 1.0.2.1 handler RVAs (handlers.tsv) and generates:
  - profiles/natives.1.0.2.1.json  (vise.native_map.v1 runtime catalog)
  - sdk/include/vise_natives.hpp   (header-only C++20 namespace constants)
  - sdk/luau/vise.d.luau           (Luau LSP type definitions & autocomplete)
"""

from __future__ import annotations

import argparse
import collections
import csv
import json
import re
import sys
from dataclasses import dataclass
from pathlib import Path

BUILD_ID = "1.0.2.1"
SCHEMA_ID = "vise.native_map.v1"
MAX_NATIVE_MAP_JSON_BYTES = 16 * 1024 * 1024

# Binary-proven 1.0.2.1 name corrections where upstream ragetools/vi-natives
# had shifted names relative to the actual CVehicleModelInfo +0x1DC type checks.
# Applied as the primary name in both JSON and C++/Luau headers.
BINARY_VERIFIED_NAME_OVERRIDES: dict[int, tuple[str, str]] = {
    0x53852E42645E00E9: ("VEHICLE", "IS_THIS_MODEL_A_CAR"),       # impl 0x0213BDB0: [model+0x1DC] == 0 (CAR)
    0x6241EB3F464A92E9: ("VEHICLE", "IS_THIS_MODEL_A_HELI"),      # impl 0x0213BD70: [model+0x1DC] == 5 (HELI)
    0xB9874E62FB539C94: ("VEHICLE", "_IS_THIS_MODEL_A_JETSKI"),   # impl 0x0213BD20: [model+0x1DC] in 9..11 && ([+0x408]>>7)
}

# Existing VISE canonical names preserved in profiles/natives.1.0.2.1.json for
# backward compatibility with CTest suites and existing Luau scripts.
# sdk/include/vise_natives.hpp exposes BOTH the upstream ragetools name and the
# compatibility alias for every entry in this table.
COMPAT_JSON_NAME_OVERRIDES: dict[int, tuple[str, str]] = {
    0x3C0878C4D64CF2F8: ("MAP", "_GET_WAYPOINT_COORDS"),
    0xB97496400434A90C: ("WEAPON", "_SET_PED_INFINITE_AMMO_ALL"),
    0x494358BE0455E1F9: ("WEAPON", "_SET_PED_INFINITE_AMMO_CLIP"),
    0x88C97E5E37D82C5F: ("PLAYER", "SET_PLAYER_WANTED_LEVEL"),
}

# Names checked by hosts/test-host/native_registry_tests.cpp.
REQUIRED_CTEST_NAMES: tuple[str, ...] = (
    "PLAYER::PLAYER_PED_ID",
    "ENTITY::GET_ENTITY_COORDS",
    "CLOCK::GET_CLOCK_HOURS",
    "WEAPON::_SET_PED_INFINITE_AMMO_ALL",
    "MAP::_GET_WAYPOINT_COORDS",
    "VEHICLE::SET_VEHICLE_FORWARD_SPEED",
    "MISC::SET_TIME_SCALE",
)

# Primary gameplay/scripting namespaces included in Luau LSP string-literal
# autocomplete unions so VS Code / luau-lsp stays fast while covering key APIs.
LUAU_AUTOCOMPLETE_NAMESPACES: tuple[str, ...] = (
    "PLAYER",
    "ENTITY",
    "PED",
    "VEHICLE",
    "WEAPON",
    "CLOCK",
    "CAMERA",
    "MAP",
    "MISC",
    "STREAMING",
    "TASK",
    "HUD",
    "GRAPHICS",
    "AUDIO",
    "FIRE",
    "LAW",
    "OBJECT",
    "PAD",
)

# Confidence tags considered high-confidence for Luau LSP autocomplete unions.
HIGH_CONFIDENCE_EXACT: frozenset[str] = frozenset(
    {
        "corroborated",
        "verified-high",
        "verified-medium",
        "verified-descriptive",
        "inferred-high",
        "rage.tools hash-proven",
        "rage.tools hash-rdr3-community",
        "rage.tools exe-ghidra-consensus-3",
        "rage.tools exe-ghidra-consensus",
        "rage.tools exe-ghidra-adjudicated",
        "rage.tools exe-ghidra-official",
        "rage.tools exe-ghidra-medium-official",
        "rage.tools exe-ghidra",
        "rage.tools exe-behaviour",
        "rage.tools exe-behaviour+list",
        "rage.tools model-verified",
        "rage.tools context+layout",
        "rage.tools context+layout+scripthook-vi",
        "rage.tools context+layout+model",
        "rage.tools layout",
        "rage.tools layout+scripthook-vi",
        "rage.tools iter1-high",
        "rage.tools iter1-official",
        "rage.tools iter2-high",
        "rage.tools iter2-official",
        "rage.tools r1-high",
        "rage.tools r1-official",
        "rage.tools r2-official",
    }
)

# C++20 keywords and alternative tokens.
CPP_KEYWORDS: frozenset[str] = frozenset(
    {
        "alignas", "alignof", "and", "and_eq", "asm", "atomic_cancel",
        "atomic_commit", "atomic_noexcept", "auto", "bitand", "bitor", "bool",
        "break", "case", "catch", "char", "char8_t", "char16_t", "char32_t",
        "class", "compl", "concept", "const", "consteval", "constexpr",
        "constinit", "const_cast", "continue", "co_await", "co_return",
        "co_yield", "decltype", "default", "delete", "do", "double",
        "dynamic_cast", "else", "enum", "explicit", "export", "extern",
        "false", "float", "for", "friend", "goto", "if", "inline", "int",
        "long", "mutable", "namespace", "new", "noexcept", "not", "not_eq",
        "nullptr", "operator", "or", "or_eq", "private", "protected", "public",
        "reflexpr", "register", "reinterpret_cast", "requires", "return",
        "short", "signed", "sizeof", "static", "static_assert", "static_cast",
        "struct", "switch", "synchronized", "template", "this", "thread_local",
        "throw", "true", "try", "typedef", "typeid", "typename", "union",
        "unsigned", "using", "virtual", "void", "volatile", "wchar_t", "while",
        "xor", "xor_eq",
    }
)

# Well-known Win32 <Windows.h> preprocessor macros that must never be used raw
# as unqualified C++ identifiers in a public header.
WIN32_MACROS: frozenset[str] = frozenset(
    {
        "ABSOLUTE", "CALLBACK", "CDECL", "CONST", "CREATE_EVENT", "DELETE",
        "DIFFERENCE", "DOMAIN", "ERROR", "FALSE", "FAR", "FASTCALL", "IGNORE",
        "IN", "INFINITE", "INTERFACE", "MAX", "MEMORY", "MIN", "NEAR",
        "NO_ERROR", "NULL", "OPAQUE", "OPTIONAL", "OUT", "OVERFLOW", "PASCAL",
        "RELATIVE", "RGB", "SMALL", "STRICT", "TEXT", "TRANSPARENT", "TRUE",
        "UNDERFLOW", "VOID", "WAIT", "WINAPI",
        "CreateDialog", "CreateEvent", "CreateFile", "CreateFont", "CreateMutex",
        "CreateProcess", "CreateSemaphore", "CreateThread", "CreateWindow",
        "DeleteFile", "DrawText", "FindResource", "FormatMessage", "GetClassName",
        "GetCurrentTime", "GetMessage", "GetObject", "GetProp", "GetUserName",
        "LoadImage", "MessageBox", "PlaySound", "PostMessage", "SendMessage",
        "SetEvent", "SetPort", "SetProp", "Yield", "max", "min",
    }
)

IDENT_INVALID_RE = re.compile(r"[^A-Za-z0-9_]")


@dataclass(frozen=True)
class SyncedNative:
    hash_val: int
    rva_val: int
    upstream_ns: str
    upstream_name: str
    json_ns: str
    json_name: str
    confidence: str

    @property
    def hash_hex(self) -> str:
        return f"0x{self.hash_val:016X}"

    @property
    def rva_hex(self) -> str:
        return f"0x{self.rva_val:08X}"

    @property
    def json_full_name(self) -> str:
        return f"{self.json_ns}::{self.json_name}"

    @property
    def upstream_full_name(self) -> str:
        return f"{self.upstream_ns}::{self.upstream_name}"


def parse_hex_int(raw: str, bits: int, label: str) -> int:
    text = raw.strip()
    if not text.startswith(("0x", "0X")):
        raise ValueError(f"Expected 0x hex string for {label}, got {raw!r}")
    val = int(text, 16)
    if val <= 0 or val >= (1 << bits):
        raise ValueError(f"Out-of-range {bits}-bit value for {label}: {raw!r}")
    return val


def sanitize_cpp_identifier(name: str) -> str:
    cleaned = IDENT_INVALID_RE.sub("_", name)
    if not cleaned:
        cleaned = "_UNNAMED"
    if cleaned[0].isdigit():
        cleaned = f"_{cleaned}"
    if cleaned in CPP_KEYWORDS or cleaned.lower() in CPP_KEYWORDS or cleaned in WIN32_MACROS:
        cleaned = f"{cleaned}_"
    return cleaned


def load_handlers_tsv(path: Path) -> dict[int, int]:
    handlers: dict[int, int] = {}
    with path.open("r", encoding="utf-8", newline="") as handle:
        reader = csv.DictReader(handle, delimiter="\t")
        if not reader.fieldnames or "hash" not in reader.fieldnames or "rva" not in reader.fieldnames:
            raise ValueError(f"{path} is missing required 'hash'/'rva' columns")
        for row in reader:
            h = parse_hex_int(row["hash"], 64, "handlers.tsv hash")
            rva = parse_hex_int(row["rva"], 32, "handlers.tsv rva")
            if h in handlers and handlers[h] != rva:
                raise ValueError(f"Conflicting RVA in handlers.tsv for 0x{h:016X}")
            handlers[h] = rva
    return handlers


def load_and_crossref(
    vi_natives_path: Path, handlers: dict[int, int]
) -> tuple[list[SyncedNative], dict[str, int]]:
    with vi_natives_path.open("r", encoding="utf-8") as handle:
        raw = json.load(handle)

    if not isinstance(raw, dict):
        raise ValueError("vi-natives.json root must be a namespace-keyed object")

    stats = {
        "upstream_namespaces": len(raw),
        "upstream_total": 0,
        "skipped_not_in_handlers": 0,
        "rva_mismatches": 0,
        "disambiguated_names": 0,
        "compat_overrides": 0,
    }

    # First pass: collect every entry that exists in handlers.tsv.
    candidates: list[tuple[int, int, str, str, str]] = []
    seen_hashes: set[int] = set()
    for ns, entries in sorted(raw.items()):
        if not isinstance(entries, dict):
            raise ValueError(f"Namespace {ns!r} must map hash -> object")
        for hash_str, info in sorted(entries.items()):
            stats["upstream_total"] += 1
            h = parse_hex_int(hash_str, 64, f"{ns} hash")
            if h in seen_hashes:
                raise ValueError(f"Duplicate hash 0x{h:016X} in vi-natives.json")
            seen_hashes.add(h)

            if h not in handlers:
                stats["skipped_not_in_handlers"] += 1
                continue

            rva = handlers[h]
            research = info.get("research") or {}
            if isinstance(research, dict) and research.get("rva"):
                research_rva = parse_hex_int(str(research["rva"]), 32, f"{ns} research.rva")
                if research_rva != rva:
                    stats["rva_mismatches"] += 1

            raw_name = str(info.get("name", "")).strip()
            if not raw_name:
                raw_name = f"_0x{h:016X}"
            if h in BINARY_VERIFIED_NAME_OVERRIDES:
                ns, raw_name = BINARY_VERIFIED_NAME_OVERRIDES[h]
            confidence = str(info.get("confidence", "")).strip()
            candidates.append((h, rva, ns, raw_name, confidence))

    # Disambiguate any duplicate upstream NS::NAME deterministically.
    upstream_counts = collections.Counter((ns, name) for _, _, ns, name, _ in candidates)
    used_upstream_names: set[tuple[str, str]] = set()
    used_json_names: set[tuple[str, str]] = set()

    synced: list[SyncedNative] = []
    for h, rva, ns, raw_name, confidence in candidates:
        up_name = raw_name
        if upstream_counts[(ns, raw_name)] > 1 or (ns, up_name) in used_upstream_names:
            suffix = f"_{h & 0xFFFF:04X}"
            up_name = f"{raw_name}{suffix}"
            if (ns, up_name) in used_upstream_names:
                up_name = f"{raw_name}_{h & 0xFFFFFFFF:08X}"
            stats["disambiguated_names"] += 1
        used_upstream_names.add((ns, up_name))

        if h in COMPAT_JSON_NAME_OVERRIDES:
            json_ns, json_name = COMPAT_JSON_NAME_OVERRIDES[h]
            stats["compat_overrides"] += 1
        else:
            json_ns, json_name = ns, up_name

        if (json_ns, json_name) in used_json_names:
            json_name = f"{json_name}_{h & 0xFFFF:04X}"
            stats["disambiguated_names"] += 1
        used_json_names.add((json_ns, json_name))

        synced.append(
            SyncedNative(
                hash_val=h,
                rva_val=rva,
                upstream_ns=ns,
                upstream_name=up_name,
                json_ns=json_ns,
                json_name=json_name,
                confidence=confidence,
            )
        )

    synced.sort(key=lambda item: (item.json_ns, item.json_name, item.hash_val))
    return synced, stats


def build_native_map_json(entries: list[SyncedNative]) -> str:
    payload = {
        "schema": SCHEMA_ID,
        "build": BUILD_ID,
        "source": (
            "ragetools/vi-natives (rage.tools/#/gta6/natives) + "
            "reditec/SparkIV & reditec/openrage + "
            "VISE 1.0.2.1 handlers.tsv RVA verification"
        ),
        "notes": (
            "GTA VI Xbox Series 1.0.2.1 native hashes, canonical rage.tools names, "
            "and binary-verified handler RVAs generated by scripts/sync-vi-natives.py."
        ),
        "natives": [
            {
                "hash": e.hash_hex,
                "name": e.json_full_name,
                "rva": e.rva_hex,
            }
            for e in entries
        ],
    }
    text = json.dumps(payload, indent=2, ensure_ascii=True) + "\n"
    encoded = text.encode("utf-8")
    if len(encoded) > MAX_NATIVE_MAP_JSON_BYTES:
        raise ValueError(
            f"Generated JSON ({len(encoded)} bytes) exceeds {MAX_NATIVE_MAP_JSON_BYTES} byte limit"
        )
    return text


def validate_catalog(entries: list[SyncedNative]) -> None:
    seen_hashes: set[int] = set()
    seen_names: set[str] = set()
    for e in entries:
        if e.hash_val == 0 or e.rva_val == 0:
            raise ValueError(f"Zero hash or RVA in entry {e}")
        if e.hash_val in seen_hashes:
            raise ValueError(f"Duplicate hash {e.hash_hex}")
        if e.json_full_name in seen_names:
            raise ValueError(f"Duplicate JSON name {e.json_full_name}")
        seen_hashes.add(e.hash_val)
        seen_names.add(e.json_full_name)

    missing = [name for name in REQUIRED_CTEST_NAMES if name not in seen_names]
    if missing:
        raise ValueError(f"Missing required CTest native names: {missing}")


def build_cpp_header(entries: list[SyncedNative]) -> tuple[str, int, int]:
    by_ns: dict[str, list[tuple[str, int, str | None]]] = collections.defaultdict(list)
    used_in_ns: dict[str, set[str]] = collections.defaultdict(set)

    for e in entries:
        ns_ident = sanitize_cpp_identifier(e.upstream_ns)
        name_ident = sanitize_cpp_identifier(e.upstream_name)
        if name_ident in used_in_ns[ns_ident]:
            name_ident = f"{name_ident}_{e.hash_val & 0xFFFF:04X}"
        used_in_ns[ns_ident].add(name_ident)
        by_ns[ns_ident].append((name_ident, e.hash_val, None))

    compat_alias_count = 0
    for e in entries:
        if e.hash_val not in COMPAT_JSON_NAME_OVERRIDES:
            continue
        c_ns, c_name = COMPAT_JSON_NAME_OVERRIDES[e.hash_val]
        ns_ident = sanitize_cpp_identifier(c_ns)
        alias_ident = sanitize_cpp_identifier(c_name)
        if alias_ident in used_in_ns[ns_ident]:
            continue
        used_in_ns[ns_ident].add(alias_ident)
        by_ns[ns_ident].append(
            (alias_ident, e.hash_val, f"VISE compatibility alias for {e.upstream_full_name}")
        )
        compat_alias_count += 1

    sorted_namespaces = sorted(by_ns.keys())
    lines: list[str] = [
        "#pragma once",
        "",
        "// Auto-generated by scripts/sync-vi-natives.py — do not edit manually.",
        f"// Target build : GTA VI {BUILD_ID}",
        f"// Catalog size : {len(entries)} binary-verified natives across {len(sorted_namespaces)} namespaces",
        "// Upstream     : ragetools/vi-natives (https://rage.tools/#/gta6/natives)",
        "//                & reditec (SparkIV / OpenRage) with 1.0.2.1 handler RVA verification",
        "",
        "#include <cstddef>",
        "#include <cstdint>",
        "",
        "namespace vise::natives {",
        "",
        f'inline constexpr const char* kBuild = "{BUILD_ID}";',
        f"inline constexpr std::size_t kNativeCount = {len(entries)}u;",
        f"inline constexpr std::size_t kNamespaceCount = {len(sorted_namespaces)}u;",
        "",
    ]

    for ns in sorted_namespaces:
        lines.append(f"namespace {ns} {{")
        ns_entries = sorted(by_ns[ns], key=lambda item: (item[0], item[1]))
        for ident, hash_val, comment in ns_entries:
            if comment:
                lines.append(
                    f"inline constexpr std::uint64_t {ident} = 0x{hash_val:016X}ULL; // {comment}"
                )
            else:
                lines.append(f"inline constexpr std::uint64_t {ident} = 0x{hash_val:016X}ULL;")
        lines.append(f"}} // namespace {ns}")
        lines.append("")

    lines.append("} // namespace vise::natives")
    lines.append("")
    return "\n".join(lines), len(sorted_namespaces), compat_alias_count


def is_high_confidence(entry: SyncedNative) -> bool:
    return (
        entry.confidence in HIGH_CONFIDENCE_EXACT
        or entry.hash_val in COMPAT_JSON_NAME_OVERRIDES
        or entry.json_full_name in REQUIRED_CTEST_NAMES
    )


SEVERITY_BADGE: dict[str, str] = {
    "critical_crash_hazard": "CRITICAL",
    "high_abi_mismatch": "HIGH",
    "medium_behavior_stub": "MEDIUM",
    "info_any_upgrade": "ABI",
}


def load_abi_patches(patches_json: Path | None) -> dict[int, dict[str, object]]:
    """Load binary-verified ABI signatures and hazard annotations keyed by native hash."""
    if patches_json is None or not patches_json.is_file():
        return {}
    doc = json.loads(patches_json.read_text(encoding="utf-8"))
    by_hash: dict[int, dict[str, object]] = {}
    for patch in doc.get("patches", []):
        raw_hash = patch.get("hash")
        if not isinstance(raw_hash, str):
            continue
        try:
            h_val = int(raw_hash, 16)
        except ValueError:
            continue
        by_hash[h_val] = patch
    return by_hash


def _format_luau_patch_comment(patch: dict[str, object]) -> str:
    sev = str(patch.get("severity", ""))
    badge = SEVERITY_BADGE.get(sev, "ABI")
    sig = str(patch.get("verified_x64_sig", "")).replace('"', "'").strip()
    cats = patch.get("categories", [])
    cat_str = ""
    if isinstance(cats, list) and cats:
        cat_str = ", ".join(str(c).replace('"', "'") for c in cats[:2])
    parts: list[str] = [f"[{badge}]"]
    if sig:
        parts.append(f"sig: {sig}")
    if cat_str and sev in ("critical_crash_hazard", "high_abi_mismatch", "medium_behavior_stub"):
        parts.append(f"({cat_str})")
    return " -- " + " ".join(parts)


def build_luau_definitions(
    entries: list[SyncedNative],
    patches_by_hash: dict[int, dict[str, object]] | None = None,
) -> tuple[str, int]:
    ns_groups: dict[str, list[tuple[str, int]]] = collections.defaultdict(list)
    patches = patches_by_hash or {}

    for e in entries:
        ns_groups[e.json_ns].append((e.json_full_name, e.hash_val))

    total_autocomplete = 0
    total_annotated = 0
    all_namespaces = sorted(ns_groups.keys())
    lines: list[str] = [
        "-- Auto-generated by scripts/sync-vi-natives.py — do not edit manually.",
        "-- VISE Luau Language Server (luau-lsp) global type definitions.",
        f"-- Target build: GTA VI {BUILD_ID} ({len(entries)} binary-verified natives across {len(all_namespaces)} namespaces).",
        "-- Includes binary-verified ABI signatures and hazard annotations from docs/ragetools-pr-patches.json.",
        "--",
        '-- VS Code setup (.vscode/settings.json):',
        '--   "luau-lsp.types.definitionFiles": ["sdk/luau/vise.d.luau"]',
        "",
        "-- Opaque 16-byte binary native entity/ped/vehicle/object handle returned by",
        "-- 'h' / 'handle' native signatures.",
        "type ViseHandle = string",
        "",
        "-- Common VISE ABI 1.1 native marshaling signatures ('<args>-><rets>').",
        "-- Slot tokens: i32, u32, b/bool, f32, i64, u64, h/handle, v3/vec3,",
        "-- str/string (text: a Luau string as an argument; a string, or nil, as a return);",
        "-- arguments only: buf/buffer (a non-empty Luau buffer, passed as the address of its bytes).",
        "type ViseNativeSignature =",
        '    | "->"',
        '    | "->b"',
        '    | "->i32"',
        '    | "->u32"',
        '    | "->f32"',
        '    | "->u64"',
        '    | "->h"',
        '    | "->v3"',
        '    | "b->"',
        '    | "i32->"',
        '    | "f32->"',
        '    | "h->"',
        '    | "h->b"',
        '    | "h->i32"',
        '    | "h->f32"',
        '    | "h->v3"',
        '    | "h,b->"',
        '    | "h,b->h"',
        '    | "h,b->v3"',
        '    | "h,i32->"',
        '    | "h,f32->"',
        '    | "h,f32,b->"',
        '    | "h,v3,b,b,b,f32->"',
        '    | "i32->h"',
        '    | "i32->v3"',
        '    | "i32,i32,i32,b->"',
        '    | "u64->"',
        '    | "u64->b"',
        '    | "v3->"',
        '    | "buf->"',
        '    | "buf->i32"',
        '    | "h,buf->b"',
        '    | "h,buf,i32->b"',
        '    | "str->"',
        '    | "->str"',
        '    | "i32->b"',
        '    | "u32->b"',
        '    | "u32,str->b"',
        '    | "u64,v3,f32->i32"',
        '    | "buf,i32->u32"',
        "    | string",
        "",
    ]

    ns_type_names: list[str] = []
    for ns in all_namespaces:
        items = sorted(ns_groups[ns], key=lambda pair: pair[0])
        if not items:
            continue
        total_autocomplete += len(items)
        type_name = f"ViseNative_{ns}"
        ns_type_names.append(type_name)
        lines.append(f"-- Verified {ns} natives ({len(items)} entries)")
        lines.append(f"type {type_name} =")
        for full_name, h_val in items:
            patch = patches.get(h_val)
            if patch is not None:
                total_annotated += 1
                lines.append(f'    | "{full_name}"{_format_luau_patch_comment(patch)}')
            else:
                lines.append(f'    | "{full_name}"')
        lines.append("")

    lines.append(
        f"-- Full-catalog union of all {total_autocomplete} verified GTA VI {BUILD_ID} natives "
        f"({len(ns_type_names)} namespaces, {total_annotated} ABI-annotated)."
    )
    lines.append("type ViseKnownNativeName =")
    for tn in ns_type_names:
        lines.append(f"    | {tn}")
    lines.append("")

    lines.extend(
        [
            "-- VISE host-provided built-in natives (hud_hint, interaction_text, text_labels,",
            "-- text_messages, outfit_collections, vehicle_create, ped_create, objective_text).",
            "type ViseBuiltinNativeName =",
            '    | "VISE::_SHOW_HINT"',
            '    | "VISE::_SET_INTERACTION_PROMPT_TEXT"',
            '    | "VISE::_SET_TEXT_LABEL"',
            '    | "VISE::_CLEAR_TEXT_LABEL"',
            '    | "VISE::_ADD_TEXT_MESSAGE"',
            '    | "VISE::_LOAD_OUTFIT_COLLECTION"',
            '    | "VISE::_CREATE_VEHICLE"',
            '    | "VISE::_CREATE_PED"',
            '    | "VISE::_SHOW_OBJECTIVE"',
            '    | "VISE::_CLEAR_OBJECTIVE"',
            "",
            "-- Any canonical 'NAMESPACE::NAME' in profiles/natives.1.0.2.1.json,",
            "-- VISE built-in native ('VISE::...'), or 64-bit hex hash literal ('0x...').",
            "type ViseNativeTarget = ViseKnownNativeName | ViseBuiltinNativeName | string",
            "",
            "-- RGBA color table accepted by vise.ui.window({ bg = ... }).",
            "-- Accepts either array form { r, g, b, a? } or keyed form { r = ..., g = ..., b = ..., a = ... }.",
            "type ViseUiColor =",
            "    { r: number, g: number, b: number, a: number? }",
            "    | { number }",
            "",
            "-- Named or numeric (0..5) UI style color target for vise.ui.push_color.",
            "type ViseUiColorTarget =",
            '    | "window_bg"',
            '    | "text"',
            '    | "button"',
            '    | "button_hover"',
            '    | "border"',
            '    | "title_bg"',
            "    | number",
            "",
            "-- Optional window geometry, behavior flags, and background color.",
            "type ViseUiWindowOptions = {",
            "    x: number?,",
            "    y: number?,",
            "    w: number?,",
            "    h: number?,",
            "    no_title: boolean?,",
            "    no_resize: boolean?,",
            "    no_move: boolean?,",
            "    no_bg: boolean?,",
            "    auto_resize: boolean?,",
            "    bg: ViseUiColor?,",
            "}",
            "",
            "type ViseNativeApi = {",
            "    -- Returns true when the host exposes the ABI 1.1 native invocation bridge.",
            "    available: () -> boolean,",
            '    -- Resolves a canonical native name to an uppercase "0x%016llX" hex string or nil.',
            "    resolve: (name: ViseNativeTarget) -> string?,",
            "    -- Returns true iff handle is a 16-byte string containing at least one non-zero byte.",
            "    handle_valid: (handle: any) -> boolean,",
            "    -- Invokes a native by canonical name or 64-bit hex hash on an active script tick.",
            "    -- Disallowed during script init or UI callbacks (raises a pcall-catchable error).",
            "    call: (target: ViseNativeTarget, sig: ViseNativeSignature, ...any) -> ...any,",
            "    -- Invokes a typed interface virtual slot through the ABI 1.1 marshaler.",
            "    interface_call: (",
            "        type_id: number,",
            "        method_slot: number,",
            "        sig: ViseNativeSignature,",
            "        ...any",
            "    ) -> ...any,",
            "}",
            "",
            "-- Win32 virtual-key code (0..255) or case-insensitive friendly key name",
            "-- (matches plugins/luau/src/input_keys.cpp).",
            "type ViseKeyCode =",
            "    | number",
            '    | "A" | "B" | "C" | "D" | "E" | "F" | "G" | "H" | "I" | "J" | "K" | "L" | "M"',
            '    | "N" | "O" | "P" | "Q" | "R" | "S" | "T" | "U" | "V" | "W" | "X" | "Y" | "Z"',
            '    | "0" | "1" | "2" | "3" | "4" | "5" | "6" | "7" | "8" | "9"',
            '    | "F1" | "F2" | "F3" | "F4" | "F5" | "F6" | "F7" | "F8" | "F9" | "F10" | "F11" | "F12"',
            '    | "F13" | "F14" | "F15" | "F16" | "F17" | "F18" | "F19" | "F20" | "F21" | "F22" | "F23" | "F24"',
            '    | "SPACE" | "SPACEBAR" | "SHIFT" | "LSHIFT" | "RSHIFT"',
            '    | "CTRL" | "CONTROL" | "LCTRL" | "LCONTROL" | "RCTRL" | "RCONTROL"',
            '    | "ALT" | "MENU" | "LALT" | "LMENU" | "RALT" | "RMENU"',
            '    | "ENTER" | "RETURN" | "ESC" | "ESCAPE" | "TAB" | "BACKSPACE" | "BACK"',
            '    | "PAUSE" | "CAPSLOCK" | "CAPS"',
            '    | "UP" | "DOWN" | "LEFT" | "RIGHT" | "HOME" | "END"',
            '    | "PAGEUP" | "PGUP" | "PAGEDOWN" | "PGDN" | "INSERT" | "INS" | "DELETE" | "DEL"',
            '    | "NUMPAD0" | "NUMPAD1" | "NUMPAD2" | "NUMPAD3" | "NUMPAD4"',
            '    | "NUMPAD5" | "NUMPAD6" | "NUMPAD7" | "NUMPAD8" | "NUMPAD9"',
            '    | "NUM0" | "NUM1" | "NUM2" | "NUM3" | "NUM4"',
            '    | "NUM5" | "NUM6" | "NUM7" | "NUM8" | "NUM9"',
            '    | "MULTIPLY" | "ADD" | "SUBTRACT" | "DECIMAL" | "DIVIDE"',
            '    | "LMB" | "MOUSE1" | "RMB" | "MOUSE2" | "MMB" | "MOUSE3"',
            '    | "XBUTTON1" | "MOUSE4" | "XBUTTON2" | "MOUSE5"',
            '    | "SEMICOLON" | "EQUALS" | "PLUS" | "COMMA" | "MINUS" | "PERIOD"',
            '    | "SLASH" | "GRAVE" | "TILDE" | "LBRACKET" | "BACKSLASH" | "RBRACKET" | "APOSTROPHE"',
            '    | "-" | "=" | "[" | "]" | ";" | "\'" | "," | "." | "/" | "\\\\" | "`"',
            "    | string",
            "",
            "type ViseMemoryApi = {",
            "    -- Copies `size` bytes (1..4096) at `address` into a new buffer. `address` is the hex string",
            '    -- a `u64` native return gives ("0x..."), or a number. Returns nil when any of the bytes is',
            "    -- not readable (a null, unmapped or wrong address): the read is checked and cannot crash",
            "    -- the game. A stale address whose memory is still mapped reads whatever is there now.",
            "    read: (address: string | number, size: number) -> buffer?,",
            "    -- Reads the NUL-terminated text at `address`, or nil when the memory stops being readable",
            "    -- before the text ends. Text with no NUL in its first 4096 bytes is cut to those bytes.",
            "    -- The same checked read a `str` native return uses.",
            "    read_string: (address: string | number) -> string?,",
            "}",
            "",
            "-- Gamepad button names for vise.input.pad_is_down / pad_just_pressed (case-insensitive).",
            "-- Xbox and PlayStation names for the same position are interchangeable.",
            "type VisePadButton =",
            '    | "A" | "B" | "X" | "Y" | "CROSS" | "CIRCLE" | "SQUARE" | "TRIANGLE"',
            '    | "LB" | "RB" | "L1" | "R1" | "LEFT_SHOULDER" | "RIGHT_SHOULDER"',
            '    | "LT" | "RT" | "L2" | "R2" | "LEFT_TRIGGER" | "RIGHT_TRIGGER"',
            '    | "LS" | "RS" | "L3" | "R3" | "LEFT_STICK" | "RIGHT_STICK"',
            '    | "START" | "OPTIONS" | "BACK" | "VIEW" | "SELECT" | "SHARE"',
            '    | "DPAD_UP" | "DPAD_DOWN" | "DPAD_LEFT" | "DPAD_RIGHT"',
            "    | string",
            "",
            "-- Gamepad axis names for vise.input.pad_axis (case-insensitive).",
            'type VisePadAxis = "LX" | "LY" | "RX" | "RY" | "LT" | "RT" | string',
            "",
            "type ViseInputApi = {",
            "    -- Polls a Win32 virtual-key code (0..255). Returns false when unavailable or out of range.",
            "    is_key_down: (vk: number) -> boolean,",
            '    -- Polls whether a key (numeric VK 0..255 or friendly name like "F7", "SPACE", "NUMPAD5")',
            "    -- is currently held while the host process is foreground (Win32 and Linux evdev). Returns false when offline/invalid.",
            "    is_down: (vk_or_name: ViseKeyCode) -> boolean,",
            "    -- Rising-edge key press detector (true once per press per script tick, Win32 and Linux evdev).",
            "    -- Accepts numeric VK 0..255 or friendly key name. Returns false when offline/invalid.",
            "    just_pressed: (vk_or_name: ViseKeyCode) -> boolean,",
            "    -- True while a gamepad the game reads through XInput is connected (Windows; false elsewhere/offline).",
            "    pad_connected: () -> boolean,",
            "    -- True while a gamepad button is held. LT / RT count as held past the trigger threshold.",
            "    -- Unknown names and no gamepad answer false.",
            "    pad_is_down: (button: VisePadButton) -> boolean,",
            "    -- Rising-edge gamepad press detector (true for one script tick per press, per script).",
            "    pad_just_pressed: (button: VisePadButton) -> boolean,",
            "    -- Stick position in -1..1 with the dead zone removed (up and right are positive), or trigger",
            "    -- pull in 0..1. Unknown names and no gamepad answer 0.",
            "    pad_axis: (axis: VisePadAxis) -> number,",
            "}",
            "",
            "type ViseEventsApi = {",
            "    -- Subscribes to a named cross-script event. Returns a unique subscription token.",
            "    -- Subscriptions are automatically cleaned up when the owning script hot-reloads or unloads.",
            "    on: (name: string, callback: (payload: any) -> ()) -> number,",
            "    -- Unsubscribes a previously registered listener token owned by this script.",
            "    off: (token: number) -> boolean,",
            "    -- Broadcasts a JSON-serializable payload (nil, boolean, finite number, string, or table)",
            "    -- to all active subscribers across loaded scripts. Returns the number of listeners invoked.",
            "    emit: (name: string, payload: any?) -> number,",
            "}",
            "",
            "type ViseTimerApi = {",
            "    -- Schedules a one-shot callback after delay_ms milliseconds on the script tick thread.",
            "    -- Returns a positive integer timer_id; automatically cleaned up on script reload/unload.",
            "    after: (delay_ms: number, fn: () -> ()) -> number,",
            "    -- Schedules a recurring callback every interval_ms milliseconds (clamped min 1 ms).",
            "    -- Returns a positive integer timer_id; automatically cleaned up on script reload/unload.",
            "    every: (interval_ms: number, fn: () -> ()) -> number,",
            "    -- Cancels an active timer owned by this script; returns true if found and removed.",
            "    cancel: (timer_id: number) -> boolean,",
            "    -- Cancels all active timers owned by this script; returns the count cancelled.",
            "    clear: () -> number,",
            "}",
            "",
            "-- JSON-serializable value persisted by vise.storage.",
            "type ViseStorageValue = boolean | number | string | { [any]: any }",
            "",
            "type ViseStorageApi = {",
            "    -- Reads a persisted value for key from this script's sandboxed KV store, or nil if absent.",
            "    get: (key: string) -> any,",
            "    -- Persists a JSON-serializable value under key (or removes key when value is nil).",
            "    -- Stored atomically in <scripts_dir>/.data/<script_stem>.json (default 64 KiB cap; configurable via vise.ini max_storage_bytes).",
            "    set: (key: string, value: ViseStorageValue?) -> boolean,",
            "    -- Removes a key from this script's KV store; returns true if the key existed.",
            "    remove: (key: string) -> boolean,",
            "    -- Clears all keys in this script's KV store.",
            "    clear: () -> boolean,",
            "    -- Returns a sorted array of all stored keys for this script.",
            "    keys: () -> { string },",
            "}",
            "",
            "type ViseMenuApi = {",
            "    -- Atomically writes a validated JSON menu definition (<= 32 KiB) to",
            "    -- %LOCALAPPDATA%\\VISE\\custom_menu.json (Windows) or $TMPDIR/VISE/custom_menu.json (Linux) for vise-menu's Extensions bridge.",
            "    sync: (json_str: string) -> boolean,",
            "    -- Polls %LOCALAPPDATA%\\VISE\\custom_menu_cmd.json (Windows) or $TMPDIR/VISE/custom_menu_cmd.json (Linux, <= 32 KiB) for the latest",
            "    -- command dispatched by vise-menu, or returns nil when absent/unreadable.",
            "    poll_cmd: () -> string?,",
            "}",
            "",
            "type ViseAudioApi = {",
            "    -- Plays a WAV or Ogg Opus (.opus) file from a path relative to the runner's",
            "    -- scripts directory. Returns true when Windows PlaySoundW accepted it; false",
            "    -- on Linux, a missing/invalid path, or any other extension. An .opus file is",
            "    -- decoded with the Opus decoder that ships with Windows (mono or stereo, at",
            "    -- most 4 MiB and three minutes) and is false when it is not valid or there",
            "    -- is no decoder. Playback is asynchronous and a new call replaces the sound",
            "    -- already playing.",
            "    play: (path: string) -> boolean,",
            "}",
            "",
            "type ViseUiApi = {",
            "    -- Returns true when the host has bound an overlay UI bridge.",
            "    available: () -> boolean,",
            "    -- Registers a render-thread callback invoked while the overlay menu is open (init only).",
            "    on_menu: (callback: () -> ()) -> (),",
            "    -- Registers a render-thread callback invoked every rendered frame (init only).",
            "    on_hud: (callback: () -> ()) -> (),",
            "    -- Opens a floating ImGui window and invokes body while open; always balances end_window.",
            "    window: (title: string, body: () -> (), opts: ViseUiWindowOptions?) -> (),",
            "    -- Renders a line of text inside an active UI callback.",
            "    text: (value: string) -> (),",
            "    -- Renders a clickable button; returns true on the frame it is clicked.",
            "    button: (label: string) -> boolean,",
            "    -- Renders a checkbox; returns (next_checked, changed).",
            "    checkbox: (label: string, checked: boolean) -> (boolean, boolean),",
            "    -- Renders a float slider; returns (next_value, changed).",
            "    slider_float: (",
            "        label: string,",
            "        value: number,",
            "        min_value: number,",
            "        max_value: number",
            "    ) -> (number, boolean),",
            "    -- Renders an integer slider; returns (next_value, changed).",
            "    slider_int: (",
            "        label: string,",
            "        value: number,",
            "        min_value: number,",
            "        max_value: number",
            "    ) -> (number, boolean),",
            "    -- Draws a horizontal separator line.",
            "    separator: () -> (),",
            "    -- Places the next widget on the same horizontal line.",
            "    same_line: () -> (),",
            "    -- Pushes a style color onto the UI color stack (auto-balanced on window exit/error).",
            "    push_color: (",
            "        target: ViseUiColorTarget,",
            "        r: number,",
            "        g: number,",
            "        b: number,",
            "        a: number",
            "    ) -> (),",
            "    -- Pops count (default 1) colors from the UI color stack.",
            "    pop_color: (count: number?) -> (),",
            "    -- Draws a filled screen-space rectangle on the HUD overlay.",
            "    draw_rect: (",
            "        x: number,",
            "        y: number,",
            "        w: number,",
            "        h: number,",
            "        r: number,",
            "        g: number,",
            "        b: number,",
            "        a: number,",
            "        rounding: number?",
            "    ) -> (),",
            "    -- Draws screen-space text on the HUD overlay.",
            "    -- Optional font_id selects a font from load_font; omitted uses the active font.",
            "    draw_text: (",
            "        x: number,",
            "        y: number,",
            "        text: string,",
            "        r: number,",
            "        g: number,",
            "        b: number,",
            "        a: number,",
            "        font_id: number?",
            "    ) -> (),",
            "    -- Draws a screen-space line on the HUD overlay.",
            "    draw_line: (",
            "        x1: number,",
            "        y1: number,",
            "        x2: number,",
            "        y2: number,",
            "        r: number,",
            "        g: number,",
            "        b: number,",
            "        a: number,",
            "        thickness: number?",
            "    ) -> (),",
            "    -- Draws a cached image (png/jpg/jpeg/bmp/gif) from a path relative to the",
            "    -- runner's scripts directory. Returns true when the image was drawn.",
            "    draw_image: (",
            "        path: string,",
            "        x: number,",
            "        y: number,",
            "        w: number,",
            "        h: number,",
            "        r: number,",
            "        g: number,",
            "        b: number,",
            "        a: number",
            "    ) -> boolean,",
            "    -- Loads a .ttf or .otf under scripts/ at size_px (6..128). Returns a handle, or nil.",
            "    -- Same path and rounded size returns the same handle. Safe at top level and in UI callbacks.",
            "    load_font: (path: string, size_px: number) -> number?,",
            "    -- Pushes a loaded font. False when the handle is not ready yet. Auto-popped if leaked.",
            "    push_font: (font_id: number) -> boolean,",
            "    -- Pops one font pushed by this callback. No-op when the stack is empty.",
            "    pop_font: () -> (),",
            "    -- Measures text in pixels. font_id nil or 0 uses the active font. 0, 0 when unavailable.",
            "    measure_text: (text: string, font_id: number?) -> (number, number),",
            "}",
            "",
            "type ViseVersionInfo = {",
            "    version: string,",
            "    abi_major: number,",
            "    abi_minor: number,",
            "    engine: string,",
            "}",
            "",
            'type VisePlatform = "windows" | "linux" | "unknown"',
            "",
            "type ViseRuntimeStats = {",
            "    uptime_ms: number,",
            "    ticks: number,",
            "    scripts_loaded: number,",
            "    active_listeners: number,",
            "    active_timers: number,",
            "    storage_keys: number,",
            "    last_tick_us: number,",
            "    max_tick_us: number,",
            "}",
            "",
            "-- Named or numeric (0..5) notice kind for vise.gameui.notice.",
            "type ViseGameUiNoticeKind =",
            '    | "tip"',
            '    | "toast"',
            '    | "banner"',
            '    | "big"',
            '    | "card"',
            '    | "choice"',
            "    | number",
            "",
            "-- Picture key or page handle returned by vise.gameui (64-bit decimal/hex string or number).",
            "type ViseGameUiKey = string | number",
            "",
            "-- vise.gameui.game_atlas(): a rectangle is { x, y, w, h } in atlas pixels, at indices 1 to 4.",
            "type ViseGameUiAtlasRect = { number }",
            "",
            "type ViseGameUiAtlasFont = {",
            "    face: string,",
            "    size: number,",
            "    line: number,",
            "    ascent: number,",
            "    descent: number,",
            "    pad: number,",
            "    cap_top: number,",
            "    cap: number,",
            "    -- seven numbers a glyph: code, x, y, w, h, xoff, advance",
            "    glyphs: { number },",
            "}",
            "",
            "type ViseGameUiAtlas = {",
            "    key: string,",
            "    name: string,",
            "    hash: number,",
            "    width: number,",
            "    height: number,",
            "    fonts: { ViseGameUiAtlasFont },",
            "    shapes: { [string]: ViseGameUiAtlasRect },",
            "    icons: { [string]: ViseGameUiAtlasRect },",
            "}",
            "",
            "type ViseGameUiPhoneApi = {",
            "    app_add: (id: string, label: string?, icon_key: ViseGameUiKey?) -> (number | boolean, string?),",
            "    app_remove: (id: number) -> (boolean, string?),",
            "    reminder_add: (title: string, body: string?) -> (number | boolean, string?),",
            "    message_send: (thread: string, body: string) -> (number | boolean, string?),",
            "    feed_post: (author: string, body: string?, picture_key: ViseGameUiKey?) -> (number | boolean, string?),",
            "    wallpaper_set: (picture_key: ViseGameUiKey) -> (boolean, string?),",
            "    picture_set: (picture_key: ViseGameUiKey) -> (boolean, string?),",
            "}",
            "",
            "type ViseGameUiPauseApi = {",
            "    row_add: (label: string) -> (number | boolean, string?),",
            "    row_remove: (id: number) -> (boolean, string?),",
            "}",
            "",
            "type ViseGameUiSettingsApi = {",
            "    section_add: (title: string) -> (number | boolean, string?),",
            "    section_remove: (id: number) -> (boolean, string?),",
            '    row_add: (section_id: number, label: string, kind: ("bool" | number)?, value: (boolean | number)?, on_change: ((value: boolean) -> ())?) -> (number | boolean, string?),',
            "    row_remove: (id: number) -> (boolean, string?),",
            "}",
            "",
            "type ViseGameUiRadioApi = {",
            "    station_add: (name: string, picture_key: ViseGameUiKey?) -> (number | boolean, string?),",
            "    station_remove: (id: number) -> (boolean, string?),",
            "    tile_set: (station_id: number, picture_key: ViseGameUiKey) -> (boolean, string?),",
            "}",
            "",
            "-- Native Game UI bridge (present when host integrates vise::gameui).",
            "type ViseGameUiApi = {",
            "    available: () -> boolean,",
            "    status: () -> string,",
            "    notice: (kind: ViseGameUiNoticeKind, title: string?, body: string?, picture_key: ViseGameUiKey?, seconds: number?, answers: { string }?) -> (number | boolean, string?),",
            "    cancel: (id: number) -> (boolean, string?),",
            "    hud: (native_type: number, title: string?, body: string?, picture_key: ViseGameUiKey?, seconds: number?, answers: { string }?) -> (number | boolean, string?),",
            "    hud_poll: (id: number) -> (number | boolean, string?),",
            "    prompt: (text: string) -> (number | boolean, string?),",
            "    prompt_pressed: (id: number) -> (boolean, string?),",
            "    prompt_hide: (id: number) -> (boolean, string?),",
            "    group: (heading: string?, choices: { string }) -> (number | boolean, string?),",
            "    group_poll: (id: number) -> (number | boolean, string?),",
            "    group_close: (id: number) -> (boolean, string?),",
            "    page: (title: string?, body: string?, buttons: { string }?, priority: number?, background: number?) -> (string | boolean, string?),",
            "    page_update: (handle: ViseGameUiKey, title: string?, body: string?, buttons: { string }?) -> (boolean, string?),",
            "    page_poll: (handle: ViseGameUiKey) -> (number | boolean, string?),",
            "    page_close: (handle: ViseGameUiKey) -> (boolean, string?),",
            "    picture_load: (path: string, name: string?) -> (string | boolean, string?),",
            "    picture_release: (key: ViseGameUiKey) -> (boolean, string?),",
            "    picture_bind: (key: ViseGameUiKey, dict: string?, tex: string?) -> (boolean, string?),",
            "    -- The UI kit's atlas of the game's own font and button icons, built once a session from the",
            "    -- game's files: nil, \"building\" while it runs; nil, reason when it can't be built (docs/ui/pictures.md).",
            "    game_atlas: () -> (ViseGameUiAtlas?, string?),",
            "    -- Ask the game to load one of its own texture sets: true once loaded, false while loading.",
            "    texture_set: (key: ViseGameUiKey) -> (boolean?, string?),",
            "    texture_set_release: (key: ViseGameUiKey) -> (boolean, string?),",
            "    phone: ViseGameUiPhoneApi,",
            "    pause: ViseGameUiPauseApi,",
            "    settings: ViseGameUiSettingsApi,",
            "    radio: ViseGameUiRadioApi,",
            "}",
            "",
            "type ViseApi = {",
            "    -- Writes a UTF-8 message (max 256 bytes) to the VISE host log sink.",
            "    log: (message: string) -> (),",
            "    -- Registers a coroutine tick handler during script initialization (up to 8 per script).",
            "    on_tick: (callback: (dt_seconds: number) -> ()) -> (),",
            "    -- Registers a cleanup handler (up to 8 per script, at any time). Handlers run once, newest first,",
            "    -- when the script is replaced by a reload, removed from the scripts folder, or released at shutdown.",
            "    -- Natives work for \"reload\" and \"removed\" (both run on the script tick), not for \"shutdown\".",
            "    on_unload: (callback: (reason: \"reload\" | \"removed\" | \"shutdown\") -> ()) -> (),",
            "    -- Yields the current tick handler for 0..60000 ms of positive host tick time.",
            "    wait: (ms: number) -> (),",
            "    -- Computes the case-insensitive ASCII Jenkins One-At-A-Time uint32 hash (RAGE convention).",
            "    joaat: (text: string) -> number,",
            "    -- Computes the case-sensitive literal Jenkins One-At-A-Time uint32 hash (parEnumData keys).",
            "    joaat_lit: (text: string) -> number,",
            '    -- Computes the GTA VI 1.0.2.1 lowercase MurmurHash3-x64-128 low 64-bit hash (seed = 0),',
            '    -- returned as an exact uppercase "0x%016llX" hex string (lossless for u64 native args).',
            "    mm3_64: (text: string) -> string,",
            "    -- Returns VISE runtime version, ABI major/minor, and script engine identifier.",
            "    version: () -> ViseVersionInfo,",
            '    -- Returns the host platform identifier ("windows", "linux", or "unknown").',
            "    platform: () -> VisePlatform,",
            "    -- Returns a live snapshot of runtime tick, script, listener, timer, and storage telemetry.",
            "    stats: () -> ViseRuntimeStats,",
            "    native: ViseNativeApi,",
            "    memory: ViseMemoryApi,",
            "    input: ViseInputApi,",
            "    events: ViseEventsApi,",
            "    timer: ViseTimerApi,",
            "    storage: ViseStorageApi,",
            "    audio: ViseAudioApi,",
            "    menu: ViseMenuApi,",
            "    ui: ViseUiApi,",
            "    gameui: ViseGameUiApi,",
            "}",
            "",
            "-- Yields the current tick handler for 0..60000 ms of positive host tick time.",
            "-- Alias for vise.wait(ms); WAIT(0) yields until the next tick.",
            "declare function WAIT(ms: number): ()",
            "",
            "-- Sandboxed module loader resolving strictly inside scripts/lib/<module_name>.luau.",
            "-- Caches loaded modules per VM, rejects path traversal, and guards circular requires.",
            "declare function require(module_name: string): any",
            "",
            "-- Read-only global VISE runtime API table.",
            "declare vise: ViseApi",
            "",
        ]
    )
    return "\n".join(lines), total_autocomplete


def write_text_lf(path: Path, content: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("w", encoding="utf-8", newline="\n") as handle:
        handle.write(content)


DEFAULT_VI_NATIVES_PATH = Path(r"F:\temp\gta6_re\vi-natives.json")
DEFAULT_HANDLERS_PATH = Path(r"F:\temp\gta6_re\handlers.tsv")

CPP_CONST_RE = re.compile(
    r"^\s*inline\s+constexpr\s+std::uint64_t\s+([A-Za-z_][A-Za-z0-9_]*)\s*=\s*(0x[0-9A-Fa-f]{16})ULL;"
)
CPP_NS_OPEN_RE = re.compile(r"^\s*namespace\s+([A-Za-z_][A-Za-z0-9_]*)\s*\{")
CPP_NS_CLOSE_RE = re.compile(r"^\s*\}\s*//\s*namespace\s+([A-Za-z_][A-Za-z0-9_]*)")
LUAU_NATIVE_NAME_RE = re.compile(r'"([A-Z][A-Z0-9_]*::[A-Z0-9_]+)"')

# VISE host-provided built-in natives (not in profiles/natives.*.json).
VISE_BUILTIN_NATIVE_NAMES: tuple[str, ...] = (
    "VISE::_SHOW_HINT",
    "VISE::_SET_INTERACTION_PROMPT_TEXT",
    "VISE::_SET_TEXT_LABEL",
    "VISE::_CLEAR_TEXT_LABEL",
    "VISE::_ADD_TEXT_MESSAGE",
    "VISE::_LOAD_OUTFIT_COLLECTION",
    "VISE::_CREATE_VEHICLE",
    "VISE::_CREATE_PED",
    "VISE::_SHOW_OBJECTIVE",
    "VISE::_CLEAR_OBJECTIVE",
)


def verify_committed_outputs(
    out_json: Path,
    out_hpp: Path,
    out_luau: Path,
) -> tuple[int, int, int]:
    """Standalone CI verification when external RE inputs are absent."""
    for path in (out_json, out_hpp, out_luau):
        if not path.is_file():
            raise FileNotFoundError(f"Missing committed native artifact: {path}")

    json_text = out_json.read_text(encoding="utf-8")
    if len(json_text.encode("utf-8")) > MAX_NATIVE_MAP_JSON_BYTES:
        raise ValueError(f"{out_json} exceeds {MAX_NATIVE_MAP_JSON_BYTES} bytes")

    doc = json.loads(json_text)
    if doc.get("schema") != SCHEMA_ID:
        raise ValueError(f"{out_json}: unexpected schema {doc.get('schema')!r}")
    if doc.get("build") != BUILD_ID:
        raise ValueError(f"{out_json}: unexpected build {doc.get('build')!r}")

    raw_natives = doc.get("natives")
    if not isinstance(raw_natives, list) or len(raw_natives) < 6829:
        raise ValueError(
            f"{out_json}: expected >= 6829 natives, found {len(raw_natives) if isinstance(raw_natives, list) else type(raw_natives).__name__}"
        )

    entries: list[SyncedNative] = []
    json_names: set[str] = set()
    for item in raw_natives:
        if not isinstance(item, dict):
            raise ValueError(f"{out_json}: native entry must be an object")
        h = parse_hex_int(str(item.get("hash", "")), 64, "natives JSON hash")
        rva = parse_hex_int(str(item.get("rva", "")), 32, "natives JSON rva")
        full_name = str(item.get("name", ""))
        if "::" not in full_name:
            raise ValueError(f"{out_json}: invalid canonical name {full_name!r}")
        ns, name = full_name.split("::", 1)
        if not ns or not name:
            raise ValueError(f"{out_json}: invalid canonical name {full_name!r}")
        json_names.add(full_name)
        entries.append(
            SyncedNative(
                hash_val=h,
                rva_val=rva,
                upstream_ns=ns,
                upstream_name=name,
                json_ns=ns,
                json_name=name,
                confidence="",
            )
        )

    validate_catalog(entries)

    # Verify deterministic JSON serialization matches the committed file.
    if json_text != build_native_map_json(entries):
        raise ValueError(f"{out_json} is not canonically formatted/sorted")

    # Verify sdk/include/vise_natives.hpp contains every hash and compat alias.
    hpp_text = out_hpp.read_text(encoding="utf-8")
    if f'inline constexpr const char* kBuild = "{BUILD_ID}";' not in hpp_text:
        raise ValueError(f"{out_hpp}: missing or mismatched kBuild")
    if f"inline constexpr std::size_t kNativeCount = {len(entries)}u;" not in hpp_text:
        raise ValueError(f"{out_hpp}: missing or mismatched kNativeCount ({len(entries)}u)")

    hpp_hashes: set[int] = set()
    hpp_by_ns_name: dict[tuple[str, str], int] = {}
    current_ns: str | None = None
    const_count = 0
    for line in hpp_text.splitlines():
        m_open = CPP_NS_OPEN_RE.match(line)
        if m_open:
            current_ns = m_open.group(1)
            continue
        if CPP_NS_CLOSE_RE.match(line):
            current_ns = None
            continue
        m_const = CPP_CONST_RE.match(line)
        if m_const:
            ident = m_const.group(1)
            h_val = int(m_const.group(2), 16)
            hpp_hashes.add(h_val)
            const_count += 1
            if current_ns is not None:
                hpp_by_ns_name[(current_ns, ident)] = h_val

    json_hashes = {e.hash_val for e in entries}
    missing_in_hpp = json_hashes - hpp_hashes
    if missing_in_hpp:
        sample = [f"0x{h:016X}" for h in sorted(missing_in_hpp)[:5]]
        raise ValueError(f"{out_hpp}: missing {len(missing_in_hpp)} hashes from JSON (e.g. {sample})")
    extra_in_hpp = hpp_hashes - json_hashes
    if extra_in_hpp:
        sample = [f"0x{h:016X}" for h in sorted(extra_in_hpp)[:5]]
        raise ValueError(f"{out_hpp}: contains {len(extra_in_hpp)} hashes absent from JSON (e.g. {sample})")

    for compat_hash, (c_ns, c_name) in COMPAT_JSON_NAME_OVERRIDES.items():
        if compat_hash in json_hashes:
            key = (sanitize_cpp_identifier(c_ns), sanitize_cpp_identifier(c_name))
            if hpp_by_ns_name.get(key) != compat_hash:
                raise ValueError(f"{out_hpp}: missing compat alias {key[0]}::{key[1]} -> 0x{compat_hash:016X}")

    for bin_hash, (b_ns, b_name) in BINARY_VERIFIED_NAME_OVERRIDES.items():
        if bin_hash in json_hashes:
            key = (sanitize_cpp_identifier(b_ns), sanitize_cpp_identifier(b_name))
            if hpp_by_ns_name.get(key) != bin_hash:
                raise ValueError(f"{out_hpp}: mismatched binary-verified name {key[0]}::{key[1]} -> 0x{bin_hash:016X}")

    # Verify sdk/luau/vise.d.luau declarations and full-catalog native autocomplete names.
    luau_text = out_luau.read_text(encoding="utf-8")
    for marker in (
        "declare vise: ViseApi",
        "declare function WAIT(ms: number): ()",
        "declare function require(module_name: string): any",
        "type ViseVersionInfo =",
        "type ViseRuntimeStats =",
        "type ViseTimerApi =",
        "type ViseNativeSignature =",
        "type ViseBuiltinNativeName =",
        "type ViseGameUiApi =",
        "type ViseNative_PLAYER =",
    ):
        if marker not in luau_text:
            raise ValueError(f"{out_luau}: missing required declaration marker {marker!r}")

    luau_names = set(LUAU_NATIVE_NAME_RE.findall(luau_text))
    if not luau_names:
        raise ValueError(f"{out_luau}: no native names found in autocomplete union")
    unknown_luau_names = luau_names - json_names - set(VISE_BUILTIN_NATIVE_NAMES)
    if unknown_luau_names:
        sample = sorted(unknown_luau_names)[:5]
        raise ValueError(
            f"{out_luau}: contains {len(unknown_luau_names)} names absent from {out_json.name} (e.g. {sample})"
        )
    missing_luau_names = json_names - luau_names
    if missing_luau_names:
        sample = sorted(missing_luau_names)[:5]
        raise ValueError(
            f"{out_luau}: missing {len(missing_luau_names)} natives from {out_json.name} (e.g. {sample})"
        )

    return len(entries), const_count, len(luau_names)


def load_entries_from_native_map_json(out_json: Path) -> list[SyncedNative]:
    """Reconstruct SyncedNative records from the committed profiles/natives.1.0.2.1.json."""
    doc = json.loads(out_json.read_text(encoding="utf-8"))
    entries: list[SyncedNative] = []
    for item in doc.get("natives", []):
        full_name = item["name"]
        ns, short_name = full_name.split("::", 1)
        h_val = int(item["hash"], 16)
        rva_val = int(item["rva"], 16)
        entries.append(
            SyncedNative(
                hash_val=h_val,
                rva_val=rva_val,
                upstream_ns=ns,
                upstream_name=short_name,
                json_ns=ns,
                json_name=short_name,
                confidence="verified-high",
            )
        )
    return entries


def main(argv: list[str]) -> int:
    repo_root = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(
        description="Sync VISE GTA VI 1.0.2.1 natives with ragetools/vi-natives."
    )
    parser.add_argument(
        "--vi-natives",
        type=Path,
        default=DEFAULT_VI_NATIVES_PATH,
        help="Path to ragetools/vi-natives vi-natives.json",
    )
    parser.add_argument(
        "--handlers",
        type=Path,
        default=DEFAULT_HANDLERS_PATH,
        help="Path to 1.0.2.1 handlers.tsv with verified handler RVAs",
    )
    parser.add_argument(
        "--patches-json",
        type=Path,
        default=repo_root / "docs" / "ragetools-pr-patches.json",
        help="Path to binary-verified ABI audit patches JSON for Luau annotations",
    )
    parser.add_argument(
        "--out-json",
        type=Path,
        default=repo_root / "profiles" / "natives.1.0.2.1.json",
        help="Output path for vise.native_map.v1 JSON catalog",
    )
    parser.add_argument(
        "--out-hpp",
        type=Path,
        default=repo_root / "sdk" / "include" / "vise_natives.hpp",
        help="Output path for C++20 native hash header",
    )
    parser.add_argument(
        "--out-luau",
        type=Path,
        default=repo_root / "sdk" / "luau" / "vise.d.luau",
        help="Output path for Luau LSP declaration file",
    )
    parser.add_argument(
        "--luau-only",
        action="store_true",
        help="Regenerate only sdk/luau/vise.d.luau from committed profiles/natives.1.0.2.1.json and patches JSON.",
    )
    parser.add_argument(
        "--check",
        action="store_true",
        help="Verify existing output files match generated output without writing.",
    )
    parser.add_argument(
        "--standalone",
        action="store_true",
        help="Verify committed repo outputs against each other without external RE inputs (requires --check).",
    )
    args = parser.parse_args(argv)

    patches_by_hash = load_abi_patches(args.patches_json)

    if args.luau_only:
        entries = load_entries_from_native_map_json(args.out_json)
        luau_text, luau_autocomplete_count = build_luau_definitions(entries, patches_by_hash)
        if args.check:
            if not args.out_luau.exists() or args.out_luau.read_text(encoding="utf-8") != luau_text:
                print(f"ERROR: Out-of-date generated file: {args.out_luau}", file=sys.stderr)
                return 1
            print(f"OK: {args.out_luau} is up to date ({luau_autocomplete_count} natives).")
            return 0
        write_text_lf(args.out_luau, luau_text)
        print(
            f"Generated {args.out_luau} ({luau_autocomplete_count} verified natives, "
            f"{len(luau_text.encode('utf-8')):,} bytes)."
        )
        return 0

    using_default_inputs = (
        args.vi_natives == DEFAULT_VI_NATIVES_PATH and args.handlers == DEFAULT_HANDLERS_PATH
    )
    inputs_present = args.vi_natives.is_file() and args.handlers.is_file()

    if args.check and (args.standalone or (using_default_inputs and not inputs_present)):
        n_natives, n_consts, n_luau = verify_committed_outputs(
            args.out_json, args.out_hpp, args.out_luau
        )
        print(
            f"OK: All 3 committed native artifacts verified (standalone CI check; "
            f"{n_natives} natives, {n_consts} C++ constants, {n_luau} Luau names)."
        )
        return 0

    handlers = load_handlers_tsv(args.handlers)
    entries, stats = load_and_crossref(args.vi_natives, handlers)
    validate_catalog(entries)

    json_text = build_native_map_json(entries)
    hpp_text, cpp_ns_count, compat_alias_count = build_cpp_header(entries)
    luau_text, luau_autocomplete_count = build_luau_definitions(entries, patches_by_hash)

    outputs = [
        (args.out_json, json_text),
        (args.out_hpp, hpp_text),
        (args.out_luau, luau_text),
    ]

    if args.check:
        mismatched = []
        for path, expected in outputs:
            if not path.exists() or path.read_text(encoding="utf-8") != expected:
                mismatched.append(str(path))
        if mismatched:
            print(f"ERROR: Out-of-date generated files: {mismatched}", file=sys.stderr)
            return 1
        print(f"OK: All {len(outputs)} generated files are up to date ({len(entries)} natives).")
        return 0

    for path, content in outputs:
        write_text_lf(path, content)

    print(
        f"Synced {len(entries)} verified 1.0.2.1 natives across {cpp_ns_count} namespaces "
        f"(upstream={stats['upstream_total']}, skipped_not_in_handlers={stats['skipped_not_in_handlers']}, "
        f"rva_mismatches={stats['rva_mismatches']}, disambiguated={stats['disambiguated_names']}, "
        f"compat_overrides={stats['compat_overrides']}, cpp_compat_aliases={compat_alias_count}, "
        f"luau_autocomplete={luau_autocomplete_count})."
    )
    print(f"  JSON : {args.out_json} ({len(json_text.encode('utf-8')):,} bytes)")
    print(f"  C++20: {args.out_hpp} ({len(hpp_text.encode('utf-8')):,} bytes)")
    print(f"  Luau : {args.out_luau} ({len(luau_text.encode('utf-8')):,} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
