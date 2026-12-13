#!/usr/bin/env python3
"""Look for a per-drawable bone table: a run of u32 hashes whose SET equals the
model palette set but whose ORDER differs from the hash-sorted model palette."""
import json
import os
import struct
import zlib

import numpy as np

BASE = r"D:\GTA6WorkSpace\VISE\out\rpf9_lucia_full\packs\models"
STEM = "cs_lucia_head_fr1_lat_000_y_full.#dr_at_0000000061B29010_child_00000440"
PACK = r"D:\GTA6WorkSpace\GTA6.Xbox.v1.0.2.1-CYBERLEEK\packs.rpf"
CEN = 0x61B29010
WIN = 0x300000

sk = json.load(open(os.path.join(BASE, STEM + ".skin.json"), encoding="utf-8"))["Meshes"][0]
pal = [int(x, 16) for x in sk["Palette"]]
pset = set(pal)
print("palette %d sorted=%s" % (len(pal), pal == sorted(pal)))

with open(PACK, "rb") as f:
    f.seek(CEN - WIN)
    data = f.read(2 * WIN)
print("window %08X..%08X  %d bytes" % (CEN - WIN, CEN + WIN, len(data)))

hits = 0
best = []
for off in range(0, len(data) - 64, 4096):
    blk = data[off:off + 64]
    if not blk[:4] == b"\x00\x00\x00\x00" or blk[4] not in (0x78, 0x58):
        continue
    try:
        out = zlib.decompress(blk + data[off + 64:off + 64 + 8 * 1024 * 1024])
    except zlib.error:
        continue
    a = np.frombuffer(out, dtype="<u4")
    inpal = np.fromiter((int(x) in pset for x in a), dtype=bool, count=len(a))
    i = 0
    while i < len(a):
        if inpal[i]:
            j = i
            while j < len(a) and inpal[j]:
                j += 1
            if j - i >= 40:
                run = a[i:j]
                uniq = list(dict.fromkeys(int(x) for x in run))
                if len(uniq) >= 40:
                    hits += 1
                    best.append((j - i, len(uniq), off, run.tolist()))
            i = j
        else:
            i += 1
best.sort(reverse=True)
print("runs found: %d" % hits)
for ln, unq, off, run in best[:6]:
    print("\nrun %d (unique %d) at file+%08X sorted=%s" % (ln, unq, CEN - WIN + off, run == sorted(run)))
    print("  first: %s" % ["%08X" % x for x in run[:12]])
    print("  model palette: %s" % ["%08X" % x for x in pal[:12]])

