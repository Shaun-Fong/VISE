#!/usr/bin/env python3
"""Generate plugins/vise-menu/src/localization.{hpp,cpp} from translated chunks.

Inputs (all next to this script):
  zh/chunk0.zh.json .. zh/chunk5.zh.json  -- {english: chinese} produced per chunk
  records.json                            -- extract.py inventory (optional validation)
  toasts.json                             -- extract.py toast inventory (optional validation)

Outputs:
  plugins/vise-menu/src/localization.cpp
  plugins/vise-menu/src/localization.hpp
  chars.txt  -- every code point the UI can show (for font subsetting)
"""
from __future__ import annotations

import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[4]
LOC = Path(__file__).resolve().parent
OUT_CPP = ROOT / "plugins" / "vise-menu" / "src" / "localization.cpp"
OUT_HPP = ROOT / "plugins" / "vise-menu" / "src" / "localization.hpp"

# ---------------------------------------------------------------------------
# Hand written chrome strings (menu_ui.cpp / draw chrome) -- manual wins.
# ---------------------------------------------------------------------------
CHROME = {
    "MAIN MENU": "主菜单",
    "VISE Menu": "VISE 菜单",
    "ENTER / ESC": "回车 / ESC",
    "ESC: CLEAR": "ESC: 清除",
    "/ or Ctrl+F": "/ 或 Ctrl+F",
    "INPUT": "输入",
    "FILTER: ": "筛选: ",
    "Search catalog...": "搜索目录...",
    "No items available": "暂无内容",
    "No matching items": "无匹配项",
    "TYPE...": "输入...",
    "BACK (B)": "返回 (B)",
    "BACK": "返回",
    "ON": "开",
    "OFF": "关",
    "MAIN": "主菜单",
    "FPS": "帧率",
    "XYZ": "坐标",
    "HDG": "朝向",
    "TIME": "时间",
    "AREA": "区域",
    "SPEED": "速度",
    "MPH": "英里/时",
    "KM/H": "公里/时",
    "FREECAM": "自由视角",
    "NOCLIP": "穿墙",
    "Type name or 0xHash | Enter: Confirm | Backspace: Del | Esc: Cancel":
        "输入名称或 0xHash | 回车: 确认 | 退格: 删除 | Esc: 取消",
    "Type to filter | Up/Down | PgUp/PgDn: Fast | Enter: Select | Esc: Clear":
        "输入以筛选 | 上/下 | PgUp/PgDn: 快速 | 回车: 选择 | Esc: 清除",
    "Type to filter | Up/Down/PgUp/PgDn: Nav | Enter: Select | Esc: Clear":
        "输入以筛选 | 上/下/PgUp/PgDn: 导航 | 回车: 选择 | Esc: 清除",
    "Arrows/D-Pad: Nav | PgUp/PgDn: Fast | Enter/A | Back/B | F4/":
        "方向键/十字键: 导航 | PgUp/PgDn: 快速 | 回车/A | 返回/B | F4/",
    "Arrows/D-Pad: Nav | Enter/A: Select | Back/B | F4/":
        "方向键/十字键: 导航 | 回车/A: 选择 | 返回/B | F4/",
    "Arrows: Nav | PgUp/PgDn: Fast | Enter: Select | Back | F4: Hide":
        "方向键: 导航 | PgUp/PgDn: 快速 | 回车: 选择 | 返回 | F4: 隐藏",
    "Arrows/PgUp/PgDn: Nav | Enter: Select | Backspace: Back | F4: Hide":
        "方向键/PgUp/PgDn: 导航 | 回车: 选择 | 退格: 返回 | F4: 隐藏",
    # Section header bases: the runtime appends " (N)" -- rule R1 strips it.
    "FAVORITES": "收藏",
    "VEHICLE CLASSES": "载具类别",
    "STARRED VEHICLES": "星标载具",
    "MATCHES": "匹配结果",
    "CUSTOM PRESETS": "自定义预设",
    "SAVED SPOTS": "已保存地点",
    "BOOKMARKS": "书签",
    "LOADED WEATHER TYPES": "已加载天气类型",
    "SCRIPTS": "脚本",
    "LIVE OUTFIT PRESETS": "实时服装预设",
    "LIVE CATALOG ITEMS & KITS": "实时目录物品与套件",
    "BODYGUARDS": "保镖",
    "VEHICLE SPAWNER": "载具生成器",
    "RECENTLY SPAWNED": "最近生成",
    "LEONIDA LANDMARKS": "雷奥尼达地标",
    "WORLD POIS & SHOPS": "世界兴趣点与商店",
    "ALL WORLD POIS": "全部世界兴趣点",
    "SCENARIOS & EMOTES": "场景与表情动作",
    "ALL SCENARIOS": "全部场景",
    "SAVED LOCATIONS": "已保存位置",
    "SAVED BOOKMARKS": "已保存书签",
    "DELETE BOOKMARK": "删除书签",
    "LUAU SCRIPTS": "Luau 脚本",
    "EXAMPLE LUAU MODS": "示例 Luau 模组",
    "LOADOUT PRESETS": "配装预设",
    "LAST": "最近",
    "SEARCH": "搜索",
}

