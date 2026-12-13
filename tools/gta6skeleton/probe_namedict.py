"""Dump the structure of the name/hash dictionary page that holds `ambient_malebody`."""
import mmap
import struct
import sys
import zlib

RPF = r"D:\GTA6WorkSpace\GTA6.Xbox.v1.0.2.1-CYBERLEEK\packs.rpf"
OFF = 0x454E8CA0


def inflate_at(mm, off, cap=1 << 21):
    d = zlib.decompressobj()
    out = d.decompress(mm[off:off + cap]) + d.flush()
    stored = cap - len(d.unused_data) if d.unused_data else cap
    return out, stored


def main():
    fh = open(RPF, "rb")
    mm = mmap.mmap(fh.fileno(), 0, access=mmap.ACCESS_READ)
    b, stored = inflate_at(mm, OFF)
    print("inflated %d, stored %d" % (len(b), stored))
    print("hdr +0x00: %s" % b[:0x40].hex())
    print("slots[0..7] @0x08:", [("%08X/%08X" % struct.unpack_from("<II", b, 0x08 + 8 * i)) for i in range(8)])
    nz = [(i, struct.unpack_from("<II", b, 0x08 + 8 * i)) for i in range(4095)]
    nz = [x for x in nz if x[1] != (0, 0)]
    print("non-empty slots: %d" % len(nz))
    print("first 5 non-empty:", [("%d:%08X/%08X" % (i, a, c)) for i, (a, c) in nz[:5]])
    print("last 3 non-empty:", [("%d:%08X/%08X" % (i, a, c)) for i, (a, c) in nz[-3:]])
    hdr2 = 0x8000
    print("blk2 hdr @0x8000: %s" % b[hdr2:hdr2 + 0x88].hex())
    tail = len(b)
    print("names end guess:", b.find(b"\x00" * 8, 0x8088))
    # find the last printable run
    i = 0x8088
    last = i
    while i < tail:
        if 0x20 <= b[i] < 0x7F or b[i] == 0:
            last = i
        i += 1
    print("last ascii-ish byte at 0x%X of 0x%X" % (last, tail))
    print("after names @0x%X: %s" % (last + 1, b[last + 1:last + 65].hex()))
    print("tail 48: %s" % b[-48:].hex())


if __name__ == "__main__":
    main()
