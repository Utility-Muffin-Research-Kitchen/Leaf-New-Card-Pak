#!/bin/sh
# Each argument is a list of cases that runs in its own container, as many side
# by side as there are processors. JOBS=n for another number: each needs some disk
cd "$(dirname "$0")/.." || exit 1
mkdir -p build/test/logs || exit 1
n=0
for cases in "$@"; do
	n=$((n + 1))
	printf '%s\0%s\0' $n "$cases"
done | xargs -0 -n 2 -P "${JOBS:-$(getconf _NPROCESSORS_ONLN)}" sh -c '
	log=build/test/logs/$0.log
	docker run --rm --privileged -v "$PWD:/w" -e NAME=$0 newcard-test \
		sh -c "mount -t devtmpfs devtmpfs /dev; exec python3 -u /w/test/run.py $1" > $log 2>&1 && exit
	echo "--- failed: $1"; grep -vE "^  ok" $log | tail -40; exit 1'
bad=$?
n=0
for cases in "$@"; do
	n=$((n + 1))
	tail -1 build/test/logs/$n.log
done
exit $bad
