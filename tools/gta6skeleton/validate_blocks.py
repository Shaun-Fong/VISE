"""Validate `42 40` vertex blocks in a window of packs.rpf using the vetted contiguity rule."""
import mmap
import struct
import sys
import zlib

RPF = r"D:\GTA6WorkSpace\GTA6.Xbox.v1.0.2.1-CYBERLEEK\packs.rpf"
OFF = 0x454E8CA0
WIN_BEFORE, WIN_AFTER = 6 << 20, 10 << 20
HDR = 0x80
TAG_STRIDE = {0x21: 4, 0x25: 4, 0x26: 4, 0x27: 4, 0x28: 4, 0x42: 8, 0x63: 12, 0x8C: 16}


def stride_of(tag):
    s = ((tag >> 5) & 7) * 4
    return s if s and (tag & 15) in (1, 2, 3, 4, 5, 6, 7, 8, 12) else None


def inflate_at(mm, off, cap=1 << 21):
    if off + 2 > len(mm):
        return None, 0
    d = zlib.decompressobj()
    try:
        out = d.decompress(mm[off:off + cap])
        out += d.flush()
    except zlib.error:
        return None, 0
    if not d.eof:
        return None, 0
    stored = cap - len(d.unused_data) if d.unused_data else cap
    return out, stored


def parse_block(data, at):
    if at + HDR > len(data) or struct.unpack_from("<I", data, at)[0] != 0x4042:
        return None
    words = struct.unpack_from("<32I", data, at)
    slots = {i: (w & 0xFF, (w >> 8) * 2) for i, w in enumerate(words[:23]) if w}
    if any(stride_of(t) is None for t, _ in slots.values()):
        return None
    order = sorted(slots, key=lambda i: slots[i][1])
    if len(order) < 2 or order[0] != 0 or slots[0][1] != HDR:
        return None
    n0 = stride_of(slots[0][0])
    span = slots[order[1]][1] - HDR
    if span <= 0 or span % n0:
        return None
    count = span // n0
    for here, nxt in zip(order, order[1:]):
        st = stride_of(slots[here][0])
        if slots[nxt][1] - slots[here][1] != st * count:
            return None
    last = order[-1]
    end = at + slots[last][1] + stride_of(slots[last][0]) * count
    if end > len(data):
        return None
    return {"at": at, "count": count, "end": end, "slots": slots, "axis": words[27],
            "bias": struct.unpack_from("<3f", data, at + 0x60),
            "scale": struct.unpack_from("<3f", data, at + 0x70)}


def positions(data, blk):
    (t0, o0) = blk["slots"][0]
    if t0 != 0x42:
        return None
    n, axis, bias, scale = blk["count"], blk["axis"], blk["bias"], blk["scale"]
    if axis > 2:
        return None
    lo = [1e9] * 3
    hi = [-1e9] * 3
    for i in range(n):
        q = struct.unpack_from("<Q", data, blk["at"] + o0 + 8 * i)[0]
        a = bias[0] + scale[0] * ((q >> 8) & 0xFFFFFF)
        b = bias[1] + scale[1] * ((((q >> 32) & 0xFFFF) << 8) | (q & 0xFF))
        c = bias[2] + scale[2] * (q >> 48)
        v = (c, b, a) if axis == 0 else (b, c, a) if axis == 1 else (a, b, c)
        for k in range(3):
            lo[k] = min(lo[k], v[k])
            hi[k] = max(hi[k], v[k])
    return [round(hi[k] - lo[k], 3) for k in range(3)], [round(v, 2) for v in lo]


def main():
    fh = open(RPF, "rb")
    mm = mmap.mmap(fh.fileno(), 0, access=mmap.ACCESS_READ)
    start = max(0, (OFF - WIN_BEFORE) & ~0xF)
    end = min(len(mm), OFF + WIN_AFTER)
    blocks = []
    for off in range(start, end, 16):
        if mm[off] != 0x78 or mm[off + 1] not in (0x01, 0x9C, 0xDA):
            continue
        out, stored = inflate_at(mm, off)
        if out is None or len(out) < HDR:
            continue
        idx = 0
        while True:
            j = out.find(b"B@\x00\x00", idx)
            if j < 0:
                break
            idx = j + 1
            if j % 16:
                continue
            blk = parse_block(out, j)
            if blk:
                blocks.append((off, blk))
    print("valid 42 40 blocks: %d" % len(blocks))
    rows = []
    for off, blk in blocks:
        out, _ = inflate_at(mm, off)
        pos = positions(out, blk)
        if not pos:
            continue
        span, lo = pos
        rows.append((blk["count"], span, lo, off, blk))
    rows.sort(key=lambda r: -r[0])
    print("with decodable positions: %d" % len(rows))
    for count, span, lo, off, blk in rows[:16]:
        tags = ",".join("%02X" % t for t, _ in blk["slots"].values())
        print("stream 0x%08X blk@0x%06X n=%5d axis=%d span=%s lo=%s tags=%s" % (
            off, blk["at"], count, blk["axis"], span, lo, tags))
    body = [r for r in rows if 1.4 < max(r[1]) < 2.0 and min(r[1]) > 0.2]
    print("human-scaled candidates: %d" % len(body))
    for count, span, lo, off, blk in body[:8]:
        print("  0x%08X blk@0x%06X n=%5d span=%s lo=%s" % (off, blk["at"], count, span, lo))


if __name__ == "__main__":
    main()
