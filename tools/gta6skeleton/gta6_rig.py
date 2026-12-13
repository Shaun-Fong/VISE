"""Extract a GTA VI (RAGE9) master humanoid skeleton out of a retail packs.rpf and write it as glTF.

No TOC is read; the skeleton is found by content.

  1. A `.#ft` system page holds the skeleton **name block**: one NUL-separated run of names that ends
     with the `skel` marker. Hashing every name in it with joaat32 gives the hash -> name dictionary
     (`SKEL_ROOT` = 0x6686685C, `SKEL_Head` = 0x34C53E77, ...), so the block is self-checking.
  2. The 0x50-byte skeleton instance table follows in the graphics pages. Retail tables are read one
     0x40 page late by older notes: a record really starts 0x40 bytes *before* the old "row" start, so
     the layout is  rotation(0x00) translation(0x10) joaat(0x1C) scale(0x20) name(0x30) parent(0x46)
     own index(0x48). The discriminating signature is `u16 @ rec+0x48 == own index`, unique to the true
     layout, and every `+0x1C` hash must resolve through the name block.

Default pose == bind pose, so a joint's inverse bind matrix is the inverse of its composed world
transform: nothing is invented and the glTF skin is exact.

    python -I gta6_rig.py <packs.rpf> --list
    python -I gta6_rig.py <packs.rpf> --rig male --out out/jason_malebody
    python -I gta6_rig.py <packs.rpf> --name-offset 0x45449F70 --out out/female
"""
import argparse
import json
import math
import mmap
import os
import re
import struct
import sys
import zlib

ZLIB_HDR = re.compile(b"\x78[\x01\x5e\x9c\xda]")
RESOURCE_NAME = re.compile(rb"([a-z0-9_]+\.#[A-Za-z0-9]+)")
BONE_STRIDE = 0x50
REC_ROT, REC_TRANS, REC_HASH, REC_SCALE = 0x00, 0x10, 0x1C, 0x20
REC_NAME, REC_PARENT, REC_INDEX = 0x30, 0x46, 0x48
SYSTEM, GRAPHICS = 0x50000000, 0x60000000
MALE_ONLY = ("MH_L_Toe", "MH_R_Toe", "PH_HAT_LOC")


def joaat32(name):
    h = 0
    for c in name.lower().encode("ascii", "replace"):
        h = (h + c) & 0xFFFFFFFF
        h = (h + (h << 10)) & 0xFFFFFFFF
        h ^= h >> 6
    h = (h + (h << 3)) & 0xFFFFFFFF
    h ^= h >> 11
    h = (h + (h << 15)) & 0xFFFFFFFF
    return h


def u16(b, o):
    return struct.unpack_from("<H", b, o)[0]


def u32(b, o):
    return struct.unpack_from("<I", b, o)[0]


def u64(b, o):
    return struct.unpack_from("<Q", b, o)[0]


def f32(b, o, n=1):
    return struct.unpack_from("<%df" % n, b, o)


def inflate_stream(mm, off, cap=1 << 20):
    """Inflate one RSC8 page stream at `off`. Returns (payload, stored_len) or (None, 0)."""
    chunk = mm[off:off + (1 << 17)]
    d = zlib.decompressobj()
    try:
        out = d.decompress(chunk, cap)
    except zlib.error:
        return None, 0
    if not out:
        return None, 0
    return out, len(chunk) - len(d.unused_data)


# ---------------------------------------------------------------- the name block

def name_block(payload):
    """Every printable token in a bone-name page.

    The block is a NUL-separated run of names ending with the `skel` marker, but retail pages break it
    with double NULs and multi-page name blocks, so the tokens are taken wholesale and the hashes
    filter them: only a real bone name resolves to the hash a record stores.
    """
    if b"skel\x00" not in payload:
        return []
    names = []
    for raw in re.findall(rb"[\x20-\x7e]{3,}", payload):
        names.append(raw.decode("ascii"))
    return names


def hash_map(names):
    return {joaat32(n): n for n in names}


