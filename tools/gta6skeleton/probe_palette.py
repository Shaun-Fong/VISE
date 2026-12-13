"""Find sorted joaat32 palette arrays (bones of our skeleton) inside the inflated pages of an archive."""
import json
import mmap
import os
import struct
import sys
import zlib

PAGE = 4096
SYS = 0x50000000
RIG = r"D:\GTA6WorkSpace\VISE\out\jason_malebody.json"


def inflate_at(mm, off, cap=4 * PAGE):
    d = zlib.decompressobj()
    try:
        out = d.decompress(mm[off:off + cap]) + d.flush()
    except zlib.error:
        return None
    return out if d.eof else None


def main():
    archive = sys.argv[1]
    rig = json.load(open(RIG, encoding="utf-8"))
    bones = {int(b["hash"], 16): b["name"] for b in rig["bones"]}
    hashes = set(bones)
    # rarest-looking bones: fingers/toes/teeth
    probes = [h for h, n in bones.items() if any(k in n for k in ("Toe", "Teeth", "Finger", "Eye"))][:60]
    size = os.path.getsize(archive)
    fh = open(archive, "rb")
    mm = mmap.mmap(fh.fileno(), 0, access=mmap.ACCESS_READ)
    pages = hits = 0
    found = []
    for page in range(0, size - PAGE - 16, PAGE):
        at = page + 16
        if mm[page:at] != b"\x00" * 16 or mm[at] != 0x78:
            continue
        data = inflate_at(mm, at)
        if data is None or len(data) < 4096:
            continue
        pages += 1
        for h in probes:
            pat = struct.pack("<I", h)
            idx = data.find(pat)
            while idx >= 0:
                if idx % 4 == 0:
                    start = idx
                    while start >= 4 and struct.unpack_from("<I", data, start - 4)[0] in hashes:
                        start -= 4
                    end = idx
                    while end + 4 <= len(data) and struct.unpack_from("<I", data, end + 4)[0] in hashes:
                        end += 4
                    n = (end - start) // 4 + 1
                    if n >= 16:
                        run = struct.unpack_from("<%dI" % n, data, start)
                        if all(run[i] < run[i + 1] for i in range(n - 1)):
                            found.append((at, start, n, [bones.get(v, "?") for v in run[:4]]))
                            hits += 1
                idx = data.find(pat, idx + 4)
    print("pages inflated=%d palette runs=%d" % (pages, hits))
    seen = set()
    for at, start, n, names in found:
        if (at, start) in seen:
            continue
        seen.add((at, start))
        print("  res=0x%08X run@+0x%X len=%d first=%s" % (at, start, n, names))


if __name__ == "__main__":
    main()
