#!/usr/bin/env python3
"""Write pak/res/pair: the one xylem image and the one Leaf zip this pak makes cards from.

make-pair.py xylem-mlp1.img.xz Leaf-1.0.0-xylem-mlp1.zip [IMAGE-URL LEAF-URL]

Without the addresses the pair is for tests: package-smoke.py --release refuses it."""
import hashlib, lzma, pathlib, sys, zipfile

if len(sys.argv) not in (3, 5):
    sys.exit(__doc__)
image, leaf = map(pathlib.Path, sys.argv[1:3])
urls = sys.argv[3:] or ["-", "-"]


def sha(path):
    with open(path, "rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


raw = 0
with lzma.open(image) as f:
    while block := f.read(1 << 24):
        raw += len(block)
with zipfile.ZipFile(leaf) as z:
    unpacked = sum(i.file_size for i in z.infolist())
lines = [("image", image, urls[0], raw), ("leaf", leaf, urls[1], unpacked)]
out = pathlib.Path(__file__).resolve().parent.parent / "pak/res/pair"
out.write_text("".join(f"{kind}\t{p.name}\t{url}\t{p.stat().st_size}\t{sha(p)}\t{size}\n" for kind, p, url, size in lines))
print(out.read_text(), end="")
