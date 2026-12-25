"""Convert the game's own test screenshots (sdmc:/br3ds/shots/*.bin, written by gfx::captureScreens) to PNGs:
the top screen over the bottom one, plus grid.png with every shot of the run side by side in order.
Usage: at_shots.py <shots dir> <out dir>"""
import glob
import os
import struct
import sys

from PIL import Image


def screen(data, off):
    w, h = struct.unpack_from("<HH", data, off)
    off += 4
    if not w or not h:
        return None, off
    raw = data[off:off + w * h * 3]
    off += w * h * 3
    # the render target is the screen turned on its side: w = screen height, h = screen width, BGR
    img = Image.frombytes("RGB", (w, h), raw, "raw", "BGR")
    img = img.transpose(Image.Transpose.ROTATE_90)
    if img.height > 240 or img.width > 400:   # antialiased top target (2x along one or both axes)
        img = img.resize((min(img.width, 400), min(img.height, 240)), Image.Resampling.BOX)
    return img, off


def main():
    src, out = sys.argv[1], sys.argv[2]
    os.makedirs(out, exist_ok=True)
    for old in glob.glob(os.path.join(out, "*.png")):
        os.remove(old)
    files = sorted(glob.glob(os.path.join(src, "*.bin")), key=os.path.getmtime)
    pages = []
    for f in files:
        data = open(f, "rb").read()
        if data[:4] != b"BRS1":
            continue
        top, off = screen(data, 4)
        bot, off = screen(data, off)
        page = Image.new("RGB", (400, 480))
        if top:
            page.paste(top, (0, 0))
        if bot:
            page.paste(bot, (40, 240))
        name = os.path.splitext(os.path.basename(f))[0]
        page.save(os.path.join(out, name + ".png"))
        pages.append(page)
        print(name)
    if pages:
        cols = min(len(pages), 4)
        rows = (len(pages) + cols - 1) // cols
        grid = Image.new("RGB", (400 * cols, 480 * rows))
        for i, pg in enumerate(pages):
            grid.paste(pg, (400 * (i % cols), 480 * (i // cols)))
        grid.save(os.path.join(out, "grid.png"))


if __name__ == "__main__":
    main()
