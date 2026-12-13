#!/usr/bin/env python3
"""Diagnose whether sem17 really indexes the 51-bone palette in stored order.

Metric: for each vertex, the palette bone nearest to it in bind pose must be one
of the joints the vertex actually references.  A correct mapping scores high;
a shuffled palette scores near zero.
"""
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


def load():
    sk = json.load(open(os.path.join(BASE, STEM + ".skin.json"), encoding="utf-8"))
    m = sk["Meshes"][0]
    raw = np.fromfile(os.path.join(BASE, STEM + ".model_0_geometry_0.vtx.bin"), dtype=np.uint8)
    verts = np.array(
        [[float(x) for x in ln.split()[1:4]]
         for ln in open(os.path.join(BASE, STEM + ".obj"), encoding="utf-8") if ln.startswith("v ")],
        dtype=float)
    rig = json.load(open(RIG, encoding="utf-8"))
    return m, raw, verts, rig


def slot(raw, fmt, sem, n):
    off, size = fmt[3 * sem], fmt[3 * sem + 1]
    if off < 0 or size <= 0:
        return None
    return raw[off:off + size * n]


def main():
    m, raw, V, rig = load()
    fmt = m["FormatSlots"]
    n = m["VertexCount"]
    pal = [int(x, 16) for x in m["Palette"]]
    byhash = {joaat(b["name"]): b for b in rig["bones"]}
    names = [byhash[h]["name"] if h in byhash else "%08X" % h for h in pal]
    P = np.array([byhash[h]["world_xyz"] if h in byhash else [0, 0, 0] for h in pal], float)
    print("verts %d  stride %d  palette %d  matched %d" %
          (n, m["VertexStride"], len(pal), sum(1 for i, h in enumerate(pal) if h in byhash)))
    print("bbox %s .. %s" % (V.min(0).round(3), V.max(0).round(3)))

    near_pal = np.linalg.norm(V[:, None, :] - P[None, :, :], axis=2).argmin(1)
    fullP = np.array([b["world_xyz"] for b in rig["bones"]], float)
    near_full = np.linalg.norm(V[:, None, :] - fullP[None, :, :], axis=2).argmin(1)
    print("expected share of BM_Head %.1f%%  SKEL_Neck0 %.1f%%  FB_Jaw %.1f%%" % (
        100 * (near_pal == names.index("BM_Head")).mean() if "BM_Head" in names else -1,
        100 * (near_pal == names.index("SKEL_Neck0")).mean() if "SKEL_Neck0" in names else -1,
        100 * (near_pal == names.index("FB_Jaw")).mean() if "FB_Jaw" in names else -1))

    for sem in (17, 20, 21, 4, 11, 24, 25, 26, 28):
        if fmt[3 * sem + 1] != 4:
            continue
        j = slot(raw, fmt, sem, n).reshape(n, 4).astype(int)
        agree = (j == near_pal[:, None]).mean()
        anyh = (j == near_pal[:, None]).any(1).mean()
        # does it index the full 560-bone array instead?
        agree_full = ((j == near_full[:, None]).mean(), (j == near_full[:, None]).any(1).mean())
        print("sem %2d max %3d | pal: all %.3f any %.3f | full560: all %.3f any %.3f" %
              (sem, j.max(), agree, anyh, agree_full[0], agree_full[1]))

    J = slot(raw, fmt, 17, n).reshape(n, 4).astype(int)
    W = slot(raw, fmt, 16, n).reshape(n, 4).astype(float)
    share = np.zeros(len(pal))
    np.add.at(share, J.ravel(), W.ravel())
    tot = share.sum()
    print("\ntop weighted bones (sem16/sem17, stored palette order):")
    for k in np.argsort(-share)[:10]:
        print("  %-24s %5.1f%%" % (names[k], 100 * share[k] / tot))
    print("\ntop bones by vertex count as nearest (expected):")
    cnt = np.bincount(near_pal, minlength=len(pal))
    for k in np.argsort(-cnt)[:10]:
        print("  %-24s %5.1f%%" % (names[k], 100 * cnt[k] / n))


if __name__ == "__main__":
    sys.exit(main())
