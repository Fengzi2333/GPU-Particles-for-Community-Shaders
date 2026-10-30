import os, collections
from PIL import Image

src = r"D:\Documents\SSEMod\NewMod\Temp\debug capture"
out = r"D:\Documents\SSEMod\NewMod\Temp\debug capture\analysis2"
os.makedirs(out, exist_ok=True)

files = sorted([f for f in os.listdir(src) if f.endswith(".png")])
for i, f in enumerate(files):
    im = Image.open(os.path.join(src, f)).convert("RGB")
    print("==", f, im.size)
    # 1:1 crop of the blob interior (original 2560x1440 coords)
    crop = im.crop((900, 400, 1300, 800)).resize((800, 800), Image.NEAREST)
    crop.save(os.path.join(out, f"blob_crop_{i}.png"))
    px = list(im.crop((900, 400, 1300, 800)).getdata())
    c = collections.Counter(px)
    print("   top colors:", c.most_common(6))
    n = len(px)
    white = sum(1 for p in px if p[0] > 250 and p[1] > 250 and p[2] > 250)
    green = sum(1 for p in px if p[1] > 120 and p[1] > p[0] + 40 and p[1] > p[2] + 40)
    print(f"   near-white {white}/{n} = {white/n:.1%}   green-dominant {green/n:.1%}")
    # full-frame near-white stats (exposure of the WHOLE frame, not just the blob)
    allpx = list(im.getdata())
    aw = sum(1 for p in allpx if p[0] > 250 and p[1] > 250 and p[2] > 250)
    print(f"   whole frame near-white: {aw}/{len(allpx)} = {aw/len(allpx):.2%}")
