"""Build the annotated side-by-side gallery and the measured colour table for the UX audit.

  python tools/ux_compose.py
"""

import os

from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "docs", "ux-audit")
RAW = os.path.join(ROOT, "obj", "ux-audit", "raw")
CROPS = os.path.join(ROOT, "obj", "ux-audit", "crops")
SHEETS = os.path.join(ROOT, "obj", "ux-audit", "sheets")

BG = (22, 22, 24)
HEAD = (255, 214, 102)
NOTE = (120, 200, 255)


def font(size):
    for name in ("segoeui.ttf", "arial.ttf"):
        try:
            return ImageFont.truetype(name, size)
        except OSError:
            pass
    return ImageFont.load_default()


def load(path):
    return Image.open(path).convert("RGB")


def pair(name, left_path, right_path, left_label, right_label, notes, height=760, crop_left=None,
         crop_right=None, max_width=1900):
    """Place two images side by side at equal height, labelled, with numbered notes."""
    left = load(left_path)
    right = load(right_path)
    if crop_left:
        left = left.crop(crop_left)
    if crop_right:
        right = right.crop(crop_right)
    lw = int(left.width * height / left.height)
    rw = int(right.width * height / right.height)
    scale = min(1.0, (max_width - 40) / float(lw + rw + 30))
    lw, rw, height = int(lw * scale), int(rw * scale), int(height * scale)
    left = left.resize((lw, height), Image.LANCZOS)
    right = right.resize((rw, height), Image.LANCZOS)

    pad, top, bottom = 20, 34, 20 + 26 * len(notes)
    canvas = Image.new("RGB", (lw + rw + 30 + pad * 2, height + top + bottom), BG)
    d = ImageDraw.Draw(canvas)
    d.text((pad, 8), left_label, font=font(20), fill=HEAD)
    d.text((pad + lw + 30, 8), right_label, font=font(20), fill=HEAD)
    canvas.paste(left, (pad, top))
    canvas.paste(right, (pad + lw + 30, top))
    y = height + top + 12
    for i, n in enumerate(notes, 1):
        d.text((pad, y), "%d. %s" % (i, n), font=font(16), fill=NOTE)
        y += 26
    path = os.path.join(OUT, name)
    canvas.save(path)
    print("wrote", path, canvas.size)
    return path


def annotate_pairs():
    # 1. full workspace
    pair("pair_01_workspace.png",
         os.path.join(RAW, "hover", "f009.png"),
         os.path.join(ROOT, "docs", "ux-audit", "pp_layers.png"),
         "CPhoto — default workspace (1600x1000 window, 1200x800 document)",
         "Photopea — default workspace (1600x1000 browser, new 1080x1080 document)",
         ["CPhoto: no rulers, no scrollbars, no canvas border or shadow; document floats on flat grey.",
          "CPhoto: dock starts with a 220x160 colour field; Layers gets ~150 px of height.",
          "CPhoto: permanent dev pill 'Trace JSON' + 'RAM 7.1M Cache 0.0K Disk 0.0K' in the status bar.",
          "Photopea: every dock group has a visible tab strip; Layers/Info/Properties stack stays compact.",
          "Photopea: bottom status strip carries zoom, size, and document info in one 24 px line."])

    # 2. Window menu
    pair("pair_02_windowmenu.png",
         os.path.join(CROPS, "win_window.png"),
         os.path.join(ROOT, "docs", "ux-audit", "pp_windowmenu.png"),
         "CPhoto — Window menu", "Photopea — Window menu",
         ["Both use checkmarks for visible panels; CPhoto's list is alphabetical and already mixes live and dead entries.",
          "CPhoto: every panel in one alphabetical list, roughly half the visible rows greyed; the list is taller than the window.",
          "CPhoto: no submenus or grouping, so Workspace and Arrange sit at eye level with Brush Settings.",
          "CPhoto: the checkmark is a 12 px glyph at the far right of the label; Photopea puts it in a left gutter."],
         crop_right=(330, 0, 560, 830))

    # 3. New document
    pair("pair_03_newdoc.png",
         os.path.join(CROPS, "newdoc.png"),
         os.path.join(RAW, "pp_newdoc.png"),
         "CPhoto — New Document", "Photopea — New Project",
         ["CPhoto: form column has four different control widths; right half is an empty 'Recent: None yet' box.",
          "CPhoto: 'Color Mode: RGB Color' is drawn in disabled grey inside an enabled-looking field.",
          "CPhoto: Cancel is an outlined pill, OK a filled blue pill; the rest of the app uses square flat buttons.",
          "Photopea: presets are visual tiles with sizes and aspect ratios, grouped by category tabs."],
         crop_right=(330, 130, 1120, 700))

    # 4. Layers panel
    pair("pair_04_layers.png",
         os.path.join(RAW, "hover", "f009.png"),
         os.path.join(ROOT, "docs", "ux-audit", "pp_layers.png"),
         "CPhoto — Layers group", "Photopea — Layers group",
         ["CPhoto: blend + Opacity on one row, then Lock row, then a row of four filter chips (All/Px/Adj/Grp).",
          "CPhoto: layer thumbnail is an empty white square with a 1 px border; no checkerboard, no content.",
          "CPhoto: eight 16 px footer buttons in one undivided row; disabled ones are nearly invisible.",
          "Photopea: three tabs (Layers/Channels/Paths) at 22 px, then blend/opacity/lock, then rows."],
         crop_left=(1275, 430, 1584, 940), crop_right=(780, 70, 1078, 700))

    # 5. Move tool options bar
    pair("pair_05_options.png",
         os.path.join(RAW, "move_final.png"),
         os.path.join(ROOT, "docs", "ux-audit", "pp_layers.png"),
         "CPhoto — Move tool options bar", "Photopea — Move tool options bar",
         ["CPhoto: one flat strip of labelled fields; no separators between the tool settings and the alignment group.",
          "CPhoto: 'px' / '%' suffixes inside 62 px fields; every field is the same width regardless of content.",
          "Photopea: checkboxes with live labels (Auto-Select, Transform controls, Distances) then align/distribute icons.",
          "Photopea: 'Align to a Grid' and the '...' overflow keep secondary options out of the main row."],
         height=420, crop_left=(0, 30, 1200, 80), crop_right=(0, 30, 1078, 70))

    # 6. Status bar
    pair("pair_06_status.png",
         os.path.join(CROPS, "status.png"),
         os.path.join(ROOT, "docs", "ux-audit", "pp_layers.png"),
         "CPhoto — status bar", "Photopea — bottom status strip",
         ["CPhoto: zoom 94.3 % | 1200 x 800 px | RGB Color | 8 bit | 1L  ->  '1L' is not explained.",
          "CPhoto: no file size, no RAM, no profile name; message field is 3x wider than the text it holds.",
          "CPhoto: developer metrics (Trace JSON / RAM / Cache / Disk) are part of the shipping chrome.",
          "Photopea: zoom + 'Doc: 1.3M/6.5M' + current tool tip string in the same 24 px line."],
         height=200, crop_left=(0, 0, 1584, 26), crop_right=(0, 880, 1080, 900))


