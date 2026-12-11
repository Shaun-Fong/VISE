#!/usr/bin/env python3
"""Preview a UI kit script without the game.

Runs a script in VISE's offline host with a stand-in `vise` (keys and pad
buttons pressed by a scene file, memory storage, pictures by path), records
every piece the kit draws, and renders the frames the scene asks for to PNG
from the same atlas the game would use.

    py -I scripts/ui-kit-preview.py <script.luau> <scene.txt> <out folder>
        [--host <vise-offline-demo.exe>] [--lib <scripts/lib>]

Scene file, one step a line (# comments):
    size 1920 1080          screen size in pixels (default 1920x1080)
    background <image.png>  picture behind the UI (default: a dark gradient)
    paused <image.png>      picture behind the UI while the game's pause look plays
                            (the world blurred, as the game shows it; default: background)
    wait 0.5                let 0.5 s pass
    key F5                  tap a key (vise.input names: RETURN, BACK, UP, F5...)
    pad A                   tap a pad button (A, B, X, Y, LB, RB, DPAD_UP...)
    hold DOWN 0.8           hold a key (or pad:DPAD_DOWN) for 0.8 s
    shot name               write <out>/name.png of the current frame
    frames name 4           write every frame for 4 s as <out>/name/00001.png ...

Standard library only (zlib PNG reading and writing). Windows or Linux.
"""
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
FPS = 30

FAKE = r'''--!nocheck
-- Stand-in vise for ui-kit-preview.py (offline previews only).
local real = vise
local F = { keys = {}, pad = {}, store = {}, tick = nil, real = real }
local input = {
    is_down = function(k) return F.keys[string.upper(k)] == true end,
    just_pressed = function(_k) return false end,
    pad_is_down = function(b) return F.pad[string.upper(b)] == true end,
    pad_axis = function(_a) return 0 end,
    pad_connected = function() return true end,
}
F.vise = setmetatable({
    log = function(s) real.log("UIK L " .. tostring(s)) end,
    storage = {
        get = function(k) return F.store[k] end,
        set = function(k, v) F.store[k] = v return true end,
    },
    gameui = { picture_load = function(path, _name) return "PIC:" .. path end },
    native = { available = function() return true end, call = function(name, _sig, ...) return F.native(name, ...) end },
    input = input,
    on_tick = function(fn) F.tick = fn end,
}, { __index = real })
-- A few natives the kit asks for, answered as a simple scene would: the player
-- (handle 1) stands at 0, 0, 0 and people (handles 2..) around them; the camera
-- is 6 m behind the player looking along +y.
F.frame = 0
F.screen = { 1920, 1080 }
F.peds = { [1] = { 0, 0, 0 }, [2] = { -2.2, 3.5, 0 }, [3] = { 2.6, 6, 0 } }
F.postfx = {}
-- the kit calls by hash: back to names for this stand-in
F.names = {
    ["0x9F47B86CD5A28148"] = "GRAPHICS::_DRAW_SCRIPT_SPRITE_WITH_UV", ["0x42128CC45D5AE796"] = "GRAPHICS::_IS_TEXTURE_IN_DICT",
    ["0xE374C7EB303387C6"] = "GRAPHICS::SET_SCRIPT_GFX_DRAW_ORDER", ["0xB7AE79EB148BBA50"] = "GRAPHICS::GET_ACTUAL_SCREEN_RESOLUTION",
    ["0x3374F13934AF2850"] = "GRAPHICS::GET_SCREEN_COORD_FROM_WORLD_COORD", ["0x030EFF3E882056A7"] = "MISC::GET_FRAME_COUNT",
    ["0x6A8DA5B50C5DE432"] = "PAD::IS_CONTROL_PRESSED", ["0xF863094301664992"] = "PAD::DISABLE_CONTROL_ACTION",
    ["0x6471F11FF69D8A77"] = "PLAYER::PLAYER_PED_ID", ["0x6C660BB25792A0F9"] = "ENTITY::GET_ENTITY_COORDS",
    ["0xA44F6468DBED263F"] = "ENTITY::GET_ENTITY_FORWARD_VECTOR",
}
function F.native(name, ...)
    name = F.names[name] or name
    local a = { ... }
    if name == "MISC::GET_FRAME_COUNT" then
        F.frame += 1
        return F.frame
    elseif name == "PAD::IS_CONTROL_PRESSED" or name == "PAD::DISABLE_CONTROL_ACTION" then
        return false
    elseif name == "GRAPHICS::GET_ACTUAL_SCREEN_RESOLUTION" then
        buffer.writei32(a[1], 0, F.screen[1])
        buffer.writei32(a[2], 0, F.screen[2])
        return nil
    elseif name == "PLAYER::PLAYER_PED_ID" then
        return 1
    elseif name == "ENTITY::GET_ENTITY_COORDS" then
        local p = F.peds[a[1]]
        if p == nil then
            error("no such entity")
        end
        return p[1], p[2], p[3]
    elseif name == "ENTITY::GET_ENTITY_FORWARD_VECTOR" then
        return 0.35, 0.94, 0
    elseif name == "GRAPHICS::_IS_ANIMPOSTFX_STACKHASH_PLAYING" then
        -- the pause look: a scene's background is the game's own screen, look included
        return F.postfx[a[1]] == true
    elseif name == "GRAPHICS::_PLAY_ANIMPOSTFX_STACKHASH" or name == "GRAPHICS::_STOP_ANIMPOSTFX_STACKHASH" then
        F.postfx[a[1]] = name == "GRAPHICS::_PLAY_ANIMPOSTFX_STACKHASH"
        return nil
    elseif name == "GRAPHICS::GET_SCREEN_COORD_FROM_WORLD_COORD" then
        local depth = a[2] + 6
        if depth < 0.5 then
            return false
        end
        local x = 0.5 + a[1] / depth * 0.9
        local y = 0.56 - (a[3] - 1.2) / depth * 0.9 * F.screen[1] / F.screen[2]
        buffer.writef32(a[4], 0, x)
        buffer.writef32(a[5], 0, y)
        return x >= 0 and x <= 1 and y >= 0 and y <= 1
    end
    error("not in the offline preview: " .. tostring(name))
end
return F
'''

