"""Crop the blow-out edge at high zoom so the transition can be judged directly.

The question: is the boundary a HARD line (a discontinuity), a smooth ramp, or
does it follow the sprite shapes (a density effect)?
"""

import os
from PIL import Image

CAPTURE = r"D:\Documents\SSEMod\NewMod\Temp\debug capture"
OUT = r"D:\Documents\SSEMod\NewMod\Temp\debug capture\analysis"
os.makedirs(OUT, exist_ok=True)

CASES = [
    ("level", "Skyrim Special Edition 2026_10_26 23_36_24.png", (600, 520, 1500, 780), 2),
    ("up", "Skyrim Special Edition 2026_10_26 23_36_28.png", (450, 900, 1350, 1130), 2),
    ("down", "Skyrim Special Edition 2026_10_26 23_36_20.png", (650, 250, 1250, 750), 1),
]

for tag, name, box, zoom in CASES:
    img = Image.open(os.path.join(CAPTURE, name)).convert("RGB")
    crop = img.crop(box)
    crop = crop.resize((crop.width * zoom, crop.height * zoom), Image.LANCZOS)
    path = os.path.join(OUT, f"{tag}_crop.png")
    crop.save(path)
    print(f"{tag}: {path}  crop={box} zoom={zoom} out={crop.size}")