# Prefix rules for strings assembled at runtime ("Paint: " + name, ...).
PREFIXES = {
    "Recently Spawned Vehicles (": "最近生成的载具 (",
    "Morph into live CModelInfo ped ": "变形为实时 CModelInfo 人物 ",
    "Apply live COutfitManager preset ": "应用实时 COutfitManager 预设 ",
    "Safely warps you right behind ": "安全传送到其身后 ",
    "Auto-filtered to ": "已自动筛选至 ",
    "Type to filter ": "输入以筛选 ",
    "Expected folder: ": "期望目录: ",
    "Distance: ": "距离: ",
    "Spawn preset: ": "生成预设: ",
    "Set Plate: ": "设置车牌: ",
    "Verified model '": "已验证模型 '",
    "Paint: ": "涂装: ",
    "Spawn all ": "生成全部 ",
    "Search all ": "搜索全部 ",
    "Filter all ": "筛选全部 ",
    "Teleport to ": "传送到 ",
    "Browse ": "浏览 ",
    "Manage ": "管理 ",
    "Reload ": "重新加载 ",
    "Enter: ": "回车: ",
    "Install ": "安装 ",
    "Remove ": "移除 ",
    "Deletes ": "删除 ",
    "Delete ": "删除 ",
    "Restores ": "恢复 ",
    "Moves ": "移动 ",
    "Spawns a copy of ": "生成 ",
    "Morph into ": "变形为 ",
    "Spawn ": "生成 ",
}


def load_json(path: Path):
    with path.open(encoding="utf-8") as fh:
        return json.load(fh)


def cxx_escape(text: str) -> str:
    out = []
    for ch in text:
        if ch == "\\":
            out.append("\\\\")
        elif ch == '"':
            out.append('\\"')
        elif ch == "\n":
            out.append("\\n")
        elif ch == "\r":
            out.append("\\r")
        elif ch == "\t":
            out.append("\\t")
        elif ord(ch) < 0x20:
            out.append(f"\\x{ord(ch):02x}")
        else:
            out.append(ch)
    return '"' + "".join(out) + '"'


