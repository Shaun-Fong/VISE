#!/usr/bin/env python3
"""Rasterize fonts from a Scaleform/GFx or SWF file (DefineFont3 tags).

Standard library only. The font file comes from the player's own game
install; nothing from it is stored here.

    list_fonts(path) -> [names]
    rasterize(path, font_name, px, codes) -> {"ascent","descent","line","glyphs"}

CLI:
    py -I ui_kit_swf_font.py <swf> --list
    py -I ui_kit_swf_font.py <swf> --sheet out.png
"""
import math
import os
import struct
import sys
import zlib

EM = 20480.0  # DefineFont3 EM square in twips (1024 * 20)
PAD = 2
SUB = 8  # vertical sub-scanlines per pixel row

_cache = {}


class _Bits:
    def __init__(self, data, pos, end=None):
        self.d = data
        self.p = pos
        self.bit = 0
        self.end = len(data) if end is None else end  # bytes past this are not read

    def align(self):
        if self.bit:
            self.p += 1
            self.bit = 0

    def ub(self, n):
        v = 0
        for _ in range(n):
            if self.p >= self.end:
                raise ValueError("read past the end of the record")
            byte = self.d[self.p]
            v = (v << 1) | ((byte >> (7 - self.bit)) & 1)
            self.bit += 1
            if self.bit == 8:
                self.bit = 0
                self.p += 1
        return v

    def sb(self, n):
        if n == 0:
            return 0
        v = self.ub(n)
        if v & (1 << (n - 1)):
            v -= 1 << n
        return v


def _cache_key(path):
    """The path with the file's size and time: a changed file is read again."""
    st = os.stat(path)
    return (os.path.abspath(path), st.st_size, st.st_mtime_ns)


def _load(path):
    key = _cache_key(path)
    if key in _cache:
        return _cache[key]
    with open(path, "rb") as f:
        raw = f.read()
    sig = raw[:3]
    if sig in (b"CWS", b"CFX"):
        body = zlib.decompress(raw[8:])
    elif sig in (b"FWS", b"GFX"):
        body = raw[8:]
    else:
        raise ValueError("not a SWF/GFx file")
    # RECT frame size
    br = _Bits(body, 0)
    n = br.ub(5)
    for _ in range(4):
        br.ub(n)
    br.align()
    pos = br.p + 4  # frame rate + frame count
    fonts = {}
    order = []
    while pos + 2 <= len(body):
        h = struct.unpack_from("<H", body, pos)[0]
        pos += 2
        code, ln = h >> 6, h & 63
        if ln == 63:
            ln = struct.unpack_from("<I", body, pos)[0]
            pos += 4
        end = pos + ln
        if code == 0:
            break
        if code == 75 and end <= len(body):
            try:
                # Read from the tag's own bytes: nothing of the next tag is font data.
                fnt = _parse_font3(memoryview(body)[:end], pos, end)
            except Exception:
                fnt = None
            if fnt:
                name = fnt["name"]
                base, k = name, 2
                while name in fonts:
                    name = "%s#%d" % (base, k)
                    k += 1
                fnt["name"] = name
                fonts[name] = fnt
                order.append(name)
        pos = end
    _cache[key] = (fonts, order)
    return fonts, order


