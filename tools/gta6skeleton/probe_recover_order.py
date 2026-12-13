#!/usr/bin/env python3
"""Recover the drawable-local bone order: for each local joint index, cost to
every palette bone = mean vertex-to-bone distance over the vertices using it.
A correct order makes the cost matrix near-diagonal after permutation."""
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
names = [byhash[h]["name"] for h in pal]
P = np.array([byhash[h]["world_xyz"] for h in pal])


def sl(sem):
    off, size = fmt[3 * sem], fmt[3 * sem + 1]
    return raw[off:off + size * n].reshape(n, -1)


J = sl(17).astype(int)
W = sl(16).astype(float)
prim = J[:, 0]
used = np.bincount(prim, minlength=len(pal)) > 20
print("used local indices: %d" % used.sum())

cost = np.full((len(pal), len(pal)), np.inf)
for i in np.where(used)[0]:
    v = V[prim == i]
    cost[i] = np.linalg.norm(v[:, None, :] - P[None, :, :], axis=2).mean(0)

idx = np.where(used)[0]
sub = cost[np.ix_(idx, idx)]
print("\nlocal idx -> palette slot (greedy nearest), cost, name:")
for k, i in enumerate(idx):
    j = int(sub[k].argmin())
    print("  %2d -> %2d (%.3f) %-22s | identity slot %-22s (%.3f)" %
          (i, idx[j], sub[k, j], names[idx[j]], names[i], cost[i, i]))

# bijection check: is argmin over the full palette a permutation?
full = cost[np.ix_(idx, np.arange(len(pal)))].argmin(1)
print("\nbijective into full palette: %s (distinct %d/%d)" %
      (len(set(full.tolist())) == len(idx), len(set(full.tolist())), len(idx)))
print("\ntop-3 candidates per local index:")
for k, i in enumerate(idx[:12]):
    order = np.argsort(cost[i])[:3]
    print("  %2d: %s" % (i, ", ".join("%s %.3f" % (names[j], cost[i, j]) for j in order)))
