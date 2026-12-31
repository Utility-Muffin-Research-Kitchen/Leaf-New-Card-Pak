#!/usr/bin/env python3
"""Put NewCard.pak together from pak/ and build/, and zip it the same way every time."""
import json, pathlib, shutil, stat, sys, zipfile

root = pathlib.Path(__file__).resolve().parent.parent
package, archive = root / "build/mlp1/package/NewCard.pak", root / "build/mlp1/NewCard.pak.zip"
if package.exists():
    shutil.rmtree(package)  # only ever made here
ignore = shutil.ignore_patterns(".DS_Store")
shutil.copytree(root / "pak", package, ignore=ignore)
if not (package / "res/pair").is_file():
    sys.exit("no pak/res/pair: scripts/make-pair.py makes it")
(package / "bin").mkdir()
for program in ("newcard", "newcard-engine", "newcard-get", "tools/bin/sfdisk", "tools/bin/mkfs.exfat", "tools/bin/fsck.exfat"):
    shutil.copy2(root / "build" / program, package / "bin")
shutil.copy2(root / "LICENSE", package / "licenses/New-Card.txt")
for text in (root / "build/tools").glob("*-COPYING.txt"):
    shutil.copy2(text, package / "licenses")
lock = json.loads((root / "release-lock.json").read_text())
(package / "licenses/SOURCES.txt").write_text(
    "New Card is MIT licensed; so are Catastrophe and cJSON, which it is built with.\n\n"
    "sfdisk (util-linux) and mkfs.exfat and fsck.exfat (exfatprogs) are GPL 2.0 or later. newcard-engine\n"
    "has liblzma (0BSD), OpenSSL 3.2.1's libcrypto (Apache 2.0) and glibc 2.38 (LGPL 2.1 or later) in it,\n"
    "and the tools have glibc too. Built by scripts/build-tools.sh and the Makefile in\n"
    "https://github.com/Utility-Muffin-Research-Kitchen/Leaf-New-Card-Pak from:\n\n"
    + "".join(f"{name}\n  {s['url']}\n  sha256 {s['sha256']}\n" for name, s in lock["sources"].items())
    + f"\nToolchain, with glibc and OpenSSL:\n  {lock['mlp1_toolchain_image']}\n")

with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    for path in sorted(p for p in package.rglob("*") if p.is_file()):
        name = path.relative_to(package.parent)
        info = zipfile.ZipInfo(name.as_posix(), (1980, 1, 1, 0, 0, 0))
        program = path.parent.name == "bin" or path.name == "launch.sh"
        path.chmod(0o755 if program else 0o644)
        info.external_attr = (stat.S_IFREG | (0o755 if program else 0o644)) << 16
        info.create_system = 3
        info.compress_type = zipfile.ZIP_DEFLATED
        z.writestr(info, path.read_bytes(), compresslevel=9)
print(f"{archive.relative_to(root)}: {archive.stat().st_size} bytes")
