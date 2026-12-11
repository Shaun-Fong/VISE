#!/usr/bin/env python3
"""Compare VISE's C++ GFX reader (vise_swf_dump) with the Python tools.

Runs on files from the player's own game; nothing from them is stored.

    py -I scripts/test-swf-raster.py [--fonts <gfxfontlib_efigs.gfx>]
                                     [--icons <input_icons.gfx>]
                                     [--atlas <gfxfontlib_efigs.gfx> <input_icons.gfx>]
                                     [--dump <vise_swf_dump.exe>]

--fonts prints "fonts: 8 rasters, all glyphs match" when every glyph of the
kit's four faces at 30 and 60 px is the same as ui_kit_swf_font.py gives.
--icons prints "icons: 35 match" when the kit's 35 button icons
(make-ui-kit-atlas.py BUTTONS, 40/1280 px a twip, pad 1) are the same as
ui_kit_swf_icons.py gives.
--atlas prints "atlas: WxH, every pixel and rectangle matches" when VISE's
kit atlas (kit_atlas.cpp) is the one make-ui-kit-atlas.py --swf --icons packs
from the same files. Each skips with a note when its file is absent.
"""
import ast
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import ui_kit_swf_font as swf  # noqa: E402
import ui_kit_swf_icons as icons_swf  # noqa: E402

FACES = ("gta_art_deco_regular", "gta_art_deco_bold",
         "gta_art_deco_condensed_bold", "gta_art_deco_condensed_heavy")
SIZES = (30, 60)
EXTRA = "\u00a0£©°·éèàçöüäñ–—‘’“”•…€×←↑→↓"
CHARS = list(range(32, 127)) + [ord(c) for c in EXTRA]


def opt(args, name, default=None):
    if name in args:
        i = args.index(name)
        if i + 1 < len(args):
            return args[i + 1]
    return default


def dump_font(exe, path, face, size):
    out = subprocess.run([exe, "font", path, face, str(size), ",".join(map(str, CHARS))],
                         capture_output=True, text=True, check=False)
    if out.returncode != 0:
        raise RuntimeError("vise_swf_dump failed: " + out.stderr.strip())
    lines = out.stdout.splitlines()
    ascent, descent, line = map(int, lines[0].split())
    glyphs = []
    for row in lines[1:]:
        code, w, h, xoff, adv, alpha = row.split()
        glyphs.append((int(code), int(w), int(h), int(xoff), int(adv), bytes.fromhex(alpha)))
    return {"ascent": ascent, "descent": descent, "line": line, "glyphs": glyphs}


def compare_fonts(exe, path):
    rasters = 0
    worst = 0
    problems = []
    for face in FACES:
        for size in SIZES:
            want = swf.rasterize(path, face, size, CHARS)
            got = dump_font(exe, path, face, size)
            rasters += 1
            tag = "%s %d" % (face, size)
            for key in ("ascent", "descent", "line"):
                if want[key] != got[key]:
                    problems.append("%s: %s %d != %d" % (tag, key, got[key], want[key]))
            if len(want["glyphs"]) != len(got["glyphs"]):
                problems.append("%s: %d glyphs != %d" % (tag, len(got["glyphs"]), len(want["glyphs"])))
                continue
            for wg, gg in zip(want["glyphs"], got["glyphs"]):
                if wg[:5] != gg[:5]:
                    problems.append("%s: glyph %r != %r" % (tag, gg[:5], wg[:5]))
                    continue
                if len(gg[5]) != gg[1] * gg[2] or len(wg[5]) != wg[1] * wg[2]:
                    problems.append("%s: glyph %d has %d alpha bytes, not %d"
                                    % (tag, wg[0], len(gg[5]), gg[1] * gg[2]))
                    continue
                diff = max((abs(a - b) for a, b in zip(wg[5], gg[5])), default=0)
                worst = max(worst, diff)
                if diff > 0:
                    problems.append("%s: glyph %d alpha differs by up to %d" % (tag, wg[0], diff))
    return rasters, worst, problems


