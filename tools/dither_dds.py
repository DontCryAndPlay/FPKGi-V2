# DXT1 version of a splash picture with less banding: Floyd-Steinberg error diffusion down to
# RGB565 (DXT1's endpoint precision) before ImageMagick's DXT1 encoder, then the 128-byte header
# of an existing system-accepted .dds is kept.
# usage: python3 tools/dither_dds.py sce_sys/pic1.png sce_sys/pic1.dds
import subprocess
import sys
import tempfile

import numpy as np
from PIL import Image

src, dst = sys.argv[1], sys.argv[2]
img = np.asarray(Image.open(src).convert("RGB"), dtype=np.float32)
h, w, _ = img.shape
levels = np.array([31.0, 63.0, 31.0], dtype=np.float32)  # 5-6-5 bits
out = np.empty_like(img)
err = img.copy()
for y in range(h):
    row = err[y]
    for x in range(w):
        old = row[x]
        new = np.round(old / 255.0 * levels) / levels * 255.0
        new = np.clip(new, 0, 255)
        out[y, x] = new
        e = old - new
        if x + 1 < w:
            row[x + 1] += e * (7 / 16)
        if y + 1 < h:
            if x > 0:
                err[y + 1, x - 1] += e * (3 / 16)
            err[y + 1, x] += e * (5 / 16)
            if x + 1 < w:
                err[y + 1, x + 1] += e * (1 / 16)

with open(dst, "rb") as f:
    header = f.read(128)
with tempfile.TemporaryDirectory() as tmp:
    Image.fromarray(np.clip(out, 0, 255).astype(np.uint8)).save(f"{tmp}/d.png")
    subprocess.run(["convert", f"{tmp}/d.png", "-define", "dds:compression=dxt1", "-define", "dds:mipmaps=0",
                    "-define", "dds:cluster-fit=true", f"{tmp}/d.dds"], check=True)
    with open(f"{tmp}/d.dds", "rb") as f:
        body = f.read()[128:]
with open(dst, "wb") as f:
    f.write(header + body)
print(dst, len(header) + len(body), "bytes")
