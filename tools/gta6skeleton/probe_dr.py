"""Look for 42 40 vertex blocks inside a drawable entry's neighbourhood.

Usage: probe_dr.py <archive> <entry_offset_hex> [span_bytes]

For every 16-aligned offset in the window we try to inflate a zlib stream (an
RPF9 page) and also treat the raw window as a buffer.  In each buffer we look
for a `42 40 00 00` block header and decode it with the same rules the geometry
reader uses, then try to find the meshlet group that follows the vertex streams.
"""
from __future__ import annotations

import mmap
import struct
import sys
import zlib

H = 0x80
SLOT0 = 0x60
SLOT_STRIDE = 4
SLOT_TYPES = {0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x61, 0x62, 0x63}


def _stride(tag: int) -> int:
    return ((tag >> 5) & 7) * 4


def _span(slots) -> int:
    for (i, tag, off), (j, _, noff) in zip(slots, slots[1:]):
        if noff > off:
            d = noff - off
            if d % _stride(tag) == 0 and 0 < d // _stride(tag) <= 65536:
                return d
    return 0


def parse_block(buf: bytes, at: int):
    if len(buf) < at + H:
        return None
    words = struct.unpack_from("<47I", buf, at)
    if words[0] != 0x4042:
        return None
    slots = []
    for i in range(23):
        w = words[24 + i]
        tag = w & 0xFF
        off = (w >> 8) * 2
        if not tag:
            continue
        if tag not in SLOT_TYPES:
            return None
        if off == 0 or off % 8 or off > 0x20000:
            return None
        slots.append((i, tag, off))
    if not slots or slots[0][0] != 0 or slots[0][2] != H:
        return None
    span = _span(slots)
    if not span or span > 0x200000:
        return None
    n = span // _stride(slots[0][1])
    if not 8 <= n <= 400000:
        return None
    end = at + slots[-1][2] + _stride(slots[-1][1]) * n
    if end > len(buf):
        return None
    return {"at": at, "n": n, "end": end, "slots": slots, "bias": struct.unpack_from("<3f", buf, at + 0x60), "axis": struct.unpack_from("<I", buf, at + 0x6C)[0], "step": struct.unpack_from("<3f", buf, at + 0x70), "flags": words[23]}


def decode_positions(buf: bytes, blk):
    lo, step, axis = blk["bias"], blk["step"], blk["axis"]
    xs, ys, zs = [], [], []
    for i in range(blk["n"]):
        q = struct.unpack_from("<Q", buf, blk["at"] + H + 8 * i)[0]
        a = lo[0] + step[0] * ((q >> 8) & 0xFFFFFF)
        b = lo[1] + step[1] * ((((q >> 32) & 0xFFFF) << 8) | (q & 0xFF))
        c = lo[2] + step[2] * (q >> 48)
        if axis == 1:
            a, b, c = b, c, a
        elif axis == 2:
            a, b, c = c, a, b
        xs.append(a)
        ys.append(b)
        zs.append(c)
    return xs, ys, zs


def find_group(buf: bytes, start: int, limit: int = 96):
    for at in range(start, min(start + limit, len(buf) - 12)):
        if at % 4:
            continue
        k = struct.unpack_from("<I", buf, at)[0]
        if (k & 0x80000000) == 0:
            continue
        meshlets = k & 0x7FFFFFFF
        if not 1 <= meshlets <= 8192:
            continue
        tris, refs = struct.unpack_from("<II", buf, at + 4)
        if not 1 <= tris <= 400000 or not 1 <= refs <= 400000:
            continue
        return {"at": at, "meshlets": meshlets, "triangles": tris, "refs": refs}
    return None


def candidates(window: bytes, label: str, limit: int = 40):
    out = []
    pos = window.find(b"B@\x00\x00")
    while pos != -1 and len(out) < limit:
        if pos % 4 == 0:
            blk = parse_block(window, pos)
            if blk:
                try:
                    xs, ys, zs = decode_positions(window, blk)
                    blk["bbox"] = (
                        round(min(xs), 3), round(min(ys), 3), round(min(zs), 3),
                        round(max(xs), 3), round(max(ys), 3), round(max(zs), 3),
                    )
                    blk["group"] = find_group(window, blk["end"])
                    blk["src"] = label
                    blk["tags"] = [t for _, t, _ in blk["slots"]]
                    out.append(blk)
                except (struct.error, ValueError):
                    pass
        pos = window.find(b"B@\x00\x00", pos + 1)
    return out


def main() -> int:
    archive, off_hex = sys.argv[1], sys.argv[2]
    span = int(sys.argv[3], 0) if len(sys.argv) > 3 else 0x100000
    entry = int(off_hex, 16)
    f = open(archive, "rb")
    m = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
    window = m[entry : entry + span]
    found = candidates(window, "raw")
    pages = 0
    for o in range(0, len(window) - 4096, 16):
        if window[o] != 0x78 or window[o + 1] not in (0x01, 0x9C, 0xDA):
            continue
        d = zlib.decompressobj()
        try:
            data = d.decompress(window[o : o + 0x10000 + 0x1000]) + d.flush()
        except zlib.error:
            continue
        if not d.eof:
            continue
        pages += 1
        found.extend(candidates(data, f"page+0x{o:X}"))
    print(f"window=0x{len(window):X} pages_inflated={pages} blocks={len(found)}")
    for blk in found[:24]:
        print(
            "  %-14s +0x%06X n=%-6d tags=%s bbox=%s group=%s"
            % (blk["src"], blk["at"], blk["n"], ",".join("%02X" % t for t in blk["tags"]), blk["bbox"], blk["group"])
        )
    m.close()
    f.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
