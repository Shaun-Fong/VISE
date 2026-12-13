"""Hunt for vertex blocks (`42 40 00 00`) near the male-body skeleton resource and describe them."""
import mmap
import struct
import sys
import zlib

RPF = r"D:\GTA6WorkSpace\GTA6.Xbox.v1.0.2.1-CYBERLEEK\packs.rpf"
OFF = 0x454E8CA0
WIN_BEFORE, WIN_AFTER = 6 << 20, 10 << 20
TAG_BYTES = {0x21: 4, 0x25: 4, 0x26: 4, 0x27: 4, 0x28: 4, 0x42: 8, 0x63: 12, 0x8C: 16}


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


def describe(payload):
    slots = list(struct.unpack_from("<23I", payload, 0))
    tags, offs = [], []
    for w in slots:
        if w == 0:
            tags.append(0)
            offs.append(None)
            continue
        tags.append(w & 0xFF)
        offs.append(((w >> 8) & 0xFFFFFF) * 2)
    if tags[0] != 0x42 or offs[0] is None:
        return None
    live = [(t, o) for t, o in zip(tags, offs) if o is not None]
    starts = sorted({o for _, o in live})
    first = starts.index(min(starts))
    nxt = starts[first + 1] if first + 1 < len(starts) else None
    if nxt is None:
        return None
    n = (nxt - offs[0]) // 8
    if not (20 <= n <= 400000):
        return None
    bias = struct.unpack_from("<3f", payload, 0x60)
    scale = struct.unpack_from("<3f", payload, 0x70)
    axis = struct.unpack_from("<I", payload, 0x6C)[0]
    if any(abs(v) > 1e4 for v in bias + scale):
        return None
    lo = [1e9] * 3
    hi = [-1e9] * 3
    base = 0x80 + offs[0]
    for i in range(n):
        q = struct.unpack_from("<Q", payload, base + 8 * i)[0]
        lo16 = q & 0xFFFF
        qx = ((q >> 16) & 0xFFFF00) | (lo16 & 0xFF)
        qy = ((q >> 32) & 0xFFFF00) | (lo16 >> 8)
        qz = (q >> 48) & 0xFFFF
        px = bias[0] + scale[0] * qx
        py = bias[1] + scale[1] * qy
        pz = bias[2] + scale[2] * qz
        v = (px, py, pz) if axis == 2 else ((pz, py, px) if axis == 0 else (pz, px, py))
        for k in range(3):
            lo[k] = min(lo[k], v[k])
            hi[k] = max(hi[k], v[k])
    return {
        "n": n, "tags": tags, "offs": offs, "bias": bias, "scale": scale, "axis": axis,
        "lo": [round(v, 3) for v in lo], "hi": [round(v, 3) for v in hi],
    }


def main():
    fh = open(RPF, "rb")
    mm = mmap.mmap(fh.fileno(), 0, access=mmap.ACCESS_READ)
    start = max(0, (OFF - WIN_BEFORE) & ~0xF)
    end = min(len(mm), OFF + WIN_AFTER)
    hits, tried = [], 0
    for off in range(start, end, 16):
        if mm[off] != 0x78 or mm[off + 1] not in (0x01, 0x9C, 0xDA):
            continue
        out, stored = inflate_at(mm, off)
        if out is None or len(out) < 0x90:
            continue
        tried += 1
        if out[:4] != b"B@\x00\x00":
            continue
        d = describe(out)
        if d:
            hits.append((off, stored, len(out), d))
    hits.sort(key=lambda h: -h[3]["n"])
    print("streams inflated: %d, vertex blocks: %d" % (tried, len(hits)))
    for off, stored, size, d in hits[:14]:
        tags = ",".join("%02X" % t for t in d["tags"] if t)
        span = [round(d["hi"][k] - d["lo"][k], 3) for k in range(3)]
        print("0x%08X stored=%6d infl=%7d n=%6d axis=%d span=%s lo=%s tags=%s" % (
            off, stored, size, d["n"], d["axis"], span, d["lo"], tags))
    if hits:
        off, stored, size, d = hits[0]
        out, _ = inflate_at(mm, off)
        print("best 0x%08X first 0x90: %s" % (off, out[:0x90].hex()))
        print("best tail: %s" % out[-32:].hex())


if __name__ == "__main__":
    main()
