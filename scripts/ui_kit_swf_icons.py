#!/usr/bin/env python3
"""Rasterize the game's controller button icons from its input_icons.gfx.

The icons are vector art: each export is a sprite that places a few shapes
(solid fills and strokes) on one frame. Standard library only. The file comes
from the player's own game install; nothing from it is stored here.

    list_icons(path) -> {export name: character id}
    bounds(path, name, scale=None) -> (x0, y0, x1, y1) in twips (lines at
        least a pixel wide when `scale` is given, as render draws them)
    render(path, name, scale, pad=2) -> (w, h, rgba bytearray)   scale = px per twip

CLI:
    py -I ui_kit_swf_icons.py <gfx> --list
    py -I ui_kit_swf_icons.py <gfx> --sheet out.png
"""
import math
import os
import struct
import sys
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ui_kit_swf_font import _Bits, _cache_key, _coverage  # noqa: E402

_cache = {}


def _tags(d, p, end):
    while p + 2 <= end:
        h = struct.unpack_from("<H", d, p)[0]
        p += 2
        code, ln = h >> 6, h & 63
        if ln == 63:
            ln = struct.unpack_from("<I", d, p)[0]
            p += 4
        if p + ln > end:
            raise ValueError("a tag runs past its file or sprite")
        yield code, p, ln
        p += ln
        if code == 0:
            return


def _matrix(br):
    sx = sy = 1.0
    r0 = r1 = 0.0
    if br.ub(1):
        n = br.ub(5)
        sx = br.sb(n) / 65536.0
        sy = br.sb(n) / 65536.0
    if br.ub(1):
        n = br.ub(5)
        r0 = br.sb(n) / 65536.0
        r1 = br.sb(n) / 65536.0
    n = br.ub(5)
    tx = br.sb(n)
    ty = br.sb(n)
    br.align()
    return (sx, r0, r1, sy, tx, ty)  # x' = x*sx + y*r1 + tx ; y' = x*r0 + y*sy + ty


def _cxform(br):
    add = br.ub(1)
    mult = br.ub(1)
    n = br.ub(4)
    m = [256, 256, 256, 256]
    a = [0, 0, 0, 0]
    if mult:
        m = [br.sb(n) for _ in range(4)]
    if add:
        a = [br.sb(n) for _ in range(4)]
    br.align()
    return (m, a)


def _mul(a, b):
    """a after b: apply b first, then a."""
    sx, r0, r1, sy, tx, ty = a
    bsx, br0, br1, bsy, btx, bty = b
    return (bsx * sx + br0 * r1, bsx * r0 + br0 * sy,
            br1 * sx + bsy * r1, br1 * r0 + bsy * sy,
            btx * sx + bty * r1 + tx, btx * r0 + bty * sy + ty)


def _styles(d, p):
    fills = []
    cnt = d[p]
    p += 1
    if cnt == 0xFF:
        cnt = struct.unpack_from("<H", d, p)[0]
        p += 2
    for _ in range(cnt):
        kind = d[p]
        p += 1
        if kind != 0:
            raise ValueError("fill kind %d not supported" % kind)
        fills.append(tuple(d[p:p + 4]))
        p += 4
    lines = []
    cnt = d[p]
    p += 1
    if cnt == 0xFF:
        cnt = struct.unpack_from("<H", d, p)[0]
        p += 2
    for _ in range(cnt):
        lines.append((struct.unpack_from("<H", d, p)[0], tuple(d[p + 2:p + 6])))
        p += 6
    return fills, lines, p


