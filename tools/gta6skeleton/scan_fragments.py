"""Index every fragment in packs.rpf: header offset, drawable name, model/geometry counts (JSONL out)."""
import json
import mmap
import os
import struct
import sys
import zlib

RPF = r"D:\GTA6WorkSpace\GTA6.Xbox.v1.0.2.1-CYBERLEEK\packs.rpf"
OUT = r"D:\GTA6WorkSpace\VISE\out\fragments.jsonl"
PAGE = 4096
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


def inflate_at(mm, off, cap=4 * PAGE):
    d = zlib.decompressobj()
    try:
        out = d.decompress(mm[off:off + cap])
        out += d.flush()
    except zlib.error:
        return None, 0
    if not d.eof:
        return None, 0
    return out, cap - len(d.unused_data) if d.unused_data else cap


def next_page(mm, start):
    pos = (start + PAGE - 1) & ~(PAGE - 1)
    end = len(mm)
    while pos + PAGE + 16 <= end:
        at = pos + 16
        if mm[at] == 0x78 and mm[at + 1] in (0x01, 0x9C, 0xDA):
            out, stored = inflate_at(mm, at)
            if out is not None and 192 <= len(out) <= 0x40000:
                return out, at, stored
        pos += PAGE
    return None


def read_system(mm, at):
    out, used = inflate_at(mm, at)
    if out is None or len(out) < 192:
        return None
    directory = u64(out, 8) - SYS
    if not 0 <= directory < MAX_SYS:
        return None
    parts, total, fp, pages = [out], len(out), at + used, 1
    while directory + 10 > total:
        nxt = next_page(mm, fp)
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
        nxt = next_page(mm, fp)
        if nxt is None:
            return None
        parts.append(nxt[0])
        fp = nxt[1] + nxt[2]
        pages += 1
    return b"".join(parts)


def fragment_header(b):
    if len(b) < 176 or u64(b, 0) != 0:
        return False
    if not all(is_sys(u64(b, at)) for at in (8, 24, 168)):
        return False
    if not all(u64(b, at) == 0 or is_sys(u64(b, at)) for at in (16, 32, 40)):
        return False
    a, bb, c, d = struct.unpack_from("<4H", b, 48)
    return 0 < a <= 4096 and bb <= 4096 and c <= d <= 4096


def drawable_header(b):
    if len(b) < 176 or u64(b, 0) != 0:
        return False
    if not (is_sys(u64(b, 8)) and is_sys(u64(b, 16)) and is_sys(u64(b, 80)) and is_sys(u64(b, 168))):
        return False
    radius = struct.unpack_from("<f", b, 44)[0]
    return 0 <= radius < 1e6


def cstr(b, off, limit=160):
    if not 0 <= off < len(b) - 2:
        return None
    end = b.find(b"\x00", off, off + limit)
    if end < 0:
        return None
    try:
        s = b[off:end].decode("ascii")
    except UnicodeDecodeError:
        return None
    return s if s and all(0x20 <= ord(ch) < 0x7F for ch in s) else None


def describe(system):
    main = u64(system, 24) - SYS
    if not (0 <= main <= len(system) - 176):
        return None
    name_ptr = u64(system, main + 168)
    name = cstr(system, name_ptr - SYS) if name_ptr else None
    lod = u64(system, main + 80) - SYS
    models = []
    if 0 <= lod <= len(system) - 16:
        n = u16(system, lod + 8)
        arr = u64(system, lod) - SYS
        for k in range(min(n, 8)):
            if not 0 <= arr + 8 * k <= len(system) - 8:
                break
            model = u64(system, arr + 8 * k) - SYS
            if not (0 <= model <= len(system) - 56):
                break
            models.append({"off": model, "geoms": u16(system, model + 16),
                           "pal_len": u32(system, model + 12), "pal_ptr": u64(system, model + 32)})
    return {"main": main, "drawables": u16(system, 48), "name": name, "models": models}


def main():
    path = sys.argv[1] if len(sys.argv) > 1 else RPF
    out_path = sys.argv[2] if len(sys.argv) > 2 else OUT
    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    size = os.path.getsize(path)
    print("archive: %s (%d bytes)" % (path, size), flush=True)
    fh = open(path, "rb")
    mm = mmap.mmap(fh.fileno(), 0, access=mmap.ACCESS_READ)
    hits = 0
    named = 0
    with open(out_path, "w", encoding="utf-8") as fh_out:
        for page in range(0, size - PAGE - 16, PAGE):
            at = page + 16
            if mm[page:at] != b"\x00" * 16:
                continue
            if mm[at] != 0x78 or mm[at + 1] not in (0x01, 0x9C, 0xDA):
                continue
            out, stored = inflate_at(mm, at)
            if out is None or len(out) < 192:
                continue
            if fragment_header(out):
                kind = "frag"
            elif drawable_header(out):
                kind = "draw"
            else:
                continue
            hits += 1
            system = read_system(mm, at)
            rec = {"off": at, "kind": kind, "sys": len(system) if system else 0}
            if system:
                if kind == "frag":
                    d = describe(system)
                else:
                    name = cstr(system, u64(system, 168) - SYS) if u64(system, 168) else None
                    lod = u64(system, 80) - SYS
                    models = []
                    n = u16(system, lod + 8) if 0 <= lod <= len(system) - 16 else 0
                    arr = u64(system, lod) - SYS if 0 <= lod <= len(system) - 16 else -1
                    if not 0 <= arr <= len(system) - 8:
                        n = 0
                    for k in range(min(n, 8)):
                        model = u64(system, arr + 8 * k) - SYS
                        if not (0 <= model <= len(system) - 56):
                            break
                        models.append({"off": model, "geoms": u16(system, model + 16),
                                       "pal_len": u32(system, model + 12),
                                       "pal_ptr": u64(system, model + 32)})
                    d = {"drawables": 1, "name": name, "models": models}
                if d:
                    rec.update(d)
                    if d.get("name"):
                        named += 1
            fh_out.write(json.dumps(rec) + "\n")
            if hits % 200 == 0:
                print("fragments=%d named=%d at 0x%08X (%.0f%%)" % (
                    hits, named, at, 100.0 * page / size), flush=True)
    print("done: fragments=%d named=%d" % (hits, named))


if __name__ == "__main__":
    main()
