#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 PKPal contributors
"""Makes every file of the PKPal logo and of the icon made from it (the P with the smile) from the full-size logo picture, which is drawn by Koi
(CREDITS.md) and stays outside the repository: the README's logo, the launcher's picture and the Android app's logo and icon layers.
The leaf, the default icon, and the other ones come from draw_icons.py. Needs Pillow:  python3 tools/art/draw_logo.py /path/to/logo.png"""
import os, sys
from PIL import Image, ImageChops, ImageDraw

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "../..")
RES = "game-build/android/app/src/main/res"
LOGO_WIDTH = 1120
ICON = (.485, .155, .22)      # the icon's left, top and side, as parts of the picture's width
INK = ((.560, .250), (.599, .2425), (.6195, .2425), (.609, .2625))   # a point in the letter, in each eye and in the mouth


def save(im, name, **options):
    im.info.clear()           # no notes from the drawing program
    im.save(os.path.join(ROOT, name), **options)


def rounded(im):
    n = im.width * 4
    mask = Image.new("L", (n, n), 0)
    ImageDraw.Draw(mask).rounded_rectangle((0, 0, n - 1, n - 1), n * .23, fill=255)
    out = im.copy()
    out.putalpha(ImageChops.multiply(im.getchannel("A"), mask.resize(im.size, Image.LANCZOS)))
    return out


def one_color(full, size, height):
    """The letter with its face as a white shape in the middle of a clear square: Android's themed icon."""
    found = Image.new("L", full.size, 0)
    flat = full.convert("RGB")
    for x, y in INK:
        at = (round(x * full.width), round(y * full.width))
        filled = flat.copy()
        ImageDraw.floodfill(filled, at, (255, 0, 255), thresh=60)
        same = ImageChops.difference(filled, Image.new("RGB", full.size, (255, 0, 255))).convert("L").point(lambda v: 255 if v == 0 else 0)
        found = ImageChops.lighter(found, same)
    shape = found.crop(found.getbbox())
    high = round(size * height)
    shape = shape.resize((round(shape.width * high / shape.height), high), Image.LANCZOS)
    alpha = Image.new("L", (size, size), 0)
    alpha.paste(shape, ((size - shape.width) // 2, (size - shape.height) // 2))
    out = Image.new("RGBA", (size, size), (255, 255, 255, 0))
    out.putalpha(alpha)
    return out


def main():
    full = Image.open(sys.argv[1]).convert("RGBA")
    logo = full.crop(full.getchannel("A").getbbox())
    logo = logo.resize((LOGO_WIDTH, round(logo.height * LOGO_WIDTH / logo.width)), Image.LANCZOS)
    save(logo, "docs/assets/pkpal-logo.png", optimize=True)
    save(logo, f"{RES}/drawable-nodpi/ui_logo.webp", quality=92, method=6)

    left, top, side = (round(v * full.width) for v in ICON)
    icon = full.crop((left, top, left + side, top + side))
    save(rounded(icon.resize((256, 256), Image.LANCZOS)), "launcher/app/assets/icons/pal-256.png", optimize=True)
    # an adaptive icon is 108 units wide, of which a phone shows the middle 72 in a shape of its own
    more = side // 4
    layer = full.crop((left - more, top - more, left + side + more, top + side + more)).resize((432, 432), Image.LANCZOS)
    save(layer.convert("RGB"), f"{RES}/drawable-nodpi/ui_ic_launcher_fg_pal.webp", quality=92, method=6)
    save(one_color(full, 432, .5), f"{RES}/drawable-nodpi/ui_ic_launcher_mono_pal.webp", lossless=True)


if __name__ == "__main__":
    main()
