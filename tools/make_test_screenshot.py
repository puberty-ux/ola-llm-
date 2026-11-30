#!/usr/bin/env python3
"""Make a fake 'game screenshot' (objective text, health bar, minimap) for the emulator test."""
import sys
from PIL import Image, ImageDraw, ImageFont

out = sys.argv[1]
W, H = 1280, 720
img = Image.new("RGB", (W, H))
d = ImageDraw.Draw(img)
for y in range(H):                      # dusk sky to dark street
    t = y / H
    d.line([(0, y), (W, y)], fill=(int(40 + 60 * (1 - t)), int(50 + 40 * (1 - t)), int(90 + 60 * (1 - t))))
for i, (x, w, h) in enumerate([(60, 140, 380), (230, 110, 300), (380, 180, 460), (600, 120, 340), (760, 200, 420), (1000, 150, 360), (1160, 110, 300)]):
    d.rectangle([x, H - h, x + w, H], fill=(25 + i * 3, 28 + i * 2, 45 + i * 3))
    for wy in range(H - h + 20, H - 20, 34):
        for wx in range(x + 14, x + w - 14, 28):
            if (wx * 7 + wy) % 5: d.rectangle([wx, wy, wx + 10, wy + 14], fill=(230, 200, 120))
try:
    font = ImageFont.truetype("/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf", 30)
    small = ImageFont.truetype("/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf", 22)
except OSError:
    font = small = ImageFont.load_default()
d.rectangle([30, 30, 760, 110], fill=(0, 0, 0))
d.text((50, 40), "OBJECTIVE", font=small, fill=(255, 210, 60))
d.text((50, 68), "Reach the rooftop and stop the thieves", font=font, fill=(255, 255, 255))
d.rectangle([40, H - 70, 440, H - 40], outline=(255, 255, 255), width=3)
d.rectangle([43, H - 67, 160, H - 43], fill=(220, 40, 40))
d.text((40, H - 105), "HEALTH LOW", font=small, fill=(255, 80, 80))
d.ellipse([W - 230, 30, W - 30, 230], fill=(20, 30, 40), outline=(255, 255, 255), width=3)
d.polygon([(W - 130, 110), (W - 140, 140), (W - 120, 140)], fill=(80, 200, 255))
d.ellipse([W - 90, 60, W - 70, 80], fill=(255, 210, 60))
img.save(out, quality=92)