def main() -> int:
    translations: dict[str, str] = {}
    sources: dict[str, str] = {}
    conflicts = []
    for chunk in sorted((LOC / "zh").glob("chunk*.zh.json")):
        data = load_json(chunk)
        for en, zh in data.items():
            if en in translations and translations[en] != zh:
                conflicts.append((en, sources[en], chunk.name, translations[en], zh))
                continue
            if en in translations:
                continue
            translations[en] = zh
            sources[en] = chunk.name

    # Validate against the extracted inventory so a typo cannot silently drop a label.
    records_path = LOC / "records.json"
    toasts_path = LOC / "toasts.json"
    if records_path.exists() and toasts_path.exists():
        known = {r["en"] for r in load_json(records_path)}
        known |= {r["en"] for r in load_json(toasts_path)}
    else:
        print("records.json/toasts.json absent -- run extract.py first to validate coverage")
        known = set(translations)
    missing = [en for en in translations if en not in known]
    print(f"chunk entries: {len(translations)}  inventory: {len(known)}  unknown: {len(missing)}")
    for en in missing[:10]:
        print("  UNKNOWN KEY:", repr(en[:100]))

    for en, zh in CHROME.items():
        translations[en] = zh
    for en in PREFIXES:
        # Prefixes are matched before ": "-splitting, they never need a full entry.
        pass

    # Any source string that our manual table or chunks still miss stays English.
    untranslated = sorted(en for en in known if en not in translations)
    print(f"untranslated inventory entries: {len(untranslated)}")
    for en in untranslated[:5]:
        print("  MISS:", repr(en[:100]))

    entries = sorted(((en, zh) for en, zh in translations.items()), key=lambda kv: kv[0].encode("utf-8"))
    prefixes = sorted(PREFIXES.items(), key=lambda kv: (-len(kv[0]), kv[0]))

    codepoints = set()
    for _, zh in entries:
        for ch in zh:
            cp = ord(ch)
            if cp >= 0x80:
                codepoints.add(cp)
    for ch in "".join(translations.keys()):
        cp = ord(ch)
        if cp >= 0x80:
            codepoints.add(cp)
    codepoints = sorted(codepoints)

    body = []
    body.append('#include "localization.hpp"')
    body.append("")
    body.append("#include <algorithm>")
    body.append("#include <cstddef>")
    body.append("#include <iterator>")
    body.append("")
    body.append("namespace vise_menu::zh {")
    body.append("namespace {")
    body.append("")
    body.append("struct Entry {")
    body.append("    std::string_view en;")
    body.append("    std::string_view zh;")
    body.append("};")
    body.append("")
    body.append("// Sorted by the unsigned byte order of `en` so std::lower_bound can search it.")
    body.append(f"constexpr Entry kEntries[] = {{")
    for en, zh in entries:
        body.append(f"    {{{cxx_escape(en)}, {cxx_escape(zh)}}},")
    body.append("};")
    body.append("")
    body.append("// Longest first: the first matching prefix wins.")
    body.append("constexpr Entry kPrefixes[] = {")
    for en, zh in prefixes:
        body.append(f"    {{{cxx_escape(en)}, {cxx_escape(zh)}}},")
    body.append("};")
    body.append("")
    body.append("// Every code point the translated UI can emit (ASCII excluded).")
    body.append(f"constexpr unsigned int kCodepoints[] = {{")
    line = "    "
    for i, cp in enumerate(codepoints):
        piece = f"0x{cp:X},"
        if len(line) + len(piece) > 108:
            body.append(line)
            line = "    "
        line += piece
    if line.strip():
        body.append(line)
    body.append("};")
    body.append("")
    body.append(r"""
bool g_enabled = false;

const Entry* find_entry(std::string_view key) noexcept {
    const Entry* first = std::begin(kEntries);
    const Entry* last = std::end(kEntries);
    const Entry* it = std::lower_bound(
        first, last, key,
        [](const Entry& entry, std::string_view k) { return entry.en < k; });
    if (it != last && it->en == key) {
        return it;
    }
    return nullptr;
}

bool is_digits(std::string_view s) noexcept {
    if (s.empty()) {
        return false;
    }
    for (char c : s) {
        if (c < '0' || c > '9') {
            return false;
        }
    }
    return true;
}

// Matches a trailing " (12)" or " (12/40)" counter and reports where it starts.
bool split_counter(std::string_view text, std::string_view& base, std::string_view& tail) noexcept {
    if (text.size() < 4 || text.back() != ')') {
        return false;
    }
    const std::size_t open = text.rfind(" (");
    if (open == std::string_view::npos || open + 2 >= text.size()) {
        return false;
    }
    const std::string_view inner = text.substr(open + 2, text.size() - open - 3);
    const std::size_t slash = inner.find('/');
    const bool digits_ok = (slash == std::string_view::npos)
        ? is_digits(inner)
        : (is_digits(inner.substr(0, slash)) && is_digits(inner.substr(slash + 1)));
    if (!digits_ok) {
        return false;
    }
    base = text.substr(0, open);
    tail = text.substr(open);
    return !base.empty();
}

bool replace_all(std::string& text, std::string_view from, std::string_view to) {
    bool changed = false;
    std::size_t pos = 0;
    while ((pos = text.find(from, pos)) != std::string::npos) {
        text.replace(pos, from.size(), to);
        pos += to.size();
        changed = true;
    }
    return changed;
}

// Rules that need to build a new string. Returns false when nothing matched.
bool expand(std::string_view text, std::string& out) {
    // Rule 1: runtime counters such as "FAVORITES (12)" or "VEHICLE SPAWNER (3/9)".
    std::string_view base;
    std::string_view tail;
    if (split_counter(text, base, tail)) {
        if (const Entry* e = find_entry(base)) {
            out.assign(e->zh);
            out.append(tail);
            return true;
        }
    }

    // Rule 2: inline hint tokens assembled at call sites.
    std::string work(text);
    bool touched = false;
    touched |= replace_all(work, "[/ SEARCH]", "[/ 搜索]");
    touched |= replace_all(work, "[SEARCH]", "[搜索]");
    if (touched) {
        out = std::move(work);
        return true;
    }

    // Rule 3: leading verb ("Install X", "Paint: X", ...).
    for (const Entry& prefix : kPrefixes) {
        if (text.size() > prefix.en.size() && text.compare(0, prefix.en.size(), prefix.en) == 0) {
            out.assign(prefix.zh);
            out.append(text.substr(prefix.en.size()));
            return true;
        }
    }

    // Rule 4: "LABEL: value" where LABEL alone has a translation.
    const std::size_t colon = text.find(": ");
    if (colon != std::string_view::npos && colon > 0 && colon + 2 <= text.size()) {
        if (const Entry* e = find_entry(text.substr(0, colon))) {
            out.assign(e->zh);
            out.append("：");
            out.append(text.substr(colon + 2));
            return true;
        }
    }
    return false;
}

}  // namespace

bool enabled() noexcept {
    return g_enabled;
}

void set_enabled(bool on) noexcept {
    g_enabled = on;
}

const char* localize(std::string_view english, std::string& scratch) {
    if (!g_enabled || english.empty()) {
        return nullptr;
    }
    if (const Entry* e = find_entry(english)) {
        return e->zh.data();
    }
    scratch.clear();
    if (expand(english, scratch)) {
        return scratch.c_str();
    }
    scratch.clear();
    return nullptr;
}

std::string localize_copy(std::string_view english) {
    std::string scratch;
    if (const char* hit = localize(english, scratch)) {
        return std::string(hit);
    }
    return std::string(english);
}

void append_glyph_codepoints(std::vector<unsigned int>& out) {
    for (unsigned int cp : kCodepoints) {
        out.push_back(cp);
    }
}

void append_glyph_ranges(std::vector<unsigned short>& out) {
    // Latin-1 (printable ASCII plus accents) is always baked: the localized menu
    // mixes Chinese labels with English values, counts, key hints and hashes, and
    // those characters share the same atlas page. The dictionary table only lists
    // the code points that produced translations, so seed the base range here.
    constexpr unsigned int kLatinFirst = 0x0020;
    constexpr unsigned int kLatinLast = 0x00FF;
    out.push_back(static_cast<unsigned short>(kLatinFirst));
    out.push_back(static_cast<unsigned short>(kLatinLast));

    std::size_t i = 0;
    while (i < std::size(kCodepoints) && kCodepoints[i] <= kLatinLast) {
        ++i;
    }
    while (i < std::size(kCodepoints)) {
        unsigned int start = kCodepoints[i];
        unsigned int end = start;
        while (i + 1 < std::size(kCodepoints) && kCodepoints[i + 1] == end + 1) {
            ++i;
            end = kCodepoints[i];
        }
        out.push_back(static_cast<unsigned short>(start));
        out.push_back(static_cast<unsigned short>(end));
        ++i;
    }
    out.push_back(0);
}

std::size_t entry_count() noexcept {
    return std::size(kEntries);
}

}  // namespace vise_menu::zh
""")
    OUT_CPP.write_text("\n".join(body) + "\n", encoding="utf-8")

    hpp = '''#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

// Simplified Chinese overlay for the VISE menu.
//
// The menu model (MenuPage/MenuRow) always stays in English so tests, filters
// and saved data keep matching the upstream tree; translation happens at draw
// time only. Enable it once the renderer has a CJK capable font loaded.
namespace vise_menu::zh {

bool enabled() noexcept;
void set_enabled(bool on) noexcept;

// Returns a pointer to a NUL terminated translation, or nullptr when the text
// has no translation (the caller then keeps drawing the English original).
// `scratch` receives rule generated strings and must outlive the pointer use.
const char* localize(std::string_view english, std::string& scratch);

// Owning convenience wrapper: returns the English text unchanged when there is
// no translation.
std::string localize_copy(std::string_view english);

// Code points / compact ImGui style (start,end) ranges used by the table.
void append_glyph_codepoints(std::vector<unsigned int>& out);
void append_glyph_ranges(std::vector<unsigned short>& out);

std::size_t entry_count() noexcept;

}  // namespace vise_menu::zh
'''
    OUT_HPP.write_text(hpp, encoding="utf-8")

    chars = set()
    for _, zh in entries:
        chars.update(zh)
    for en in translations:
        chars.update(en)
    chars.update(chr(cp) for cp in range(0x20, 0x7F))
    chars.update("\u00b7\u2014\u2018\u2019\u201c\u201d\u2026\u3000")
    (LOC / "chars.txt").write_text("".join(sorted(chars)), encoding="utf-8")

    print(f"WROTE {OUT_CPP} entries={len(entries)} prefixes={len(prefixes)} codepoints={len(codepoints)}")
    print(f"WROTE {OUT_HPP}")
    print(f"WROTE {LOC / 'chars.txt'} chars={len(chars)}")
    if conflicts:
        print(f"CONFLICTS: {len(conflicts)}")
        for c in conflicts[:5]:
            print("  ", c)
    return 0


if __name__ == "__main__":
    sys.exit(main())