def _shape3(d, p, end):
    """DefineShape3 -> list of runs {fills, lines, f0, f1, ln, pts} in twips."""
    p += 2  # id
    br = _Bits(d, p)
    n = br.ub(5)
    for _ in range(4):
        br.ub(n)
    br.align()
    fills, lines, p = _styles(d, br.p)
    br = _Bits(d, p)
    nfill = br.ub(4)
    nline = br.ub(4)
    x = y = 0
    f0 = f1 = ln = 0
    runs = []
    cur = None
    while br.p < end:
        if not br.ub(1):
            fl = br.ub(5)
            if fl == 0:
                break
            if fl & 1:
                nb = br.ub(5)
                x = br.sb(nb)
                y = br.sb(nb)
            if fl & 2:
                f0 = br.ub(nfill)
            if fl & 4:
                f1 = br.ub(nfill)
            if fl & 8:
                ln = br.ub(nline)
            if fl & 16:
                br.align()
                fills, lines, q = _styles(d, br.p)
                br = _Bits(d, q)
                nfill = br.ub(4)
                nline = br.ub(4)
            cur = {"fills": fills, "lines": lines, "f0": f0, "f1": f1, "ln": ln, "pts": [(x, y)]}
            runs.append(cur)
            continue
        if cur is None:
            cur = {"fills": fills, "lines": lines, "f0": f0, "f1": f1, "ln": ln, "pts": [(x, y)]}
            runs.append(cur)
        straight = br.ub(1)
        nb = br.ub(4) + 2
        if straight:
            if br.ub(1):
                x += br.sb(nb)
                y += br.sb(nb)
            elif br.ub(1):
                y += br.sb(nb)
            else:
                x += br.sb(nb)
            cur["pts"].append((x, y))
        else:  # quadratic curve
            cx = x + br.sb(nb)
            cy = y + br.sb(nb)
            ax = cx + br.sb(nb)
            ay = cy + br.sb(nb)
            x0, y0 = x, y
            steps = 12
            for k in range(1, steps + 1):
                t = k / steps
                u = 1 - t
                cur["pts"].append((u * u * x0 + 2 * u * t * cx + t * t * ax,
                                   u * u * y0 + 2 * u * t * cy + t * t * ay))
            x, y = ax, ay
    return [r for r in runs if len(r["pts"]) > 1]


def _load(path):
    key = _cache_key(path)
    if key in _cache:
        return _cache[key]
    with open(path, "rb") as f:
        raw = f.read()
    sig = raw[:3]
    if sig in (b"CWS", b"CFX"):
        d = zlib.decompress(raw[8:])
    elif sig in (b"FWS", b"GFX"):
        d = raw[8:]
    else:
        raise ValueError("not a SWF/GFx file")
    n = d[0] >> 3
    p = (5 + n * 4 + 7) // 8 + 4
    shapes, sprites, exports = {}, {}, {}
    for code, q, ln in _tags(d, p, len(d)):
        if code == 32:
            shapes[struct.unpack_from("<H", d, q)[0]] = _shape3(d, q, q + ln)
        elif code == 39:
            sid = struct.unpack_from("<H", d, q)[0]
            places = {}
            for c2, q2, l2 in _tags(d, q + 4, q + ln):
                if c2 == 1:
                    break
                if c2 in (5, 28):  # RemoveObject (character, depth) / RemoveObject2 (depth)
                    places.pop(struct.unpack_from("<H", d, q2 + (2 if c2 == 5 else 0))[0], None)
                    continue
                if c2 not in (26, 70):
                    continue
                f = d[q2]
                r = q2 + (2 if c2 == 70 else 1)
                if c2 == 70 and d[q2 + 1] & 0x08:
                    raise ValueError("PlaceObject3 class names not supported")
                depth = struct.unpack_from("<H", d, r)[0]
                r += 2
                item = dict(places.get(depth, {}))
                if f & 0x02:
                    item["char"] = struct.unpack_from("<H", d, r)[0]
                    r += 2
                br = _Bits(d, r)
                if f & 0x04:
                    item["m"] = _matrix(br)
                if f & 0x08:
                    item["cx"] = _cxform(br)
                if f & 0x40:
                    raise ValueError("clip layers not supported")
                places[depth] = item
            sprites[sid] = [places[k] for k in sorted(places)]
        elif code == 56:
            cnt = struct.unpack_from("<H", d, q)[0]
            r = q + 2
            for _ in range(cnt):
                cid = struct.unpack_from("<H", d, r)[0]
                e = d.index(b"\0", r + 2, q + ln)  # the name ends inside the tag
                exports[d[r + 2:e].decode("latin1")] = cid
                r = e + 1
    _cache[key] = (shapes, sprites, exports)
    return _cache[key]


def list_icons(path):
    return dict(_load(path)[2])