DRIVER = r'''
local __F = require("ui_kit_fake_vise")
local __UI = require("ui_kit")
-- One entry a frame: { keys held, pad buttons held, frame name to write or "" }
local __frames = __FRAMES__
local __i = 0
-- The host keeps a few log lines a tick and cuts long ones: lines wait in a
-- queue and go out a few at a time while the scene waits.
local __out = {}
local __head = 1
local function __paused(): number
    for _, on in pairs(__F.postfx) do
        if on then
            return 1
        end
    end
    return 0
end
local __last: { string }? = nil
-- A picture key (its path) may hold spaces: spaces and % go as %XX, so it
-- stays one field of the line; "-" is no key.
local function __field(s)
    if s == nil or s == "" then
        return "-"
    end
    return (string.gsub(tostring(s), "[%%%s]", function(c)
        return string.format("%%%02X", string.byte(c))
    end))
end
local function __dump(tag)
    local list = __UI.draw.state.record
    local lines = table.create(#list)
    for _, p in ipairs(list) do
        table.insert(lines, string.format("UIK P %s %.1f %.1f %.1f %.1f %d %d %d %.3f %s %.5f %.5f %.5f %.5f %.1f",
            p[1], p[2], p[3], p[4], p[5], p[6], p[7], p[8], p[9], __field(p[10]),
            p[12], p[13], p[14], p[15], p[16]))
    end
    local same = __last ~= nil and #__last == #lines
    if same then
        for i, line in ipairs(lines) do
            if (__last :: { string })[i] ~= line then
                same = false
                break
            end
        end
    end
    if same then
        -- a still frame: one line instead of all its pieces again
        table.insert(__out, string.format("UIK S %s %d", tag, __paused()))
        return
    end
    __last = lines
    table.insert(__out, string.format("UIK F %s %d %d", tag, #list, __paused()))
    table.move(lines, 1, #lines, #__out + 1, __out)
end
-- One simulated frame per host tick (the host caps the work of one tick).
__F.real.on_tick(function(_dt)
    if __head <= #__out then
        for _ = 1, 8 do
            if __head > #__out then
                break
            end
            __F.real.log(__out[__head])
            __head += 1
        end
        if __head > #__out then
            -- all sent: let the lines go (a long scene would fill the script's memory)
            table.clear(__out)
            __head = 1
        end
        if __head > #__out and __i > #__frames then
            __F.real.log("UIK DONE")
        end
        return
    end
    if __i > #__frames then
        return
    end
    if __i == 0 then
        __UI.draw.use("record")
        __UI.draw.set_screen(__SW__, __SH__)
        __F.screen = { __SW__, __SH__ }
        __i = 1
    end
    local f = __frames[__i]
    __i += 1
    table.clear(__F.keys)
    table.clear(__F.pad)
    for _, k in ipairs(f[1]) do
        __F.keys[k] = true
    end
    for _, b in ipairs(f[2]) do
        __F.pad[b] = true
    end
    local ok, err = pcall(function()
        if __F.tick then
            __F.tick(1 / __FPS__)
        end
    end)
    if not ok then
        __F.real.log("UIK ERROR " .. tostring(err))
        __i = #__frames + 1
        return
    end
    for _, name in ipairs(f[3]) do
        __dump(name)
    end
    if __i > #__frames and __head > #__out then
        __F.real.log("UIK DONE")
    end
end)
'''


