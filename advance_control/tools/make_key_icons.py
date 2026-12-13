"""Generate the 64x64 keyboard key-cap icons used by the icon reader.

Two themes are written:

  normal/     near-black cap, white border, white glyph   (default prompts)
  highlight/  white cap, white border, black glyph        (selected / pressed)

Both use the same rounded-square geometry so swapping a theme does not move
anything.  An extra ``key_unknown`` icon (a question mark) is included for
bindings whose key cannot be identified.

Usage:
    python make_key_icons.py [--out DIR] [--contact-sheet]

``index.json`` in the output directory carries the Windows virtual-key code
and the set-1 scan code for every key, which is what the plugin needs later to
map a binding to the right picture.
"""

from __future__ import annotations

import argparse
import json
import math
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

SIZE = 64
SS = 4  # supersampling factor; everything is drawn at 4x and shrunk at the end
W = SIZE * SS

FONT_BOLD = r"C:\Windows\Fonts\segoeuib.ttf"

THEMES = {
    "normal": {
        "cap": (6, 6, 7, 255),
        "border": (255, 255, 255, 255),
        "fg": (255, 255, 255, 255),
        "sheet_bg": (24, 24, 28),
    },
    "highlight": {
        "cap": (255, 255, 255, 255),
        "border": (255, 255, 255, 255),
        "fg": (6, 6, 7, 255),
        "sheet_bg": (72, 76, 86),
    },
}

# Set per render(); the glyph helpers read these so both themes share the code.
_FG = THEMES["normal"]["fg"]
_BG = THEMES["normal"]["cap"]

# Filled in by build_key_table(): (name, label, vk, scan, kind)
#   kind = "text" (default), "arrow-up/down/left/right", "win", "menu", "return",
#          "backspace", "space"
KEYS: list[tuple[str, str, int, int, str]] = []


def add(name: str, label: str, vk: int, scan: int, kind: str = "text") -> None:
    KEYS.append((name, label, vk, scan, kind))


def build_key_table() -> None:
    # --- function row -----------------------------------------------------
    add("escape", "Esc", 0x1B, 0x01)
    for i in range(12):
        scan = 0x3B + i if i < 10 else 0x57 + (i - 10)
        add(f"f{i + 1}", f"F{i + 1}", 0x70 + i, scan)
    add("print_screen", "PrtSc", 0x2C, 0xE037)
    add("scroll_lock", "ScrLk", 0x91, 0x46)
    add("pause", "Pause", 0x13, 0xE11D)

    # --- number row + navigation block + numpad top ----------------------
    add("grave", "`", 0xC0, 0x29)
    for i, ch in enumerate("1234567890"):
        add(ch, ch, 0x31 + i if ch != "0" else 0x30, 0x02 + i)
    add("minus", "-", 0xBD, 0x0C)
    add("equals", "=", 0xBB, 0x0D)
    add("backspace", "Backspace", 0x08, 0x0E, "backspace")
    add("insert", "Ins", 0x2D, 0xE052)
    add("home", "Home", 0x24, 0xE047)
    add("page_up", "PgUp", 0x21, 0xE049)
    add("num_lock", "Num\nLock", 0x90, 0x45)
    add("numpad_divide", "/", 0x6F, 0xE035)
    add("numpad_multiply", "*", 0x6A, 0x37)
    add("numpad_subtract", "-", 0x6D, 0x4A)

    # --- QWERTY row -------------------------------------------------------
    add("tab", "Tab", 0x09, 0x0F)
    for i, ch in enumerate("qwertyuiop"):
        add(ch, ch.upper(), 0x51 + i, 0x10 + i)
    add("left_bracket", "[", 0xDB, 0x1A)
    add("right_bracket", "]", 0xDD, 0x1B)
    add("backslash", "\\", 0xDC, 0x2B)
    add("delete", "Del", 0x2E, 0xE053)
    add("end", "End", 0x23, 0xE04F)
    add("page_down", "PgDn", 0x22, 0xE051)
    for i, ch in enumerate("789"):
        add(f"numpad_{ch}", ch, 0x67 + i, 0x47 + i)
    add("numpad_add", "+", 0x6B, 0x4E)

    # --- home row ---------------------------------------------------------
    add("caps_lock", "Caps", 0x14, 0x3A)
    for i, ch in enumerate("asdfghjkl"):
        add(ch, ch.upper(), 0x41 + i, 0x1E + i)
    add("semicolon", ";", 0xBA, 0x27)
    add("apostrophe", "'", 0xDE, 0x28)
    add("enter", "Enter", 0x0D, 0x1C)
    for i, ch in enumerate("456"):
        add(f"numpad_{ch}", ch, 0x64 + i, 0x4B + i)

    # --- shift row --------------------------------------------------------
    add("shift_left", "Shift", 0xA0, 0x2A)
    add("iso_extra", "<>", 0xE2, 0x56)
    for i, ch in enumerate("zxcvbnm"):
        add(ch, ch.upper(), 0x5A + i, 0x2C + i)
    add("comma", ",", 0xBC, 0x33)
    add("period", ".", 0xBE, 0x34)
    add("slash", "/", 0xBF, 0x35)
    add("shift_right", "Shift", 0xA1, 0x36)
    add("arrow_up", "", 0x26, 0xE048, "arrow-up")
    for i, ch in enumerate("123"):
        add(f"numpad_{ch}", ch, 0x61 + i, 0x4F + i)
    add("numpad_enter", "", 0x0D, 0xE01C, "return")

    # --- bottom row -------------------------------------------------------
    add("ctrl_left", "Ctrl", 0xA2, 0x1D)
    add("win_left", "", 0x5B, 0xE05B, "win")
    add("alt_left", "Alt", 0xA4, 0x38)
    add("space", "Space", 0x20, 0x39, "space")
    add("alt_right", "Alt", 0xA5, 0xE038)
    add("win_right", "", 0x5C, 0xE05C, "win")
    add("menu", "", 0x5D, 0xE05D, "menu")
    add("ctrl_right", "Ctrl", 0xA3, 0xE01D)
    add("arrow_left", "", 0x25, 0xE04B, "arrow-left")
    add("arrow_down", "", 0x28, 0xE050, "arrow-down")
    add("arrow_right", "", 0x27, 0xE04D, "arrow-right")
    add("numpad_0", "0", 0x60, 0x52)
    add("numpad_decimal", ".", 0x6E, 0x53)

    # --- fallback for bindings we cannot identify -------------------------
    add("unknown", "?", 0, 0)


