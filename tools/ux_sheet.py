"""Build a labelled contact sheet from a capture directory (UX audit tool).

  python tools/ux_sheet.py --dir obj/ux-audit/raw/menus --out obj/ux-audit/sheets/menus.png
"""

import argparse
import glob
import os

from PIL import Image, ImageDraw


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dir", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--cols", type=int, default=4)
    ap.add_argument("--cell", type=int, default=300)
    ap.add_argument("--region", help="x0,y0,x1,y1 crop applied to every frame")
    a = ap.parse_args()
    region = tuple(int(v) for v in a.region.split(",")) if a.region else None

    files = sorted(glob.glob(os.path.join(a.dir, "*.png")))
    if not files:
        raise SystemExit("no frames in " + a.dir)
    first = Image.open(files[0])
    if region:
        first = first.crop(region)
    cw = a.cell
    ch = int(cw * first.height / first.width)
    cols = a.cols
    rows = (len(files) + cols - 1) // cols
    sheet = Image.new("RGB", (cols * (cw + 8), rows * (ch + 22)), (24, 24, 24))
    d = ImageDraw.Draw(sheet)
    for i, f in enumerate(files):
        im = Image.open(f).convert("RGB")
        if region:
            im = im.crop(region)
        im = im.resize((cw, ch))
        x = (i % cols) * (cw + 8)
        y = (i // cols) * (ch + 22)
        sheet.paste(im, (x, y + 18))
        d.text((x + 3, y + 4), os.path.basename(f), fill=(255, 214, 102))
    os.makedirs(os.path.dirname(a.out), exist_ok=True)
    sheet.save(a.out)
    print(a.out, sheet.size, len(files), "frames")


if __name__ == "__main__":
    main()
