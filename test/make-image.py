#!/usr/bin/env python3
"""A made-up xylem image with the real one's layout, for the engine's tests (in Docker: needs sfdisk)."""
import hashlib, json, lzma, pathlib, random, subprocess

MIB, SIZE = 1 << 20, 2785320 * 512
out = pathlib.Path("/w/build/test")
out.mkdir(parents=True, exist_ok=True)
raw = pathlib.Path("/tmp/raw")
rng = random.Random("xylem")
with open(raw, "wb") as f:
    f.truncate(SIZE)
table = """label: gpt
label-id: 893AD35D-D9E2-553C-A20E-F24C94D74E98
start=32768, size=131072, type=EBD0A0A2-B9E5-4433-87C0-68B6B72699C7, name=xylem-boot, attrs="LegacyBIOSBootable"
start=163840, size=2097152, type=0FC63DAF-8483-4772-8E79-3D69D8477DE4, name=rootfs
start=16384, size=16384, type=0FC63DAF-8483-4772-8E79-3D69D8477DE4, name=uboot
start=2260992, size=524288, type=0FC63DAF-8483-4772-8E79-3D69D8477DE4, name=data
"""
subprocess.run(["sfdisk", "-q", raw], input=table, text=True, check=True)
with open(raw, "r+b") as f:
    f.seek(32768)
    f.write(rng.randbytes(400_000))  # the loader
    f.seek(8 * MIB)
    f.write(b"\xd0\x0d\xfe\xed" + rng.randbytes(2 * MIB))  # U-Boot
    for at in range(16, SIZE // MIB - 1, 20):  # some of it full, most of it empty, as in the real one
        f.seek(at * MIB)
        f.write(rng.randbytes(MIB))
body = hashlib.sha256()
packed = out / "xylem.img.xz"
with open(raw, "rb") as f, lzma.open(packed, "wb", preset=0) as z:
    while block := f.read(4 * MIB):
        z.write(block)
        if 16 * MIB < f.tell() <= 1360 * MIB:  # after it only the old backup table
            body.update(block)
sha = hashlib.sha256(packed.read_bytes()).hexdigest()
(out / "xylem.json").write_text(json.dumps([packed.stat().st_size, sha, SIZE]))
(out / "body.json").write_text(json.dumps(body.hexdigest()))