def cap_image(theme: dict) -> Image.Image:
    """Near-black (normal) or white (highlight) rounded square with a white border."""
    inset = 3 * SS
    radius = 10 * SS
    cap = Image.new("RGBA", (W, W), (0, 0, 0, 0))
    d = ImageDraw.Draw(cap)
    d.rounded_rectangle((inset, inset, W - inset, W - inset), radius=radius,
                        fill=theme["cap"], outline=theme["border"], width=2 * SS)
    return cap


def measure(font: ImageFont.FreeTypeFont, lines: list[str]) -> tuple[int, int]:
    widths = [font.getlength(line) for line in lines]
    height = 0
    for line in lines:
        bbox = font.getbbox(line or "M")
        height += bbox[3] - bbox[1] if bbox[3] > bbox[1] else font.size
    return (max(widths) if widths else 0), height


def draw_label(img: Image.Image, label: str) -> None:
    lines = label.split("\n")
    max_w = W - 20 * SS
    max_h = W - 24 * SS
    size = int(38 * SS)
    while size > 8 * SS:
        font = ImageFont.truetype(FONT_BOLD, size)
        w, _ = measure(font, lines)
        if w <= max_w:
            break
        size -= SS // 2
    while size > 8 * SS:
        font = ImageFont.truetype(FONT_BOLD, size)
        _, h = measure(font, lines)
        if h <= max_h:
            break
        size -= SS // 2

    draw = ImageDraw.Draw(img)
    boxes = [font.getbbox(line or "M") for line in lines]
    heights = [b[3] - b[1] for b in boxes]
    gap = int(size * 0.14)
    total = sum(heights) + gap * (len(lines) - 1)
    y = (W - total) / 2
    for line, box, h in zip(lines, boxes, heights):
        w = font.getlength(line)
        x = (W - w) / 2
        draw.text((x, y - box[1]), line, font=font, fill=_FG)
        y += h + gap


def draw_arrow(img: Image.Image, direction: str) -> None:
    """A triangular head on a rectangular stem, rotated per direction."""
    d = ImageDraw.Draw(img)
    span = 15 * SS
    head_half = 12 * SS
    stem_half = 4 * SS
    c = W / 2
    pts = [
        (0, -span),
        (head_half, -span * 0.25),
        (stem_half, -span * 0.25),
        (stem_half, span),
        (-stem_half, span),
        (-stem_half, -span * 0.25),
        (-head_half, -span * 0.25),
    ]
    angle = {"arrow-up": 0, "arrow-right": 90, "arrow-down": 180, "arrow-left": 270}[direction]
    rad = math.radians(angle)
    cos_a, sin_a = math.cos(rad), math.sin(rad)
    rotated = [(c + x * cos_a - y * sin_a, c + x * sin_a + y * cos_a) for x, y in pts]
    d.polygon(rotated, fill=_FG)


def draw_win(img: Image.Image) -> None:
    d = ImageDraw.Draw(img)
    gap = 3 * SS
    cell = 9 * SS
    origin = W / 2 - cell - gap / 2
    for row in range(2):
        for col in range(2):
            x = origin + col * (cell + gap)
            y = origin + row * (cell + gap)
            d.rectangle((x, y, x + cell, y + cell), fill=_FG)


def draw_menu(img: Image.Image) -> None:
    d = ImageDraw.Draw(img)
    x0 = W / 2 - 12 * SS
    x1 = W / 2 + 8 * SS
    for i in range(3):
        y = W / 2 - 8 * SS + i * 8 * SS
        d.line((x0, y, x1, y), fill=_FG, width=int(2.4 * SS))
    d.polygon([(x1 + 3 * SS, W / 2 - 8 * SS), (x1 + 3 * SS, W / 2 + 8 * SS),
               (x1 + 9 * SS, W / 2)], fill=_FG)


