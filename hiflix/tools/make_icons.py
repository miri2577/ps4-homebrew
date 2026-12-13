#!/usr/bin/env python3
"""Erzeugt sce_sys/icon0.png (512x512) und sce_sys/pic1.png (1920x1080)."""
import math, os
from PIL import Image, ImageDraw, ImageFilter, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
FONT = os.path.join(HERE, "../../ps4kit/assets/Inter-Bold.ttf")
OUT = os.path.join(HERE, "../sce_sys")

def gradient(w, h, top, bottom):
    img = Image.new("RGB", (w, h))
    d = ImageDraw.Draw(img)
    for y in range(h):
        t = y / (h - 1)
        d.line([(0, y), (w, y)], fill=tuple(int(a + (b - a) * t) for a, b in zip(top, bottom)))
    return img

def waves(img, base, amp, alpha):
    w, h = img.size
    layer = Image.new("RGBA", img.size, (0, 0, 0, 0))
    d = ImageDraw.Draw(layer)
    for band in range(3):
        pts = [(x, base + band * h * 0.06 + amp * math.sin(x / (w / 5.5) + band)) for x in range(0, w + 8, 8)]
        d.polygon(pts + [(w, h), (0, h)], fill=(143, 195, 255, int(alpha * (1 - band * 0.25))))
        d.line(pts, fill=(207, 230, 255, int(alpha * 2.2)), width=max(2, w // 400))
    img.paste(Image.alpha_composite(img.convert("RGBA"), layer).convert("RGB"))

def play_mark(size):
    """Wolke mit Abspielsymbol (HiDrive + Video)."""
    s = size
    m = Image.new("L", (s, s), 0)
    d = ImageDraw.Draw(m)
    # Wolke aus Kreisen
    d.ellipse([s * 0.10, s * 0.38, s * 0.48, s * 0.76], fill=255)
    d.ellipse([s * 0.28, s * 0.20, s * 0.72, s * 0.64], fill=255)
    d.ellipse([s * 0.52, s * 0.38, s * 0.90, s * 0.76], fill=255)
    d.rounded_rectangle([s * 0.29, s * 0.50, s * 0.71, s * 0.76], radius=s * 0.02, fill=255)
    # Abspieldreieck ausstanzen
    cx, cy, r = s * 0.51, s * 0.52, s * 0.15
    d.polygon([(cx - r * 0.6, cy - r), (cx - r * 0.6, cy + r), (cx + r * 1.0, cy)], fill=0)
    return m

def icon():
    s = 512
    img = gradient(s, s, (18, 84, 190), (4, 24, 56))
    waves(img, s * 0.70, s * 0.03, 26)
    mark = play_mark(int(s * 0.78))
    glow = mark.filter(ImageFilter.GaussianBlur(14))
    off = ((s - mark.width) // 2, int(s * 0.02))
    img.paste((120, 180, 255), off, glow.point(lambda v: v * 0.45))
    img.paste((255, 255, 255), off, mark)
    d = ImageDraw.Draw(img)
    f = ImageFont.truetype(FONT, 92)
    d.text((s / 2, s * 0.80), "HiFlix", font=f, fill="white", anchor="mm")
    img.save(os.path.join(OUT, "icon0.png"))

def pic1():
    w, h = 1920, 1080
    img = gradient(w, h, (10, 59, 140), (4, 24, 56))
    waves(img, h * 0.62, h * 0.04, 20)
    # Poster-Silhouetten rechts (angedeutete Bibliothek)
    layer = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    d = ImageDraw.Draw(layer)
    for i in range(6):
        x = 1000 + i * 150
        y = 300 + (i % 2) * 40
        d.rounded_rectangle([x, y, x + 130, y + 195], radius=8, fill=(255, 255, 255, 18 + i * 4),
                            outline=(255, 255, 255, 40), width=2)
    img = Image.alpha_composite(img.convert("RGBA"), layer.filter(ImageFilter.GaussianBlur(1))).convert("RGB")
    img.save(os.path.join(OUT, "pic1.png"))

os.makedirs(OUT, exist_ok=True)
icon()
pic1()
print("icon0.png, pic1.png geschrieben")
