"""Extract user-facing English strings from the VISE menu sources.

The menu model keeps its English labels (the ctest suite asserts them), so the
Chinese UI is produced by a display-time dictionary.  This script inventories
every string literal that reaches a MenuRow / MenuPage field, so the dictionary
can be generated from data instead of by hand.
"""
from __future__ import annotations

import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[4]
SRC = ROOT / "plugins" / "vise-menu" / "src"

SOURCES = [
    "trainer.cpp",
    "menu_settings.hpp",
    "plugin_menu_registry.hpp",
    "luau_script_manager.hpp",
]

# helper -> roles for the first three positional arguments
HELPERS = {
    "make_action": ["label", "desc", None],
    "make_submenu": ["label", "desc", None],
    "make_toggle": ["label", "desc", None],
    "make_int_slider": ["label", "desc", None],
    "make_float_slider": ["label", "desc", None],
    "make_choice": ["label", "desc", None],
    "make_section": ["label"],
    "make_search_trigger": ["label", "desc"],
    "make_text_input": ["label", "desc", "prompt"],
}

ESCAPES = {"n": "\n", "t": "\t", "r": "\r", "0": "\0", "\\": "\\", '"': '"', "'": "'"}


def decode_cxx_string(body: str) -> str:
    out = []
    i = 0
    while i < len(body):
        ch = body[i]
        if ch != "\\":
            out.append(ch)
            i += 1
            continue
        i += 1
        if i >= len(body):
            break
        esc = body[i]
        if esc == "x":
            i += 1
            hexs = ""
            while i < len(body) and len(hexs) < 2 and body[i] in "0123456789abcdefABCDEF":
                hexs += body[i]
                i += 1
            out.append(chr(int(hexs, 16)) if hexs else "")
            continue
        if esc == "u":
            out.append("".join(body[i + 1:i + 5]))
            i += 5
            continue
        out.append(ESCAPES.get(esc, esc))
        i += 1
    return "".join(out)


STRING_RE = re.compile(r'(u8|u|U|L)?"((?:[^"\\]|\\.)*)"', re.S)


def parse_args(text: str, start: int):
    """Return (args, end_index) for the call whose '(' precedes text[start]."""
    depth = 0
    i = start
    args: list[str] = []
    cur = []
    in_str = False
    while i < len(text):
        ch = text[i]
        if in_str:
            if ch == "\\":
                cur.append(text[i:i + 2])
                i += 2
                continue
            cur.append(ch)
            if ch == '"':
                in_str = False
            i += 1
            continue
        if ch == '"':
            in_str = True
            cur.append(ch)
            i += 1
            continue
        if ch in "([{":
            depth += 1
            cur.append(ch)
        elif ch in ")]}":
            if depth == 0:
                args.append("".join(cur))
                return args, i + 1
            depth -= 1
            cur.append(ch)
        elif ch == "," and depth == 0:
            args.append("".join(cur))
            cur = []
        else:
            cur.append(ch)
        i += 1
    args.append("".join(cur))
    return args, len(text)


def literal_value(expr: str):
    """If expr is only adjacent C++ string literals, return the merged value."""
    expr = expr.strip()
    pos = 0
    parts = []
    while pos < len(expr):
        m = STRING_RE.match(expr, pos)
        if not m:
            return None
        parts.append(decode_cxx_string(m.group(2)))
        pos = m.end()
        while pos < len(expr) and expr[pos] in " \t\r\n":
            pos += 1
    if not parts:
        return None
    return "".join(parts)


def main() -> int:
    records = []
    dynamic = []
    for name in SOURCES:
        path = SRC / name
        if not path.exists():
            continue
        text = path.read_text(encoding="utf-8")
        # helper calls
        for helper, roles in HELPERS.items():
            for m in re.finditer(r"\b" + helper + r"\s*\(", text):
                args, _ = parse_args(text, m.end())
                line = text.count("\n", 0, m.start()) + 1
                for idx, role in enumerate(roles):
                    if role is None or idx >= len(args):
                        continue
                    val = literal_value(args[idx])
                    if val is None or not val.strip():
                        dynamic.append({
                            "file": name, "line": line, "helper": helper,
                            "role": role, "expr": args[idx].strip()[:200],
                        })
                    else:
                        records.append({"file": name, "line": line, "helper": helper,
                                        "role": role, "en": val})
        # page metadata
        for m in re.finditer(r"\.(subtitle|title|label|input_prompt|right_text)\s*=\s*([^;]+);", text):
            field = m.group(1)
            expr = m.group(2)
            val = literal_value(expr)
            line = text.count("\n", 0, m.start()) + 1
            if val is None:
                if field in ("subtitle", "title", "input_prompt"):
                    dynamic.append({"file": name, "line": line, "helper": "." + field,
                                    "role": field, "expr": expr.strip()[:200]})
                continue
            records.append({"file": name, "line": line, "helper": "." + field,
                            "role": field, "en": val})
    # Toast notifications are runtime UI text too, and they are pushed from
    # call sites rather than stored in rows, so inventory them separately.
    toasts = []
    trainer = SRC / "trainer.cpp"
    if trainer.exists():
        text = trainer.read_text(encoding="utf-8")
        for m in re.finditer(r"\b(?:push_toast|notify)\s*\(", text):
            args, _ = parse_args(text, m.end())
            val = literal_value(args[0]) if args else None
            if val is not None and val.strip():
                toasts.append({"file": "trainer.cpp",
                               "line": text.count("\n", 0, m.start()) + 1, "en": val})
    seen_toasts = {}
    for rec in toasts:
        seen_toasts.setdefault(rec["en"], rec)
    toast_unique = list(seen_toasts.values())

    # de-duplicate, keep first occurrence order
    seen = {}
    for rec in records:
        key = (rec["role"], rec["en"])
        if key in seen:
            seen[key]["count"] += 1
            continue
        rec["count"] = 1
        seen[key] = rec
    unique = list(seen.values())

    out_dir = Path(__file__).resolve().parent
    (out_dir / "records.json").write_text(json.dumps(unique, ensure_ascii=False, indent=1), encoding="utf-8")
    (out_dir / "dynamic.json").write_text(json.dumps(dynamic, ensure_ascii=False, indent=1), encoding="utf-8")
    (out_dir / "toasts.json").write_text(json.dumps(toast_unique, ensure_ascii=False, indent=1), encoding="utf-8")

    roles = {}
    for rec in unique:
        roles[rec["role"]] = roles.get(rec["role"], 0) + 1
    print("unique:", len(unique), "dynamic:", len(dynamic), "toasts:", len(toast_unique), "roles:", roles)
    chars = sorted({ch for rec in unique for ch in rec["en"] if ord(ch) > 0x7F})
    print("non-ascii chars:", "".join(chars)[:200])
    return 0


if __name__ == "__main__":
    sys.exit(main())
