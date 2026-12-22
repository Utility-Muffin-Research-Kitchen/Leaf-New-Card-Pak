#!/usr/bin/env python3
"""Fetch the tools' sources into build/src, by the hashes in release-lock.json."""
import hashlib, json, pathlib, sys, urllib.request

root = pathlib.Path(__file__).resolve().parent.parent
into = root / "build/src"
into.mkdir(parents=True, exist_ok=True)
for name, source in json.loads((root / "release-lock.json").read_text())["sources"].items():
    path = into / name
    data = path.read_bytes() if path.is_file() else urllib.request.urlopen(source["url"]).read()
    if hashlib.sha256(data).hexdigest() != source["sha256"]:
        sys.exit(f"{name}: wrong SHA-256; remove build/src/{name} and try again")
    path.write_bytes(data)
