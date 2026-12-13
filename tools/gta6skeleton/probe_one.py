"""Walk one resource's drawables/geometries and test the geometry -> graphics binding."""
import mmap
import struct
import sys

sys.path.insert(0, r"D:\GTA6WorkSpace\leonida-ce\tools")
import meshlet_page as mp  # noqa: E402

SYS = 0x50000000
GFX = 0x60000000
PAGE = 4096


def u16(b, o):
    return struct.unpack_from("<H", b, o)[0]


def u32(b, o):
    return struct.unpack_from("<I", b, o)[0]


def u64(b, o):
    return struct.unpack_from("<Q", b, o)[0]


def inflate_at(mm, off, cap=4 * PAGE):
    import zlib
    d = zlib.decompressobj()
    try:
        out = d.decompress(mm[off:off + cap]) + d.flush()
    except zlib.error:
        return None, 0
    if not d.eof:
        return None, 0
    return out, cap - len(d.unused_data) if d.unused_data else cap


def next_page_start(mm, start):
    pos = (start + PAGE - 1) & ~(PAGE - 1)
    while pos + PAGE + 16 <= len(mm):
        if mm[pos + 16] == 0x78:
            return pos + 16
        pos += PAGE
    return None


def segments(mm, at, extra=8):
    system, used = inflate_at(mm, at)
    if system is None:
        return None, None
    directory = u64(system, 8) - SYS
    parts, total, fp = [system], len(system), at + used
    while total <= directory + 10:
        nxt = inflate_at(mm, next_page_start(mm, fp))
        if nxt[0] is None:
            return None, None
        parts.append(nxt[0])
        total += len(nxt[0])
        fp = next_page_start(mm, fp) + nxt[1]
    system = b"".join(parts)
    want = system[directory + 8]
    while len(parts) < want:
        nxt = inflate_at(mm, next_page_start(mm, fp))
        if nxt[0] is None:
            break
        parts.append(nxt[0])
        system += nxt[0]
        fp = next_page_start(mm, fp) + nxt[1]
    gparts = []
    for _ in range(extra):
        start = next_page_start(mm, fp)
        if start is None:
            break
        nxt = inflate_at(mm, start)
        if nxt[0] is None or len(nxt[0]) < 4096:
            break
        gparts.append(nxt[0])
        fp = start + nxt[1]
    return system, b"".join(gparts)


def main():
    path = sys.argv[1]
    at = int(sys.argv[2], 0)
    fh = open(path, "rb")
    mm = mmap.mmap(fh.fileno(), 0, access=mmap.ACCESS_READ)
    system, graphics = segments(mm, at)
    if system is None:
        print("segments unreadable")
        return
    print("system=%d graphics=%d" % (len(system), len(graphics)))
    drawable = u64(system, 24) - SYS if mp_ok(system, 24) else 0
    print("drawable@0x%X lod0=%s" % (drawable, hex(u64(system, drawable + 80) if 0 <= drawable < len(system) - 88 else 0)))
    lod = u64(system, drawable + 80) - SYS
    models = u16(system, lod + 8)
    arr = u64(system, lod) - SYS
    print("models=%d arr@0x%X" % (models, arr))
    for i in range(min(models, 4)):
        model = u64(system, arr + 8 * i) - SYS
        print(" model[%d]@0x%X count=%d pal_len=%d pal_ptr=0x%X geoms=%d"
              % (i, model, u16(system, model + 16), u32(system, model + 12),
                 u64(system, model + 32), u16(system, model + 16)))
        print("   head: %s" % system[model:model + 64].hex())
    geoms = 0
    for gi, geom in enumerate(mp.drawable_geometries(system, drawable, 0)):
        geoms += 1
        print(" geom[%d]@0x%X rec=%s" % (gi, geom, system[geom:geom + 32].hex()))
        try:
            b = mp.draw_binding(system, graphics, geom)
            print("   bind: vb=0x%X group=0x%X verts=%d" % (b["vertex_block"], b["meshlet_group"], b["vertices"]))
            blk, end = mp.parse_other_block(graphics, b["vertex_block"])
            grp, gend = mp.parse_group(graphics, b["meshlet_group"])
            print("   block: verts=%d slots=%s" % (blk["vertices"], [(s[0], hex(s[1]), s[2]) for s in blk["slots"]]))
            print("   group: meshlets=%d tris=%d refs=%d span=%d" % (
                grp["meshlets"], grp["triangles"], grp["vertex_refs"], grp["vertex_span"]))
            pos = mp.positions_4240(graphics, blk)
            lo = [min(p[k] for p in pos) for k in range(3)]
            hi = [max(p[k] for p in pos) for k in range(3)]
            print("   bbox: lo=%s hi=%s" % ([round(v, 3) for v in lo], [round(v, 3) for v in hi]))
        except mp.PageError as exc:
            print("   bind FAILED: %s" % exc)
    print("geometries=%d" % geoms)


def mp_ok(system, at):
    return 0 <= at <= len(system) - 8 and SYS <= u64(system, at) < SYS + len(system)


if __name__ == "__main__":
    main()
