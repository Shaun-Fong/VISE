"""Render a rig JSON produced by gta6_rig.py: OBJ stick skeleton + front/side/three-quarter PNGs.

    python export_rig_view.py ..\..\out\jason_malebody.json

Writes <stem>.obj (edges, imports as a mesh in Blender) and <stem>_{front,side,persp}.png.
Colors group the bone families so a glance tells a real humanoid from a mangled hierarchy.
"""
import json
import os
import struct
import sys
import zlib

import numpy as np

W, H = 900, 1280
BG = (0.06, 0.07, 0.09)

FAMILY_COLORS = {
    "SKEL_": (0.94, 0.94, 0.96),
    "MH_": (0.96, 0.55, 0.16),
    "PH_": (0.20, 0.74, 0.96),
    "EO_": (0.36, 0.90, 0.42),
    "IK_": (0.36, 0.90, 0.42),
    "OH_": (0.96, 0.30, 0.36),
    "FB_": (0.90, 0.50, 0.80),
    "HH_": (0.90, 0.85, 0.30),
    "RB_": (0.62, 0.62, 0.66),
    "EarRig_": (0.55, 0.75, 0.95),
    "EarJaw_": (0.55, 0.75, 0.95),
}
OTHER = (0.46, 0.46, 0.52)


def color_of(name):
    for key, col in FAMILY_COLORS.items():
        if name.startswith(key):
            return col
    return OTHER


def load_bones(path):
    data = json.load(open(path, encoding="utf-8"))
    bones = data["bones"]
    pos = np.array([b["world_xyz"] for b in bones], dtype=np.float64)
    parent = np.array([b["parent"] for b in bones], dtype=np.int64)
    return data, bones, pos, parent


def write_obj(stem, bones, pos, parent):
    lines = ["# %d bones extracted by VISE gta6_rig.py" % len(bones)]
    for p in pos:
        lines.append("v %.6f %.6f %.6f" % (p[0], p[1], p[2]))
    for b, p in zip(bones, parent):
        if p >= 0:
            lines.append("l %d %d" % (p + 1, b["i"] + 1))
    with open(stem + ".obj", "w", encoding="utf-8") as fh:
        fh.write("\n".join(lines) + "\n")


def png(path, rgb):
    h, w, _ = rgb.shape
    raw = b"".join(b"\x00" + rgb[y].tobytes() for y in range(h))
    def chunk(tag, payload):
        body = tag + payload
        return struct.pack(">I", len(payload)) + body + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)
    data = (b"\x89PNG\r\n\x1a\n"
            + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw, 9))
            + chunk(b"IEND", b""))
    with open(path, "wb") as fh:
        fh.write(data)


def draw_segment(img, a, b, col, width=1.6):
    steps = int(max(abs(b[0] - a[0]), abs(b[1] - a[1]))) + 1
    r = int(width)
    for k in range(steps + 1):
        t = k / steps
        x = int(round(a[0] + (b[0] - a[0]) * t))
        y = int(round(a[1] + (b[1] - a[1]) * t))
        for dy in range(-r, r + 1):
            for dx in range(-r, r + 1):
                if dx * dx + dy * dy > width * width:
                    continue
                yy, xx = y + dy, x + dx
                if 0 <= yy < img.shape[0] and 0 <= xx < img.shape[1]:
                    img[yy, xx] = col


def project(pos, mode):
    """World XYZ -> screen XY, plus a depth used for painter ordering."""
    if mode == "front":       # look down -Y: x right, z up
        return np.stack([pos[:, 0], pos[:, 2]], 1), pos[:, 1]
    if mode == "side":        # look down +X: y right, z up
        return np.stack([pos[:, 1], pos[:, 2]], 1), -pos[:, 0]
    yaw, pitch = np.radians(35.0), np.radians(14.0)
    cy, sy = np.cos(yaw), np.sin(yaw)
    cp, sp = np.cos(pitch), np.sin(pitch)
    x = pos[:, 0] * cy - pos[:, 1] * sy
    y = pos[:, 0] * sy + pos[:, 1] * cy
    y2 = y * cp - pos[:, 2] * sp
    z2 = y * sp + pos[:, 2] * cp
    return np.stack([x, z2], 1), y2


def render(bones, pos, parent, mode, path, title_pad=True):
    pts2, depth = project(pos, mode)
    lo = pts2.min(0)
    hi = pts2.max(0)
    span = max(hi - lo)
    s = (H * 0.82) / (span or 1.0)
    cx = (lo[0] + hi[0]) / 2.0
    cy = (lo[1] + hi[1]) / 2.0
    img = np.empty((H, W, 3), dtype=np.float64)
    img[:, :] = BG
    scr = np.stack([W / 2.0 + (pts2[:, 0] - cx) * s, H * 0.52 - (pts2[:, 1] - cy) * s], 1)

    ground = pos[:, 2].min()
    g0 = np.array([lo[0], ground])
    g1 = np.array([hi[0], ground])
    gs = np.stack([W / 2.0 + (np.array([g0[0], g1[0]]) - cx) * s,
                   H * 0.52 - (np.array([g0[1], g1[1]]) - cy) * s], 1)
    draw_segment(img, gs[0], gs[1], (0.22, 0.24, 0.30), 1.2)

    segs = []
    for b, p in zip(bones, parent):
        if p < 0:
            continue
        segs.append((float((depth[b["i"]] + depth[p]) / 2.0), scr[p], scr[b["i"]], color_of(b["name"])))
    segs.sort(key=lambda s_: -s_[0])
    for _d, a, c, col in segs:
        draw_segment(img, a, c, col, 1.7)
    for i in range(len(bones)):
        x, y = int(round(scr[i][0])), int(round(scr[i][1]))
        col = color_of(bones[i]["name"])
        if 0 <= y < H and 0 <= x < W:
            img[y, x] = (min(1.0, col[0] + 0.25), min(1.0, col[1] + 0.25), min(1.0, col[2] + 0.25))
    png(path, np.clip(img * 255.0, 0, 255).astype(np.uint8))


def main():
    stem = sys.argv[1]
    if stem.endswith(".json"):
        stem = stem[:-5]
    data, bones, pos, parent = load_bones(stem + ".json")
    write_obj(stem, bones, pos, parent)
    for mode in ("front", "side", "persp"):
        render(bones, pos, parent, mode, "%s_%s.png" % (stem, mode))
    print("bones %d, roots %d, z %.3f..%.3f" % (
        len(bones), int((parent < 0).sum()), pos[:, 2].min(), pos[:, 2].max()))
    print("wrote %s.obj and %s_{front,side,persp}.png" % (stem, os.path.basename(stem)))


if __name__ == "__main__":
    main()
