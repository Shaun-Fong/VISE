"""Rasterise the exported Jason GLB (front + side) to PNG for a visual check."""
from __future__ import annotations

import json
import struct
import sys

import numpy as np
from PIL import Image, ImageDraw


def load_glb(path):
    raw = open(path, "rb").read()
    jl, _ = struct.unpack_from("<II", raw, 12)
    js = json.loads(raw[20 : 20 + jl].decode("utf-8"))
    bl, _ = struct.unpack_from("<II", raw, 20 + jl)
    binbuf = raw[28 + jl : 28 + jl + bl]
    return js, binbuf


def read_accessor(js, binbuf, index):
    acc = js["accessors"][index]
    view = js["bufferViews"][acc["bufferView"]]
    comp = {5120: "b", 5121: "B", 5122: "h", 5123: "H", 5125: "I", 5126: "f"}[acc["componentType"]]
    ncomp = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}[acc["type"]]
    size = struct.calcsize(comp)
    start = view.get("byteOffset", 0) + acc.get("byteOffset", 0)
    count = acc["count"] * ncomp
    arr = np.frombuffer(binbuf, dtype=np.dtype("<" + comp), count=count, offset=start)
    return arr.reshape(acc["count"], ncomp).astype(np.float64)


def main() -> int:
    path, out = sys.argv[1], sys.argv[2]
    js, binbuf = load_glb(path)
    tri_arrays = []
    for mesh in js["meshes"]:
        prim = mesh["primitives"][0]
        pos = read_accessor(js, binbuf, prim["attributes"]["POSITION"])
        idx = read_accessor(js, binbuf, prim["indices"]).astype(np.int64).reshape(-1, 3)
        tri_arrays.append(pos[idx])

    bones = []
    scene_nodes = js["nodes"]
    for node in scene_nodes:
        if "mesh" in node or "children" in node and node.get("name") == "rot":
            continue
        bones.append(node)
    # world transforms for the bone nodes
    by_name = {n["name"]: i for i, n in enumerate(scene_nodes)}
    world = {}

    def local_of(n):
        t = np.array(n.get("translation", [0, 0, 0]), float)
        r = np.array(n.get("rotation", [0, 0, 0, 1]), float)
        x, y, z, w = r
        m = np.eye(4)
        m[:3, :3] = [
            [1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y)],
            [2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x)],
            [2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)],
        ]
        m[:3, 3] = t
        return m

    for i, n in enumerate(scene_nodes):
        for c in n.get("children", []):
            if "_parent" not in scene_nodes[c]:
                scene_nodes[c] = dict(scene_nodes[c], _parent=i)
    pending = list(range(len(scene_nodes)))
    while pending:
        progressed = False
        rest = []
        for i in pending:
            parent = scene_nodes[i].get("_parent")
            if parent is None or parent in world:
                world[i] = local_of(scene_nodes[i]) if parent is None else world[parent] @ local_of(scene_nodes[i])
                progressed = True
            else:
                rest.append(i)
        if not progressed:
            print("unresolved nodes:", rest[:8])
            for i in rest:
                world[i] = local_of(scene_nodes[i])
            break
        pending = rest
    joints = js["skins"][0]["joints"]
    mesh_pts = np.concatenate([t.reshape(-1, 3) for t in tri_arrays])
    mlo, mhi = mesh_pts.min(axis=0), mesh_pts.max(axis=0)
    keep = np.ones(len(mesh_pts), bool)
    # aim/look-target helper bones sit metres away from the body; drop them from
    # the framing so the render actually shows the character
    pts = {}
    guard = (mhi - mlo) * 0.35
    for j in joints:
        p = world[j][:3, 3]
        if np.all(p >= mlo - guard) and np.all(p <= mhi + guard):
            pts[j] = p
    parent_of = {j: scene_nodes[j].get("_parent") for j in joints}

    allpts = np.concatenate([mesh_pts] + [np.array(list(pts.values())).reshape(-1, 3)])
    lo, hi = allpts.min(axis=0), allpts.max(axis=0)
    print("mesh+bone bbox lo=%s hi=%s (bones drawn: %d/%d)" % (np.round(lo, 3), np.round(hi, 3), len(pts), len(joints)))

    views = [("front", 0, 2), ("side", 1, 2)]
    W, H = 620, 900
    canvas = Image.new("RGB", (W * 2, H), (18, 18, 22))
    for vi, (label, ax, az) in enumerate(views):
        img = Image.new("RGB", (W, H), (18, 18, 22))
        draw = ImageDraw.Draw(img)
        pts2d = allpts[:, [ax, az]]
        lo2, hi2 = pts2d.min(axis=0), pts2d.max(axis=0)
        span = max(hi2 - lo2) * 1.08
        cx, cy = (lo2 + hi2) / 2

        def proj(p):
            x = (p[0] - cx) / span * (W * 0.92) + W / 2
            y = H / 2 - (p[1] - cy) / span * (H * 0.92)
            return x, y

        for j, p in pts.items():
            par = parent_of.get(j)
            if par in pts:
                draw.line([proj(pts[par]), proj(pts[j])], fill=(70, 110, 160), width=1)
        for j, p in pts.items():
            x, y = proj(p)
            draw.ellipse([x - 1.4, y - 1.4, x + 1.4, y + 1.4], fill=(120, 200, 255))
        for tris in tri_arrays:
            order = np.argsort(tris[:, :, 1].mean(axis=1))
            for k in order:
                a, b, c = tris[k]
                n = np.cross(b - a, c - a)
                ln = np.linalg.norm(n)
                if ln < 1e-12:
                    continue
                n /= ln
                lam = 0.28 + 0.72 * abs(n[1] * 0.7 + n[0] * 0.4 + n[2] * 0.3)
                col = (int(150 * lam), int(148 * lam), int(142 * lam))
                draw.polygon([proj(a), proj(b), proj(c)], fill=col)
        draw.text((10, 10), f"{label}   x/z scale span={span:.2f}", fill=(230, 230, 230))
        canvas.paste(img, (W * vi, 0))
    canvas.save(out)
    print("wrote", out, canvas.size)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
