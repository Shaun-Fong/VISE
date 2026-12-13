"""Diagnose the exported GLB: check the quaternion order used for bone rotations
and whether the skin's rest pose is the identity (i.e. inverse bind matrices are
consistent with the joint node transforms).

Run:  python check_skin.py out/jason_malebody.json out/jason_model.glb
"""
from __future__ import annotations

import json
import struct
import sys

import numpy as np


def quat_mat(q, order):
    if order == "xyzw":
        x, y, z, w = q
    else:  # wxyz
        w, x, y, z = q
    n = x * x + y * y + z * z + w * w
    s = 2.0 / n if n else 0.0
    return np.array([
        [1 - s * (y * y + z * z), s * (x * y - w * z), s * (x * z + w * y)],
        [s * (x * y + w * z), 1 - s * (x * x + z * z), s * (y * z - w * x)],
        [s * (x * z - w * y), s * (y * z + w * x), 1 - s * (x * x + y * y)],
    ])


def world_matrices(bones, order):
    out = [np.eye(4)] * len(bones)
    for b in bones:
        m = np.eye(4)
        m[:3, :3] = quat_mat(np.array(b["r"], float), order) @ np.diag(np.array(b["s"], float))
        m[:3, 3] = np.array(b["t"], float)
        p = b["parent"]
        out[b["i"]] = m if p < 0 else out[p] @ m
    return np.array(out)


def load_glb(path):
    raw = open(path, "rb").read()
    jl, _ = struct.unpack_from("<II", raw, 12)
    js = json.loads(raw[20 : 20 + jl].decode("utf-8"))
    bl, _ = struct.unpack_from("<II", raw, 20 + jl)
    return js, raw[28 + jl : 28 + jl + bl]


def accessor(js, binbuf, index, dtype):
    a = js["accessors"][index]
    v = js["bufferViews"][a["bufferView"]]
    ncomp = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}[a["type"]]
    arr = np.frombuffer(binbuf, dtype=dtype, count=a["count"] * ncomp, offset=v.get("byteOffset", 0))
    return arr.reshape(a["count"], ncomp)


def main() -> int:
    rig = json.load(open(sys.argv[1], encoding="utf-8"))
    bones = rig["bones"]
    truth = np.array([b["world_xyz"] for b in bones], dtype=np.float64)

    print("== quaternion order check against extracted world_xyz ==")
    for order in ("xyzw", "wxyz"):
        w = world_matrices(bones, order)
        err = np.linalg.norm(w[:, :3, 3] - truth, axis=1)
        print("  %-4s mean=%.4f  median=%.4f  max=%.4f m" % (order, err.mean(), np.median(err), err.max()))

    js, binbuf = load_glb(sys.argv[2])
    raw_ibm = accessor(js, binbuf, js["skins"][0]["inverseBindMatrices"], "<f4").reshape(-1, 4, 4).astype(np.float64)
    # glTF MAT4 is column-major, so the usable matrix is the transpose of the
    # file order; the row-major reading is what a naive reader would produce.
    ibm = np.transpose(raw_ibm, (0, 2, 1))
    ibm_naive = raw_ibm
    nodes = js["nodes"]
    parents = {}
    for i, n in enumerate(nodes):
        for c in n.get("children", []):
            parents[c] = i

    print("== rest pose check: joint_global @ ibm should be identity ==")
    for label, matrix in (("column-major (correct)", ibm), ("row-major (naive)", ibm_naive)):
        glob = {}
        pending = list(range(len(nodes)))
        while pending:
            rest = []
            for i in pending:
                n = nodes[i]
                m = np.eye(4)
                if "rotation" in n:
                    m[:3, :3] = quat_mat(np.array(n["rotation"], float), "xyzw") @ np.diag(np.array(n.get("scale", [1, 1, 1]), float))
                if "translation" in n:
                    m[:3, 3] = np.array(n["translation"], float)
                p = parents.get(i)
                if p is None or p in glob:
                    glob[i] = m if p is None else glob[p] @ m
                else:
                    rest.append(i)
            pending = rest
        worst = 0.0
        for k, j in enumerate(js["skins"][0]["joints"]):
            prod = glob[j] @ matrix[k]
            worst = max(worst, np.abs(prod - np.eye(4)).max())
        print("  %-22s max |joint*ibm - I| = %.6f" % (label, worst))

    print("== joined rest position error (what Blender will show) ==")
    for label, matrix in (("column-major", ibm), ("row-major", ibm_naive)):
        glob = {}
        pending = list(range(len(nodes)))
        while pending:
            rest = []
            for i in pending:
                n = nodes[i]
                m = np.eye(4)
                if "rotation" in n:
                    m[:3, :3] = quat_mat(np.array(n["rotation"], float), "xyzw") @ np.diag(np.array(n.get("scale", [1, 1, 1]), float))
                if "translation" in n:
                    m[:3, 3] = np.array(n["translation"], float)
                p = parents.get(i)
                if p is None or p in glob:
                    glob[i] = m if p is None else glob[p] @ m
                else:
                    rest.append(i)
            pending = rest
        joint_mats = np.array([glob[j] @ matrix[k] for k, j in enumerate(js["skins"][0]["joints"])])
        for mesh in js["meshes"][:2]:
            p = mesh["primitives"][0]
            pos = accessor(js, binbuf, p["attributes"]["POSITION"], "<f4").astype(np.float64)
            j = accessor(js, binbuf, p["attributes"]["JOINTS_0"], "<u2").astype(np.int64)
            w = accessor(js, binbuf, p["attributes"]["WEIGHTS_0"], "<f4").astype(np.float64)
            skinned = np.zeros_like(pos)
            for c in range(4):
                m = joint_mats[j[:, c]]
                v = np.concatenate([pos, np.ones((len(pos), 1))], axis=1)
                skinned += w[:, c : c + 1] * np.einsum("nij,nj->ni", m, v)[:, :3]
            d = np.linalg.norm(skinned - pos, axis=1)
            print("  %-13s %-16s mean=%.4f max=%.4f m" % (label, mesh["name"], d.mean(), d.max()))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