def luau_str(s: str) -> str:
    return '"' + s.replace(chr(92), chr(92) * 2).replace('"', chr(92) + '"') + '"'


def parse_scene(path: str):
    # Plans the scene frame by frame: (keys held, pad buttons held, names to write).
    frames, size, bg, paused = [], (1920, 1080), None, None
    held = {}  # "KEY" or "pad:BUTTON" -> frames left

    def advance(n, rec=None):
        for i in range(n):
            keys = sorted(k for k, left in held.items() if left > 0 and not k.startswith("pad:"))
            pads = sorted(k[4:] for k, left in held.items() if left > 0 and k.startswith("pad:"))
            for k in list(held):
                held[k] -= 1
                if held[k] <= 0:
                    del held[k]
            names = [f"{rec}/{i + 1:05d}"] if rec else []
            frames.append([keys, pads, names])

    for raw in open(path, encoding="utf-8"):
        line = raw.split("#", 1)[0].strip()
        if not line:
            continue
        p = line.split()
        op = p[0]
        if op == "size":
            size = (int(p[1]), int(p[2]))
        elif op == "background":
            bg = os.path.join(os.path.dirname(os.path.abspath(path)), " ".join(p[1:]))
        elif op == "paused":
            paused = os.path.join(os.path.dirname(os.path.abspath(path)), " ".join(p[1:]))
        elif op == "wait":
            advance(max(1, round(float(p[1]) * FPS)))
        elif op in ("key", "pad"):
            held[("pad:" if op == "pad" else "") + p[1].upper()] = 1
            advance(2)
        elif op == "hold":
            # "hold pad:DPAD_DOWN 0.8" holds a pad button; the prefix stays lower case
            name = p[1]
            name = "pad:" + name[4:].upper() if name.lower().startswith("pad:") else name.upper()
            held[name] = max(1, round(float(p[2]) * FPS))
            advance(held[name] + 1)
        elif op == "shot":
            if not frames:
                advance(1)
            frames[-1][2].append(p[1])
        elif op == "frames":
            advance(max(1, round(float(p[2]) * FPS)), p[1])
        else:
            sys.exit(f"{path}: unknown step {op!r}")
    out = []
    for keys, pads, names in frames:
        out.append("{ {" + ", ".join(map(luau_str, keys)) + "}, {" + ", ".join(map(luau_str, pads))
                   + "}, {" + ", ".join(map(luau_str, names)) + "} }")
    shots = sum(len(names) for _, _, names in frames)
    return "{\n" + ",\n".join(out) + "\n}", size, bg, len(frames), shots, paused


