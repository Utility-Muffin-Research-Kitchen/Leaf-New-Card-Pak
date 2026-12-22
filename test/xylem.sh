#!/bin/sh
# A card the engine made, seen by xylem's own first boot and Leaf installer.
#   test/xylem.sh XYLEM-CHECKOUT ROOT-IMAGE LEAF-ZIP
set -e
cd "$(dirname "$0")/.."
xylem=$1 root=$2 zip=$3
docker run --rm --privileged -v "$PWD:/w" -v "$zip:/leaf.zip:ro" -e LEAF_NAME="${zip##*/}" -e NAME=x newcard-test \
	sh -c "mount -t devtmpfs devtmpfs /dev; exec python3 -u /w/test/run.py real"
docker run --rm --privileged -v "$PWD:/w" -v "$xylem:/src:ro" "$root" sh /w/test/in-xylem.sh
