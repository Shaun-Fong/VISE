"""Export Lucia's head drawable with the game's own skin weights.

Inputs
  --rig    out/jason_malebody.json        bone names/parents/rest TRS (shared skeleton)
  --skin   ...child_xxxx.skin.json        palette + vertex format slots from rpf9dump
  --vtx    ...child_xxxx.vtx.bin          raw vertex buffer (deinterleaved streams)
  --obj    ...child_xxxx.obj              decoded positions / uvs / triangles
  --out    path.glb

The head drawable carries a 51-bone palette (a subset of the full skeleton) and
per-vertex skin data in the 8-influence layout: joint indices in semantics 20/21
(R8G8B8A8_UINT, 8 per vertex, all < palette length) and UNORM weights in
semantics 16/17 that sum to 255.  Each local index is looked up in the palette and
mapped onto the shared 560-bone rig, so the exported GLB keeps the real skinning
instead of a distance heuristic.
"""
from __future__ import annotations

import json
import os
import struct
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from export_jason_mesh_glb import Builder, load_obj, trs_matrix


def joaat(name: str) -> int:
    h = 0
    for byte in name.lower().encode("utf-8"):
        h = (h + byte) & 0xFFFFFFFF
        h = (h + (h << 10)) & 0xFFFFFFFF
        h ^= h >> 6
    h = (h + (h << 3)) & 0xFFFFFFFF
    h ^= h >> 11
    h = (h + (h << 15)) & 0xFFFFFFFF
    return h & 0xFFFFFFFF


def slot(raw: np.ndarray, fmt: list[int], sem: int, n: int) -> np.ndarray:
    off, size, _ = fmt[3 * sem], fmt[3 * sem + 1], fmt[3 * sem + 2]
    seg = raw[off:off + size * n]
    if size == 4:
        return seg.reshape(n, 4).astype(np.int32)
    if size == 8:
        return seg.reshape(n, 2).view("<u2").astype(np.int32)
    raise SystemExit(f"semantic {sem}: unsupported element size {size}")


