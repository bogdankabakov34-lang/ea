#!/usr/bin/env python3
"""compare.py movie.rgb frames.ansi frame_index out.png - source still vs ascii."""
import sys
import numpy as np
from PIL import Image
sys.path.insert(0, __import__('os').path.dirname(__file__))
import ansi2png

movie, ansifile, idx, out = sys.argv[1], sys.argv[2], int(sys.argv[3]), sys.argv[4]
data = open(movie,'rb').read()
w = int.from_bytes(data[0:4],'little'); h = int.from_bytes(data[4:8],'little')
fs = w*h*3
src = np.frombuffer(data[12+idx*fs:12+(idx+1)*fs], dtype=np.uint8).reshape(h,w,3)
frames = ansi2png.parse_frames(ansifile)
art = ansi2png.raster_frame(frames[min(idx,len(frames)-1)], 9, 18)
src_img = Image.fromarray(src).resize((art.width, art.height), Image.LANCZOS)
cmp = Image.new('RGB', (art.width*2+16, art.height), (18,18,20))
cmp.paste(src_img,(0,0)); cmp.paste(art,(art.width+16,0))
cmp.save(out); print(out, art.size)