def families(names):
    fam = {}
    for n in names:
        head = n.split("_")[0] + "_"
        fam[head] = fam.get(head, 0) + 1
    return fam


def rig_kind(bones, names):
    if any(b in names for b in MALE_ONLY):
        return "male"
    if "SEC_L_Breast" in names or "SEC_R_Breast" in names:
        return "female"
    return "unknown"


# ---------------------------------------------------------------- skeleton instance table

def looks_like_record_table(mm, base, n_max):
    """`u16 @ base + 0x50*i + 0x48 == i` for every record: true only at the real array start."""
    if base < 0 or base + 4 * BONE_STRIDE + REC_INDEX + 2 > len(mm):
        return False
    head = mm[base:base + 4 * BONE_STRIDE]
    return all(u16(head, i * BONE_STRIDE + REC_INDEX) == i for i in range(4))


def count_records(mm, base, hmap):
    n = 0
    while base + (n + 1) * BONE_STRIDE <= len(mm):
        rec = mm[base + n * BONE_STRIDE:base + (n + 1) * BONE_STRIDE]
        if u16(rec, REC_INDEX) != n:
            break
        n += 1
        if n > 8192:
            break
    if n < 32:
        return 0
    good = sum(1 for i in range(n) if u32(mm, base + i * BONE_STRIDE + REC_HASH) in hmap)
    return n if good >= 0.95 * n else 0


def scan_buffer(buf, hmap, limit=None):
    """First offset in `buf` that holds the skeleton instance table."""
    last = (limit if limit is not None else len(buf)) - 4 * BONE_STRIDE
    for pos in range(0, max(0, last), 16):
        if looks_like_record_table(buf, pos, 8192):
            n = count_records(buf, pos, hmap)
            if n:
                return pos, n
    return None, 0


def find_records(mm, start, window, hmap):
    """Locate the instance table: raw in the archive, or inside the next zlib page after the names.

    The instance table lives in the resource's graphics pages, which retail stores as one compressed
    stream per 64 KiB page (the 131,072-byte page is 57,250 bytes on disk), so both forms are tried.
    """
    end = min(len(mm), start + window)
    pos = (start + 0xF) & ~0xF
    while pos < end:
        if looks_like_record_table(mm, pos, 8192):
            n = count_records(mm, pos, hmap)
            if n:
                return mm, pos, pos, n
        if mm[pos] == 0x78 and mm[pos + 1] in (0x01, 0x5E, 0x9C, 0xDA):
            blob, _stored = inflate_stream(mm, pos)
            if blob and len(blob) >= 4 * BONE_STRIDE:
                hit, n = scan_buffer(blob, hmap)
                if hit is not None:
                    return blob, pos, hit, n
        pos += 16
    return None, 0, 0, 0


def read_records(mm, base, n, hmap):
    bones = []
    for i in range(n):
        rec = mm[base + i * BONE_STRIDE:base + (i + 1) * BONE_STRIDE]
        h = u32(rec, REC_HASH)
        parent = u16(rec, REC_PARENT)
        bones.append({
            "i": i,
            "name": hmap.get(h) or "bone_%08X" % h,
            "named": h in hmap,
            "hash": "0x%08X" % h,
            "parent": parent if parent < n else -1,
            "r": [round(v, 7) for v in f32(rec, REC_ROT, 4)],
            "t": [round(v, 7) for v in f32(rec, REC_TRANS, 3)],
            "s": [round(v, 7) for v in f32(rec, REC_SCALE, 3)],
        })
    return bones


# ---------------------------------------------------------------- math

