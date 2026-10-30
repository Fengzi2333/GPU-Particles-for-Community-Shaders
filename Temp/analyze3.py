import os
from PIL import Image

src = r"D:\Documents\SSEMod\NewMod\Temp\debug capture"
out = r"D:\Documents\SSEMod\NewMod\Temp\debug capture\analysis2"
os.makedirs(out, exist_ok=True)

# 图2：云的上方有云杉枝，下面是岩石。取云内部的一条带，和云上方的树枝带对比。
f2 = os.path.join(src, "Skyrim Special Edition 2026_10_27 16_20_59.png")
im = Image.open(f2).convert("RGB")
# 云内部（横向切过云的左半）
im.crop((760, 430, 1320, 590)).resize((1120, 320), Image.NEAREST).save(os.path.join(out, "in_cloud_band.png"))
# 同一根树的枝，在云上方（未被云覆盖）
im.crop((760, 150, 1320, 310)).resize((1120, 320), Image.NEAREST).save(os.path.join(out, "above_cloud_band.png"))
print("saved in_cloud_band.png / above_cloud_band.png")

# 量化：云内部像素的"树枝结构"是否与上方树枝同频
import numpy as np
a = np.asarray(im.crop((760, 430, 1320, 590)).convert("L"), dtype=float)
b = np.asarray(im.crop((760, 150, 1320, 310)).convert("L"), dtype=float)
def rowprofile(x):
    return x.mean(axis=1)
pa, pb = rowprofile(a), rowprofile(b)
print("in-cloud   row profile (every 8th):", np.round(pa[::8], 1))
print("above-cloud row profile (every 8th):", np.round(pb[::8], 1))
print("corr(in-cloud, above-cloud) =", round(float(np.corrcoef(pa, pb)[0, 1]), 3))
