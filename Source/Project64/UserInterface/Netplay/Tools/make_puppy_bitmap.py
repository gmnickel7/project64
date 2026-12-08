#!/usr/bin/env python3
"""Turns the corgi photo into the bitmap the "Match host settings?" popup shows.

Photo: "Fawn and white Welsh Corgi puppy standing on rear legs and sticking out
the tongue", Wikimedia Commons, CC0 1.0 (originally Pixabay 3389729):
https://commons.wikimedia.org/wiki/File:Fawn_and_white_Welsh_Corgi_puppy_standing_on_rear_legs_and_sticking_out_the_tongue.jpg

Usage:
  python3 make_puppy_bitmap.py corgi.jpg            -> writes ../puppy.bmp
  python3 make_puppy_bitmap.py --placeholder        -> writes a plain placeholder

The bitmap is a 240 x 240 24-bit BMP, center-cropped to a square. The popup
crops it again to fill its 160 x 160 (at 100% scaling) photo box.
Needs Pillow (pip install pillow).
"""
import os
import sys

from PIL import Image, ImageDraw

SIZE = 240
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "puppy.bmp")


def from_photo(path):
    img = Image.open(path).convert("RGB")
    w, h = img.size
    side = min(w, h)
    left = (w - side) // 2
    top = max(0, (h - side) // 3)  # keep a little more of the top (the face)
    img = img.crop((left, top, left + side, top + side)).resize((SIZE, SIZE), Image.LANCZOS)
    img.save(OUT, "BMP")


def placeholder():
    img = Image.new("RGB", (SIZE, SIZE), (250, 236, 214))
    d = ImageDraw.Draw(img)
    # A simple paw print so the box is clearly a stand-in for the photo
    d.ellipse((80, 110, 160, 180), fill=(214, 150, 92))
    for cx, cy in ((72, 86), (102, 66), (138, 66), (168, 86)):
        d.ellipse((cx - 16, cy - 18, cx + 16, cy + 18), fill=(214, 150, 92))
    d.text((52, 200), "corgi photo goes here", fill=(120, 90, 60))
    img.save(OUT, "BMP")


if __name__ == "__main__":
    if len(sys.argv) == 2 and sys.argv[1] == "--placeholder":
        placeholder()
    elif len(sys.argv) == 2:
        from_photo(sys.argv[1])
    else:
        print(__doc__)
        sys.exit(1)
    print("wrote", os.path.normpath(OUT))
