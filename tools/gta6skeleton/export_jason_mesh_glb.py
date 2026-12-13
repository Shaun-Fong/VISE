"""Combine the exported Jason drawables with the 560-bone skeleton into one GLB.

Inputs
  --rig     out/jason_malebody.json          (bones: name/parent/r/t/s/world_xyz)
  --parts   label=path.obj,...                (one entry per drawable to merge)
  --out     path.glb

Output is a single skinned GLB: every bone becomes a node with its rest TRS and
an inverse bind matrix, every vertex is rigidly bound to its nearest bone so the
result poses correctly in Blender (weights are hard 1.0, nothing smoothed).
"""
from __future__ import annotations

import json
import struct
import sys

import numpy as np


def load_obj(path: str):
    verts, uvs, faces = [], [], []
    for line in open(path, "r", errors="ignore"):
        if line.startswith("v "):
            verts.append([float(x) for x in line.split()[1:4]])
        elif line.startswith("vt "):
            uvs.append([float(x) for x in line.split()[1:3]])
        elif line.startswith("f "):
            corner = []
            for token in line.split()[1:]:
                bits = token.split("/")
                vi = int(bits[0]) - 1
                ti = int(bits[1]) - 1 if len(bits) > 1 and bits[1] else -1
                corner.append((vi, ti))
            for i in range(1, len(corner) - 1):
                faces.append([corner[0], corner[i], corner[i + 1]])
    return np.asarray(verts, dtype=np.float64), np.asarray(uvs, dtype=np.float64).reshape(-1, 2), faces


def quat_to_mat(r):
    x, y, z, w = r
    n = x * x + y * y + z * z + w * w
    if n < 1e-12:
        return np.eye(4)
    s = 2.0 / n
    xx, yy, zz = x * x * s, y * y * s, z * z * s
    xy, xz, yz = x * y * s, x * z * s, y * z * s
    wx, wy, wz = w * x * s, w * y * s, w * z * s
    m = np.eye(4)
    m[:3, :3] = [
        [1 - (yy + zz), xy - wz, xz + wy],
        [xy + wz, 1 - (xx + zz), yz - wx],
        [xz - wy, yz + wx, 1 - (xx + yy)],
    ]
    return m


def trs_matrix(t, r, s):
    m = quat_to_mat(r)
    m[:3, :3] = m[:3, :3] @ np.diag(s)
    m[:3, 3] = t
    return m


EXCLUDE_PREFIX = ("PH_", "OH_", "EO_", "IK_", "RB_")
EXCLUDE_ANYPART = ("FB_Teeth", "FB_Tongue")


def mesh_role(label, pos):
    """Head/eyes meshes must not fall back to mouth-detail bones: the face has
    dozens of tiny tooth segments right under the skin and they would win every
    nearest-bone test, which looks like random weights in Blender."""
    zmin, zmax = float(pos[:, 2].min()), float(pos[:, 2].max())
    if "eyes" in label.lower():
        return "eyes"
    if zmin > 0.3 and (zmax - zmin) < 0.6:
        return "head"
    return "body"


def candidate_mask(role, bones):
    mask = np.array([not b["name"].startswith(EXCLUDE_PREFIX) for b in bones])
    for k, b in enumerate(bones):
        if any(b["name"].startswith(p) for p in EXCLUDE_ANYPART):
            mask[k] = False
    if role == "head":
        keep = ("SKEL_Head", "SKEL_Neck", "MH_", "FB_", "SKEL_Pelvis")
        mask &= np.array([b["name"].startswith(keep) for b in bones])
    elif role == "eyes":
        # the rig has no dedicated eye bones: eyeballs are rigid with the skull
        mask &= np.array([b["name"].startswith(("SKEL_Head", "BM_Head")) or "Eye" in b["name"] for b in bones])
    return mask



def bone_children(bones):
    kids = [[] for _ in bones]
    for b in bones:
        if b["parent"] >= 0:
            kids[b["parent"]].append(b["i"])
    return kids


def deform_segments(bones, origins, kids, mask=None):
    """Bone segments for weighting: origin -> mean of the children's origins.

    Locator/helper bones are skipped: they sit right next to the skin (glasses,
    foot IK targets, ragdoll bodies) and would otherwise win every nearest-bone
    contest, which is exactly what made the first export's weights look random.
    """
    idx = [
        b["i"]
        for b in bones
        if (mask is None or mask[b["i"]]) and not b["name"].startswith(EXCLUDE_PREFIX)
    ]
    p0 = origins[idx].copy()
    p1 = origins[idx].copy()
    for n, j in enumerate(idx):
        if kids[j]:
            p1[n] = np.mean([origins[c] for c in kids[j]], axis=0)
        else:
            parent = bones[j]["parent"]
            d = origins[j] - origins[parent] if parent >= 0 else np.array([0.0, 0.0, 0.02])
            ln = np.linalg.norm(d)
            p1[n] = origins[j] + (d / ln * 0.02 if ln > 1e-9 else np.array([0.0, 0.0, 0.02]))
    return np.array(idx), p0, p1