# --- PNG ------------------------------------------------------------------

def png_read(path: str):
    """Returns (w, h, rgba bytearray). 8-bit RGB/RGBA/grey(+alpha), non-interlaced."""
    data = open(path, "rb").read()
    assert data[:8] == b"\x89PNG\r\n\x1a\n", path
    pos, idat, w = 8, [], 0
    while pos < len(data):
        n = struct.unpack(">I", data[pos:pos + 4])[0]
        kind = data[pos + 4:pos + 8]
        body = data[pos + 8:pos + 8 + n]
        if kind == b"IHDR":
            w, h, depth, ctype, _, _, inter = struct.unpack(">IIBBBBB", body)
            assert depth == 8 and inter == 0, f"{path}: only 8-bit non-interlaced PNGs"
        elif kind == b"IDAT":
            idat.append(body)
        pos += 12 + n
    ch = {0: 1, 2: 3, 4: 2, 6: 4}[ctype]
    raw = zlib.decompress(b"".join(idat))
    stride = w * ch
    out = bytearray(stride * h)
    prev = bytearray(stride)
    i = 0
    for y in range(h):
        f = raw[i]
        line = bytearray(raw[i + 1:i + 1 + stride])
        i += 1 + stride
        if f == 1:
            for x in range(ch, stride):
                line[x] = (line[x] + line[x - ch]) & 255
        elif f == 2:
            for x in range(stride):
                line[x] = (line[x] + prev[x]) & 255
        elif f == 3:
            for x in range(stride):
                a = line[x - ch] if x >= ch else 0
                line[x] = (line[x] + ((a + prev[x]) >> 1)) & 255
        elif f == 4:
            for x in range(stride):
                a = line[x - ch] if x >= ch else 0
                b = prev[x]
                c = prev[x - ch] if x >= ch else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if pa <= pb and pa <= pc else (b if pb <= pc else c)
                line[x] = (line[x] + pr) & 255
        out[y * stride:(y + 1) * stride] = line
        prev = line
    if ch == 4:
        return w, h, out
    rgba = bytearray(w * h * 4)
    for p in range(w * h):
        if ch == 3:
            rgba[p * 4:p * 4 + 3] = out[p * 3:p * 3 + 3]
            rgba[p * 4 + 3] = 255
        elif ch == 1:
            v = out[p]
            rgba[p * 4:p * 4 + 4] = bytes((v, v, v, 255))
        else:
            v = out[p * 2]
            rgba[p * 4:p * 4 + 4] = bytes((v, v, v, out[p * 2 + 1]))
    return w, h, rgba


def png_write(path: str, w: int, h: int, planes) -> None:
    r, g, b = planes
    rows = bytearray()
    for y in range(h):
        rows.append(0)
        o = y * w
        row = bytearray(w * 3)
        row[0::3] = r[o:o + w]
        row[1::3] = g[o:o + w]
        row[2::3] = b[o:o + w]
        rows += row

    def chunk(k: bytes, d: bytes) -> bytes:
        return struct.pack(">I", len(d)) + k + d + struct.pack(">I", zlib.crc32(k + d) & 0xFFFFFFFF)
    os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
                + chunk(b"IDAT", zlib.compress(bytes(rows), 6)) + chunk(b"IEND", b""))


# --- Render ------------------------------------------------------------------

_BACKDROPS = {}  # (background, w, h) -> its scaled r, g, b: built once, copied per frame


