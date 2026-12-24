#!/usr/bin/env python3
"""tools/make_demo.py - build a synthetic RGB24 clip (plasma + moving shapes)
so the renderer, the docs and the demo mode can be produced without any
third-party footage. usage: make_demo.py out.rgb"""
import sys
import math
import numpy as np
from PIL import Image, ImageDraw, ImageFont

W, H = 640, 360


def plasma(t):
    y, x = np.mgrid[0:H, 0:W].astype(np.float32)
    fx, fy = x / W, y / H
    d = (np.sin(fx * 9 + t * 1.7) + np.sin(fy * 7 - t * 1.1) +
         np.sin((fx + fy) * 5 + t * 2.3))
    r = 0.5 + 0.5 * np.sin(d * 1.1)
    g = 0.5 + 0.5 * np.sin(d * 1.4 + 2.1)
    b = 0.5 + 0.5 * np.sin(d * 0.9 + 4.2)
    band = 0.35 + 0.65 * np.abs(np.sin(fy * 26 + t * 2.0)) ** 0.4
    img = np.stack([r, g, b], axis=-1) * band[..., None]
    return (np.clip(img, 0, 1) * 255).astype(np.uint8)


def scene(t):
    """A synthetic night street: buildings with lit windows, neon signs and
    light trails. No third-party footage, and it reads beautifully in ASCII."""
    import random
    rnd = random.Random(7)
    W2, H2 = W * 2, H          # wider than the frame so the camera can pan
    im = Image.new("RGB", (W2, H2), (6, 8, 18))
    d = ImageDraw.Draw(im)

    # sky
    for y in range(0, 300):
        k = y / 300.0
        d.line([(0, y), (W2, y)], fill=(int(8 + 26 * k), int(10 + 16 * k), int(26 + 44 * k)))

    # buildings
    x = 0
    while x < W2:
        bw = rnd.randint(46, 110)
        bh = rnd.randint(215, 330)
        base = 330
        top = base - bh
        shade = rnd.randint(0, 26)
        d.rectangle([x, top, x + bw, base], fill=(14 + shade // 3, 16 + shade // 3, 26 + shade))
        # lit windows
        wcol = [(255, 208, 120), (150, 230, 255), (255, 120, 170), (190, 255, 190), (255, 255, 230)]
        for wy in range(top + 8, base - 8, 13):
            for wx in range(x + 7, x + bw - 8, 12):
                if rnd.random() < 0.62:
                    flick = 1.0 if rnd.random() > 0.06 else 0.35
                    c = wcol[rnd.randrange(len(wcol))]
                    c = tuple(int(v * flick * rnd.uniform(0.7, 1.0)) for v in c)
                    d.rectangle([wx, wy, wx + 7, wy + 9], fill=c)
        # neon signs
        if rnd.random() < 0.75:
            col = rnd.choice([(255, 40, 90), (40, 255, 200), (255, 190, 40), (140, 90, 255)])
            sh = rnd.randint(26, 60)
            sy = rnd.randint(top + 20, base - 80)
            d.rectangle([x + 10, sy, x + bw - 10, sy + sh], fill=col)
        x += bw + rnd.randint(2, 10)

    # street
    d.rectangle([0, 330, W2, H2], fill=(10, 10, 14))
    for i in range(90):
        tx = rnd.randint(0, W2)
        tw = rnd.randint(2, 7)
        col = rnd.choice([(255, 60, 50), (255, 230, 200), (120, 200, 255), (255, 160, 40)])
        off = int((rnd.random() * 40 + t * 60) % 40)
        d.line([(tx, 330 + off), (tx, H2)], fill=col, width=tw)

    # glow pass
    from PIL import ImageFilter
    glow = im.filter(ImageFilter.GaussianBlur(6))
    im = Image.blend(im, glow, 0.62)

    # camera pan
    pan = int((t * 220) % (W2 - W))
    frame = im.crop((pan, 0, pan + W, H))
    # vignette-ish darkening at the very bottom
    a = np.asarray(frame).astype(np.float32)
    yl = np.linspace(0, 1, H)[:, None, None]
    a *= (0.86 + 0.14 * (1 - yl))
    return np.clip(a, 0, 255).astype(np.uint8)


def main():
    out = sys.argv[1]
    frames = []
    for k in range(48):
        frames.append(plasma(k / 48 * 6.0))
    for k in range(48):
        frames.append(scene(k / 47))
    with open(out, "wb") as f:
        f.write(np.uint32(W).tobytes())
        f.write(np.uint32(H).tobytes())
        f.write(np.uint32(len(frames)).tobytes())
        for fr in frames:
            f.write(fr.tobytes())
    print(f"{out}: {len(frames)} frames {W}x{H}")


if __name__ == "__main__":
    main()