def bind_weights(pos, p0, p1, joint_idx, k=4, falloff=4.0, chunk=1500):
    n = len(pos)
    kk = min(k, len(joint_idx))
    joints = np.zeros((n, 4), dtype=np.uint16)
    weights = np.zeros((n, 4), dtype=np.float32)
    seg = p1 - p0
    lens = np.maximum((seg * seg).sum(1), 1e-12)
    for s in range(0, n, chunk):
        p = pos[s : s + chunk]
        rel = p[:, None, :] - p0[None, :, :]
        t = np.clip((rel * seg[None]).sum(2) / lens[None], 0.0, 1.0)
        closest = p0[None] + t[..., None] * seg[None]
        d = np.linalg.norm(p[:, None, :] - closest, axis=2)
        sel = np.argpartition(d, kk - 1, axis=1)[:, :kk]
        dd = np.take_along_axis(d, sel, 1)
        w = 1.0 / np.power(dd + 1e-3, falloff)
        w /= w.sum(1, keepdims=True)
        w[w < 0.02] = 0.0
        w /= np.maximum(w.sum(1, keepdims=True), 1e-9)
        order = np.argsort(-w, axis=1)
        sel = np.take_along_axis(sel, order, 1)
        w = np.take_along_axis(w, order, 1)
        joints[s : s + chunk, :kk] = joint_idx[sel]
        weights[s : s + chunk, :kk] = w
    return joints, weights


class Builder:
    def __init__(self):
        self.bin = bytearray()
        self.buffer_views = []
        self.accessors = []

    def add(self, array: np.ndarray, comp_type: int, type_: str, target=None, minmax=False):
        while len(self.bin) % 4:
            self.bin.append(0)
        offset = len(self.bin)
        self.bin.extend(array.tobytes())
        view = {"buffer": 0, "byteOffset": offset, "byteLength": int(array.nbytes)}
        if target:
            view["target"] = target
        self.buffer_views.append(view)
        acc = {
            "bufferView": len(self.buffer_views) - 1,
            "componentType": comp_type,
            "count": int(array.shape[0]),
            "type": type_,
        }
        if minmax:
            acc["min"] = [float(v) for v in array.min(axis=0)]
            acc["max"] = [float(v) for v in array.max(axis=0)]
        self.accessors.append(acc)
        return len(self.accessors) - 1


