"""Map every zlib page around one fragment and resolve its system-space pointers."""
import mmap
import struct
import sys

sys.path.insert(0, r"D:\GTA6WorkSpace\VISE\tools\gta6skeleton")
import gta6_rig as G

RPF = r"D:\GTA6WorkSpace\GTA6.Xbox.v1.0.2.1-CYBERLEEK\packs.rpf"
OFF = 0x454E8CA0
WINDOW = 0x60000


def u32(b, o):
    return struct.unpack_from("<I", b, o)[0]


f = open(RPF, "rb")
mm = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)

pages = []
pos = OFF
while pos < OFF + WINDOW:
    p, stored = G.inflate_stream(mm, pos)
    if p:
        pages.append((pos, stored, p))
        pos += stored
        continue
    pos += 16

print("pages: %d, total inflated %d" % (len(pages), sum(len(p) for _, _, p in pages)))
for i, (off, stored, p) in enumerate(pages):
    print("  %2d @0x%08X +0x%05X stored=%6d inflated=%6d  %s" % (
        i, off, off - OFF, stored, len(p), p[:12].hex()))

blob = b"".join(p for _, _, p in pages)
print("\nconcat %d bytes" % len(blob))


def resolve(ptr):
    kind = ptr >> 28
    off = ptr & 0x0FFFFFFF
    return kind, off, blob[off:off + 0x40] if off < len(blob) else b""


for label, off in (("+0x08", 0x08), ("+0x10", 0x10), ("+0x18", 0x18), ("+0x20", 0x20), ("+0x28", 0x28)):
    raw = u32(pages[0][2], off)
    print("%s raw 0x%08X ->" % (label, raw))
    for cand in (raw, struct.unpack("<I", struct.pack(">I", raw))[0]):
        if cand >> 28 in (5, 6):
            kind, o, data = resolve(cand)
            print("    as 0x%08X (kind %d, off %d): %s" % (cand, kind, o, data.hex()))
            if data:
                print("      words:", ["0x%08X" % u32(data, 4 * i) for i in range(min(8, len(data) // 4))])

for magic in (b"B@\x00\x00", b"c0\x00\x00"):
    idx, hits = 0, []
    while len(hits) < 6:
        j = blob.find(magic, idx)
        if j < 0:
            break
        hits.append(j)
        idx = j + 1
    print("magic %s -> %s" % (magic.hex(), ["0x%X" % h for h in hits]))
