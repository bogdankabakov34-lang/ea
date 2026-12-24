#!/usr/bin/env python3
"""Render documentation screenshots from the real renderer (tools/preview.c).

usage: mkshots.py  (expects ./tools/preview built and /tmp/test.rgb present)
"""
import os
import subprocess
import sys

from PIL import Image, ImageDraw, ImageFont

sys.path.insert(0, os.path.dirname(__file__))
import ansi2png

COLS, ROWS, FW, FH = 190, 58, 7, 13
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "docs")


def render(movie, idx, mode, out_png, hud_top, hud_bottom):
    subprocess.run(["/tmp/preview", movie, "/tmp/shot.ansi", str(COLS), str(ROWS),
                    str(mode), "45"], check=True, capture_output=True)
    frames = ansi2png.parse_frames("/tmp/shot.ansi")
    art = ansi2png.raster_frame(frames[min(idx, len(frames) - 1)], FW, FH).convert("RGB")
    d = ImageDraw.Draw(art)
    font = ImageFont.truetype("/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf", 12)

    def bar(row, text, col, bg=(4, 8, 6)):
        y = row * FH
        d.rectangle([0, y, art.width, y + FH - 1], fill=bg)
        d.text((4, y + 1), text.ljust(COLS), fill=col, font=font)

    bar(0, hud_top, (150, 255, 200))
    bar(ROWS - 1, hud_bottom, (110, 210, 160))
    art.save(out_png)
    print(out_png, art.size)


if __name__ == "__main__":
    os.makedirs(OUT, exist_ok=True)
    movie = "/tmp/demo.rgb"
    top = " ascii-video  video  30fps  00:20 / 03:12  truecolour  flicker 45  190x58 "
    bottom = " space pause  <- -> 10s  up/down 1min  c colour  f flicker  +/- size  h hide  q quit "
    render(movie, 70, 0, os.path.join(OUT, "shot-truecolour.png"), top, bottom)
    render(movie, 78, 2, os.path.join(OUT, "shot-green.png"),
           top.replace("truecolour", "green     "), bottom)
    render(movie, 86, 3, os.path.join(OUT, "shot-amber.png"),
           top.replace("truecolour", "amber     "), bottom)