def quat_mat(q):
    x, y, z, w = q
    n = math.sqrt(x * x + y * y + z * z + w * w) or 1.0
    x, y, z, w = x / n, y / n, z / n, w / n
    return [
        [1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
        [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
        [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)],
    ]


def world_matrices(bones):
    out = []
    for b in bones:                                  # parents always have a lower index
        m = quat_mat(b["r"])
        s = b["s"]
        for i in range(3):
            for j in range(3):
                m[i][j] *= s[j]
        t = b["t"]
        m = [row + [t[k]] for k, row in enumerate(m)] + [[0.0, 0.0, 0.0, 1.0]]
        p = b["parent"]
        if p >= 0:
            pm = out[p]
            m = [[sum(pm[r][k] * m[k][c] for k in range(4)) for c in range(4)] for r in range(3)]
            m.append([0.0, 0.0, 0.0, 1.0])
        out.append(m)
    return out


def inverse_mat4(m):
    a = [[m[i][j] for j in range(3)] for i in range(3)]
    det = (a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1])
           - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0])
           + a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]))
    if abs(det) < 1e-12:
        return [[1, 0, 0, 0], [0, 1, 0, 0], [0, 0, 1, 0], [0, 0, 0, 1]]
    inv = [[0.0] * 3 for _ in range(3)]
    for i in range(3):
        for j in range(3):
            inv[j][i] = ((a[(i + 1) % 3][(j + 1) % 3] * a[(i + 2) % 3][(j + 2) % 3]
                          - a[(i + 1) % 3][(j + 2) % 3] * a[(i + 2) % 3][(j + 1) % 3]) / det)
    t = [m[i][3] for i in range(3)]
    ti = [-sum(inv[i][k] * t[k] for k in range(3)) for i in range(3)]
    return [inv[0] + [ti[0]], inv[1] + [ti[1]], inv[2] + [ti[2]], [0.0, 0.0, 0.0, 1.0]]


# ---------------------------------------------------------------- glTF

Z_UP_TO_Y_UP = [-math.sqrt(0.5), 0.0, 0.0, math.sqrt(0.5)]


def build_glb(bones, worlds, name):
    n = len(bones)
    ibm = b"".join(struct.pack("<16f", *[v for row in inverse_mat4(w) for v in row])
                   for w in worlds)
    tri = [(0.0, 0.0, 0.0), (0.02, 0.0, 0.0), (0.0, 0.0, 0.02)]
    blobs, views = [], []

    def view(data, target=None):
        off = sum(len(b) for b in blobs)
        blobs.append(data + b"\x00" * (-len(data) % 4))
        v = {"buffer": 0, "byteOffset": off, "byteLength": len(data)}
        if target:
            v["target"] = target
        views.append(v)
        return len(views) - 1

    v_ibm = view(ibm)
    v_pos = view(b"".join(struct.pack("<3f", *p) for p in tri), 34962)
    v_jnt = view(struct.pack("<4H", 0, 0, 0, 0) * 3, 34962)
    v_wgt = view(struct.pack("<4f", 1.0, 0.0, 0.0, 0.0) * 3, 34962)
    v_idx = view(struct.pack("<3H", 0, 1, 2), 34963)
    bindata = b"".join(blobs)

    nodes, node_of = [], {}
    for b in bones:
        node_of[b["i"]] = len(nodes)
        nodes.append({"name": b["name"], "translation": b["t"],
                      "rotation": b["r"], "scale": b["s"]})
    children, roots = {}, []
    for b in bones:
        (children.setdefault(b["parent"], []).append(node_of[b["i"]])
         if b["parent"] >= 0 else roots.append(node_of[b["i"]]))
    for i, ch in children.items():
        nodes[node_of[i]]["children"] = ch
    rig = len(nodes)
    nodes.append({"name": name, "rotation": Z_UP_TO_Y_UP, "children": roots})
    mesh_node = len(nodes)
    nodes.append({"name": "_rig_probe", "mesh": 0, "skin": 0})

    gltf = {
        "asset": {"version": "2.0", "generator": "VISE gta6_rig.py"},
        "scene": 0,
        "scenes": [{"nodes": [rig, mesh_node]}],
        "nodes": nodes,
        "meshes": [{"name": "rig_probe", "primitives": [{
            "attributes": {"POSITION": 1, "JOINTS_0": 2, "WEIGHTS_0": 3},
            "indices": 4, "mode": 4}]}],
        "skins": [{"name": name, "joints": [node_of[b["i"]] for b in bones],
                   "skeleton": roots[0] if roots else node_of[0],
                   "inverseBindMatrices": 0}],
        "accessors": [
            {"bufferView": v_ibm, "componentType": 5126, "count": n, "type": "MAT4"},
            {"bufferView": v_pos, "componentType": 5126, "count": 3, "type": "VEC3",
             "min": [min(p[i] for p in tri) for i in range(3)],
             "max": [max(p[i] for p in tri) for i in range(3)]},
            {"bufferView": v_jnt, "componentType": 5123, "count": 3, "type": "VEC4"},
            {"bufferView": v_wgt, "componentType": 5126, "count": 3, "type": "VEC4"},
            {"bufferView": v_idx, "componentType": 5123, "count": 3, "type": "SCALAR"},
        ],
        "bufferViews": views,
        "buffers": [{"byteLength": len(bindata)}],
    }
    js = json.dumps(gltf, separators=(",", ":")).encode("utf-8")
    js += b" " * (-len(js) % 4)
    out = bytearray()
    total = 12 + 8 + len(js) + 8 + len(bindata)
    out += struct.pack("<4sII", b"glTF", 2, total)
    out += struct.pack("<I4s", len(js), b"JSON") + js
    out += struct.pack("<I4s", len(bindata), b"BIN\x00") + bindata
    return bytes(out)