def luminance(c):
    def f(v):
        v /= 255.0
        return v / 12.92 if v <= 0.03928 else ((v + 0.055) / 1.055) ** 2.4
    r, g, b = c
    return 0.2126 * f(r) + 0.7152 * f(g) + 0.0722 * f(b)


def ratio(a, b):
    la, lb = luminance(a), luminance(b)
    hi, lo = max(la, lb), min(la, lb)
    return (hi + 0.05) / (lo + 0.05)


def colour_stats(img, box=None):
    im = img.crop(box) if box else img
    px = list(im.getdata())
    counts = {}
    for p in px:
        counts[p] = counts.get(p, 0) + 1
    bg = max(counts.items(), key=lambda kv: kv[1])[0]
    text = sorted(px, key=lambda p: -luminance(p))
    # brightest 1 % of pixels approximate the text colour
    top = text[: max(1, len(px) // 100)]
    fg = tuple(sum(c[i] for c in top) // len(top) for i in range(3))
    return bg, fg


def measure():
    rows = []
    f009 = load(os.path.join(RAW, "hover", "f009.png"))
    menu = load(os.path.join(CROPS, "menu_01.png"))
    pp = load(os.path.join(ROOT, "docs", "ux-audit", "pp_layers.png"))

    tests = [
        ("CPhoto menu bar label 'File'", f009, (12, 6, 44, 26)),
        ("CPhoto enabled menu item", menu, (14, 8, 120, 26)),
        ("CPhoto menu, mixed enabled/disabled rows", menu, (14, 190, 200, 240)),
        ("CPhoto dock group label 'Properties'", f009, (1292, 330, 1360, 346)),
        ("CPhoto layer name 'Background'", f009, (1352, 574, 1428, 592)),
        ("CPhoto status bar info text", f009, (94, 940, 350, 958)),
        ("CPhoto disabled footer icon row", f009, (1290, 880, 1520, 900)),
        ("Photopea menu bar label 'File'", pp, (8, 6, 40, 26)),
        ("Photopea layers tab label", pp, (820, 88, 860, 104)),
        ("Photopea layer name 'Background'", pp, (890, 176, 950, 192)),
        ("Photopea info numbers", pp, (800, 120, 900, 140)),
    ]
    for name, img, box in tests:
        bg, fg = colour_stats(img, box)
        rows.append((name, bg, fg, ratio(bg, fg)))
    print("\n| Element | background | text | contrast |")
    print("|---|---|---|---|")
    for name, bg, fg, r in rows:
        print("| %s | #%02x%02x%02x | #%02x%02x%02x | %.2f:1 |" % (name, *bg, *fg, r))

    # element heights, measured on the 1:1 capture
    print("\nheights")
    for label, box in [("menu bar", (0, 2, 600, 30)), ("options bar", (0, 36, 600, 66)),
                       ("document tab", (84, 72, 400, 96)), ("status bar", (0, 936, 600, 961))]:
        print(label, box[3] - box[1], "px")


def main():
    os.makedirs(OUT, exist_ok=True)
    annotate_pairs()
    measure()


if __name__ == "__main__":
    main()
