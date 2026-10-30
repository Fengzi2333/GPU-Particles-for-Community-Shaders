"""Analyse the three debug capture screenshots for the blow-out region.

Read only. Writes nothing except the crops it prints out. Goal: decide whether the
hard edge that separates the blown-out upper half of the particle cloud from the
normal lower half is a SCREEN SPACE edge (a horizontal line in the frame) or a
WORLD SPACE edge (a shape that follows the cloud as the camera pitches).
"""

import os
import numpy as np
from PIL import Image

CAPTURE = r"D:\Documents\SSEMod\NewMod\Temp\debug capture"
OUT = r"D:\Documents\SSEMod\NewMod\Temp\debug capture\analysis"
os.makedirs(OUT, exist_ok=True)

FILES = [
    ("down", "Skyrim Special Edition 2026_10_26 23_36_20.png"),
    ("level", "Skyrim Special Edition 2026_10_26 23_36_24.png"),
    ("up", "Skyrim Special Edition 2026_10_26 23_36_28.png"),
]


def bloom_mask(rgb):
    """Pixels that are blown out warm: bright, and warmer than they are blue.

    The particle cloud's blow-out is a yellow/white saturating blob; the scene's
    snow and sky are bright but neutral or blue.
    """
    r = rgb[..., 0].astype(np.int32)
    g = rgb[..., 1].astype(np.int32)
    b = rgb[..., 2].astype(np.int32)
    bright = (r > 230) & (g > 220)
    warm = (r - b) > 18
    return bright & warm


def particle_mask(rgb):
    """Pixels that carry a strong particle tint: saturated green / red / blue."""
    r = rgb[..., 0].astype(np.int32)
    g = rgb[..., 1].astype(np.int32)
    b = rgb[..., 2].astype(np.int32)
    mx = np.maximum(np.maximum(r, g), b)
    mn = np.minimum(np.minimum(r, g), b)
    sat = mx - mn
    green = (g > 60) & (g - r > 30) & (g - b > 30)
    red = (r > 60) & (r - g > 30) & (r - b > 20)
    blue = (b > 60) & (b - r > 30) & (b - g > 20)
    return (green | red | blue) & (sat > 40)


for tag, name in FILES:
    path = os.path.join(CAPTURE, name)
    img = Image.open(path).convert("RGB")
    rgb = np.asarray(img)
    h, w, _ = rgb.shape

    bloom = bloom_mask(rgb)
    part = particle_mask(rgb)

    print("=" * 78)
    print(f"{tag}: {name}")
    print(f"  size {w}x{h}")

    if bloom.any():
        ys, xs = np.nonzero(bloom)
        print(f"  blow-out pixels: {bloom.sum()}  bbox x[{xs.min()}..{xs.max()}] y[{ys.min()}..{ys.max()}]")
        # Per row: how many blow-out pixels, and the x extent.
        rows = []
        for y in range(ys.min(), ys.max() + 1):
            m = bloom[y]
            if m.any():
                xi = np.nonzero(m)[0]
                rows.append((y, int(m.sum()), int(xi.min()), int(xi.max())))
        # Print a condensed profile: every 10th row plus the transition rows.
        print("  row profile (y, count, xmin, xmax) - every 10th row:")
        for y, c, x0, x1 in rows[:: max(1, len(rows) // 30)]:
            print(f"    {y:5d} {c:6d}  x[{x0}..{x1}]")
        # Where the count drops below 10% of the maximum: the bottom edge.
        peak = max(c for _, c, _, _ in rows)
        edge = None
        for y, c, x0, x1 in rows:
            if c < 0.10 * peak:
                edge = y
                break
        print(f"  peak row count {peak}; bottom edge (below 10% of peak) at y = {edge}")
        if edge is not None:
            band = [r for r in rows if abs(r[0] - edge) <= 3]
            for y, c, x0, x1 in band:
                print(f"    edge row {y}: count {c} x[{x0}..{x1}] width {x1 - x0 + 1}")
    else:
        print("  blow-out pixels: 0")

    if part.any():
        ys, xs = np.nonzero(part)
        print(f"  tinted particle pixels: {part.sum()}  bbox x[{xs.min()}..{xs.max()}] y[{ys.min()}..{ys.max()}]")
    else:
        print("  tinted particle pixels: 0")

    # Crops around the transition, so the edge can be looked at directly.
    if bloom.any():
        ys, xs = np.nonzero(bloom)
        cy = int(ys.mean())
        crop = img.crop((max(0, xs.min() - 40), max(0, cy - 260), min(w, xs.max() + 40), min(h, cy + 120)))
        crop = crop.resize((crop.width * 2, crop.height * 2), Image.NEAREST)
        crop.save(os.path.join(OUT, f"{tag}_edge.png"))
        print(f"  wrote {tag}_edge.png")
