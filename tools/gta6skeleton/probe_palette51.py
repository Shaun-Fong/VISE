#!/usr/bin/env python3
"""Print the head drawable's 51-bone palette and test whether a bijective
relabeling can explain the vertex joint indices (Hungarian assignment)."""
import json
import os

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


sk = json.load(open(os.path.join(BASE, STEM + ".skin.json"), encoding="utf-8"))["Meshes"][0]
raw = np.fromfile(os.path.join(BASE, STEM + ".model_0_geometry_0.vtx.bin"), dtype=np.uint8)
V = np.array([[float(x) for x in ln.split()[1:4]]
              for ln in open(os.path.join(BASE, STEM + ".obj"), encoding="utf-8") if ln.startswith("v ")])
rig = json.load(open(RIG, encoding="utf-8"))
fmt, n = sk["FormatSlots"], sk["VertexCount"]
pal = [int(x, 16) for x in sk["Palette"]]
byhash = {joaat(b["name"]): b for b in rig["bones"]}
print("palette %d entries:" % len(pal))
for i, h in enumerate(pal):
    print("  %2d %-26s %s" % (i, byhash[h]["name"] if h in byhash else "?", "MATCH" if h in byhash else "MISSING"))

for nm in ("SKEL_Head", "BM_Head", "FB_Jaw", "FB_L_Eye", "OH_L_Eyeline01"):
    b = next((x for x in rig["bones"] if x["name"] == nm), None)
    print("%-16s rig=%s hash=%08X inPalette=%s" % (
        nm, bool(b), joaat(nm), joaat(nm) in pal))


def sl(sem):
    off, size = fmt[3 * sem], fmt[3 * sem + 1]
    return raw[off:off + size * n].reshape(n, -1)


J = sl(17)[:, 0].astype(int)
W = sl(16).astype(float)
cnt = np.bincount(J, minlength=len(pal))
C = np.zeros((len(pal), 3))
np.add.at(C, J, V)
C /= np.maximum(cnt, 1)[:, None]
P = np.array([byhash[h]["world_xyz"] if h in byhash else [0, 0, 0] for h in pal])
D = np.linalg.norm(C[:, None, :] - P[None, :, :], axis=2)
used = cnt > 5
try:
    from scipy.optimize import linear_sum_assignment
    r, c = linear_sum_assignment(D[used])
    idx = np.where(used)[0]
    d = D[used][r, c]
    print("\nhungarian over %d used indices: mean %.3f median %.3f max %.3f" %
          (used.sum(), d.mean(), np.median(d), d.max()))
    for k in range(min(8, len(r))):
        i = idx[r[k]]
        print("  idx %2d (%5d v) -> %-24s %.3f" % (i, cnt[i], byhash[pal[c[k]]]["name"], d[k]))
except ImportError:
    print("\nscipy not available; best-per-index distances:")
    for i in np.argsort(-cnt)[:8]:
        j = int(np.argmin(D[i]))
        print("  idx %2d -> %-24s %.3f" % (i, byhash[pal[j]]["name"], D[i, j]))
