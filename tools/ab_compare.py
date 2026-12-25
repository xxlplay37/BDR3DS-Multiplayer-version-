"""Side-by-side of an Azahar window capture (top screen cropped) and a Godot reference render.
usage: python -I tools/ab_compare.py <azahar.png> <reference.png> <out.png>"""
import sys
import numpy as np
from PIL import Image

az = Image.open(sys.argv[1]).convert("RGB")
a = np.array(az)
g = a.sum(2)
# top screen: widest non-black run in the upper third; height follows from the 400x240 aspect
row = a.shape[0] // 4
cols = np.where(g[row, :] > 20)[0]
x0, x1 = cols[0], cols[-1] + 1
w = x1 - x0
h = round(w * 240 / 400)
# the menu bar is a flat colour across the window; the top screen starts where that colour ends
cx = (x0 + x1) // 2
bar = g[70, cx]
y0 = 70
while y0 < a.shape[0] // 2 and abs(int(g[y0, cx]) - int(bar)) < 6 and abs(int(g[y0, x0 + 3]) - int(bar)) < 6:
    y0 += 1
top = az.crop((x0, y0, x1, y0 + h)).resize((400, 240), Image.NEAREST)
ref = Image.open(sys.argv[2]).convert("RGB")
rw, rh = ref.size
# reference is 16:9; crop to 5:3 around the centre the way Godot's keep-height fov does
cw = rw if abs(rw / rh - 400 / 240) > 0.01 and "--stretched" in sys.argv else round(rh * 400 / 240)
ref = ref.crop(((rw - cw) // 2, 0, (rw - cw) // 2 + cw, rh)).resize((400, 240), Image.BILINEAR)
out = Image.new("RGB", (800, 240))
out.paste(top, (0, 0))
out.paste(ref, (400, 0))
out.save(sys.argv[3])
ta, ra = np.array(top).reshape(-1, 3).mean(0), np.array(ref).reshape(-1, 3).mean(0)
print("3ds mean", ta.round(1), " ref mean", ra.round(1))