def kit_buttons():
    """BUTTONS from make-ui-kit-atlas.py, read as text (not imported)."""
    with open(os.path.join(HERE, "make-ui-kit-atlas.py"), encoding="utf-8") as fh:
        text = fh.read()
    found = re.search(r"^BUTTONS = (\{.*?\n\})", text, re.S | re.M)
    return ast.literal_eval(found.group(1))


def dump_icon(exe, path, export, scale, pad):
    out = subprocess.run([exe, "icon", path, export, repr(scale), str(pad)],
                         capture_output=True, text=True, check=False)
    if out.returncode != 0:
        raise RuntimeError("vise_swf_dump failed: " + out.stderr.strip())
    w, h, rgba = out.stdout.split()
    return int(w), int(h), bytes.fromhex(rgba)


def compare_icons(exe, path):
    scale = 40 / 1280.0
    problems = []
    worst = 0
    buttons = kit_buttons()
    for name, number in buttons.items():
        export = "platform_xbsx.input_icons.Main_Button_%d" % number
        w, h, want = icons_swf.render(path, export, scale, pad=1)
        gw, gh, got = dump_icon(exe, path, export, scale, 1)
        if (w, h) != (gw, gh):
            problems.append("%s: %dx%d != %dx%d" % (name, gw, gh, w, h))
            continue
        if len(got) != gw * gh * 4 or len(want) != w * h * 4:
            problems.append("%s: %d RGBA bytes, not %d" % (name, len(got), gw * gh * 4))
            continue
        diff = max((abs(a - b) for a, b in zip(want, got)), default=0)
        worst = max(worst, diff)
        if diff:
            problems.append("%s: pixels differ by up to %d" % (name, diff))
    return len(buttons), worst, problems


