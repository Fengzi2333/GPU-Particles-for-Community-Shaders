"""Sample the actual pixel colours in the blown-out region and just below its edge.

Question: is the blow-out a SCALAR lighting factor (the hue is preserved and
everything is clipped to the same bright colour) or ADDITIVE ACCUMULATION of
several differently coloured sprites (red + green + blue -> white)?

Read only.
"""

import os
import numpy as np
from PIL import Image

CAPTURE = r"D:\Documents\SSEMod\NewMod\Temp\debug capture"

CASES = [
    ("level", "Skyrim Special Edition 2026_10_26 23_36_24.png", 640),
    ("up", "Skyrim Special Edition 2026_10_26 23_36_28.png", 1015),
]

for tag, name, edge in CASES:
    rgb = np.asarray(Image.open(os.path.join(CAPTURE, name)).convert("RGB")).astype(np.int32)
    print("=" * 78)
    print(f"{tag}: edge row {edge}")

    for label, y0, y1 in [
        ("far above edge", edge - 220, edge - 60),
        ("just above edge", edge - 40, edge - 6),
        ("just below edge", edge + 6, edge + 45),
        ("well below edge", edge + 80, edge + 160),
    ]:
        band = rgb[max(0, y0):y1, 600:1450]
        flat = band.reshape(-1, 3)
        # Saturated pixels only: the ones that belong to the particle mass.
        mx = flat.max(axis=1)
        mn = flat.min(axis=1)
        sat = mx - mn
        sel = flat[(mx > 200)]
        if sel.size == 0:
            print(f"  {label:16s}: no bright pixels")
            continue
        r, g, b = sel[:, 0], sel[:, 1], sel[:, 2]
        print(
            f"  {label:16s}: n={len(sel):7d}  mean RGB=({r.mean():5.1f},{g.mean():5.1f},{b.mean():5.1f})"
            f"  median=({int(np.median(r)):3d},{int(np.median(g)):3d},{int(np.median(b)):3d})"
            f"  pct_white={100.0 * ((sel.min(axis=1) > 245)).mean():5.1f}%"
            f"  mean_sat={sat[mx > 200].mean():5.1f}"
        )
