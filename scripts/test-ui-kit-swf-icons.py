#!/usr/bin/env python3
"""Tests scripts/ui_kit_swf_icons.py on a small SWF built here: a sprite that
places a filled square and a stroked line, exported under a button's name."""
import os
import struct
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ui_kit_swf_icons as icons  # noqa: E402


class Bits:
    def __init__(self):
        self.bits = []

    def ub(self, v, n):
        self.bits += [(v >> (n - 1 - i)) & 1 for i in range(n)]

    def sb(self, v, n):
        self.ub(v & ((1 << n) - 1), n)

    def bytes(self):
        b = self.bits + [0] * (-len(self.bits) % 8)
        return bytes(int("".join(map(str, b[i:i + 8])), 2) for i in range(0, len(b), 8))


def rect(x0, x1, y0, y1):
    w = Bits()
    w.ub(12, 5)
    for v in (x0, x1, y0, y1):
        w.sb(v, 12)
    return w.bytes()


def tag(code, body):
    if len(body) < 63:
        return struct.pack("<H", code << 6 | len(body)) + body
    return struct.pack("<HI", code << 6 | 63, len(body)) + body


def edge(w, dx, dy):
    w.ub(1, 1)  # edge
    w.ub(1, 1)  # straight
    w.ub(12 - 2, 4)
    if dx and dy:
        w.ub(1, 1)
        w.sb(dx, 12)
        w.sb(dy, 12)
    else:
        w.ub(0, 1)
        w.ub(1 if dy else 0, 1)
        w.sb(dy or dx, 12)


def move(w, flags, x, y):
    w.ub(0, 1)
    w.ub(flags | 1, 5)
    w.ub(12, 5)
    w.sb(x, 12)
    w.sb(y, 12)


def square():
    """id 1: a red square 0..200 twips (fill style 1 on its right side)."""
    body = struct.pack("<H", 1) + rect(0, 200, 0, 200)
    body += bytes([1, 0, 255, 0, 0, 255]) + bytes([0])  # one solid fill, no lines
    w = Bits()
    w.ub(1, 4)
    w.ub(0, 4)
    move(w, 4, 0, 0)
    w.ub(1, 1)  # fill1 = 1
    for dx, dy in ((200, 0), (0, 200), (-200, 0), (0, -200)):
        edge(w, dx, dy)
    w.ub(0, 6)  # end
    return tag(32, body + w.bytes())


def line():
    """id 3: a blue line 200 twips long, 40 twips wide."""
    body = struct.pack("<H", 3) + rect(-20, 220, -20, 20)
    body += bytes([0]) + bytes([1]) + struct.pack("<H", 40) + bytes([0, 0, 255, 255])
    w = Bits()
    w.ub(0, 4)
    w.ub(1, 4)
    move(w, 8, 0, 0)
    w.ub(1, 1)  # line style 1
    edge(w, 200, 0)
    w.ub(0, 6)
    return tag(32, body + w.bytes())


def place(depth, char, tx, ty):
    m = Bits()
    m.ub(0, 1)
    m.ub(0, 1)
    m.ub(12, 5)
    m.sb(tx, 12)
    m.sb(ty, 12)
    return tag(26, bytes([0x06]) + struct.pack("<HH", depth, char) + m.bytes())


def swf(name, remove_line=False):
    sprite = struct.pack("<HH", 2, 1) + place(1, 1, 100, 100) + place(2, 3, 100, 400)
    if remove_line:  # RemoveObject2 at depth 2 before the frame shows
        sprite += tag(28, struct.pack("<H", 2))
    sprite += tag(1, b"") + tag(0, b"")
    export = struct.pack("<HH", 1, 2) + name.encode() + b"\0"
    body = rect(0, 2000, 0, 2000) + struct.pack("<HH", 0x1800, 1)
    body += square() + line() + tag(39, sprite) + tag(56, export) + tag(0, b"")
    return b"FWS" + bytes([10]) + struct.pack("<I", 8 + len(body)) + body


def main():
    name = "platform_xbsx.input_icons.Main_Button_30"
    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, "input_icons.gfx")
        with open(path, "wb") as f:
            f.write(swf(name))
        assert icons.list_icons(path) == {name: 2}, icons.list_icons(path)
        # square 100..300 x 100..300; line 100..300 at y 400, 20 twips each side
        assert icons.bounds(path, name) == (80, 100, 320, 420), icons.bounds(path, name)
        w, h, px = icons.render(path, name, 0.1, pad=2)
        assert (w, h) == (28, 36), (w, h)

        def at(x, y):
            return tuple(px[(y * w + x) * 4:(y * w + x) * 4 + 4])
        # pixel = twip * 0.1 + pad - bounds origin * 0.1
        assert at(14, 12) == (255, 0, 0, 255), at(14, 12)   # inside the square
        assert at(14, 32)[2] == 255 and at(14, 32)[3] > 200, at(14, 32)  # on the line
        assert at(14, 26)[3] == 0, at(14, 26)                # between them
        assert at(0, 0)[3] == 0, at(0, 0)                    # outside
        # At 0.01 px a twip the 40-twip line is drawn a pixel wide: bounds hold it.
        assert icons.bounds(path, name, 0.01) == (50, 100, 350, 450), icons.bounds(path, name, 0.01)
        # A part removed before the frame shows is not drawn; the changed file
        # is read again, not taken from the cache.
        with open(path, "wb") as f:
            f.write(swf(name, remove_line=True))
        assert icons.bounds(path, name) == (100, 100, 300, 300), icons.bounds(path, name)
    print("test-ui-kit-swf-icons: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