def png_pixels(path):
    """RGBA rows of an 8-bit RGBA PNG, unfiltered."""
    with open(path, "rb") as fh:
        data = fh.read()
    pos, idat, w, h = 8, b"", 0, 0
    while pos < len(data):
        length, kind = struct.unpack_from(">I4s", data, pos)
        body = data[pos + 8:pos + 8 + length]
        if kind == b"IHDR":
            w, h = struct.unpack(">II", body[:8])
        elif kind == b"IDAT":
            idat += body
        pos += 12 + length
    raw = zlib.decompress(idat)
    stride = w * 4
    out = bytearray()
    prev = bytearray(stride)
    for y in range(h):
        kind = raw[y * (stride + 1)]
        line = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for i in range(stride if kind else 0):
            a = line[i - 4] if i >= 4 else 0
            b = prev[i]
            c = prev[i - 4] if i >= 4 else 0
            if kind == 1:
                line[i] = (line[i] + a) & 255
            elif kind == 2:
                line[i] = (line[i] + b) & 255
            elif kind == 3:
                line[i] = (line[i] + (a + b) // 2) & 255
            elif kind == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[i] = (line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        out += line
        prev = line
    return w, h, bytes(out)


def lua_tables(path):
    with open(path, encoding="utf-8") as fh:
        text = fh.read()

    def section(name):
        found = re.search(r"\n    " + name + r" = \{\n(.*?)\n    \},", text, re.S)
        return {k: tuple(map(int, v.split(","))) for k, v in
                re.findall(r"(\w+) = \{ ([-\d, ]+) \}", found.group(1))}
    fonts = []
    for m in re.finditer(r'\{ face = "(\w+)", size = (\d+), line = (-?\d+), ascent = (-?\d+), '
                         r'descent = (-?\d+), pad = (\d+), cap_top = (-?\d+), cap = (\d+), '
                         r'glyphs = \{(.*?)\}', text, re.S):
        fonts.append((m.group(1),) + tuple(map(int, m.groups()[1:8])) +
                     (tuple(map(int, re.findall(r"-?\d+", m.group(9)))),))
    return section("shapes"), section("icons"), fonts


def compare_atlas(exe, fontlib, icons):
    work = tempfile.mkdtemp(prefix="vise-atlas-")
    try:
        made = subprocess.run([sys.executable, "-I", os.path.join(HERE, "make-ui-kit-atlas.py"),
                               "--swf", fontlib, "--icons", icons, "--out", work],
                              capture_output=True, text=True, check=False)
        if made.returncode != 0:
            raise RuntimeError("make-ui-kit-atlas.py failed: " + made.stderr.strip())
        mine = os.path.join(work, "vise.png")
        out = subprocess.run([exe, "atlas", fontlib, icons, mine],
                             capture_output=True, text=True, check=False)
        if out.returncode != 0:
            raise RuntimeError("vise_swf_dump failed: " + out.stderr.strip())
        problems = []
        want = png_pixels(os.path.join(work, "ui_kit_atlas_game.png"))
        got = png_pixels(mine)
        if want[:2] != got[:2]:
            problems.append("size %dx%d != %dx%d" % (got[0], got[1], want[0], want[1]))
        elif want[2] != got[2]:
            differ = sum(1 for i in range(0, len(want[2]), 4) if want[2][i:i + 4] != got[2][i:i + 4])
            problems.append("%d pixels differ" % differ)
        shapes, icons_want, fonts = lua_tables(os.path.join(work, "ui_kit_font_game.luau"))
        got_shapes, got_icons, got_fonts = {}, {}, []
        for line in out.stdout.splitlines():
            if line.startswith("shape "):
                _, name, *v = line.split()
                got_shapes[name] = tuple(map(int, v))
            elif line.startswith("icon "):
                _, name, *v = line.split()
                got_icons[name] = tuple(map(int, v))
            elif line.startswith("font "):
                head, glyphs = line.split(":", 1)
                _, face, *v = head.split()
                got_fonts.append((face,) + tuple(map(int, v)) +
                                 (tuple(int(x) for g in glyphs.split() for x in g.split(",")),))
        for what, a, b in (("shapes", shapes, got_shapes), ("icons", icons_want, got_icons),
                           ("fonts", fonts, got_fonts)):
            if a != b:
                problems.append(what + " differ")
        return want[0], want[1], problems
    finally:
        shutil.rmtree(work, ignore_errors=True)


def main(args):
    exe = opt(args, "--dump", os.path.join(HERE, "..", "build", "hosts", "test-host",
                                            "vise_swf_dump.exe"))
    status = 0
    if "--fonts" in args:
        path = opt(args, "--fonts", "")
        if not os.path.isfile(path):
            print("fonts: skipped (no file at %s)" % path)
        else:
            rasters, worst, problems = compare_fonts(exe, path)
            if not problems:
                print("fonts: %d rasters, all glyphs match" % rasters)
            else:
                for p in problems[:20]:
                    print("  " + p)
                print("fonts: %d rasters, %d differences (largest alpha difference %d)"
                      % (rasters, len(problems), worst))
                status = 1
    if "--icons" in args:
        path = opt(args, "--icons", "")
        if not os.path.isfile(path):
            print("icons: skipped (no file at %s)" % path)
        else:
            count, worst, problems = compare_icons(exe, path)
            if not problems:
                print("icons: %d match" % count)
            else:
                for p in problems[:20]:
                    print("  " + p)
                print("icons: %d of %d differ (largest difference %d)"
                      % (len(problems), count, worst))
                status = 1
    if "--atlas" in args:
        i = args.index("--atlas")
        files = args[i + 1:i + 3]
        if len(files) < 2 or not all(os.path.isfile(f) for f in files):
            print("atlas: skipped (needs the font and icon files)")
        else:
            w, h, problems = compare_atlas(exe, files[0], files[1])
            if not problems:
                print("atlas: %dx%d, every pixel and rectangle matches" % (w, h))
            else:
                for p in problems:
                    print("  " + p)
                print("atlas: %d differences" % len(problems))
                status = 1
    return status


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
