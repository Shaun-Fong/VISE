"""按键图标生成器：生成 `advance_control\\icon\\<键名>.png`。

插件（0.17.x）按 keymap 里每个手柄按钮**第一条**绑定的键名去找
`advance_control\\icon\\<键名>.png`，键名和 `keymap.cpp` 的 `key_label()` 输出一致：
`A`-`Z`、`0`-`9`、`F1`-`F24`、`Space`、`Enter`、`Tab`、`Esc`、`Backspace`、`Delete`、
`Insert`、`Home`、`End`、`PageUp`、`PageDown`、`Up`、`Down`、`Left`、`Right`、`Shift`、
`LShift`、`RShift`、`Ctrl`、`LCtrl`、`RCtrl`、`Alt`、`LAlt`、`RAlt`、`CapsLock`、
`Mouse1`-`Mouse5`、`WheelUp`、`WheelDown`。

画的是“键帽”：黑底圆角方块 + 白色描边 + 中间的白字（96x96，透明底）。空格、回车、
退格、Tab、Shift、方向键等用键盘上常见的符号；长名字用缩写，因为游戏里每张图最终会被
量化成 32x32 的色块，超过两个字符基本糊成一团。

用法（任意 Python 3 + Pillow）：

    python gen_key_icons.py --out ..\\..\\custom-plugins\\advance_control\\icon
    python gen_key_icons.py --out out --preview preview.png     # 顺便出预览图
    python gen_key_icons.py --out out --opaque                  # 角上不透明（万一游戏不吃 alpha）

`--preview` 出来的图：左边是原图，右边是插件量化后实际画出来的样子（黑底模拟游戏界面）。
"""

import argparse
import os

from PIL import Image, ImageDraw, ImageFont

FONT_TEXT = r"C:\Windows\Fonts\segoeuib.ttf"
FONT_SYMBOL = r"C:\Windows\Fonts\seguisym.ttf"

FILL = (0, 0, 0, 255)
EDGE = (255, 255, 255, 255)
INK = (255, 255, 255, 255)

# 键名 -> (要画的字, 字体)。没列出来的按名字推：单字符直接用，F 键用 F<数字>。
CAPTIONS = {
    "Space": ("\u2423", FONT_SYMBOL),          # ␣ 空格符号
    "Enter": ("\u21b5", FONT_SYMBOL),          # ↵
    "Tab": ("\u21e5", FONT_SYMBOL),            # ⇥
    "Esc": ("Esc", FONT_TEXT),
    "Backspace": ("\u232b", FONT_SYMBOL),      # ⌫
    "Delete": ("\u2326", FONT_SYMBOL),         # ⌦
    "Insert": ("Ins", FONT_TEXT),
    "Home": ("\u2302", FONT_SYMBOL),           # ⌂
    "End": ("End", FONT_TEXT),
    "PageUp": ("\u21de", FONT_SYMBOL),         # ⇞
    "PageDown": ("\u21df", FONT_SYMBOL),       # ⇟
    "Up": ("\u2191", FONT_SYMBOL),
    "Down": ("\u2193", FONT_SYMBOL),
    "Left": ("\u2190", FONT_SYMBOL),
    "Right": ("\u2192", FONT_SYMBOL),
    "Shift": ("\u21e7", FONT_SYMBOL),          # ⇧
    "LShift": ("\u21e7", FONT_SYMBOL),
    "RShift": ("\u21e7", FONT_SYMBOL),
    "Ctrl": ("Ctrl", FONT_TEXT),
    "LCtrl": ("Ctrl", FONT_TEXT),
    "RCtrl": ("Ctrl", FONT_TEXT),
    "Alt": ("Alt", FONT_TEXT),
    "LAlt": ("Alt", FONT_TEXT),
    "RAlt": ("Alt", FONT_TEXT),
    "CapsLock": ("\u21ea", FONT_SYMBOL),       # ⇪
    "WheelUp": ("W\u2191", FONT_SYMBOL),
    "WheelDown": ("W\u2193", FONT_SYMBOL),
}

LABELS = (
    [chr(code) for code in range(ord("A"), ord("Z") + 1)]
    + [str(digit) for digit in range(10)]
    + ["F%d" % (index + 1) for index in range(24)]
    + [
        "Space", "Enter", "Tab", "Esc", "Backspace", "Delete", "Insert", "Home", "End",
        "PageUp", "PageDown", "Up", "Down", "Left", "Right", "Shift", "LShift", "RShift",
        "Ctrl", "LCtrl", "RCtrl", "Alt", "LAlt", "RAlt", "CapsLock",
        "Mouse1", "Mouse2", "Mouse3", "Mouse4", "Mouse5", "WheelUp", "WheelDown",
    ]
)


def caption_for(label):
    if label in CAPTIONS:
        return CAPTIONS[label]
    if len(label) == 1:
        return (label, FONT_TEXT)
    if label.startswith("Mouse"):
        return ("M" + label[5:], FONT_TEXT)
    return (label, FONT_TEXT)


