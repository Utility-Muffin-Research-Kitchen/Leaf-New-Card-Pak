#!/bin/sh
# The built pak in a stock root image, with stock's own shell and libraries:
#   test/stock.sh ROOTFS.IMG...
# No screen or pad there: SDL's dummy driver saves what the app draws.
cd "$(dirname "$0")/.." || exit 1
mkdir -p build/stock
n=0 all=
for image in "$@"; do
	n=$((n + 1))
	docker run --rm --privileged -v "$PWD:/w:ro" -v "$PWD/build/stock:/out" -v "$image:/stock.img:ro" -e N=$n newcard-test \
		sh /w/test/in-stock.sh > build/stock/$n.log 2>&1 &
	all="$all $!"
done
bad=0 i=0
for p in $all; do
	i=$((i + 1))
	wait "$p" || bad=1
	cat build/stock/$i.log
done
exit $bad
