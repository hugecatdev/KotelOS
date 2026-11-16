#!/usr/bin/env python3
"""Значок установленного приложения (bundle.py --pwa) -> config/icon.png: логотип (bundles/dwm/logo.png) на
чёрном, как фон страницы, 512x512. Логотип целиком в круге 80% - безопасной зоне Android (purpose maskable):
лаунчер режет значок кругом, каплей или квадратом.
Нужен Pillow; PNG лежит в git: python3 scripts/icon.py"""
import math
import os

from PIL import Image

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
SIZE = 512
SAFE = 0.4 * SIZE  # радиус безопасной зоны


def main():
    logo = Image.open(os.path.join(ROOT, "bundles/dwm/logo.png")).convert("RGBA")
    logo = logo.crop(logo.getchannel("A").getbbox())
    w, h = logo.size
    a = logo.getchannel("A").load()
    # самая дальняя от центра видимая точка ложится на край зоны
    far = max(math.hypot(x + 0.5 - w / 2, y + 0.5 - h / 2) for y in range(h) for x in range(w) if a[x, y] > 32)
    k = SAFE / far
    logo = logo.resize((round(w * k), round(h * k)), Image.LANCZOS)
    im = Image.new("RGBA", (SIZE, SIZE), (0, 0, 0, 255))
    im.alpha_composite(logo, ((SIZE - logo.width) // 2, (SIZE - logo.height) // 2))
    out = os.path.join(ROOT, "config/icon.png")
    im.convert("RGB").save(out, optimize=True)
    print("значок ->", os.path.normpath(out))


if __name__ == "__main__":
    main()
