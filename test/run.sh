#!/bin/sh
# Each argument is a list of cases that runs in its own container, side by side
cd "$(dirname "$0")/.." || exit 1
mkdir -p build/test/logs
n=0 all=
for cases in "$@"; do
	n=$((n + 1))
	docker run --rm --privileged -v "$PWD:/w" -e NAME=$n newcard-test \
		sh -c "mount -t devtmpfs devtmpfs /dev; exec python3 -u /w/test/run.py $cases" > build/test/logs/$n.log 2>&1 &
	all="$all $!"
done
bad=0 i=0
for p in $all; do
	i=$((i + 1))
	wait "$p" || { bad=1; echo "--- failed: group $i"; grep -vE "^  ok" build/test/logs/$i.log | tail -40; }
	tail -1 build/test/logs/$i.log
done
exit $bad
