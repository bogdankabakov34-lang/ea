#!/usr/bin/env python3
"""tools/ansi2png.py - rasterise harness output so the look can be judged.

usage: ansi2png.py frames.ansi out.png [frame_index | strip | ref:movie.rgb]
"""
import sys
import numpy as np
from PIL import Image, ImageDraw, ImageFont

FONT_CANDIDATES = [
    "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
    "/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf",
]


def load_font(size):
    for p in FONT_CANDIDATES:
        try:
            return ImageFont.truetype(p, size)
        except Exception:
            continue
    return ImageFont.load_default()


def parse_frames(path):
    data = open(path, "rb").read()
    frames, off = [], 0
    while off + 4 <= len(data):
        ln = int.from_bytes(data[off:off + 4], "little")
        off += 4
        frames.append(data[off:off + ln].decode("ascii", "replace"))
        off += ln
        if ln == 0:
            break
    return frames


def raster_frame(frame, fw, fh):
    """Parse one frame: ESC[<row>;<col>H and ESC[38;2;r;g;bm / ESC[0m."""
    cells = {}
    cur = (200, 200, 200)
    r = c = 1
    i, n = 0, len(frame)
    while i < n:
        if frame[i] == "\x1b" and i + 1 < n and frame[i + 1] == "[":
            j = i + 2
            while j < n and (frame[j].isdigit() or frame[j] == ";"):
                j += 1
            if j >= n:
                break
            final = frame[j]
            body = frame[i + 2:j]
            nums = [int(x) if x else 0 for x in body.split(";")] if body else []
            if final == "H":
                r = nums[0] if len(nums) > 0 else 1
                c = nums[1] if len(nums) > 1 else 1
            elif final == "m":
                if nums[:2] == [38, 2] and len(nums) >= 5:
                    cur = (nums[2], nums[3], nums[4])
                elif nums[:2] == [38, 5] and len(nums) >= 3:
                    q = nums[2]
                    if q >= 232:
                        v = 8 + (q - 232) * 10
                        cur = (v, v, v)
                    elif q >= 16:
                        q -= 16
                        cur = (int(95 * (q // 36 % 6)), int(95 * (q // 6 % 6)), int(95 * (q % 6)))
                    else:
                        cur = (200, 200, 200)
                elif nums and nums[0] == 0:
                    cur = (200, 200, 200)
            i = j + 1
            continue
        ch = frame[i]
        i += 1
        if ch == "\n":
            r, c = r + 1, 1
            continue
        if ch == "\r":
            c = 1
            continue
        cells[(r, c)] = (ch, cur)
        c += 1
    if not cells:
        return Image.new("RGB", (10, 10))
    maxr = max(k[0] for k in cells)
    maxc = max(k[1] for k in cells)
    img = Image.new("RGB", (maxc * fw, maxr * fh), (0, 0, 0))
    d = ImageDraw.Draw(img)
    font = load_font(int(fh * 0.98))
    for (rr, cc), (ch, col) in cells.items():
        if ch == " ":
            continue
        d.text(((cc - 1) * fw + fw / 2, (rr - 1) * fh + fh / 2), ch, fill=col,
               font=font, anchor="mm")
    return img


def ref_blocks(movie, idx, cols, rows):
    data = open(movie, "rb").read()
    w = int.from_bytes(data[0:4], "little")
    h = int.from_bytes(data[4:8], "little")
    fs = w * h * 3
    a = np.frombuffer(data[12 + idx * fs:12 + (idx + 1) * fs], dtype=np.uint8).reshape(h, w, 3)
    im = Image.fromarray(a).resize((cols, rows), Image.BOX)
    return im


def main():
    src, dst = sys.argv[1], sys.argv[2]
    which = sys.argv[3] if len(sys.argv) > 3 else "0"
    fw, fh = (int(sys.argv[4]), int(sys.argv[5])) if len(sys.argv) > 5 else (8, 15)
    frames = parse_frames(src)
    if not frames:
        print("no frames")
        return

    if which.startswith("ref:"):
        movie = which[4:]
        ref = ref_blocks(movie, int(sys.argv[6]) if len(sys.argv) > 6 else 0,
                         frames[0].count("\n") or 160, 45)
        art = raster_frame(frames[int(sys.argv[6]) if len(sys.argv) > 6 else 0], fw, fh)
        ref_big = ref.resize(art.size, Image.NEAREST)
        out = Image.new("RGB", (art.width * 2 + 16, art.height), (18, 18, 20))
        out.paste(ref_big, (0, 0))
        out.paste(art, (art.width + 16, 0))
        out.save(dst)
        print(f"{dst}: ref vs ascii")
        return

    if which == "strip":
        idxs = sorted(set(min(int(len(frames) * k / 4), len(frames) - 1) for k in range(4)))
        imgs = [raster_frame(frames[i], fw, fh) for i in idxs]
        W = sum(im.width for im in imgs) + 12 * (len(imgs) - 1)
        H = max(im.height for im in imgs)
        out = Image.new("RGB", (W, H), (25, 25, 28))
        x = 0
        for im in imgs:
            out.paste(im, (x, 0))
            x += im.width + 12
        out.save(dst)
    else:
        raster_frame(frames[min(int(which), len(frames) - 1)], fw, fh).save(dst)
    print(f"{dst}: {len(frames)} frames")


if __name__ == "__main__":
    main()
