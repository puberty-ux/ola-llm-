"""Ola Pro's images: pro/brand/icon0.png (512x512), pic1.png (1920x1080) and logo.bin (Garlic's PIMG format:
"PIMG", u32 count, then per image <HHI width, height, offset of RGBA bytes; the mark at 48 and 168 px).

Run: python3 pro/make_brand.py   (needs Pillow and the DejaVu Sans Bold font)
"""

import struct
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

OUT = Path(__file__).resolve().parent / "brand"
FONT = "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"
BG = (11, 16, 32)
LEFT, RIGHT = (124, 92, 255), (64, 160, 255)


def gradient(w, h):
    g = Image.new("RGB", (w, h))
    px = g.load()
    for x in range(w):
        t = x / max(1, w - 1)
        c = tuple(int(LEFT[i] + (RIGHT[i] - LEFT[i]) * t) for i in range(3))
        for y in range(h):
            px[x, y] = c
    return g


def mark(size, ss=4):
    """The round gradient badge with a white O, on a transparent background."""
    s = size * ss
    mask = Image.new("L", (s, s), 0)
    ImageDraw.Draw(mask).ellipse((0, 0, s - 1, s - 1), fill=255)
    im = Image.new("RGBA", (s, s), (0, 0, 0, 0))
    im.paste(gradient(s, s), (0, 0), mask)
    d = ImageDraw.Draw(im)
    f = ImageFont.truetype(FONT, int(s * 0.58))
    d.text((s / 2, s / 2 + s * 0.02), "O", font=f, fill=(255, 255, 255, 255), anchor="mm")
    return im.resize((size, size), Image.LANCZOS)


def icon():
    im = Image.new("RGB", (512, 512), BG)
    badge = mark(300)
    im.paste(badge, (106, 50), badge)
    d = ImageDraw.Draw(im)
    f = ImageFont.truetype(FONT, 64)
    d.text((256, 430), "Ola", font=f, fill=(236, 240, 255), anchor="mm")
    pill = Image.new("RGBA", (120, 52), (0, 0, 0, 0))
    pd = ImageDraw.Draw(pill)
    pd.rounded_rectangle((0, 0, 119, 51), radius=26, fill=(255, 255, 255, 255))
    pd.text((60, 27), "PRO", font=ImageFont.truetype(FONT, 30), fill=(108, 92, 255, 255), anchor="mm")
    im.paste(pill, (360, 60), pill)
    return im


def background():
    w, h = 1920, 1080
    im = Image.new("RGB", (w, h), BG)
    glow = Image.new("RGB", (w, h), BG)
    gd = ImageDraw.Draw(glow)
    for r in range(700, 0, -10):   # a soft violet glow at the top left, a blue one at the bottom right
        a = (700 - r) / 700
        gd.ellipse((-200 - r, -300 - r, -200 + r, -300 + r), fill=tuple(int(BG[i] + (LEFT[i] - BG[i]) * a * 0.35) for i in range(3)))
    im = Image.blend(im, glow, 1.0)
    badge = mark(260)
    im.paste(badge, (w // 2 - 130, 330), badge)
    d = ImageDraw.Draw(im)
    d.text((w // 2, 680), "Ola Pro", font=ImageFont.truetype(FONT, 96), fill=(236, 240, 255), anchor="mm")
    d.text((w // 2, 770), "Qwen3.5-9B on your PS4", font=ImageFont.truetype(FONT, 40), fill=(150, 160, 200), anchor="mm")
    return im


def logo_bin():
    imgs = [mark(48), mark(168)]
    head = b"PIMG" + struct.pack("<I", len(imgs))
    off = len(head) + 8 * len(imgs)
    table, data = b"", b""
    for im in imgs:
        table += struct.pack("<HHI", im.width, im.height, off + len(data))
        data += im.tobytes()   # straight-alpha RGBA
    return head + table + data


OUT.mkdir(exist_ok=True)
icon().save(OUT / "icon0.png")
background().save(OUT / "pic1.png")
(OUT / "logo.bin").write_bytes(logo_bin())
print("wrote", *(p.name for p in OUT.iterdir()))
