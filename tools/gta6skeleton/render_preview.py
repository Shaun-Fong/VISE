"""Rasterise a skinned GLB (front + side) to a PNG preview.

Usage: render_preview.py <model.glb> <out.png> [title]
"""
from __future__ import annotations

import json
import struct
import sys

import numpy as np
from PIL import Image, ImageDraw

BG = (18, 18, 22)


def load_glb(path):
    data = open(path, "rb").read()
    if data[:4] != b"glTF":
        raise SystemExit(f"{path}: not a GLB")
    off, js, bn = 12, None, b""
    while off < len(data):
        ln, ty = struct.unpack_from("<II", data, off)
        off += 8
        chunk = data[off:off + ln]
        off += ln
        if ty == 0x4E4F534A:
            js = json.loads(chunk)
        elif ty == 0x004E4942:
            bn = chunk
    return js, bn


def read_accessor(js, bn, index):
    a = js["accessors"][index]
    bv = js["bufferViews"][a["bufferView"]]
    width = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}[a["type"]]
    code = {5126: "<f4", 5125: "<u4", 5123: "<u2", 5121: "<u1", 5122: "<i2"}[a["componentType"]]
    base = bv.get("byteOffset", 0) + a.get("byteOffset", 0)
    raw = np.frombuffer(bn, dtype=code, count=a["count"] * width, offset=base)
    return raw.reshape(a["count"], width) if width > 1 else raw


def quat_matrix(r, t, s):
    x, y, z, w = (float(v) for v in r)
    n = x * x + y * y + z * z + w * w
    if n < 1e-12:
        return np.eye(4)
    k = 2.0 / n
    m = np.eye(4)
    m[:3, :3] = [
        [1 - k * (y * y + z * z), k * (x * y - w * z), k * (x * z + w * y)],
        [k * (x * y + w * z), 1 - k * (x * x + z * z), k * (y * z - w * x)],
        [k * (x * z - w * y), k * (y * z + w * x), 1 - k * (x * x + y * y)],
    ] @ np.diag([float(v) for v in s])
    m[:3, 3] = [float(v) for v in t]
    return m


def world_matrices(js):
    nodes = js["nodes"]
    parent = {}
    for i, n in enumerate(nodes):
        for c in n.get("children", []):
            parent[c] = i
    world = {}

    def resolve(i, depth=0):
        if i in world:
            return world[i]
        n = nodes[i]
        local = quat_matrix(n.get("rotation", [0, 0, 0, 1]), n.get("translation", [0, 0, 0]),
                            n.get("scale", [1, 1, 1]))
        world[i] = local if i not in parent else resolve(parent[i], depth + 1) @ local
        return world[i]

    for i in range(len(nodes)):
        resolve(i)
    return world, parent


def main() -> int:
    glb, out = sys.argv[1], sys.argv[2]
    title = sys.argv[3] if len(sys.argv) > 3 else ""
    js, bn = load_glb(glb)
    world, parent = world_matrices(js)

    tris_world = []
    for mi, mesh in enumerate(js["meshes"]):
        holder = next((i for i, n in enumerate(js["nodes"]) if n.get("mesh") == mi), None)
        xform = world[holder] if holder is not None else np.eye(4)
        for prim in mesh["primitives"]:
            pos = read_accessor(js, bn, prim["attributes"]["POSITION"]).astype(np.float64)
            idx = read_accessor(js, bn, prim["indices"]).astype(np.int64).reshape(-1, 3)
            pts = pos[idx].reshape(-1, 3)
            pts = (xform[:3, :3] @ pts.T).T + xform[:3, 3]
            tris_world.append(pts.reshape(-1, 3, 3))
    if not tris_world:
        raise SystemExit("no mesh primitives")
    mesh_pts = np.concatenate([t.reshape(-1, 3) for t in tris_world])
    mlo, mhi = mesh_pts.min(axis=0), mesh_pts.max(axis=0)
    guard = (mhi - mlo) * 0.35

    joints = js["skins"][0]["joints"] if js.get("skins") else []
    bone_pts = {}
    for j in joints:
        p = (world[j] @ np.array([0.0, 0.0, 0.0, 1.0]))[:3]
        if np.all(np.isfinite(p)) and np.all(p >= mlo - guard) and np.all(p <= mhi + guard):
            bone_pts[j] = p
    print(f"verts={len(mesh_pts)} tris={sum(len(t) for t in tris_world)} bones drawn={len(bone_pts)}/{len(joints)}")

    allpts = np.concatenate([mesh_pts] + ([np.array(list(bone_pts.values()))] if bone_pts else []))
    W, H = 640, 900
    canvas = Image.new("RGB", (W * 2, H), BG)
    for vi, (label, ax) in enumerate((("front", 0), ("side", 2))):
        img = Image.new("RGB", (W, H), BG)
        draw = ImageDraw.Draw(img)
        plane = allpts[:, [ax, 1]]
        lo, hi = plane.min(axis=0), plane.max(axis=0)
        span = float(max(hi - lo)) * 1.10
        if not np.isfinite(span) or span <= 0:
            raise SystemExit("degenerate bounds")
        cx, cy = (lo + hi) / 2.0

        def proj(p):
            return (int((p[0] - cx) / span * (W * 0.9) + W / 2),
                    int(H / 2 - (p[1] - cy) / span * (H * 0.9)))

        for j, p in bone_pts.items():
            par = parent.get(j)
            if par in bone_pts:
                draw.line([proj(bone_pts[par]), proj(p)], fill=(58, 96, 150), width=1)
        for j, p in bone_pts.items():
            x, y = proj(p)
            draw.ellipse([x - 2, y - 2, x + 2, y + 2], fill=(120, 200, 255))

        light = np.array([0.35, -0.55, 0.75])
        light /= np.linalg.norm(light)
        order = np.concatenate([np.argsort(t[:, :, 2].mean(axis=1)) for t in tris_world])
        flat_tris = np.concatenate(tris_world)
        for k in order:
            a, b, c = flat_tris[k]
            n = np.cross(b - a, c - a)
            ln = np.linalg.norm(n)
            if ln < 1e-14:
                continue
            lam = 0.22 + 0.78 * abs(float(n / ln @ light))
            col = (int(196 * lam), int(178 * lam), int(166 * lam))
            draw.polygon([proj(a), proj(b), proj(c)], fill=col)
        if title:
            draw.text((12, 10), f"{title}  {label}", fill=(235, 235, 235))
        else:
            draw.text((12, 10), label, fill=(235, 235, 235))
        canvas.paste(img, (W * vi, 0))
    canvas.save(out)
    ink = np.asarray(canvas).any(axis=2)
    print(f"wrote {out} {canvas.size}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