class Canvas:
    def __init__(self, w: int, h: int, bg):
        self.w, self.h = w, h
        key = (id(bg), w, h)
        if key in _BACKDROPS:
            self.r, self.g, self.b = (bytearray(c) for c in _BACKDROPS[key])
            return
        self._backdrop(w, h, bg)
        _BACKDROPS[key] = (bytes(self.r), bytes(self.g), bytes(self.b))

    def _backdrop(self, w: int, h: int, bg):
        if bg is not None:
            bw, bh, px = bg
            self.r, self.g, self.b = bytearray(w * h), bytearray(w * h), bytearray(w * h)
            for y in range(h):
                sy = min(bh - 1, y * bh // h)
                for x in range(w):
                    sx = min(bw - 1, x * bw // w)
                    i = (sy * bw + sx) * 4
                    o = y * w + x
                    self.r[o], self.g[o], self.b[o] = px[i], px[i + 1], px[i + 2]
        else:
            self.r, self.g, self.b = bytearray(w * h), bytearray(w * h), bytearray(w * h)
            for y in range(h):
                t = y / h
                v = (int(58 - 30 * t), int(66 - 34 * t), int(74 - 36 * t))
                o = y * w
                self.r[o:o + w] = bytes((v[0],)) * w
                self.g[o:o + w] = bytes((v[1],)) * w
                self.b[o:o + w] = bytes((v[2],)) * w

    def fill(self, x0, y0, x1, y1, c, a):
        """Solid rectangle (pixel bounds, fractional edges blended)."""
        if a <= 0:
            return
        ix0, iy0 = max(0, int(math.floor(x0))), max(0, int(math.floor(y0)))
        ix1, iy1 = min(self.w, int(math.ceil(x1))), min(self.h, int(math.ceil(y1)))
        if ix0 >= ix1 or iy0 >= iy1:
            return
        luts = {}

        def lut(cov):
            k = round(cov * 32)
            if k not in luts:
                aa = a * k / 32
                luts[k] = tuple(bytes(min(255, int(v * (1 - aa) + ch * aa + 0.5)) for v in range(256)) for ch in c)
            return luts[k]
        for y in range(iy0, iy1):
            cy = min(y + 1, y1) - max(y, y0)
            if cy <= 0:
                continue
            o = y * self.w
            # inner span
            sx0 = ix0 + (1 if x0 > ix0 else 0)
            sx1 = ix1 - (1 if x1 < ix1 else 0)
            t = lut(min(1.0, cy))
            if sx1 > sx0:
                self.r[o + sx0:o + sx1] = self.r[o + sx0:o + sx1].translate(t[0])
                self.g[o + sx0:o + sx1] = self.g[o + sx0:o + sx1].translate(t[1])
                self.b[o + sx0:o + sx1] = self.b[o + sx0:o + sx1].translate(t[2])
            for x in {ix0, ix1 - 1}:
                if sx0 <= x < sx1:
                    continue
                cx = min(x + 1, x1) - max(x, x0)
                if cx > 0:
                    tt = lut(min(1.0, cx * cy))
                    i = o + x
                    self.r[i], self.g[i], self.b[i] = tt[0][self.r[i]], tt[1][self.g[i]], tt[2][self.b[i]]

    def textured(self, x0, y0, x1, y1, tex, uv, c, a, heading):
        tw, th, px = tex
        u1, v1, u2, v2 = uv
        cx, cy = (x0 + x1) / 2, (y0 + y1) / 2
        hw, hh = (x1 - x0) / 2, (y1 - y0) / 2
        rad = math.radians(heading)
        cs, sn = math.cos(rad), math.sin(rad)
        ext = abs(hw * cs) + abs(hh * sn), abs(hw * sn) + abs(hh * cs)
        bx0, by0 = max(0, int(cx - ext[0])), max(0, int(cy - ext[1]))
        bx1, by1 = min(self.w, int(math.ceil(cx + ext[0]))), min(self.h, int(math.ceil(cy + ext[1])))
        if bx0 >= bx1 or by0 >= by1 or hw <= 0 or hh <= 0:
            return
        cr, cg, cb = c
        for y in range(by0, by1):
            o = y * self.w
            for x in range(bx0, bx1):
                dx, dy = x + 0.5 - cx, y + 0.5 - cy
                lx = dx * cs + dy * sn
                ly = -dx * sn + dy * cs
                fu = (lx + hw) / (2 * hw)
                fv = (ly + hh) / (2 * hh)
                if fu < 0 or fu >= 1 or fv < 0 or fv >= 1:
                    continue
                tu = (u1 + (u2 - u1) * fu) * tw - 0.5
                tv = (v1 + (v2 - v1) * fv) * th - 0.5
                iu, iv = int(math.floor(tu)), int(math.floor(tv))
                fu2, fv2 = tu - iu, tv - iv
                acc = [0.0, 0.0, 0.0, 0.0]
                for (ou, ov, wgt) in ((0, 0, (1 - fu2) * (1 - fv2)), (1, 0, fu2 * (1 - fv2)),
                                      (0, 1, (1 - fu2) * fv2), (1, 1, fu2 * fv2)):
                    if wgt <= 0:
                        continue
                    su = min(tw - 1, max(0, iu + ou))
                    sv = min(th - 1, max(0, iv + ov))
                    j = (sv * tw + su) * 4
                    sa = px[j + 3] * wgt
                    acc[0] += px[j] * sa
                    acc[1] += px[j + 1] * sa
                    acc[2] += px[j + 2] * sa
                    acc[3] += sa
                if acc[3] <= 0.5:
                    continue
                al = acc[3] / 255 * a
                sr, sg, sb = acc[0] / acc[3] * cr / 255, acc[1] / acc[3] * cg / 255, acc[2] / acc[3] * cb / 255
                i = o + x
                self.r[i] = min(255, int(self.r[i] * (1 - al) + sr * al + 0.5))
                self.g[i] = min(255, int(self.g[i] * (1 - al) + sg * al + 0.5))
                self.b[i] = min(255, int(self.b[i] * (1 - al) + sb * al + 0.5))


def render(pieces, size, ui_w, textures, bg, out_path):
    w, h = size
    cv = Canvas(w, h, bg)
    s = h / 1080.0
    for p in pieces:
        kind, x, y, pw, ph = p[0], *map(float, p[1:5])
        r, g, b, a = int(p[5]), int(p[6]), int(p[7]), float(p[8])
        key = p[9]
        uv = tuple(map(float, p[10:14]))
        heading = float(p[14])
        x0, y0, x1, y1 = x * s, y * s, (x + pw) * s, (y + ph) * s
        if kind == "rect" and heading == 0:
            cv.fill(x0, y0, x1, y1, (r, g, b), a)
            continue
        tex = textures.get(key)
        if tex is None:
            continue
        cv.textured(x0, y0, x1, y1, tex, uv, (r, g, b), a, heading)
    png_write(out_path, w, h, (cv.r, cv.g, cv.b))


def main() -> None:
    a = sys.argv[1:]
    if len(a) < 3:
        sys.exit(__doc__)

    def opt(name, default=None):
        return a[a.index(name) + 1] if name in a else default
    script, scene, out = map(os.path.abspath, a[:3])
    host = opt("--host", os.path.join(HERE, "..", "build", "hosts", "offline-demo", "vise-offline-demo.exe"))
    lib = os.path.abspath(opt("--lib", os.path.join(HERE, "lib")))
    steps, size, bg_path, total, shots, paused_path = parse_scene(scene)
    work = tempfile.mkdtemp(prefix="ui-kit-preview-")
    try:
        os.makedirs(os.path.join(work, "lib"))
        for name in os.listdir(lib):
            src = os.path.join(lib, name)
            if not os.path.isfile(src):
                continue
            if name.endswith(".luau") and name.startswith("ui_kit"):
                text = open(src, encoding="utf-8").read()
                text = 'local vise = require("ui_kit_fake_vise").vise\n' + text
                open(os.path.join(work, "lib", name), "w", encoding="utf-8").write(text)
            else:
                shutil.copy(src, os.path.join(work, "lib", name))
        open(os.path.join(work, "lib", "ui_kit_fake_vise.luau"), "w", encoding="utf-8").write(FAKE)
        body = open(script, encoding="utf-8").read()
        driver = (DRIVER.replace("__FRAMES__", steps).replace("__SW__", str(size[0]))
                  .replace("__SH__", str(size[1])).replace("__FPS__", str(FPS)))
        open(os.path.join(work, "preview_run.luau"), "w", encoding="utf-8").write(
            'local vise = require("ui_kit_fake_vise").vise\n' + body + "\n" + driver)
        # pictures the script loads by path, relative to its scripts folder
        pic_root = os.path.dirname(script)
        open(os.path.join(work, "vise.ini"), "w").write("[luau]\nmax_source_bytes = 262144\n")
        # One Enter = two host ticks and a written frame goes out 8 lines a
        # tick, so a busy frame (640 pieces) needs about 40 more Enters.
        enters = total // 2 + 1500 + shots * 45
        proc = subprocess.run([host, "--watch", work], input="\n" * enters + "quit\n", capture_output=True,
                              text=True, encoding="utf-8", errors="replace", timeout=600 + enters // 20)
        lines = proc.stdout.splitlines()
        if os.environ.get("UIK_DEBUG"):
            open(os.path.join(os.path.dirname(out), "preview-host.log"), "w", encoding="utf-8").write(proc.stdout + proc.stderr)
    finally:
        shutil.rmtree(work, ignore_errors=True)

    frames, cur, ok = [], None, False
    for line in lines:
        m = re.search(r"UIK (\w) ?(.*)$", line)
        if not m:
            if "rror" in line:
                print(line)
            continue
        k, rest = m.group(1), m.group(2)
        if k == "F":
            name, _n, paused = rest.rsplit(" ", 2)
            cur = (name, [], paused == "1")
            frames.append(cur)
        elif k == "S" and cur is not None:
            name, paused = rest.rsplit(" ", 1)
            cur = (name, cur[1], paused == "1")
            frames.append(cur)
        elif k == "P" and cur is not None:
            fields = rest.split()
            if len(fields) > 9:  # the key: %XX back to the characters (__field)
                fields[9] = re.sub(r"%([0-9A-Fa-f]{2})", lambda m: chr(int(m.group(1), 16)), fields[9])
            cur[1].append(fields)
        elif k == "L":
            print("log:", rest)
    for line in lines:
        if "UIK DONE" in line:
            ok = True
        if "UIK ERROR" in line or "rror" in line:
            print(line.strip())
    if not ok:
        sys.exit("the script did not finish: see the lines above")
    textures = {}
    textures["-"] = png_read(os.path.join(lib, "ui_kit_atlas.png"))
    bg = png_read(bg_path) if bg_path else None
    paused_bg = png_read(paused_path) if paused_path else bg
    for name, pieces, _paused in frames:
        for p in pieces:
            key = p[9]
            if key.startswith("PIC:") and key not in textures:
                path = os.path.join(pic_root, key[4:])
                if not os.path.exists(path):  # lib/... pictures: beside the kit's lib folder
                    path = os.path.join(os.path.dirname(lib), key[4:])
                try:
                    textures[key] = png_read(path)
                except (OSError, AssertionError, KeyError) as e:
                    print(f"picture {path}: {e}")
                    textures[key] = None
    os.makedirs(out, exist_ok=True)
    last, last_path = None, None
    for name, pieces, paused in frames:
        path = os.path.join(out, name + ".png")
        back = paused_bg if paused else bg
        if (pieces, back) == last:  # a still menu: the same picture as the frame before
            os.makedirs(os.path.dirname(path), exist_ok=True)
            shutil.copyfile(last_path, path)
        else:
            render(pieces, size, None, textures, back, path)
            last, last_path = (pieces, back), path
        print(f"{path}: {len(pieces)} pieces")


if __name__ == "__main__":
    main()