def draw_return(img: Image.Image) -> None:
    d = ImageDraw.Draw(img)
    right = W / 2 + 11 * SS
    left = W / 2 - 9 * SS
    top = W / 2 - 9 * SS
    bottom = W / 2 + 9 * SS
    width = int(2.6 * SS)
    d.line((right, top, right, bottom), fill=_FG, width=width)
    d.line((right, bottom, left + 4 * SS, bottom), fill=_FG, width=width)
    d.polygon([(left, bottom), (left + 7 * SS, bottom - 5 * SS),
               (left + 7 * SS, bottom + 5 * SS)], fill=_FG)


def draw_backspace(img: Image.Image) -> None:
    """A left-pointing pentagon with a cut-out x, the usual backspace glyph."""
    d = ImageDraw.Draw(img)
    c = W / 2
    s = 15 * SS
    pts = [(c - s, c), (c - s * 0.62, c - s * 0.85), (c + s, c - s * 0.85),
           (c + s, c + s * 0.85), (c - s * 0.62, c + s * 0.85)]
    d.polygon(pts, fill=_FG)
    width = int(2.4 * SS)
    d.line((c - s * 0.18, c - s * 0.36, c + s * 0.42, c + s * 0.36),
           fill=_BG, width=width)
    d.line((c + s * 0.42, c - s * 0.36, c - s * 0.18, c + s * 0.36),
           fill=_BG, width=width)


def draw_space(img: Image.Image) -> None:
    """The open-box space glyph: a wide baseline with short uprights at both ends."""
    d = ImageDraw.Draw(img)
    c = W / 2
    half = 17 * SS
    bar = 3.6 * SS
    tick = 9 * SS
    width = int(bar)
    points = [(c - half, c - tick), (c - half, c + bar / 2),
              (c + half, c + bar / 2), (c + half, c - tick)]
    d.line(points, fill=_FG, width=width, joint="curve")
    r = width / 2
    for x in (c - half, c + half):
        d.ellipse((x - r, c - tick - r, x + r, c - tick + r), fill=_FG)


def render(label: str, kind: str, theme: dict) -> Image.Image:
    global _FG, _BG
    _FG = theme["fg"]
    _BG = theme["cap"]

    img = Image.new("RGBA", (W, W), (0, 0, 0, 0))
    img.alpha_composite(cap_image(theme))

    if kind == "text":
        draw_label(img, label)
    elif kind.startswith("arrow-"):
        draw_arrow(img, kind)
    elif kind == "win":
        draw_win(img)
    elif kind == "menu":
        draw_menu(img)
    elif kind == "return":
        draw_return(img)
    elif kind == "backspace":
        draw_backspace(img)
    elif kind == "space":
        draw_space(img)

    return img.resize((SIZE, SIZE), Image.LANCZOS)


def contact_sheet(images: list[tuple[str, Image.Image]], out: Path, background: tuple[int, int, int],
                  title: str) -> None:
    cols = 12
    pad = 10
    cell = SIZE + pad
    rows = (len(images) + cols - 1) // cols
    sheet_w = cols * cell + pad
    sheet_h = rows * cell + pad + 18
    sheet = Image.new("RGB", (sheet_w, sheet_h), background)
    d = ImageDraw.Draw(sheet)
    small = ImageFont.truetype(FONT_BOLD, 9)
    for i, (_, im) in enumerate(images):
        x = pad + (i % cols) * cell
        y = pad + (i // cols) * cell
        sheet.paste(im, (x, y), im)
    d.text((pad, sheet_h - 15), title, font=small,
           fill=(200, 200, 205) if sum(background) < 400 else (40, 40, 45))
    sheet.save(out)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--out", default=str(Path(__file__).resolve().parent.parent / "key_icons"))
    parser.add_argument("--contact-sheet", action="store_true")
    args = parser.parse_args()

    build_key_table()
    root = Path(args.out)
    root.mkdir(parents=True, exist_ok=True)

    for theme_name, theme in THEMES.items():
        out = root / theme_name
        out.mkdir(parents=True, exist_ok=True)
        rendered: list[tuple[str, Image.Image]] = []
        for name, label, vk, scan, kind in sorted(KEYS):
            image = render(label, kind, theme)
            image.save(out / f"key_{name}.png", "PNG")
            rendered.append((name, image))
        if args.contact_sheet:
            contact_sheet(rendered, out / "_contact_sheet.png", theme["sheet_bg"],
                          f"advance_control key icons / {theme_name} — "
                          f"{len(rendered)} files, 64x64 RGBA")
        print(f"wrote {len(rendered)} icons to {out}")

    manifest = []
    for name, label, vk, scan, _ in sorted(KEYS):
        manifest.append({
            "name": f"key_{name}",
            "label": label.replace("\n", " "),
            "vk": f"0x{vk:02X}" if vk else None,
            "scan": f"0x{scan:04X}" if scan else None,
        })
    (root / "index.json").write_text(
        json.dumps(manifest, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