# ---------------------------------------------------------------- driver

def find_rigs(mm, window):
    """Every stream that carries a bone-name block, with the instance table it leads to."""
    found = []
    for m in ZLIB_HDR.finditer(mm):
        off = m.start()
        payload, stored = inflate_stream(mm, off)
        if payload is None or b"skel\x00" not in payload:
            continue
        names = name_block(payload)
        if len(names) < 100 or "SKEL_ROOT" not in names:
            continue
        hmap = hash_map(names)
        buf, page, base, n = find_records(mm, off + stored, window, hmap)
        if not n:
            continue
        bones = read_records(buf, base, n, hmap)
        bn = [b["name"] for b in bones]
        res = RESOURCE_NAME.search(payload)
        found.append({
            "offset": off, "offset_hex": "0x%X" % off, "stored": stored,
            "resource": res.group(1).decode() if res else "",
            "inflated": len(payload), "names": len(names), "bones": n,
            "records_at": "0x%X" % base, "page_at": "0x%X" % page, "named": sum(1 for b in bones if b["named"]),
            "kind": rig_kind(bones, names), "families": families(bn),
            "sample": bn[:4],
        })
        print("KEEP 0x%08X bones=%4d named=%4d %-7s %s" % (
            off, n, found[-1]["named"], found[-1]["kind"], found[-1]["families"]), flush=True)
    return found


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("archive")
    ap.add_argument("--list", action="store_true")
    ap.add_argument("--rig", default=None, choices=["male", "female", "kid"])
    ap.add_argument("--resource", default=None,
                    help="exact resource name, e.g. ambient_malebody.#ft (from --list)")
    ap.add_argument("--name-offset", default=None)
    ap.add_argument("--out", default=None, help="output stem; writes <stem>.glb/.json/.csv")
    ap.add_argument("--window", type=lambda s: int(s, 0), default=0x20000)
    ap.add_argument("--refresh", action="store_true")
    ap.add_argument("--rigs-json", default=os.path.join(
        os.path.dirname(os.path.abspath(__file__)), "rigs_candidates.json"))
    args = ap.parse_args()

    with open(args.archive, "rb") as f:
        mm = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
        stamp = {"name": os.path.basename(args.archive), "size": len(mm), "window": args.window}
        rigs = None
        if not args.refresh and os.path.exists(args.rigs_json):
            with open(args.rigs_json, encoding="utf-8") as fh:
                cached = json.load(fh)
            if cached.get("stamp") == stamp:
                rigs = cached["rigs"]
                print("candidates from cache (%d)" % len(rigs))
        if rigs is None:
            print("scanning %.2f GiB for bone-name blocks .." % (len(mm) / 2**30), flush=True)
            rigs = find_rigs(mm, args.window)
            with open(args.rigs_json, "w", encoding="utf-8") as fh:
                json.dump({"stamp": stamp, "rigs": rigs}, fh, indent=1)
        print("%d rig candidate(s)" % len(rigs))
        for r in (rigs if args.list else rigs[:8]):
            print("  %s %4d bones %-22s %s" % (
                r["offset_hex"], r["bones"], r.get("resource", "?"), r["sample"]))
        if args.list:
            return 0

        if args.name_offset:
            want = int(args.name_offset, 0)
            targets = [r for r in rigs if r["offset"] == want]
        elif args.resource:
            targets = [r for r in rigs if r.get("resource") == args.resource]
        elif args.rig:
            targets = [r for r in rigs if r["kind"] == args.rig]
            if args.rig == "male":
                targets = sorted(targets, key=lambda r: -r["bones"])
        else:
            print("pick one with --name-offset, --resource or --rig")
            return 2
        if not targets:
            print("no candidate matched")
            return 2

        for r in targets:
            payload, stored = inflate_stream(mm, r["offset"])
            hmap = hash_map(name_block(payload))
            buf, page, base, n = find_records(mm, r["offset"] + stored, args.window, hmap)
            bones = read_records(buf, base, n, hmap)
            worlds = world_matrices(bones)
            zs = [w[2][3] for w in worlds]
            named = sum(1 for b in bones if b["named"])
            print("build 0x%08X: %d bones, records @0x%X, %d/%d named, %s" % (
                r["offset"], n, base, named, n, r["kind"]))
            print("  families %s" % families([b["name"] for b in bones]))
            print("  bind-space Z %.4f .. %.4f  (span %.4f m)" % (min(zs), max(zs), max(zs) - min(zs)))
            roots = [b for b in bones if b["parent"] < 0]
            print("  roots %s" % [b["name"] for b in roots][:8])
            for probe in ("SKEL_ROOT", "SKEL_Pelvis", "SKEL_Spine3", "SKEL_Head", "SKEL_L_Hand"):
                for b, w in zip(bones, worlds):
                    if b["name"].upper() == probe:
                        print("  %-12s (%8.4f %8.4f %8.4f)" % (b["name"], w[0][3], w[1][3], w[2][3]))
                        break
            if args.out:
                stem = args.out
                folder = os.path.dirname(os.path.abspath(stem))
                os.makedirs(folder, exist_ok=True)
                label = os.path.splitext(os.path.basename(stem))[0]
                with open(stem + ".glb", "wb") as fh:
                    fh.write(build_glb(bones, worlds, label))
                dump = []
                for b, w in zip(bones, worlds):
                    e = dict(b)
                    e["parent_name"] = bones[b["parent"]]["name"] if b["parent"] >= 0 else ""
                    e["world_xyz"] = [round(w[0][3], 6), round(w[1][3], 6), round(w[2][3], 6)]
                    dump.append(e)
                with open(stem + ".json", "w", encoding="utf-8") as fh:
                    json.dump({"source": {"archive": args.archive,
                                          "name_stream": "0x%X" % r["offset"],
                                          "records_at": "0x%X" % base, "page_at": "0x%X" % page,
                                          "bones": n, "named": named,
                                          "kind": r["kind"],
                                          "bind_min": [round(min(w[i][3] for w in worlds), 5) for i in range(3)],
                                          "bind_max": [round(max(w[i][3] for w in worlds), 5) for i in range(3)]},
                               "bones": dump}, fh, indent=1)
                with open(stem + ".csv", "w", encoding="utf-8") as fh:
                    fh.write("index,parent,name,hash,world_x,world_y,world_z\n")
                    for b, w in zip(bones, worlds):
                        fh.write("%d,%d,%s,%s,%.5f,%.5f,%.5f\n" % (
                            b["i"], b["parent"], b["name"], b["hash"], w[0][3], w[1][3], w[2][3]))
                print("  wrote %s.glb / .json / .csv" % stem)
        mm.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