def _parse_font3(d, pos, end):
    pos += 2  # font id
    flags = d[pos]
    pos += 2  # flags + language code
    nlen = d[pos]
    pos += 1
    if pos + nlen > len(d):
        raise ValueError("font name runs past its tag")
    name = bytes(d[pos:pos + nlen]).split(b"\0")[0].decode("latin-1")
    pos += nlen
    n = struct.unpack_from("<H", d, pos)[0]
    pos += 2
    if n == 0:  # no glyphs: nothing more to read
        return {
            "name": name, "n": 0, "flags": flags, "d": d, "shapes": [], "codes": [],
            "ascent": 0, "descent": 0, "leading": 0, "adv": [], "paths": {},
        }
    wide_off = bool(flags & 8)
    wide_code = bool(flags & 4)
    has_layout = bool(flags & 0x80)
    osz = 4 if wide_off else 2
    fmt = "<I" if wide_off else "<H"
    table_start = pos
    offs = [struct.unpack_from(fmt, d, pos + i * osz)[0] for i in range(n)]
    pos += n * osz
    code_off = struct.unpack_from(fmt, d, pos)[0]
    pos += osz
    # The glyph shapes follow the offset table, in order, and end where the
    # code table starts; all of it inside the font's tag.
    for i in range(n):
        nxt = offs[i + 1] if i + 1 < n else code_off
        if offs[i] < (n + 1) * osz or offs[i] > nxt:
            raise ValueError("font glyph table out of order")
    if table_start + code_off > len(d):
        raise ValueError("font code table past its tag")
    shapes = []
    for i in range(n):
        s = table_start + offs[i]
        e = table_start + (offs[i + 1] if i + 1 < n else code_off)
        shapes.append((s, e))
    cpos = table_start + code_off
    codes = []
    for i in range(n):
        if wide_code:
            codes.append(struct.unpack_from("<H", d, cpos)[0])
            cpos += 2
        else:
            codes.append(d[cpos])
            cpos += 1
    ascent = descent = leading = 0
    adv = [0] * n
    if has_layout:
        ascent, descent, leading = struct.unpack_from("<hhh", d, cpos)
        cpos += 6
        adv = list(struct.unpack_from("<%dh" % n, d, cpos))
        cpos += 2 * n
    return {
        "name": name, "n": n, "flags": flags, "d": d, "shapes": shapes,
        "codes": codes, "ascent": ascent, "descent": descent,
        "leading": leading, "adv": adv, "paths": {},
    }


def _glyph_edges(fnt, gi):
    """Return list of (weight, [points]) polylines in twips (y down)."""
    if gi in fnt["paths"]:
        return fnt["paths"][gi]
    d = fnt["d"]
    s, e = fnt["shapes"][gi]
    if not s <= e <= len(d):
        raise ValueError("a glyph outline lies outside its font")
    br = _Bits(d, s, e)  # the outline and its end record are the glyph's own bytes
    nfill = br.ub(4)
    nline = br.ub(4)
    x = y = 0
    fill0 = fill1 = 0
    segs = []  # (weight, [pts])
    cur = None

    def start():
        nonlocal cur
        cur = [(x, y)]

    start_pt = True
    while True:
        edge = br.ub(1)
        if not edge:
            fl = br.ub(5)
            if fl == 0:
                break
            if fl & 1:
                nb = br.ub(5)
                x = br.sb(nb)
                y = br.sb(nb)
                cur = None
            if fl & 2:
                fill0 = br.ub(nfill)
            if fl & 4:
                fill1 = br.ub(nfill)
            if fl & 8:
                br.ub(nline)
            if fl & 16:
                # new styles: not expected in fonts; skip fill/line arrays
                br.align()
                p = br.p
                if p >= e:
                    raise ValueError("a glyph outline has no end")
                cnt = d[p]
                p += 1
                if cnt == 0xFF:
                    if p + 2 > e:
                        raise ValueError("a glyph outline has no end")
                    cnt = struct.unpack_from("<H", d, p)[0]
                    p += 2
                for _ in range(cnt):
                    if p >= e:
                        raise ValueError("a glyph outline has no end")
                    t = d[p]
                    p += 1
                    if t == 0:
                        p += 3
                    else:
                        break
                if p >= e:
                    raise ValueError("a glyph outline has no end")
                br.p = p
                cnt = d[br.p]
                br.p += 1
                br.p += cnt * 5
                br.bit = 0
                nfill = br.ub(4)
                nline = br.ub(4)
            w = (1 if fill1 else 0) - (1 if fill0 else 0)
            if cur is None or (fl & 1):
                cur = [(x, y)]
                segs.append([w, cur])
            else:
                # style change without move: new run with new weight
                cur = [(x, y)]
                segs.append([w, cur])
            continue
        if cur is None:
            cur = [(x, y)]
            segs.append([(1 if fill1 else 0) - (1 if fill0 else 0), cur])
        if br.ub(1):  # straight
            nb = br.ub(4) + 2
            if br.ub(1):
                dx = br.sb(nb)
                dy = br.sb(nb)
            elif br.ub(1):
                dx = 0
                dy = br.sb(nb)
            else:
                dx = br.sb(nb)
                dy = 0
            x += dx
            y += dy
            cur.append((x, y))
        else:
            nb = br.ub(4) + 2
            cx = x + br.sb(nb)
            cy = y + br.sb(nb)
            ax = cx + br.sb(nb)
            ay = cy + br.sb(nb)
            steps = 8
            x0, y0 = x, y
            for k in range(1, steps + 1):
                t = k / steps
                u = 1 - t
                cur.append((u * u * x0 + 2 * u * t * cx + t * t * ax,
                            u * u * y0 + 2 * u * t * cy + t * t * ay))
            x, y = ax, ay
    out = [(w, pts) for w, pts in segs if w != 0 and len(pts) > 1]
    fnt["paths"][gi] = out
    return out


