#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""The SLOOP logo: a four-colour sail (the four tracks: blue, green, yellow, orange) on the
mast of a 270-degree dial (the knobs of the UI), a hull, and a geometric monoline wordmark.

  tools/gen_logo.py OUT.h          firmware boot splash (RLE, 16-colour palette, RGB565)
  tools/gen_logo.py --assets DIR   sloop-logo.svg, sloop-logo.png, sloop-icon.svg/png, sloop-splash.png
"""
import base64
import math
import os
import sys
import zlib
from pathlib import Path

from PIL import Image, ImageDraw

BLUE, GREEN, YELLOW, ORANGE = (40, 124, 255), (30, 204, 112), (255, 198, 24), (255, 98, 26)
WHITE, BLACK = (242, 242, 242), (0, 0, 0)
HEX = lambda c: "#%02X%02X%02X" % c
SAIL = [BLUE, GREEN, YELLOW, ORANGE]

# ---- geometry (units: the icon is 240 x 240, the wordmark x-height is 72) -------------------
ICON = dict(r=106, w=12, mast_dx=-30, top=-80, bot=38, sail_w=96, gap=6, hull=64)
XH, SW = 72, 12                                  # wordmark x-height, stroke


def sail_bands(cx, cy, k):
    g = ICON
    mx, top, bot = cx + g["mast_dx"] * k, cy + g["top"] * k, cy + g["bot"] * k
    sx, h, wmax, gap = mx + 11 * k, bot - top, g["sail_w"] * k, g["gap"] * k
    bh = (h - 3 * gap) / 4
    out = []
    for i, c in enumerate(SAIL):
        y0 = top + i * (bh + gap)
        y1 = y0 + bh
        out.append((c, [(sx, y0), (sx + wmax * (y0 - top) / h, y0), (sx + wmax * (y1 - top) / h, y1), (sx, y1)]))
    return mx, top, bot, out


def rrect(d, box, r, fill):
    """rounded rectangle (ImageDraw.rounded_rectangle needs Pillow 8.2)"""
    x0, y0, x1, y1 = box
    r = min(r, (x1 - x0) / 2, (y1 - y0) / 2)
    d.rectangle([x0 + r, y0, x1 - r, y1], fill=fill)
    d.rectangle([x0, y0 + r, x1, y1 - r], fill=fill)
    for cx, cy in ((x0 + r, y0 + r), (x1 - r, y0 + r), (x0 + r, y1 - r), (x1 - r, y1 - r)):
        d.ellipse([cx - r, cy - r, cx + r, cy + r], fill=fill)


def draw_icon(d, ox, oy, k):
    g = ICON
    cx, cy, r, w = ox + 120 * k, oy + 120 * k, g["r"] * k, g["w"] * k
    d.arc([cx - r, cy - r, cx + r, cy + r], start=135, end=405, fill=WHITE, width=max(1, round(w)))
    for a in (135, 405):
        x = cx + (r - w / 2) * math.cos(math.radians(a))
        y = cy + (r - w / 2) * math.sin(math.radians(a))
        d.ellipse([x - w / 2, y - w / 2, x + w / 2, y + w / 2], fill=WHITE)
    mx, top, bot, bands = sail_bands(cx, cy, k)
    rrect(d, [mx - 5 * k, top - 4 * k, mx + 5 * k, bot + 14 * k], 5 * k, WHITE)
    for c, poly in bands:
        d.polygon(poly, fill=c)
    rrect(d, [cx - g["hull"] * k, bot + 24 * k, cx + g["hull"] * k, bot + 36 * k], 6 * k, WHITE)


def word_width(k):
    # A compact 5x7 pixel wordmark; keep it legible on the 240 px boot splash.
    cell = (XH * k / 7) * 0.78
    return 53 * cell


def draw_word(d, ox, oy, k, col=WHITE):
    glyphs = {
        "H": ("10001", "10001", "10001", "11111", "10001", "10001", "10001"),
        "O": ("01110", "10001", "10001", "10001", "10001", "10001", "01110"),
        "R": ("11110", "10001", "10001", "11110", "10100", "10010", "10001"),
        "A": ("01110", "10001", "10001", "11111", "10001", "10001", "10001"),
        "T": ("11111", "00100", "00100", "00100", "00100", "00100", "00100"),
        "I": ("11111", "00100", "00100", "00100", "00100", "00100", "11111"),
        "-": ("00000", "00000", "00000", "11111", "00000", "00000", "00000"),
        "1": ("00100", "01100", "00100", "00100", "00100", "00100", "01110"),
    }
    cell = (XH * k / 7) * 0.78
    x0 = ox
    y0 = oy + (XH * k - 7 * cell) / 2
    for ch in "HORATIO-1":
        pattern = glyphs[ch]
        for yy, bits in enumerate(pattern):
            for xx, bit in enumerate(bits):
                if bit == "1":
                    x = x0 + xx * cell
                    y = y0 + yy * cell
                    d.rectangle([x, y, x + cell, y + cell], fill=col)
        x0 += 6 * cell


def render(kind, W, H, k, bg=BLACK, ss=4):
    im = Image.new("RGB", (W * ss, H * ss), bg)
    d = ImageDraw.Draw(im)
    K = k * ss
    if kind == "h":                                   # icon + wordmark side by side
        draw_icon(d, 10 * K, (H * ss - 240 * K) / 2, K)
        draw_word(d, 270 * K, H * ss / 2 - 36 * K, K)
    elif kind == "v":                                 # icon over the wordmark (the boot splash)
        draw_icon(d, (W * ss - 240 * K) / 2, 0, K)
        draw_word(d, (W * ss - word_width(K)) / 2, 262 * K, K)
    else:
        draw_icon(d, (W * ss - 240 * K) / 2, (H * ss - 240 * K) / 2, K)
    return im.resize((W, H), Image.LANCZOS)


# ---- SVG (stroke centred on the path) ---------------------------------------------------------
def svg_icon(ox, oy):
    g, k = ICON, 1.0
    cx, cy, w = ox + 120, oy + 120, g["w"]
    r = g["r"] - w / 2
    a0, a1 = math.radians(135), math.radians(405)
    p0 = (cx + r * math.cos(a0), cy + r * math.sin(a0))
    p1 = (cx + r * math.cos(a1), cy + r * math.sin(a1))
    s = [f'<path d="M{p0[0]:.2f} {p0[1]:.2f} A{r:.2f} {r:.2f} 0 1 1 {p1[0]:.2f} {p1[1]:.2f}" fill="none" '
         f'stroke="{HEX(WHITE)}" stroke-width="{w}" stroke-linecap="round"/>']
    mx, top, bot, bands = sail_bands(cx, cy, k)
    s.append(f'<rect x="{mx - 5:.2f}" y="{top - 4:.2f}" width="10" height="{bot + 14 - top + 4:.2f}" rx="5" fill="{HEX(WHITE)}"/>')
    for c, poly in bands:
        s.append('<polygon points="' + " ".join(f"{x:.2f},{y:.2f}" for x, y in poly) + f'" fill="{HEX(c)}"/>')
    s.append(f'<rect x="{cx - g["hull"]:.2f}" y="{bot + 24:.2f}" width="{2 * g["hull"]}" height="12" rx="6" fill="{HEX(WHITE)}"/>')
    return s


def svg_word(ox, oy):
    w, xh, col = SW, XH, HEX(WHITE)
    base, x = oy + xh, ox
    ry, rx = (xh + w) / 4 - w / 2, 0.29 * xh - w / 2
    c1 = (x + 0.29 * xh, oy + (xh + w) / 4)
    c2 = (x + 0.29 * xh, base - (xh + w) / 4)

    def pt(c, a):
        a = math.radians(a)
        return c[0] + rx * math.cos(a), c[1] + ry * math.sin(a)
    s = []
    # top bowl 90 -> 335 (clockwise on screen), bottom bowl 270 -> 515
    for c, a, b in ((c1, 90, 335), (c2, 270, 515)):
        p, q = pt(c, a), pt(c, b)
        large = 1 if (b - a) > 180 else 0
        s.append(f'<path d="M{p[0]:.2f} {p[1]:.2f} A{rx:.2f} {ry:.2f} 0 {large} 1 {q[0]:.2f} {q[1]:.2f}" fill="none" '
                 f'stroke="{col}" stroke-width="{w}" stroke-linecap="round"/>')
    x += 2 * 0.29 * xh + 20
    s.append(f'<line x1="{x + w / 2:.2f}" y1="{oy - 32 + w / 2:.2f}" x2="{x + w / 2:.2f}" y2="{base - w / 2:.2f}" '
             f'stroke="{col}" stroke-width="{w}" stroke-linecap="round"/>')
    x += w + 20
    R = xh / 2
    for i in range(3):
        s.append(f'<circle cx="{x + R:.2f}" cy="{oy + R:.2f}" r="{R - w / 2:.2f}" fill="none" stroke="{col}" stroke-width="{w}"/>')
        if i < 2:
            x += 2 * R + 18
    s.append(f'<line x1="{x + w / 2:.2f}" y1="{oy + R:.2f}" x2="{x + w / 2:.2f}" y2="{base + 36 - w / 2:.2f}" '
             f'stroke="{col}" stroke-width="{w}" stroke-linecap="round"/>')
    return s


def svg(kind):
    if kind == "h":
        W, H = 760, 260
        body = svg_icon(10, 10) + ['<text x="270" y="158" fill="#F2F2F2" font-family="Arial, Helvetica, sans-serif" font-size="56" font-weight="700" letter-spacing="1.5">HORATIO-1</text>']
    else:
        W, H = 240, 240
        body = svg_icon(0, 0)
    return (f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {W} {H}" width="{W}" height="{H}" role="img" '
            f'aria-label="HORATIO-1">\n<rect width="{W}" height="{H}" fill="#000"/>\n' + "\n".join(body) + "\n</svg>\n")


# ---- firmware splash ---------------------------------------------------------------------------
SPLASH_W, SPLASH_H = 240, 188
# The compact HORATIO-1 pixel wordmark fits below the icon on the FM-1 splash.
SPLASH_K = 0.5
assert (262 + 72 + 6) * SPLASH_K <= SPLASH_H, "the HORATIO-1 wordmark must fit the splash"


def rgb565(c):
    r, g, b = c
    return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)


def synthwave_splash_legacy():
    """Compact 240x188 HORATIO boot art: outrun ship, striped sun and neon sea."""
    W, H = 240, 188
    im = Image.new("RGB", (W, H), (4, 3, 24))
    d = ImageDraw.Draw(im)
    # Sixteen deliberately chosen RGB565-friendly colours.
    pal = [
        (4, 3, 24), (9, 7, 42), (17, 12, 68), (30, 18, 105),
        (57, 25, 142), (105, 25, 174), (174, 20, 190), (238, 35, 164),
        (255, 91, 139), (255, 151, 105), (255, 203, 116), (255, 235, 190),
        (13, 66, 145), (17, 139, 210), (24, 225, 235), (92, 245, 255)
    ]
    # Deep starfield and a warm, striped sunset.
    for y in range(0, 118):
        c = pal[1] if y < 42 else pal[2] if y < 82 else pal[3]
        d.line((0, y, W, y), fill=c)
    d.ellipse((58, 7, 182, 131), fill=pal[9], outline=pal[8], width=2)
    for y in range(45, 130, 8):
        d.rectangle((55, y, 185, y + 3), fill=pal[7] if y < 88 else pal[6])
    # Stars, kept sparse around the ship.
    stars = [(12,13),(31,29),(51,9),(198,18),(222,38),(17,68),(215,78),
             (37,91),(194,96),(229,12),(83,18),(165,28),(8,104),(232,106)]
    for x,y in stars:
        d.point((x,y), fill=pal[15])
        if (x+y) % 3 == 0:
            d.line((x-2,y,x+2,y), fill=pal[14])
            d.line((x,y-2,x,y+2), fill=pal[14])
    # Distant mountain silhouettes.
    d.polygon([(0,111),(18,91),(31,103),(48,94),(72,119),(0,126)], fill=pal[3])
    d.polygon([(240,111),(220,92),(205,104),(187,96),(166,119),(240,126)], fill=pal[3])
    d.line([(0,111),(18,91),(31,103),(48,94),(72,119)], fill=pal[5], width=1)
    d.line([(240,111),(220,92),(205,104),(187,96),(166,119)], fill=pal[5], width=1)
    # Horizon and luminous water.
    d.line((0,119,239,119), fill=pal[14], width=2)
    d.rectangle((0,121,239,148), fill=pal[1])
    for y in range(123,149,4):
        d.line((0,y,239,y), fill=pal[4] if y%8 else pal[6], width=1)
    for x in range(-30,280,24):
        d.line((120,121,x,151), fill=pal[4], width=1)
    # Ship rigging behind the sails.
    rig = pal[11]
    d.line((117,18,117,110), fill=rig, width=2)
    d.line((88,43,117,18,149,44), fill=rig, width=1)
    d.line((73,65,117,39,174,68), fill=pal[8], width=1)
    d.line((60,91,117,62,188,94), fill=rig, width=1)
    d.line((117,18,117,12,130,19), fill=pal[8], width=1)
    # Three dark sails with neon edges.
    d.polygon([(119,24),(146,35),(149,55),(119,49)], fill=pal[1], outline=pal[8])
    d.polygon([(115,42),(154,56),(166,83),(116,70)], fill=pal[1], outline=pal[7])
    d.polygon([(113,61),(166,82),(183,107),(111,91)], fill=pal[1], outline=pal[8])
    d.polygon([(111,42),(83,54),(72,75),(111,68)], fill=pal[2], outline=pal[7])
    d.polygon([(109,67),(71,81),(61,105),(109,91)], fill=pal[2], outline=pal[8])
    d.polygon([(111,91),(60,105),(52,120),(113,111)], fill=pal[2], outline=pal[7])
    # Hull, bow and deck.
    d.polygon([(47,113),(111,108),(188,103),(174,124),(145,132),(72,129),(52,123)],
              fill=pal[1], outline=pal[8])
    d.line((49,116,178,107), fill=pal[11], width=2)
    d.line((57,123,145,128), fill=pal[7], width=1)
    d.line((117,20,117,108), fill=pal[8], width=1)
    # Cyan wake and broken reflections.
    d.line((39,132,69,135,91,130,112,137,135,131,159,137,190,130), fill=pal[14], width=3)
    d.line((54,137,81,139,101,136), fill=pal[15], width=1)
    for x,y,w in [(15,139,23),(49,144,18),(83,141,31),(145,145,26),(190,139,34),(112,148,18)]:
        d.line((x,y,x+w,y), fill=pal[7] if y%2 else pal[14], width=1)
    # Lower dark grid, restrained so the title remains readable.
    d.rectangle((0,151,239,187), fill=pal[0])
    for y in (154,160,168,178,187):
        d.line((0,y,239,y), fill=pal[4], width=1)
    for x in range(-100,341,24):
        d.line((120,151,x,187), fill=pal[4], width=1)
    # Large compact HORATIO pixel wordmark.
    glyphs = {
        "H":("10001","10001","10001","11111","10001","10001","10001"),
        "O":("01110","10001","10001","10001","10001","10001","01110"),
        "R":("11110","10001","10001","11110","10100","10010","10001"),
        "A":("01110","10001","10001","11111","10001","10001","10001"),
        "T":("11111","00100","00100","00100","00100","00100","00100"),
        "I":("11111","00100","00100","00100","00100","00100","11111")
    }
    cell, gap = 3, 1
    word = "HORATIO"
    width = len(word) * (5*cell+gap)-gap
    ox, oy = (W-width)//2, 153
    for ch in word:
        for yy,row in enumerate(glyphs[ch]):
            for xx,b in enumerate(row):
                if b == "1":
                    x, y = ox+xx*cell, oy+yy*cell
                    d.rectangle((x,y,x+cell-1,y+cell-1), fill=pal[11])
                    if y+cell < H-1:
                        d.point((x,y+cell), fill=pal[7])
        ox += 5*cell+gap
    # Anchor emblem and a slim neon boot progress bar.
    d.line((120,178,120,184), fill=pal[11], width=1)
    d.line((116,180,124,180), fill=pal[11], width=1)
    d.arc((116,179,124,187), 0, 180, fill=pal[11], width=1)
    d.rounded_rectangle((43,184,197,187), radius=2, outline=pal[14], width=1)
    d.rectangle((46,185,133,186), fill=pal[7])
    return im, pal



# A compact, hand-finished 16-colour HORATIO frigate image.  The indexed pixels
# are zlib-compressed here so the build still emits the normal RGB565/RLE header.
_HORATIO_SPLASH_Z = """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"""
_HORATIO_SPLASH_PALETTE = [
    (3, 2, 20), (10, 7, 39), (24, 12, 65), (44, 17, 91),
    (73, 23, 119), (111, 29, 145), (154, 31, 157), (205, 35, 159),
    (244, 56, 151), (255, 105, 151), (255, 151, 139), (255, 194, 147),
    (255, 226, 183), (14, 67, 130), (27, 145, 188), (104, 220, 222),
]

def synthwave_splash():
    if os.environ.get("HORATIO_PLAITS", "0") != "1":
        return synthwave_splash_legacy()

    # More naturalistic 16-bit maritime scene, designed at the FM-1's
    # native 240x188 resolution. Restrained dusk colours and layered
    # pixel shading give the frigate convincing volume without gradients.
    W, H = 240, 188
    # The original HORATIO reference: saturated, fully filled synthwave
    # artwork, not a monochrome ship drawing with neon contour lines.
    pal = [
        (4, 2, 24),        # 0 near-black indigo
        (12, 5, 43),       # 1 deep violet sky
        (28, 9, 75),       # 2 indigo / distant cloud shadow
        (55, 13, 111),     # 3 violet
        (101, 16, 145),    # 4 purple
        (158, 18, 165),    # 5 electric violet
        (215, 24, 164),    # 6 hot magenta
        (250, 48, 151),    # 7 sunset pink
        (255, 111, 91),    # 8 glowing orange
        (255, 190, 104),   # 9 golden sunset
        (255, 226, 190),   # 10 warm ivory
        (37, 13, 70),      # 11 deep purple ship shading
        (9, 8, 37),        # 12 navy hull shadow
        (8, 20, 73),       # 13 deep blue ocean
        (0, 169, 225),     # 14 cyan wave light
        (112, 239, 255),   # 15 bright cyan foam
    ]
    im = Image.new("RGB", (W, H), pal[0])
    d = ImageDraw.Draw(im)

    # Dusk sky: quiet tonal bands rather than a graphic neon sun.
    for y in range(0, 124):
        c = pal[1] if y < 24 else pal[2] if y < 49 else pal[3] if y < 72 else pal[4] if y < 94 else pal[6] if y < 111 else pal[7]
        d.line((0, y, 239, y), fill=c)
    # Broken, layered clouds catch the last low sunlight.
    clouds = [
        ([(0,42),(18,37),(31,40),(44,34),(61,39),(76,48),(55,49),(39,46),(22,51),(0,49)], pal[2]),
        ([(0,58),(22,53),(39,56),(58,51),(77,58),(91,65),(66,64),(48,61),(25,67),(0,65)], pal[3]),
        ([(148,43),(164,37),(178,41),(193,34),(211,39),(239,33),(239,49),(218,48),(199,53),(177,48),(159,52)], pal[2]),
        ([(151,61),(173,54),(189,57),(205,51),(225,56),(239,52),(239,68),(218,66),(197,70),(174,65)], pal[3]),
        ([(0,82),(25,77),(46,81),(66,76),(88,82),(105,88),(81,89),(57,86),(34,91),(0,89)], pal[4]),
        ([(153,82),(174,75),(193,79),(212,73),(239,78),(239,91),(215,89),(195,94),(173,88)], pal[4]),
    ]
    for poly, col in clouds:
        d.polygon(poly, fill=col)
    d.line((0,106,239,106), fill=pal[8], width=2)
    # Soft opening in the clouds and a low sun, partially veiled by haze.
    d.ellipse((83,62,157,136), fill=pal[8])
    d.ellipse((88,67,152,131), fill=pal[9])
    # Horizontal synthwave cuts turn the lower sun into vivid pink bands.
    d.rectangle((87,108,153,132), fill=pal[7])
    d.rectangle((91,119,149,132), fill=pal[6])
    # Sunlight streaks through gaps in the clouds.
    for coords in [(13,99,64,96),(177,96,230,91),(24,111,72,109),(167,112,221,108)]:
        d.line(coords, fill=pal[8], width=1)

    # Distant coast and headlands softened by atmospheric perspective.
    d.polygon([(0,111),(17,101),(29,105),(44,97),(59,104),(75,112),(0,119)], fill=pal[2])
    d.polygon([(239,108),(222,99),(211,103),(194,96),(179,104),(163,113),(239,120)], fill=pal[2])
    d.line((0,118,239,118), fill=pal[7], width=1)

    # Sea in long dark bands; small broken highlights follow the swell.
    d.rectangle((0,119,239,187), fill=pal[13])
    for y, col in [(122,pal[7]),(126,pal[5]),(132,pal[4]),(140,pal[3]),(151,pal[2]),(164,pal[1]),(179,pal[1])]:
        d.line((0,y,239,y), fill=col, width=1)
    for x,y,w in [(8,125,25),(44,129,19),(183,124,35),(216,132,17),
                  (3,143,37),(54,148,22),(164,143,39),(207,151,24),
                  (18,162,30),(72,169,26),(177,165,34),(121,180,28)]:
        d.line((x,y,x+w,y), fill=pal[14] if y < 150 else pal[2], width=1)

    # HMS Victory-inspired first-rate ship of the line, broadside view.
    # Stern is left, bow is right. All yards cross their own masts; shrouds
    # terminate at the chain plates; stays run from mastheads to the hull.
    # The three gun decks, raised quarterdeck/forecastle and deep tumblehome
    # make the silhouette read as a real 18th-century battleship.
    # Render the vessel into its own transparent sprite. The background and sea
    # remain in im; the visualiser composites this layer independently.
    boat = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    d = ImageDraw.Draw(boat)
    mast = pal[11]
    # Keel-to-deck mast positions: mizzen, main, fore.
    mast_x = (78, 118, 158)
    mast_top = (34, 14, 29)
    mast_foot = (127, 130, 126)
    for x, top, foot in zip(mast_x, mast_top, mast_foot):
        d.line((x, foot, x, top), fill=mast, width=3)
        d.line((x-1, foot, x-1, top+4), fill=pal[10], width=1)
        # Topmast and royal mast are continuous extensions of each lower mast.
        d.line((x, top+10, x, max(5, top-13)), fill=pal[10], width=1)
        d.line((x-2, max(5, top-13), x+2, max(5, top-13)), fill=pal[10], width=1)

    # Bowsprit, jib boom and their stays all meet the foremast and stem.
    d.line((158, 91, 211, 65), fill=pal[10], width=2)
    d.line((158, 91, 215, 73), fill=pal[11], width=1)
    d.line((194, 74, 225, 58), fill=pal[10], width=1)
    d.line((211, 65, 225, 58), fill=pal[11], width=1)
    # Standing stays: masthead-to-bow, masthead-to-stern, and inter-mast.
    for coords in [
        (78, 21, 42, 126), (78, 21, 116, 128),
        (118, 5, 43, 126), (118, 5, 202, 119),
        (158, 17, 116, 128), (158, 17, 202, 119),
        (158, 17, 211, 65), (118, 5, 211, 65),
        (78, 21, 158, 126)
    ]:
        d.line(coords, fill=pal[10], width=1)

    # Square yards: each yard is centred on and physically touches its mast.
    yards = [
        (78, 49, 57, 99), (78, 70, 49, 108), (78, 91, 45, 112),
        (118, 30, 89, 147), (118, 53, 78, 158),
        (118, 77, 69, 168), (118, 101, 63, 176),
        (158, 45, 137, 179), (158, 67, 128, 187),
        (158, 89, 121, 193)
    ]
    for x, y, left, right in yards:
        d.line((left, y, right, y), fill=pal[11], width=2)
        d.line((left, y-1, right, y-1), fill=pal[10], width=1)
        d.point((x, y), fill=pal[10])

    # Ratline shrouds descend to the chain plates on the outer hull.
    for mast_index, (x, top, foot) in enumerate(zip(mast_x, mast_top, mast_foot)):
        left = x - (22 if mast_index != 1 else 27)
        right = x + (22 if mast_index != 1 else 27)
        d.line((x, top+8, left, foot), fill=pal[10], width=1)
        d.line((x, top+8, right, foot), fill=pal[10], width=1)
        for y in range(top+20, foot-2, 7):
            t = (y-(top+8)) / max(1, foot-(top+8))
            lx = int(x + (left-x)*t)
            rx = int(x + (right-x)*t)
            d.line((lx, y, rx, y), fill=pal[4], width=1)

    # Sails are a transparent overlay so treble can animate the cloth alone.
    sail_layer = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    d = ImageDraw.Draw(sail_layer)
    # Three tiers of square sails on all three masts. Panels are filled cloth,
    # with curved-looking stepped leeches, seams and reef bands—not outline-only triangles.
    sails = [
        # mizzen (aft)
        ([(78,51),(83,52),(92,57),(98,65),(98,70),(88,68),(78,64)], pal[4]),
        ([(78,72),(87,74),(98,80),(106,88),(106,94),(91,90),(78,84)], pal[3]),
        ([(78,93),(89,96),(101,103),(109,112),(109,118),(91,113),(78,106)], pal[4]),
        # main (largest)
        ([(118,32),(128,34),(140,40),(147,49),(147,55),(132,52),(118,46)], pal[4]),
        ([(118,55),(132,58),(146,65),(157,75),(158,82),(139,77),(118,68)], pal[3]),
        ([(118,79),(135,83),(151,92),(166,103),(168,111),(146,105),(118,93)], pal[4]),
        ([(118,103),(137,108),(155,117),(173,127),(176,133),(151,129),(118,117)], pal[3]),
        # fore (forward)
        ([(158,47),(167,49),(177,55),(183,63),(183,69),(169,66),(158,60)], pal[4]),
        ([(158,69),(170,73),(182,80),(190,89),(191,96),(174,91),(158,82)], pal[3]),
        ([(158,91),(172,96),(186,104),(197,114),(198,120),(179,116),(158,105)], pal[4]),
    ]
    for poly, col in sails:
        d.polygon(poly, fill=col, outline=pal[6])

    # Yard edges, panel seams and reef bands meet the mast at their centre.
    for x, y, left, right in yards:
        d.line((left+2, y, x, y+1, right-2, y), fill=pal[5], width=1)
    for coords in [
        (83,53,85,66),(91,57,94,69),(80,75,85,86),(91,79,98,91),
        (81,97,88,111),(94,102,103,115),
        (122,35,126,50),(132,39,139,54),(121,59,130,74),(137,66,148,81),
        (121,84,133,101),(142,93,158,109),(122,108,137,124),(146,119,164,133),
        (162,50,166,65),(174,57,181,72),(161,73,171,89),(178,83,188,98),
        (161,96,173,113),(182,107,194,120)
    ]:
        d.line(coords, fill=pal[7], width=1)
    # Short reef bands are parallel to their yards and stop at the sail edges.
    for coords in [
        (79,62,97,69),(79,82,105,94),(79,104,108,117),
        (119,44,146,55),(119,65,157,82),(119,90,167,111),(119,114,175,133),
        (159,59,182,70),(159,80,190,97),(159,103,197,121)
    ]:
        d.line(coords, fill=pal[11], width=1)

    d = ImageDraw.Draw(boat)
    # Hull construction: raised quarterdeck aft, forecastle forward, three
    # gun-deck strakes, pronounced tumblehome and a continuous keel.
    hull = [(32,119),(39,112),(51,108),(66,108),(78,111),(101,111),
            (124,110),(147,108),(169,105),(188,101),(202,99),(210,103),
            (204,116),(195,128),(181,137),(160,144),(136,148),
            (110,148),(84,144),(62,138),(45,130),(36,124)]
    d.polygon(hull, fill=pal[12], outline=pal[6])
    # Upper bulwark and the broad, curved gun-deck side.
    d.polygon([(38,116),(51,112),(68,112),(84,115),(108,115),(133,113),
               (158,111),(181,107),(202,102),(202,114),(192,125),
               (178,133),(157,139),(134,143),(109,143),(84,139),
               (62,133),(45,125)], fill=pal[11])
    # Lower wale and keel shadow follow the same continuous hull curve.
    d.polygon([(45,126),(64,133),(86,139),(110,143),(135,144),(159,139),
               (180,132),(193,124),(184,136),(164,144),(139,150),
               (111,151),(84,147),(61,140)], fill=pal[12])
    d.line((37,116,52,112,69,112,85,115,109,115,134,113,159,111,183,107,202,102),
           fill=pal[9], width=2)
    d.line((46,126,66,133,88,139,112,143,136,143,159,138,180,130,194,120),
           fill=pal[5], width=1)
    d.line((61,141,86,148,111,151,139,150,164,144), fill=pal[1], width=2)

    # Three gun decks: ports follow the curvature of each strake and align
    # vertically in believable gun stations. Dark openings, brass lids and muzzles.
    gun_x = (69,82,95,108,121,134,147,160,173,185)
    for row, base_y in enumerate((116,124,132)):
        for x in gun_x:
            y = base_y + (1 if x < 82 else 0) + (1 if x > 169 else 0)
            d.rectangle((x,y,x+4,y+3), fill=pal[0], outline=pal[6])
            d.line((x+1,y+1,x+3,y+1), fill=pal[10], width=1)
            d.point((x+4,y+2), fill=pal[8])
    # Port lids and gun-deck rails remain parallel to the hull.
    d.line((57,120,83,123,111,124,140,122,169,118,190,113), fill=pal[7], width=1)
    d.line((55,128,83,135,111,138,140,137,168,131,188,123), fill=pal[5], width=1)

    # Stern: square transom, quarter galleries, windows and stern lanterns.
    d.polygon([(32,111),(35,103),(43,99),(56,101),(59,111),(49,116),(37,116)],
              fill=pal[3], outline=pal[7])
    d.rectangle((37,105,42,110), fill=pal[10], outline=pal[6])
    d.rectangle((45,104,50,110), fill=pal[10], outline=pal[6])
    d.rectangle((52,106,56,111), fill=pal[10], outline=pal[6])
    d.line((34,101,55,99,61,105), fill=pal[9], width=2)
    d.line((34,112,34,124), fill=pal[10], width=1)
    d.rectangle((29,105,32,111), fill=pal[8], outline=pal[10])
    # Quarterdeck rail and aft deck fittings.
    d.line((43,99,63,103,78,108), fill=pal[10], width=1)
    d.line((47,96,62,99,76,104), fill=pal[5], width=1)

    # Forecastle, beakhead, figurehead and bow rails.
    d.polygon([(183,101),(197,96),(207,98),(211,104),(202,109),(187,109)],
              fill=pal[4], outline=pal[7])
    d.line((185,100,203,96,211,101), fill=pal[9], width=2)
    d.line((202,101,215,89,225,83), fill=pal[10], width=2)
    d.line((204,103,216,96,226,92), fill=pal[11], width=1)
    d.polygon([(224,82),(229,79),(227,87),(223,88)], fill=pal[9])
    d.line((208,104,215,105,221,101), fill=pal[10], width=1)
    # Chain plates visibly anchor each shroud to the hull, directly below masts.
    for x in mast_x:
        d.line((x-4,132,x-7,139), fill=pal[10], width=1)
        d.line((x+4,132,x+7,139), fill=pal[10], width=1)
    # Sternpost, rudder and continuous keel complete the ship's structure.
    d.line((33,119,30,136,34,140), fill=pal[10], width=2)
    d.line((33,139,60,146,88,152,115,155,141,153,164,147), fill=pal[11], width=2)
    # Deck-level gunwale and the three mast partners meet the deck.
    d.line((61,109,85,111,110,111,135,109,160,107,184,103), fill=pal[10], width=1)
    for x, y in zip(mast_x, (109,111,107)):
        d.rectangle((x-2,y-2,x+2,y+2), fill=pal[9], outline=pal[11])

    global HORATIO_SAIL_RGBA, HORATIO_BOAT_RGBA
    HORATIO_SAIL_RGBA = sail_layer.tobytes()
    HORATIO_BOAT_RGBA = boat.tobytes()
    d = ImageDraw.Draw(im)
    # Natural foam at the bow and stern; highlights are broken, not neon.
    d.polygon([(27,139),(43,135),(58,137),(73,134),(91,139),(108,136),
               (127,141),(146,136),(164,139),(184,135),(207,138),
               (193,145),(174,143),(154,148),(132,145),(111,149),
               (89,145),(68,149),(47,145)], fill=pal[14])
    d.line((30,139,45,137,59,140,74,137,91,142,108,139,127,144,
            145,139,164,143,183,139,201,140), fill=pal[15], width=1)
    d.line((43,144,59,143,75,146,91,143,105,147), fill=pal[10], width=1)
    d.line((144,146,159,143,175,146,190,142), fill=pal[10], width=1)
    for x,y in [(34,136),(42,133),(51,137),(64,135),(77,139),(88,136),
                (101,140),(116,138),(132,142),(149,137),(166,141),(181,137),(196,139)]:
        d.point((x,y), fill=pal[15])
    # Reflected sunset is a broken warm path behind and below the ship.
    for x,y,w in [(92,124,18),(105,130,26),(88,137,15),(116,148,31),
                  (98,155,21),(129,162,25),(107,171,18),(139,178,22)]:
        d.line((x,y,x+w,y), fill=pal[6] if y < 150 else pal[4], width=1)

    # Dark lower margin and a restrained title, retaining the boot identity.
    d.rectangle((0,157,239,187), fill=pal[0])
    title = "HORATIO"
    glyphs = {
        "H":("11000011","11000011","11000011","11111111","11000011","11000011","11000011"),
        "O":("00111100","01100110","11000011","11000011","11000011","01100110","00111100"),
        "R":("11111100","11000110","11000011","11111100","11011000","11001100","11000110"),
        "A":("00111100","01100110","11000011","11111111","11000011","11000011","11000011"),
        "T":("11111111","11111111","00011000","00011000","00011000","00011000","00011000"),
        "I":("11111111","00111100","00011000","00011000","00011000","00111100","11111111"),
    }
    scale, advance = 3, 9
    width = len(title) * advance * scale - scale
    ox, oy = (W-width)//2, 158
    for n,ch in enumerate(title):
        gx = ox+n*advance*scale
        for yy,row in enumerate(glyphs[ch]):
            for xx,bit in enumerate(row):
                if bit == "1":
                    d.rectangle((gx+xx*scale,oy+yy*scale,gx+xx*scale+1,oy+yy*scale+1), fill=pal[10])
    # Small anchor and the magenta-to-cyan loading bar from the reference.
    d.line((120,179,120,184), fill=pal[10], width=1)
    d.line((116,181,124,181), fill=pal[10], width=1)
    d.arc((116,179,124,187), 0, 180, fill=pal[10], width=1)
    d.rounded_rectangle((47,184,193,187), radius=2, outline=pal[14], width=1)
    d.rectangle((50,185,119,186), fill=pal[6])
    return im, pal

HORATIO_BOAT_RGBA = None
HORATIO_SAIL_RGBA = None

def splash_header(path):
    global HORATIO_BOAT_RGBA, HORATIO_SAIL_RGBA
    im, cols = synthwave_splash()
    src = im.tobytes()
    px = []
    cache = {}
    for i in range(0, len(src), 3):
        p = (src[i], src[i + 1], src[i + 2])
        if p not in cache:
            cache[p] = min(range(16), key=lambda k: sum((p[j] - cols[k][j]) ** 2 for j in range(3)))
        px.append(cache[p])
    rle = bytearray()
    i = 0
    while i < len(px):
        j = i
        while j < len(px) and px[j] == px[i] and j - i < 16:
            j += 1
        rle.append(((j - i - 1) << 4) | px[i])
        i = j
    boat_rle = bytearray()
    boat_offsets = [0]
    boat_src = HORATIO_BOAT_RGBA
    if boat_src:
        for y in range(SPLASH_H):
            row = []
            for x in range(SPLASH_W):
                q = y * SPLASH_W * 4 + x * 4
                if boat_src[q + 3] == 0:
                    row.append(0)
                else:
                    p = tuple(boat_src[q:q + 3])
                    row.append(max(1, min(range(16), key=lambda k: sum((p[j] - cols[k][j]) ** 2 for j in range(3)))))
            x = 0
            while x < SPLASH_W:
                z = x + 1
                while z < SPLASH_W and row[z] == row[x] and z - x < 16:
                    z += 1
                boat_rle.append(((z - x - 1) << 4) | row[x])
                x = z
            boat_offsets.append(len(boat_rle))
    sail_rle = bytearray()
    sail_offsets = [0]
    sail_src = HORATIO_SAIL_RGBA
    if sail_src:
        for y in range(SPLASH_H):
            row = []
            for x in range(SPLASH_W):
                q = y * SPLASH_W * 4 + x * 4
                if sail_src[q + 3] == 0:
                    row.append(0)
                else:
                    p = tuple(sail_src[q:q + 3])
                    row.append(max(1, min(range(16), key=lambda k: sum((p[j] - cols[k][j]) ** 2 for j in range(3)))))
            x = 0
            while x < SPLASH_W:
                z = x + 1
                while z < SPLASH_W and row[z] == row[x] and z - x < 16:
                    z += 1
                sail_rle.append(((z - x - 1) << 4) | row[x])
                x = z
            sail_offsets.append(len(sail_rle))
    L = ["/* generated by tools/gen_logo.py: the HORATIO synthwave boot splash */", "#pragma once", "#include <stdint.h>",
         f"#define SLOOP_SPLASH_W {SPLASH_W}", f"#define SLOOP_SPLASH_H {SPLASH_H}",
         "static const uint16_t SLOOP_SPLASH_PAL[16] = {" + ", ".join(f"0x{rgb565(c):04X}" for c in cols) + "};",
         f"static const uint8_t SLOOP_SPLASH_RLE[{len(rle)}] = {{"]
    for k in range(0, len(rle), 24):
        L.append("    " + ", ".join(str(b) for b in rle[k:k + 24]) + ",")
    L.append("};")
    if boat_rle:
        L.append(f"static const uint16_t SLOOP_BOAT_ROW_OFF[{len(boat_offsets)}] = {{" + ", ".join(str(v) for v in boat_offsets) + "};")
        L.append(f"static const uint8_t SLOOP_BOAT_RLE[{len(boat_rle)}] = {{")
        for k in range(0, len(boat_rle), 24):
            L.append("    " + ", ".join(str(b) for b in boat_rle[k:k + 24]) + ",")
        L.append("};")
    if sail_rle:
        L.append(f"static const uint16_t SLOOP_SAIL_ROW_OFF[{len(sail_offsets)}] = {{" + ", ".join(str(v) for v in sail_offsets) + "};")
        L.append(f"static const uint8_t SLOOP_SAIL_RLE[{len(sail_rle)}] = {{")
        for k in range(0, len(sail_rle), 24):
            L.append("    " + ", ".join(str(b) for b in sail_rle[k:k + 24]) + ",")
        L.append("};")
    Path(path).write_text("\n".join(L) + "\n")
    print(f"logo: HORATIO synthwave splash {SPLASH_W}x{SPLASH_H}, {len(rle)} B RLE -> {path}")

def assets(out):
    out = Path(out)
    out.mkdir(parents=True, exist_ok=True)
    (out / "sloop-logo.svg").write_text(svg("h"))
    (out / "sloop-icon.svg").write_text(svg("i"))
    render("h", 1520, 520, 2.0).save(out / "sloop-logo.png")
    render("i", 512, 512, 512 / 240).save(out / "sloop-icon.png")
    render("v", SPLASH_W, SPLASH_H, SPLASH_K).resize((SPLASH_W * 2, SPLASH_H * 2), Image.NEAREST).save(out / "sloop-splash.png")
    print(f"logo: assets in {out}")


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--assets":
        assets(sys.argv[2])
    elif len(sys.argv) == 2:
        splash_header(sys.argv[1])
    else:
        sys.exit(__doc__)
