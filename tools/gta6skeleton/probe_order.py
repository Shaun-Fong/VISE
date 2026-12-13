#!/usr/bin/env python3
"""Which ordering turns index -> palette slot?  Score = distance between each
index's weighted vertex centroid and the candidate bone's bind position."""
import json
import os
import sys

import numpy as np

BASE = r"D:\GTA6WorkSpace\VISE\out\rpf9_lucia_full\packs\models"
STEM = "cs_lucia_head_fr1_lat_000_y_full.#dr_at_0000000061B29010_child_00000440"
RIG = r"D:\GTA6WorkSpace\VISE\out\jason_malebody.json"


def joaat(name):
    h = 0
    for ch in name.lower().encode("utf-8"):
        h = (h + ch) & 0xFFFFFFFF
        h = (h + (h << 10)) & 0xFFFFFFFF
        h ^= h >> 6
    h = (h + (h << 3)) & 0xFFFFFFFF
    h ^= h >> 11
    h = (h + (h << 15)) & 0xFFFFFFFF
    return h & 0xFFFFFFFF


m = json.load(open(os.path.join(BASE, STEM + ".skin.json"), encoding="utf-8"))["Meshes"][0]
raw = np.fromfile(os.path.join(BASE, STEM + ".model_0_geometry_0.vtx.bin"), dtype=np.uint8)
V = np.array([[float(x) for x in ln.split()[1:4]]
              for ln in open(os.path.join(BASE, STEM + ".obj"), encoding="utf-8") if ln.startswith("v ")])
rig = json.load(open(RIG, encoding="utf-8"))
fmt, n = m["FormatSlots"], m["VertexCount"]
pal = [int(x, 16) for x in m["Palette"]]
byhash = {joaat(b["name"]): b for b in rig["bones"]}
ptab = np.array([[0.0, 0.0, 0.0] if h not in byhash else byhash[h]["world_xyz"] for h in pal])
ridx = np.array([-1 if h not in byhash else i for i, b in enumerate(rig["bones"])
                 for h in [joaat(b["name"])]])
hash_order = np.array(sorted(range(len(pal)), key=lambda i: pal[i]))


def sl(sem):
    off, size = fmt[3 * sem], fmt[3 * sem + 1]
    return raw[off:off + size * n].reshape(n, -1)


def score(perm, meant="mean"):
    """perm[i] = palette slot used for local index i."""
    J = sl(17)[:, 0].astype(int)
    C = np.zeros((len(perm), 3))
    cnt = np.bincount(sl(17)[:, 0].astype(int), minlength=len(perm))
    np.add.at(C, J, V)
    C /= np.maximum(cnt, 1)[:, None]
    ok = cnt > 5
    d = np.linalg.norm(C[ok] - ptab[perm][ok], axis=1)
    return float(np.mean(d)), float(np.median(d)), int(ok.sum())


print("identity   %s" % (score(np.arange(len(pal))),))
print("hashsorted %s" % (score(hash_order),))
order_by_rig = np.array(sorted(range(len(pal)), key=lambda i: (ridx[i] if ridx[i] >= 0 else 999)))
print("rigsorted  %s" % (score(order_by_rig),))

# per-index detail for the identity ordering: centroid vs bone
J = sl(17)[:, 0].astype(int)
cnt = np.bincount(J, minlength=51)
C = np.zeros((51, 3))
np.add.at(C, J, V)
C /= np.maximum(cnt, 1)[:, None]
names = [byhash[h]["name"] if h in byhash else "%08X" % h for h in pal]
print("\nidx cnt  centroid                bone@                    dist  name")
for i in np.argsort(-cnt)[:16]:
    print("%3d %5d %s %s %7.3f %s" % (i, cnt[i], C[i].round(3), ptab[i].round(3),
                                      np.linalg.norm(C[i] - ptab[i]), names[i]))
