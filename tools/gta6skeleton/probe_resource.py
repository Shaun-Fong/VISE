"""Walk a resource's page chain backwards from a known page, then look for a fragment header."""
import mmap
import struct
import sys
import zlib

sys.path.insert(0, r"D:\GTA6WorkSpace\VISE\tools\gta6skeleton")

RPF = r"D:\GTA6WorkSpace\GTA6.Xbox.v1.0.2.1-CYBERLEEK\packs.rpf"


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


def chain_backward(mm, end_off, window=0x40000):
    """Pages that finish exactly at `end_off`, newest first."""
    chain = []
    cur = end_off
    for _ in range(8):
        found = None
        lo = max(0, cur - window)
        for off in range((cur - 4) & ~0xF, lo, -16):
            out, stored = inflate_at(mm, off)
            if out is not None and off + stored == cur and len(out) in (0x10000, 0x20000):
                found = (off, stored, out)
                break
        if not found:
            break
        chain.append(found)
        cur = found[0]
    chain.reverse()
    return chain, cur


def main():
    off = int(sys.argv[1], 0) if len(sys.argv) > 1 else 0x454E8CA0
    fh = open(RPF, "rb")
    mm = mmap.mmap(fh.fileno(), 0, access=mmap.ACCESS_READ)
    out, stored = inflate_at(mm, off)
    print("page at 0x%08X: inflated %s stored %s" % (off, len(out) if out else None, stored))
    chain, start = chain_backward(mm, off)
    print("preceding pages: %d, resource start 0x%08X" % (len(chain), start))
    pages = chain + [(off, stored, out)]
    for i, (o, st, p) in enumerate(pages):
        print("  page %d @0x%08X stored=%6d inflated=%6d  %s" % (
            i, o, st, len(p), p[:24].hex()))
    blob = b"".join(p for _, _, p in pages)
    print("concat %d bytes" % len(blob))
    for magic in (b"B@\x00\x00", b"c0\x00\x00"):
        idx, hits = 0, []
        while len(hits) < 8:
            j = blob.find(magic, idx)
            if j < 0:
                break
            hits.append(j)
            idx = j + 1
        print("  %s -> %s" % (magic.hex(), ["0x%X" % h for h in hits]))
    print("first words:", ["0x%08X" % struct.unpack_from("<I", blob, 4 * i)[0] for i in range(12)])
    print("u16@0x30..:", [struct.unpack_from("<H", blob, 0x30 + 2 * i)[0] for i in range(4)])


if __name__ == "__main__":
    main()