def render(label, size, opaque=False):
    image = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    draw = ImageDraw.Draw(image)
    inset = max(1, round(size * 0.02))
    radius = max(2, round(size * 0.12))
    edge = max(2, round(size * 0.055))
    if opaque:
        draw.rectangle([0, 0, size - 1, size - 1], fill=FILL)
    draw.rounded_rectangle(
        [inset, inset, size - 1 - inset, size - 1 - inset],
        radius=radius,
        fill=FILL,
        outline=EDGE,
        width=edge,
    )
    text, font_path = caption_for(label)
    if text == "bar":
        bar_w = round(size * 0.46)
        bar_h = max(2, round(size * 0.10))
        x0 = (size - bar_w) // 2
        y0 = (size - bar_h) // 2
        draw.rounded_rectangle([x0, y0, x0 + bar_w, y0 + bar_h], radius=bar_h // 2, fill=INK)
        return image

    limit_w = size * 0.62
    limit_h = size * 0.44
    best = None
    for point in range(round(size * 0.62), 6, -1):
        font = ImageFont.truetype(font_path, point)
        left, top, right, bottom = font.getbbox(text)
        width = right - left
        height = bottom - top
        if width <= limit_w and height <= limit_h:
            best = (font, left, top, right, bottom)
            break
    if best is None:
        font = ImageFont.truetype(font_path, 8)
        left, top, right, bottom = font.getbbox(text)
        best = (font, left, top, right, bottom)
    font, left, top, right, bottom = best
    # 光学校正：按实际墨迹包围盒居中，再往下压一点点（大写字母的视觉中心偏低）。
    x = (size - (right - left)) / 2.0 - left
    y = (size - (bottom - top)) / 2.0 - top + size * 0.02
    draw.text((x, y), text, font=font, fill=INK)
    return image


def mosaic(image, grid=32):
    """复刻 ac_gfx.cpp 的 gfx_mosaic_rects：格心取样、5 位量化、贪心合并，返回矩形和颜色。"""
    width, height = image.size
    pixels = image.load()
    cells = []
    for gy in range(grid):
        row = []
        py = min(height - 1, (2 * gy * height + height) // (2 * grid))
        for gx in range(grid):
            px = min(width - 1, (2 * gx * width + width) // (2 * grid))
            r, g, b, a = pixels[px, py]
            if a == 0:
                r = g = b = 0
            elif a != 255:
                r = min(255, r * 255 // a)
                g = min(255, g * 255 // a)
                b = min(255, b * 255 // a)
            row.append(((a << 24) | ((r & 0xF8) << 16) | ((g & 0xF8) << 8) | (b & 0xF8)))
        cells.append(row)

    used = [[False] * grid for _ in range(grid)]
    quads = []
    for gy in range(grid):
        for gx in range(grid):
            if used[gy][gx]:
                continue
            color = cells[gy][gx]
            x1 = gx
            while x1 + 1 < grid and not used[gy][x1 + 1] and cells[gy][x1 + 1] == color:
                x1 += 1
            y1 = gy
            while y1 + 1 < grid:
                if any(used[y1 + 1][x] or cells[y1 + 1][x] != color for x in range(gx, x1 + 1)):
                    break
                y1 += 1
            for y in range(gy, y1 + 1):
                for x in range(gx, x1 + 1):
                    used[y][x] = True
            quads.append((gx, gy, x1 + 1, y1 + 1, color))
    return quads, grid


def paint_mosaic(quads, grid, size):
    image = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    draw = ImageDraw.Draw(image)
    step = size / float(grid)
    for gx0, gy0, gx1, gy1, color in quads:
        a = (color >> 24) & 0xFF
        r = (color >> 16) & 0xFF
        g = (color >> 8) & 0xFF
        b = color & 0xFF
        draw.rectangle(
            [int(gx0 * step), int(gy0 * step), int(gx1 * step) - 1, int(gy1 * step) - 1],
            fill=(r, g, b, a),
        )
    return image


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--out", required=True, help="输出目录（advance_control\\icon）")
    parser.add_argument("--size", type=int, default=96)
    parser.add_argument("--opaque", action="store_true", help="角上不透明")
    parser.add_argument("--preview", default=None, help="写一张预览图")
    parser.add_argument("--grid", type=int, default=32, help="量化格子数（插件里是 32）")
    args = parser.parse_args()

    os.makedirs(args.out, exist_ok=True)
    rendered = []
    worst = 0
    for label in LABELS:
        image = render(label, args.size, args.opaque)
        image.save(os.path.join(args.out, label + ".png"))
        quads, grid = mosaic(image, args.grid)
        worst = max(worst, len(quads))
        rendered.append((label, image, quads, grid))
        if len(quads) > 255:
            print("!! %s 需要 %d 个色块，超过 255，插件会跳过这个图标" % (label, len(quads)))
    print("生成 %d 张图标 -> %s（最多色块数 %d）" % (len(rendered), args.out, worst))

    if args.preview:
        columns = 8
        cell = args.size
        gap = 6
        label_h = 16
        rows = (len(rendered) + columns - 1) // columns
        sheet = Image.new("RGBA", (columns * (cell * 2 + gap) + gap, rows * (cell + label_h + gap) + gap),
                          (24, 26, 30, 255))
        draw = ImageDraw.Draw(sheet)
        font = ImageFont.truetype(FONT_TEXT, 12)
        for index, (label, image, quads, grid) in enumerate(rendered):
            cx = gap + (index % columns) * (cell * 2 + gap)
            cy = gap + (index // columns) * (cell + label_h + gap)
            sheet.alpha_composite(image, (cx, cy))
            actual = paint_mosaic(quads, grid, cell)
            backdrop = Image.new("RGBA", (cell, cell), (34, 37, 43, 255))
            backdrop.alpha_composite(actual)
            sheet.alpha_composite(backdrop, (cx + cell, cy))
            draw.text((cx, cy + cell), label, font=font, fill=(200, 205, 212, 255))
        sheet.convert("RGB").save(args.preview)
        print("预览图 ->", args.preview)


if __name__ == "__main__":
    main()
