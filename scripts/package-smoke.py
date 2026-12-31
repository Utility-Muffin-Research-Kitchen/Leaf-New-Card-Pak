#!/usr/bin/env python3
"""Check the built pak. With --release, also that it names files people can get."""
import hashlib, json, pathlib, stat, struct, sys, zipfile

root = pathlib.Path(__file__).resolve().parent.parent
package, archive = root / "build/mlp1/package/NewCard.pak", root / "build/mlp1/NewCard.pak.zip"
STOCK = {"libSDL2-2.0.so.0", "libSDL2_ttf-2.0.so.0", "libSDL2_image-2.0.so.0", "libm.so.6", "libpthread.so.0", "libc.so.6", "ld-linux-aarch64.so.1"}


def check(right, what):
    if not right:
        sys.exit(f"package-smoke: {what}")


def needed(path):
    """What an aarch64 program asks the system for; None for a static one"""
    data = path.read_bytes()
    check(data[:6] == b"\x7fELF\x02\x01" and struct.unpack_from("<H", data, 18)[0] == 183, f"{path.name} isn't an aarch64 program")
    at, size, count = struct.unpack_from("<Q", data, 32)[0], *struct.unpack_from("<HH", data, 54)
    heads = [struct.unpack_from("<IIQQQQQQ", data, at + i * size) for i in range(count)]
    if not any(h[0] == 3 for h in heads):  # PT_INTERP
        return None
    dynamic = next(h for h in heads if h[0] == 2)
    tags = [struct.unpack_from("<qQ", data, dynamic[2] + i) for i in range(0, dynamic[5], 16)]
    strings = next(v for t, v in tags if t == 5)
    load = next(h for h in heads if h[0] == 1 and h[3] <= strings < h[3] + h[5])
    strings += load[2] - load[3]
    return {data[strings + v:data.index(b"\0", strings + v)].decode() for t, v in tags if t == 1}


manifest = json.loads((package / "pak.json").read_text())
store = json.loads((root / "pakrat.json").read_text())["leaf"]["packages"]
check(len(store) == 1, "pakrat.json has more than one package")
for ours, theirs in (("pak_version", "version"), ("platform", "platform")):
    check(manifest[ours] == store[0][theirs], f"pak.json and pakrat.json differ on {ours}")
check("min_leaf_version" not in manifest and "min_leaf_version" not in store[0], "the store doesn't take a first version with min_leaf_version")
check(root / store[0]["package_dir"] == package and archive.name == store[0]["artifact_name"] and package.name == store[0]["install_name"], "pakrat.json names other files")
icon = (package / "res/icon.png").read_bytes()
check(struct.unpack(">II", icon[16:24]) == (256, 256), "the icon isn't 256x256")

libraries = needed(package / "bin/newcard")
check(libraries and libraries <= STOCK, f"newcard needs {libraries}")
libraries = needed(package / "bin/newcard-get")
check(libraries == {"libcurl.so.4", "libc.so.6", "ld-linux-aarch64.so.1"} or libraries == {"libcurl.so.4", "libc.so.6"}, f"newcard-get needs {libraries}")
for tool in ("newcard-engine", "sfdisk", "mkfs.exfat", "fsck.exfat"):
    check(needed(package / "bin" / tool) is None, f"{tool} isn't static")
engine = (package / "bin/newcard-engine").read_bytes()
check(not any(hook in engine for hook in (b"NC_CUT", b"NC_SYS", b"NC_DEV")), "the engine is a test build")

pair = {}
for line in (package / "res/pair").read_text().splitlines():
    kind, name, url, size, sha, unpacked = line.split("\t")
    check(int(size) > 0 and int(unpacked) > 0 and len(sha) == 64, f"the pair's {kind} line is wrong")
    pair[kind] = url
    if "--release" in sys.argv:
        check(url.startswith("https://") and url.endswith("/" + name), f"{name} has no address: this pak is for tests only")
check(set(pair) == {"image", "leaf"}, "the pair isn't one image and one Leaf zip")
for text in ("New-Card", "OpenSSL-Apache-2.0", "util-linux-COPYING", "exfatprogs-COPYING", "glibc-COPYING", "liblzma-COPYING", "SOURCES"):
    check((package / f"licenses/{text}.txt").stat().st_size > 0, f"no licence {text}")

files = {p.relative_to(package.parent).as_posix(): p for p in package.rglob("*") if p.is_file()}
with zipfile.ZipFile(archive) as z:
    check(sorted(z.namelist()) == sorted(files), "the zip and the folder differ")
    for info in z.infolist():
        program = "/bin/" in info.filename or info.filename.endswith("/launch.sh")
        check(info.external_attr >> 16 == stat.S_IFREG | (0o755 if program else 0o644), f"{info.filename} has the wrong mode")
        check(z.read(info) == files[info.filename].read_bytes(), f"{info.filename} differs in the zip")
print(f"package-smoke: ok, {manifest['pak_version']}, {archive.stat().st_size} bytes, sha256 {hashlib.sha256(archive.read_bytes()).hexdigest()}")
if pair["image"] == "-":
    print("package-smoke: the pair has no addresses, so this pak is for tests only")