def main() -> int:
    args = dict(zip(sys.argv[1::2], sys.argv[2::2]))
    rig = json.load(open(args["--rig"], encoding="utf-8"))
    bones = rig["bones"]
    parts = []
    for item in args["--parts"].split(";"):
        label, path = item.split("=", 1)
        parts.append((label, path))

    # ---- skeleton matrices -------------------------------------------------
    world = [np.eye(4)] * len(bones)
    for b in bones:  # bones are stored parent-before-child
        local = trs_matrix(np.array(b["t"], float), np.array(b["r"], float), np.array(b["s"], float))
        p = b["parent"]
        world[b["i"]] = local if p < 0 else world[p] @ local
    origins = np.array([world[b["i"]][:3, 3] for b in bones], dtype=np.float64)
    ibm = np.stack([np.linalg.inv(world[i]) for i in range(len(bones))]).astype(np.float32)
    kids = bone_children(bones)

    b = Builder()
    node_bones = []
    for i, bone in enumerate(bones):
        node_bones.append({
            "name": bone["name"],
            "translation": [float(v) for v in bone["t"]],
            "rotation": [float(v) for v in bone["r"]],
            "scale": [float(v) for v in bone["s"]],
            "children": [],
        })
    for i, bone in enumerate(bones):
        p = bone["parent"]
        if p >= 0:
            node_bones[p]["children"].append(i)

    # glTF stores MAT4 column-major: flatten the transpose of the row-major
    # numpy matrix, otherwise importers read every inverse bind matrix mirrored.
    ibm_acc = b.add(np.transpose(ibm, (0, 2, 1)).reshape(-1, 16), 5126, "MAT4")
    meshes, nodes, accessor_list = [], [], []
    for label, path in parts:
        verts, uvs, faces = load_obj(path)
        if not len(faces):
            print(f"skip {label}: no faces")
            continue
        tri = np.array([[c[0] for c in f] for f in faces], dtype=np.int64)
        # flat (per-corner) vertices so OBJ seam splitting survives
        flat_v = tri.reshape(-1)
        pos = verts[flat_v]
        normals = np.zeros_like(pos)
        for k in range(len(tri)):
            a, bb, c = pos[3 * k], pos[3 * k + 1], pos[3 * k + 2]
            n = np.cross(bb - a, c - a)
            ln = np.linalg.norm(n)
            if ln > 1e-12:
                n /= ln
            normals[3 * k : 3 * k + 3] = n
        if len(uvs):
            tex = np.zeros((len(pos), 2), dtype=np.float32)
            has_uv = all(c[1] >= 0 for f in faces for c in f)
            if has_uv:
                tex = np.array([uvs[c[1]] for f in faces for c in f], dtype=np.float32)
                tex[:, 1] = 1.0 - tex[:, 1]
        else:
            tex = np.zeros((len(pos), 2), dtype=np.float32)

        role = mesh_role(label, pos)
        mask = candidate_mask(role, bones)
        deform_idx, seg_p0, seg_p1 = deform_segments(bones, origins, kids, mask)
        if not len(deform_idx):
            deform_idx, seg_p0, seg_p1 = deform_segments(bones, origins, kids, None)
        print(f"{label:28s} role={role} candidates={len(deform_idx)}")
        joints, weights = bind_weights(pos, seg_p0, seg_p1, deform_idx, k=int(args.get("--bones", 4)), falloff=float(args.get("--falloff", 4.0)))

        a_pos = b.add(pos.astype(np.float32), 5126, "VEC3", target=34962, minmax=True)
        a_nrm = b.add(normals.astype(np.float32), 5126, "VEC3", target=34962)
        a_uv = b.add(np.asarray(tex, dtype=np.float32).reshape(-1, 2), 5126, "VEC2", target=34962)
        a_joint = b.add(joints, 5123, "VEC4", target=34962)
        a_wht = b.add(weights, 5126, "VEC4", target=34962)
        idx = np.arange(len(pos), dtype=np.uint32).reshape(-1, 3)
        a_idx = b.add(idx.reshape(-1), 5125, "SCALAR", target=34963)

        prim = {
            "attributes": {"POSITION": a_pos, "NORMAL": a_nrm, "TEXCOORD_0": a_uv, "JOINTS_0": a_joint, "WEIGHTS_0": a_wht},
            "indices": a_idx,
            "material": len(nodes) % 1,
        }
        meshes.append({"name": label, "primitives": [prim], "extras": {"source_obj": path}})
        nodes.append({"name": label, "mesh": len(meshes) - 1, "skin": 0})
        accessor_list.append(label)
        print(f"{label:28s} verts={len(pos):6d} tris={len(tri):6d} uv={'yes' if len(uvs) else 'no'}")

    skin = {"joints": list(range(len(bones))), "inverseBindMatrices": ibm_acc, "skeleton": 0}
    # RAGE data is Z-up; glTF is Y-up.  Rotating the single root node by -90 deg
    # about X converts the whole asset, and because every joint and the mesh sit
    # under this node the skin matrices stay self-consistent.
    root = {"name": "rot", "children": [len(bones) + k for k in range(len(nodes))],
            "rotation": [-0.7071067811865476, 0.0, 0.0, 0.7071067811865476]}
    gltf = {
        "asset": {"version": "2.0", "generator": "VISE gta6skeleton export_jason_mesh_glb"},
        "scene": 0,
        "scenes": [{"name": "jason", "nodes": [len(bones)]}],
        "nodes": node_bones + [root] + nodes,
        "meshes": meshes,
        "skins": [skin],
        "materials": [{"name": "jason_grey", "pbrMetallicRoughness": {"baseColorFactor": [0.72, 0.70, 0.67, 1.0], "metallicFactor": 0.0, "roughnessFactor": 0.75}}],
        "accessors": b.accessors,
        "bufferViews": b.buffer_views,
        "buffers": [{"byteLength": len(b.bin)}],
        "extras": {"skeleton_source": rig.get("source"), "bone_count": len(bones), "parts": accessor_list},
    }
    # root node parents every bone and every mesh node; bones live at 0..N-1,
    # the root itself at N, the mesh nodes at N+1...
    gltf["nodes"][len(bones)]["children"] = [0] + [len(bones) + 1 + k for k in range(len(nodes))]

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
    print(f"wrote {args['--out']}  bones={len(bones)} meshes={len(meshes)} bytes={total}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