def _coverage(edges, scale, ox, oy, w, h):
    """edges in twips; pixel = twip*scale + (ox, oy). Returns bytearray w*h."""
    # build segment list with weights, in pixel space
    segs = []
    for wt, pts in edges:
        pp = [(px * scale + ox, py * scale + oy) for px, py in pts]
        for a, b in zip(pp, pp[1:]):
            if a[1] != b[1]:
                segs.append((a[0], a[1], b[0], b[1], wt))
    cov = [0.0] * (w * h)
    if not segs:
        return bytearray(w * h)
    n_sub = SUB
    for row in range(h):
        for s in range(n_sub):
            sy = row + (s + 0.5) / n_sub
            xs = []
            for x0, y0, x1, y1, wt in segs:
                if y0 < y1:
                    if y0 <= sy < y1:
                        t = (sy - y0) / (y1 - y0)
                        xs.append((x0 + t * (x1 - x0), wt))
                else:
                    if y1 <= sy < y0:
                        t = (sy - y0) / (y1 - y0)
                        # downward-in-y reversed edge -> opposite direction
                        xs.append((x0 + t * (x1 - x0), -wt))
            if not xs:
                continue
            xs.sort()
            wind = 0
            sx = 0.0
            base = row * w
            for xc, dirw in xs:
                prev = wind
                wind += dirw
                if prev == 0 and wind != 0:
                    sx = xc
                elif prev != 0 and wind == 0:
                    a, b = sx, xc
                    if b <= 0 or a >= w:
                        continue
                    a = max(a, 0.0)
                    b = min(b, float(w))
                    ia, ib = int(a), int(b)
                    if ia == ib:
                        cov[base + ia] += (b - a)
                    else:
                        cov[base + ia] += (ia + 1 - a)
                        for ix in range(ia + 1, ib):
                            cov[base + ix] += 1.0
                        if ib < w:
                            cov[base + ib] += (b - ib)
    k = 255.0 / n_sub
    return bytearray(min(255, int(v * k + 0.5)) for v in cov)


def list_fonts(path):
    fonts, order = _load(path)
    return list(order)


def glyph_count(path, name):
    fonts, _ = _load(path)
    return fonts[name]["n"]


def _find(fonts, name):
    if name in fonts:
        return fonts[name]
    low = name.lower()
    for k, v in fonts.items():
        if k.lower() == low:
            return v
    raise KeyError(name)


