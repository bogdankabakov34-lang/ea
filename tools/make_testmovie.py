#!/usr/bin/env python3
"""tools/make_testmovie.py - build a synthetic RGB24 'movie' from stills
(ken-burns pan/zoom) so the renderer can be judged on lifelike content.
usage: make_testmovie.py out.rgb img1.jpg img2.jpg ...
"""
import sys
import numpy as np
from PIL import Image

W, H, FRAMES_PER = 640, 360, 48


def kenburns(img, n):
    img = img.convert("RGB")
    iw, ih = img.size
    for k in range(n):
        t = k / max(1, n - 1)
        zoom = 1.0 + 0.18 * t
        cw, ch = iw / zoom, ih / zoom
        # drift the crop window
        cx = iw / 2 + (t - 0.5) * iw * 0.10
        cy = ih / 2 + (t - 0.5) * ih * 0.06
        x0 = max(0, min(iw - cw, cx - cw / 2))
        y0 = max(0, min(ih - ch, cy - ch / 2))
        crop = img.crop((int(x0), int(y0), int(x0 + cw), int(y0 + ch))).resize((W, H), Image.LANCZOS)
        a = np.asarray(crop).astype(np.int16)
        # gentle breathing exposure
        f = 1.0 + 0.06 * np.sin(t * 6.0)
        a = np.clip(a * f, 0, 255).astype(np.uint8)
        yield a


def main():
    out_path, imgs = sys.argv[1], sys.argv[2:]
    pics = [Image.open(p) for p in imgs]
    frames = []
    for p in pics:
        frames.extend(kenburns(p, FRAMES_PER))
    with open(out_path, "wb") as f:
        f.write(np.uint32(W).tobytes())
        f.write(np.uint32(H).tobytes())
        f.write(np.uint32(len(frames)).tobytes())
        for fr in frames:
            f.write(fr.tobytes())
    print(f"{out_path}: {len(frames)} frames {W}x{H}")


if __name__ == "__main__":
    main()