def main() -> int:
    args = dict(zip(sys.argv[1::2], sys.argv[2::2]))
    rig = json.load(open(args["--rig"], encoding="utf-8"))
    bones = rig["bones"]
    by_hash = {joaat(b["name"]): b["i"] for b in bones}

    skin = json.load(open(args["--skin"], encoding="utf-8"))
    raw = np.fromfile(args["--vtx"], dtype=np.uint8)

    world = [np.eye(4)] * len(bones)
    for b in bones:  # parent-before-child
        local = trs_matrix(np.array(b["t"], float), np.array(b["r"], float), np.array(b["s"], float))
        p = b["parent"]
        world[b["i"]] = local if p < 0 else world[p] @ local
    ibm = np.stack([np.linalg.inv(world[i]) for i in range(len(bones))]).astype(np.float32)

    verts, uvs, faces = load_obj(args["--obj"])
    n = len(verts)
    m = skin["Meshes"][0]
    if m["VertexCount"] != n:
        raise SystemExit(f"vertex count mismatch: sidecar {m['VertexCount']} vs obj {n}")
    fmt = m["FormatSlots"]
    palette = [int(x, 16) for x in m["Palette"]]
    local2rig = []
    for h in palette:
        if h not in by_hash:
            raise SystemExit(f"palette hash {h:08X} is not in the rig")
        local2rig.append(by_hash[h])
    # 8-influence layout: indices live in semantics 20+21, weights in 16+17.
    joints_local = np.hstack([slot(raw, fmt, 20, n), slot(raw, fmt, 21, n)])
    weights = np.hstack([slot(raw, fmt, 16, n), slot(raw, fmt, 17, n)]).astype(np.float64)
    if joints_local.max() >= len(palette):
        raise SystemExit(f"joint index {joints_local.max()} outside palette {len(palette)}")
    total = weights.sum(axis=1)
    empty = total <= 0
    if empty.any():                     # unskinned vertices follow the head bone
        weights[empty, 0] = 1.0
        total = weights.sum(axis=1)
    weights = weights / total[:, None]
    joints_rig = np.vectorize(lambda v: local2rig[int(v)])(joints_local).astype(np.int32)
    used = sorted({int(v) for v in joints_rig[weights > 0].ravel()})
    print(f"palette={len(palette)} used bones={len(used)} influences/vertex={np.bincount((weights > 0).sum(1)).tolist()}")

    tri = np.array([[c[0] for c in f] for f in faces], dtype=np.int64)
    flat = tri.reshape(-1)
    pos = verts[flat]
    tex = np.zeros((len(flat), 2), dtype=np.float32)
    if len(uvs) and all(c[1] >= 0 for f in faces for c in f):
        tex = np.array([uvs[c[1]] for f in faces for c in f], dtype=np.float32)
        tex[:, 1] = 1.0 - tex[:, 1]
    normals = np.zeros_like(pos)
    for k in range(len(tri)):
        a, b2, c2 = pos[3 * k], pos[3 * k + 1], pos[3 * k + 2]
        nv = np.cross(b2 - a, c2 - a)
        ln = np.linalg.norm(nv)
        normals[3 * k:3 * k + 3] = nv / ln if ln > 1e-12 else 0.0

    b = Builder()
    node_bones = [{
        "name": bn["name"],
        "translation": [float(v) for v in bn["t"]],
        "rotation": [float(v) for v in bn["r"]],
        "scale": [float(v) for v in bn["s"]],
        "children": [],
    } for bn in bones]
    for bn in bones:
        if bn["parent"] >= 0:
            node_bones[bn["parent"]]["children"].append(bn["i"])

    ibm_acc = b.add(np.transpose(ibm, (0, 2, 1)).reshape(-1, 16), 5126, "MAT4")
    a_pos = b.add(pos.astype(np.float32), 5126, "VEC3", target=34962, minmax=True)
    a_nrm = b.add(normals.astype(np.float32), 5126, "VEC3", target=34962)
    a_uv = b.add(tex, 5126, "VEC2", target=34962)
    a_joint = b.add(joints_rig[flat][:, :4].astype(np.uint16), 5123, "VEC4", target=34962)
    a_wht = b.add(weights[flat][:, :4].astype(np.float32), 5126, "VEC4", target=34962)
    a_joint1 = b.add(joints_rig[flat][:, 4:].astype(np.uint16), 5123, "VEC4", target=34962)
    a_wht1 = b.add(weights[flat][:, 4:].astype(np.float32), 5126, "VEC4", target=34962)
    idx = np.arange(len(flat), dtype=np.uint32)
    a_idx = b.add(idx, 5125, "SCALAR", target=34963)

    mesh = {
        "name": "lucia_head",
        "primitives": [{
            "attributes": {"POSITION": a_pos, "NORMAL": a_nrm, "TEXCOORD_0": a_uv,
                           "JOINTS_0": a_joint, "WEIGHTS_0": a_wht,
                           "JOINTS_1": a_joint1, "WEIGHTS_1": a_wht1},
            "indices": a_idx,
            "material": 0,
        }],
        "extras": {"source_obj": args["--obj"], "palette": len(palette), "bones_used": len(used)},
    }
    mesh_node = len(bones) + 1
    gltf = {
        "asset": {"version": "2.0", "generator": "VISE gta6skeleton export_lucia_head_glb"},
        "scene": 0,
        "scenes": [{"name": "lucia_head", "nodes": [len(bones)]}],
        "nodes": node_bones + [
            {"name": "rot", "children": [0, mesh_node],
             "rotation": [-0.7071067811865476, 0.0, 0.0, 0.7071067811865476]},
            {"name": "lucia_head", "mesh": 0, "skin": 0},
        ],
        "meshes": [mesh],
        "skins": [{"joints": list(range(len(bones))), "inverseBindMatrices": ibm_acc, "skeleton": 0}],
        "materials": [{"name": "lucia_skin", "doubleSided": True,
                       "pbrMetallicRoughness": {"baseColorFactor": [0.78, 0.62, 0.55, 1.0],
                                                "metallicFactor": 0.0, "roughnessFactor": 0.62}}],
        "accessors": b.accessors,
        "bufferViews": b.buffer_views,
        "buffers": [{"byteLength": len(b.bin)}],
        "extras": {"skeleton_source": rig.get("source"), "bone_count": len(bones),
                   "palette": len(palette), "bones_used": used},
    }

    json_bytes = json.dumps(gltf, separators=(",", ":")).encode("utf-8")
    while len(json_bytes) % 4:
        json_bytes += b" "
    while len(b.bin) % 4:
        b.bin.append(0)
    total = 12 + 8 + len(json_bytes) + 8 + len(b.bin)
    with open(args["--out"], "wb") as fh:
        fh.write(struct.pack("<III", 0x46546C67, 2, total))
        fh.write(struct.pack("<II", len(json_bytes), 0x4E4F534A))
        fh.write(json_bytes)
        fh.write(struct.pack("<II", len(b.bin), 0x004E4942))
        fh.write(bytes(b.bin))
    print(f"wrote {args['--out']}  bones={len(bones)} verts={len(flat)} tris={len(tri)} bytes={total}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
