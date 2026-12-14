#!/usr/bin/env python3
"""Turn the simulator's screen captures (128x64 .pbm) into one labelled PNG sheet.

    python3 shots.py out            -> out/screens.png
Needs Pillow (pip install pillow).
"""
import glob
import os
import sys

from PIL import Image, ImageDraw

SCALE = 3          # each OLED pixel becomes 3x3
COLS = 4
PAD, LABEL = 12, 16

folder = sys.argv[1] if len(sys.argv) > 1 else "out"
files = sorted(glob.glob(os.path.join(folder, "*.pbm")))
if not files:
    sys.exit(f"no .pbm files in {folder}")

rows = (len(files) + COLS - 1) // COLS
cw, ch = 128 * SCALE + PAD, 64 * SCALE + PAD + LABEL
sheet = Image.new("RGB", (COLS * cw + PAD, rows * ch + PAD), (32, 34, 38))
draw = ImageDraw.Draw(sheet)
for i, path in enumerate(files):
    img = Image.open(path).convert("L").point(lambda v: 0 if v else 255)   # PBM 1 = lit pixel
    lit = Image.new("RGB", img.size, (120, 220, 255))
    frame = Image.composite(lit, Image.new("RGB", img.size, (0, 0, 0)), img).resize((128 * SCALE, 64 * SCALE), Image.NEAREST)
    x, y = PAD + (i % COLS) * cw, PAD + (i // COLS) * ch
    sheet.paste(frame, (x, y + LABEL))
    draw.text((x, y), os.path.splitext(os.path.basename(path))[0], fill=(200, 200, 200))
out = os.path.join(folder, "screens.png")
sheet.save(out)
print(out)