def rasterize(path, font_name, px, codes):
    fonts, _ = _load(path)
    f = _find(fonts, font_name)
    scale = px / EM
    asc_t = f["ascent"] or int(0.8 * EM)
    desc_t = f["descent"] or int(0.2 * EM)
    ascent = int(math.ceil(asc_t * scale))
    descent = int(math.ceil(desc_t * scale))
    line = int(round((asc_t + desc_t + f["leading"]) * scale))
    line = max(line, ascent + descent)
    cmap = {}
    for gi, c in enumerate(f["codes"]):
        cmap.setdefault(c, gi)
    height = ascent + descent + 2 * PAD
    glyphs = []
    for c in codes:
        gi = cmap.get(c)
        if gi is None:
            continue
        edges = _glyph_edges(f, gi)
        advance = int(round(f["adv"][gi] * scale))
        xs = [p[0] for _, pts in edges for p in pts]
        if not xs:
            glyphs.append((c, 2 * PAD, height, -PAD, advance,
                           bytes(2 * PAD * height)))
            continue
        xmin = math.floor(min(xs) * scale) - PAD
        xmax = math.ceil(max(xs) * scale) + PAD
        w = max(xmax - xmin, 1)
        cov = _coverage(edges, scale, -xmin, ascent + PAD, w, height)
        glyphs.append((c, w, height, xmin, advance, bytes(cov)))
    return {"ascent": ascent, "descent": descent, "line": line,
            "glyphs": glyphs}


DEFAULT_CODES = list(range(32, 127)) + [
    0xA0, 0xA3, 0xA9, 0xB0, 0xB7, 0xE9, 0xE8, 0xE0, 0xE7, 0xF6, 0xFC, 0xE4,
    0xF1, 0x2013, 0x2014, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2026,
    0x20AC, 0xD7, 0x2190, 0x2191, 0x2192, 0x2193]


# ---------------------------------------------------------------- CLI
def _png(path, w, h, gray):
    rows = b"".join(b"\0" + bytes(gray[y * w:(y + 1) * w]) for y in range(h))

    def chunk(t, data):
        c = struct.pack(">I", len(data)) + t + data
        return c + struct.pack(">I", zlib.crc32(t + data) & 0xFFFFFFFF)
    with open(path, "wb") as fh:
        fh.write(b"\x89PNG\r\n\x1a\n")
        fh.write(chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 0, 0, 0, 0)))
        fh.write(chunk(b"IDAT", zlib.compress(rows, 6)))
        fh.write(chunk(b"IEND", b""))


def _sheet(path, out):
    names = list_fonts(path)
    text = "The quick brown fox jumps over 0123456789 Settings Back Select"
    px = 40
    W = 1900
    rowh = px + 24
    H = rowh * len(names) + 16
    bg = 40
    img = bytearray([bg]) * (W * H)
    for i, nm in enumerate(names):
        r = rasterize(path, nm, px, DEFAULT_CODES)
        gm = {g[0]: g for g in r["glyphs"]}
        top = 8 + i * rowh
        pen = 10
        for ch in nm + "   " + text:
            g = gm.get(ord(ch))
            if not g:
                pen += px // 3
                continue
            _, w, h, xoff, adv, a = g
            gx = pen + xoff
            for yy in range(h):
                ty = top + yy
                if ty < 0 or ty >= H:
                    continue
                for xx in range(w):
                    al = a[yy * w + xx]
                    if al:
                        tx = gx + xx
                        if 0 <= tx < W:
                            o = ty * W + tx
                            img[o] = min(255, img[o] + ((255 - img[o]) * al) // 255)
            pen += adv if adv > 0 else px // 3
    _png(out, W, H, img)


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 1
    path = argv[1]
    if argv[2] == "--list":
        for nm in list_fonts(path):
            print("%s  %d glyphs" % (nm, glyph_count(path, nm)))
        return 0
    if argv[2] == "--sheet" and len(argv) > 3:
        _sheet(path, argv[3])
        return 0
    print(__doc__)
    return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