def _items(path, cid, m, cx, out):
    """Flatten a character into (runs, matrix, cxform) in draw order."""
    shapes, sprites, _ = _load(path)
    if cid in shapes:
        out.append((shapes[cid], m, cx))
    elif cid in sprites:
        for it in sprites[cid]:
            if "char" not in it:
                continue
            m2 = _mul(m, it.get("m", (1, 0, 0, 1, 0, 0)))
            c2 = it.get("cx")
            if c2 is not None and cx is not None:
                c2 = ([a * b // 256 for a, b in zip(cx[0], c2[0])],
                      [a * b // 256 + c for a, b, c in zip(cx[0], c2[1], cx[1])])
                if any(abs(v) > 1 << 40 for v in c2[0] + c2[1]):
                    raise ValueError("the icon's colour transforms grow too large")
            _items(path, it["char"], m2, c2 if c2 is not None else cx, out)
    return out


def _tx(m, p):
    sx, r0, r1, sy, tx, ty = m
    return (p[0] * sx + p[1] * r1 + tx, p[0] * r0 + p[1] * sy + ty)


def bounds(path, name, scale=None):
    cid = list_icons(path)[name]
    xs, ys = [], []
    for runs, m, _ in _items(path, cid, (1, 0, 0, 1, 0, 0), None, []):
        k = math.sqrt(abs(m[0] * m[3] - m[1] * m[2]))
        for r in runs:
            hw = r["lines"][r["ln"] - 1][0] * k / 2 if r["ln"] else 0
            if r["ln"] and scale:  # render draws a line at least a pixel wide
                hw = max(hw, 0.5 / scale)
            for p in r["pts"]:
                x, y = _tx(m, p)
                xs += [x - hw, x + hw]
                ys += [y - hw, y + hw]
    return min(xs), min(ys), max(xs), max(ys)


def _stroke(pts, hw):
    """Round-joined stroke as same-turning polygons (their union is the line)."""
    polys = []

    def add(poly):
        a = sum(x0 * y1 - x1 * y0 for (x0, y0), (x1, y1) in zip(poly, poly[1:] + poly[:1]))
        polys.append(poly if a > 0 else poly[::-1])
    for (x0, y0), (x1, y1) in zip(pts, pts[1:]):
        dx, dy = x1 - x0, y1 - y0
        ln = math.hypot(dx, dy)
        if ln == 0:
            continue
        nx, ny = -dy / ln * hw, dx / ln * hw
        add([(x0 + nx, y0 + ny), (x1 + nx, y1 + ny), (x1 - nx, y1 - ny), (x0 - nx, y0 - ny)])
    for x, y in pts:
        add([(x + hw * math.cos(i * math.pi / 8), y + hw * math.sin(i * math.pi / 8)) for i in range(16)])
    return [(1, poly + poly[:1]) for poly in polys]


def render(path, name, scale, pad=2):
    """The icon at `scale` pixels per twip, as straight-alpha RGBA."""
    x0, y0, x1, y1 = bounds(path, name, scale)
    w = int(math.ceil((x1 - x0) * scale)) + pad * 2
    h = int(math.ceil((y1 - y0) * scale)) + pad * 2
    ox, oy = pad - x0 * scale, pad - y0 * scale
    acc = [0.0] * (w * h * 4)  # premultiplied
    cid = list_icons(path)[name]

    def paint(edges, rgba, cx):
        r, g, b, a = rgba
        if cx is not None:
            (mr, mg, mb, ma), (ar, ag, ab, aa) = cx
            r, g, b, a = (max(0, min(255, v * mv // 256 + av))
                          for v, mv, av in ((r, mr, ar), (g, mg, ag), (b, mb, ab), (a, ma, aa)))
        cov = _coverage(edges, 1.0, 0.0, 0.0, w, h)
        for i, c in enumerate(cov):
            if c:
                s = (c / 255.0) * (a / 255.0)
                j = i * 4
                acc[j] = r * s + acc[j] * (1 - s)
                acc[j + 1] = g * s + acc[j + 1] * (1 - s)
                acc[j + 2] = b * s + acc[j + 2] * (1 - s)
                acc[j + 3] = 255 * s + acc[j + 3] * (1 - s)

    for runs, m, cx in _items(path, cid, (1, 0, 0, 1, 0, 0), None, []):
        k = math.sqrt(abs(m[0] * m[3] - m[1] * m[2])) * scale

        def px(pts):
            out = []
            for p in pts:
                x, y = _tx(m, p)
                out.append((x * scale + ox, y * scale + oy))
            return out
        groups = {}
        for r in runs:
            groups.setdefault(id(r["fills"]), (r["fills"], []))[1].append(r)
        for fills, rs in groups.values():
            for f in range(1, len(fills) + 1):
                edges = [((r["f1"] == f) - (r["f0"] == f), px(r["pts"])) for r in rs]
                edges = [e for e in edges if e[0]]
                if edges:
                    paint(edges, fills[f - 1], cx)
        for r in runs:
            if r["ln"]:
                width, rgba = r["lines"][r["ln"] - 1]
                paint(_stroke(px(r["pts"]), max(width * k, 1.0) / 2), rgba, cx)
    out = bytearray(w * h * 4)
    for i in range(w * h):
        a = acc[i * 4 + 3]
        if a > 0:
            out[i * 4] = min(255, int(acc[i * 4] * 255 / a + 0.5))
            out[i * 4 + 1] = min(255, int(acc[i * 4 + 1] * 255 / a + 0.5))
            out[i * 4 + 2] = min(255, int(acc[i * 4 + 2] * 255 / a + 0.5))
            out[i * 4 + 3] = min(255, int(a + 0.5))
    return w, h, out


# ---------------------------------------------------------------- CLI
def _png(path, w, h, rgba):
    rows = b"".join(b"\0" + bytes(rgba[y * w * 4:(y + 1) * w * 4]) for y in range(h))

    def chunk(t, data):
        c = struct.pack(">I", len(data)) + t + data
        return c + struct.pack(">I", zlib.crc32(t + data) & 0xFFFFFFFF)
    with open(path, "wb") as fh:
        fh.write(b"\x89PNG\r\n\x1a\n")
        fh.write(chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)))
        fh.write(chunk(b"IDAT", zlib.compress(rows, 6)))
        fh.write(chunk(b"IEND", b""))


def _sheet(path, out):
    names = sorted(list_icons(path), key=lambda s: int(s.rsplit("_", 1)[1]))
    cell, cols = 96, 8
    W, H = cell * cols, cell * ((len(names) + cols - 1) // cols)
    img = bytearray([60, 60, 66, 255] * (W * H))
    for i, nm in enumerate(names):
        x0, y0, x1, y1 = bounds(path, nm)
        s = min(64.0 / max(x1 - x0, 1), 64.0 / max(y1 - y0, 1))
        w, h, px = render(path, nm, s)
        bx, by = (i % cols) * cell + (cell - w) // 2, (i // cols) * cell + 4
        for y in range(h):
            for x in range(w):
                a = px[(y * w + x) * 4 + 3]
                if a:
                    o = ((by + y) * W + bx + x) * 4
                    for c in range(3):
                        img[o + c] = (px[(y * w + x) * 4 + c] * a + img[o + c] * (255 - a)) // 255
        # the export's number under it, as dots: tens then units
        num = int(nm.rsplit("_", 1)[1])
        for k in range(num // 10):
            o = ((by + 80) * W + bx + k * 6) * 4
            img[o:o + 4] = bytes([255, 200, 0, 255])
        for k in range(num % 10):
            o = ((by + 86) * W + bx + k * 6) * 4
            img[o:o + 4] = bytes([0, 220, 255, 255])
    _png(out, W, H, img)


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 1
    if argv[2] == "--list":
        for nm, cid in sorted(list_icons(argv[1]).items(), key=lambda kv: int(kv[0].rsplit("_", 1)[1])):
            x0, y0, x1, y1 = bounds(argv[1], nm)
            print("%s  id %d  %.0f x %.0f twips" % (nm, cid, x1 - x0, y1 - y0))
        return 0
    if argv[2] == "--sheet" and len(argv) > 3:
        _sheet(argv[1], argv[3])
        return 0
    print(__doc__)
    return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
