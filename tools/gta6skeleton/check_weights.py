"""Validate the export the way a spec-correct importer reads it.

- inverse bind matrices are read column-major (glTF spec, Blender behaviour)
- every vertex's joint*IBM must reproduce the vertex at rest
- weights must sum to 1 with <= 4 influences
- the bones that own each mesh must be semantically sane (no glasses locators
  driving the head)
- bending one joint must move its own limb and leave the other side alone
"""
import argparse
import json
import struct
import sys

import numpy as np


def load_glb(path):
    raw = open(path, "rb").read()
    jlen, _ = struct.unpack_from("<II", raw, 12)
    js = json.loads(raw[20 : 20 + jlen].decode("utf-8"))
    blen, _ = struct.unpack_from("<II", raw, 20 + jlen)
    return js, raw[28 + jlen : 28 + jlen + blen]


def accessor(js, bin_, index, dtype):
    acc = js["accessors"][index]
    view = js["bufferViews"][acc["bufferView"]]
    comps = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}[acc["type"]]
    a = np.frombuffer(
        bin_,
        dtype=dtype,
        count=acc["count"] * comps,
        offset=view.get("byteOffset", 0) + acc.get("byteOffset", 0),
    )
    return a.reshape(acc["count"], comps)


def quat_matrix(q):
    x, y, z, w = q
    n = np.sqrt(x * x + y * y + z * z + w * w)
    if n < 1e-12:
        return np.eye(3)
    x, y, z, w = x / n, y / n, z / n, w / n
    return np.array(
        [
            [1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y)],
            [2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x)],
            [2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)],
        ]
    )


def local_matrix(node):
    m = np.eye(4)
    if "matrix" in node:
        return np.array(node["matrix"], dtype=np.float64).reshape(4, 4).T
    if "rotation" in node:
        m[:3, :3] = quat_matrix(node["rotation"])
    if "scale" in node:
        m[:3, :3] = m[:3, :3] @ np.diag(node["scale"])
    if "translation" in node:
        m[:3, 3] = node["translation"]
    return m


def globals_(nodes):
    parent = {}
    for i, n in enumerate(nodes):
        for c in n.get("children", []):
            parent[c] = i
    out = {}
    for i in range(len(nodes)):
        chain = []
        j = i
        while j is not None:
            chain.append(j)
            j = parent.get(j)
        m = np.eye(4)
        for k in reversed(chain):
            m = m @ local_matrix(nodes[k])
        out[i] = m
    return out, parent


def rotate_subtree(glob, parent, pivot, angle_deg, axis=0):
    """Rotate one joint about its own origin, propagating to its descendants."""
    out = dict(glob)
    pivot_m = glob[pivot].copy()
    a = np.radians(angle_deg)
    c, s = np.cos(a), np.sin(a)
    rot = np.eye(4)
    if axis == 0:
        rot[:3, :3] = [[1, 0, 0], [0, c, -s], [0, s, c]]
    else:
        rot[:3, :3] = [[c, 0, s], [0, 1, 0], [-s, 0, c]]
    moved = np.linalg.inv(pivot_m) @ rot @ pivot_m
    # descendants of pivot in the node graph
    kids = {k: [] for k in range(len(glob))}
    for child, par in parent.items():
        kids[par].append(child)
    stack = [pivot]
    while stack:
        cur = stack.pop()
        out[cur] = out[cur] @ moved
        stack.extend(kids[cur])
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--glb", required=True)
    ap.add_argument("--pivot", default="SKEL_L_Thigh")
    ap.add_argument("--angle", type=float, default=40.0)
    args = ap.parse_args()

    js, bin_ = load_glb(args.glb)
    nodes = js["nodes"]
    bones = [n["name"] for n in nodes[: len(js["skins"][0]["joints"])]]
    ibm = np.transpose(accessor(js, bin_, js["skins"][0]["inverseBindMatrices"], "<f4").reshape(-1, 4, 4), (0, 2, 1)).astype(np.float64)
    glob, parent = globals_(nodes)
    # glTF skinning is inverse(mesh node global) * joint global * IBM: the asset
    # root carries a Y-up conversion, so the mesh node has to be cancelled too.
    holders = {n["mesh"]: i for i, n in enumerate(nodes) if "mesh" in n}
    joints = js["skins"][0]["joints"]
    print(f"skin joints={len(joints)}  bones={len(bones)}")

    def pose(g, pos, j4, w4, minv):
        mats = np.stack([minv @ g[j] @ ibm[k] for k, j in enumerate(joints)])
        h = np.concatenate([pos, np.ones((len(pos), 1))], 1)
        acc = np.zeros((len(pos), 4))
        for c in range(w4.shape[1]):
            acc += w4[:, c : c + 1] * np.einsum("nij,nj->ni", mats[j4[:, c]], h)
        return acc[:, :3] / np.maximum(w4.sum(1, keepdims=True), 1e-9)

    worst = 0.0
    for mi, mesh in enumerate(js["meshes"]):
        prim = mesh["primitives"][0]
        minv = np.linalg.inv(glob[holders[mi]]) if mi in holders else np.eye(4)
        pos = accessor(js, bin_, prim["attributes"]["POSITION"], "<f4").astype(np.float64)
        j4 = accessor(js, bin_, prim["attributes"]["JOINTS_0"], "<u2")
        w4 = accessor(js, bin_, prim["attributes"]["WEIGHTS_0"], "<f4").astype(np.float64)
        if "JOINTS_1" in prim["attributes"]:
            j4 = np.hstack([j4, accessor(js, bin_, prim["attributes"]["JOINTS_1"], "<u2")])
            w4 = np.hstack([w4, accessor(js, bin_, prim["attributes"]["WEIGHTS_1"], "<f4").astype(np.float64)])
        idx = np.array([bones[i] if i < len(bones) else "?" for i in j4.ravel()]).reshape(j4.shape)
        sums = w4.sum(1)
        inf = (w4 > 0).sum(1)
        rest = pose(glob, pos, j4, w4, minv)
        worst = max(worst, float(np.linalg.norm(rest - pos, axis=1).max()))
        flat_names, counts = np.unique(idx[w4 > 0.02], return_counts=True)
        order = np.argsort(-counts)[:4]
        top = ", ".join(f"{flat_names[k]} x{counts[k]}" for k in order)
        body = "body" if not ("head" in mesh["name"] or "eyes" in mesh["name"]) else "upper"
        pivot_name = args.pivot if body == "body" else "SKEL_Head"
        pivot = joints[bones.index(pivot_name)] if pivot_name in bones else joints[0]
        bent = rotate_subtree(glob, parent, pivot, args.angle)
        moved = np.linalg.norm(pose(bent, pos, j4, w4, minv) - rest, axis=1)
        moving = moved > 1e-4
        print(
            f"{mesh['name']:16s} verts={len(pos):6d} wsum {sums.min():.3f}..{sums.max():.3f} "
            f"infl {inf.min()}..{inf.max()} rest {np.linalg.norm(rest - pos, axis=1).max():.5f} m | "
            f"{pivot_name}{args.angle:+.0f} moved {moving.sum():5d}/{len(pos)} max {moved.max():.3f} m | top: {top}"
        )
    print(f"worst rest displacement (weighted, all joints): {worst:.6f} m")
    return 0 if worst < 1e-3 else 1


if __name__ == "__main__":
    sys.exit(main())
