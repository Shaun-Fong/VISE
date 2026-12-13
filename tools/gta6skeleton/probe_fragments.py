"""Find fragment headers in a window of packs.rpf and read their drawable names."""
import mmap
import struct
import sys
import zlib

RPF = r"D:\GTA6WorkSpace\GTA6.Xbox.v1.0.2.1-CYBERLEEK\packs.rpf"
OFF = 0x454E8CA0
WIN_BEFORE, WIN_AFTER = 8 << 20, 12 << 20
SYS = 0x50000000
MAX_SYS = 64 << 20


def u16(b, o):
    return struct.unpack_from("<H", b, o)[0]


def u32(b, o):
    return struct.unpack_from("<I", b, o)[0]


def u64(b, o):
    return struct.unpack_from("<Q", b, o)[0]


def is_sys(v):
    return SYS <= v < SYS + MAX_SYS


def inflate_at(mm, off, cap=1 << 21):
    if off + 2 > len(mm) or mm[off] not in (0x78,):
        return None, 0
    d = zlib.decompressobj()
    try:
        out = d.decompress(mm[off:off + cap]) + d.flush()
    except zlib.error:
        return None, 0
    if not d.eof:
        return None, 0
    stored = cap - len(d.unused_data) if d.unused_data else cap
    return out, stored


def next_stream(mm, start, window=0x40000):
    end = min(len(mm), start + window)
    for off in range((start + 15) & ~0xF, end, 16):
        if mm[off] == 0x78 and mm[off + 1] in (0x01, 0x9C, 0xDA):
            out, stored = inflate_at(mm, off)
            if out is not None and len(out) in (0x10000, 0x20000):
                return out, off, stored
    return None


def fragment_header(b):
    if len(b) < 176 or u64(b, 0) != 0:
        return False
    if not all(is_sys(u64(b, at)) for at in (8, 24, 168)):
        return False
    if not all(u64(b, at) == 0 or is_sys(u64(b, at)) for at in (16, 32, 40)):
        return False
    a, bb, c, d = struct.unpack_from("<4H", b, 48)
    return 0 < a <= 4096 and bb <= 4096 and c <= d <= 4096


def read_system(mm, at):
    out, used = inflate_at(mm, at)
    if out is None or len(out) < 192:
        return None
    directory = u64(out, 8) - SYS
    if not 0 <= directory < MAX_SYS:
        return None
    parts, total, fp, pages = [out], len(out), at + used, 1
    while directory + 10 > total:
        nxt = next_stream(mm, fp)
        if nxt is None or pages >= 32:
            return None
        parts.append(nxt[0])
        total += len(nxt[0])
        fp = nxt[1] + nxt[2]
        pages += 1
    joined = b"".join(parts)
    want = joined[directory + 8]
    if not 0 < want <= 32:
        return None
    while pages < want:
        nxt = next_stream(mm, fp)
        if nxt is None:
            return None
        parts.append(nxt[0])
        fp = nxt[1] + nxt[2]
        pages += 1
    return b"".join(parts)


def cstr(b, off, limit=120):
    end = b.find(b"\x00", off, off + limit)
    if end < 0:
        return None
    try:
        s = b[off:end].decode("ascii")
    except UnicodeDecodeError:
        return None
    return s if all(0x20 <= ord(ch) < 0x7F for ch in s) else None


def describe(system):
    main = u64(system, 24) - SYS
    if not (0 <= main <= len(system) - 176):
        return None
    a = u16(system, 48)
    recs = []
    for i in range(min(a, 8)):
        at = main + 0x110 * i
        if at + 176 > len(system) or u64(system, at) != 0:
            break
        lod = u64(system, at + 80) - SYS
        name_ptr = u64(system, at + 168)
        name = cstr(system, name_ptr - SYS) if name_ptr else None
        models = []
        if 0 <= lod <= len(system) - 16:
            n = u16(system, lod + 8)
            arr = u64(system, lod) - SYS
            for k in range(min(n, 8)):
                model = u64(system, arr + 8 * k) - SYS
                if not (0 <= model <= len(system) - 56):
                    break
                geoms = u16(system, model + 16)
                pal = u32(system, model + 12)
                models.append({"off": model, "geoms": geoms, "pal_len": pal,
                               "pal_ptr": u64(system, model + 32)})
        recs.append({"at": at, "name": name, "models": models})
    return {"drawables": a, "main": main, "recs": recs}


def main():
    fh = open(RPF, "rb")
    mm = mmap.mmap(fh.fileno(), 0, access=mmap.ACCESS_READ)
    start = max(0, (OFF - WIN_BEFORE) & ~0xF)
    end = min(len(mm), OFF + WIN_AFTER)
    found = 0
    for off in range(start, end, 16):
        out, stored = inflate_at(mm, off)
        if out is None or len(out) < 192:
            continue
        if not fragment_header(out):
            continue
        found += 1
        system = read_system(mm, off)
        if system is None:
            print("0x%08X  fragment (system unreadable)" % off)
            continue
        d = describe(system)
        if not d:
            print("0x%08X  fragment (drawable unreadable) sys=%d" % (off, len(system)))
            continue
        names = [r["name"] for r in d["recs"]]
        print("0x%08X  sys=%7d drawables=%d names=%s" % (off, len(system), d["drawables"], names[:3]))
        for r in d["recs"][:2]:
            for m in r["models"][:4]:
                print("      model@0x%X geoms=%d palette=%d @0x%X" % (
                    m["off"], m["geoms"], m["pal_len"], m["pal_ptr"]))
    print("fragments found in window: %d" % found)


if __name__ == "__main__":
    main()
