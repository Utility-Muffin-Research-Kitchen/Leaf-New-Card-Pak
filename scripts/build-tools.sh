#!/bin/sh
# In the MLP1 toolchain container: static sfdisk, mkfs.exfat and fsck.exfat, and
# liblzma for the engine. Stock's own tools differ between 1.3 and 1.4, so the
# app brings the versions xylem has.
set -eu
src=$PWD/build/src out=$PWD/build/tools work=$(mktemp -d)
host=aarch64-buildroot-linux-gnu
export CC=$host-gcc CFLAGS="-O2"
mkdir -p "$out/bin" "$out/include" "$out/lib"
unpack() { mkdir "$work/$1" && tar -xf "$src/$2" -C "$work/$1" --strip-components=1 && cd "$work/$1"; }

xz() (
	unpack xz xz-5.8.3.tar.xz
	./configure -q --host=$host --disable-shared --disable-nls --disable-doc --disable-scripts --disable-xz \
		--disable-xzdec --disable-lzmadec --disable-lzmainfo --disable-encoders
	make -s -j4
	cp -R src/liblzma/api/lzma.h src/liblzma/api/lzma "$out/include/"
	cp src/liblzma/.libs/liblzma.a "$out/lib/"
	cp COPYING.0BSD "$out/liblzma-COPYING.txt"
)
exfat() (
	unpack exfat exfatprogs-1.2.9.tar.xz
	./configure -q --host=$host
	make -s -j4 LDFLAGS=-all-static
	cp mkfs/mkfs.exfat fsck/fsck.exfat "$out/bin/"
	cp COPYING "$out/exfatprogs-COPYING.txt"
)
ul() (
	unpack ul util-linux-2.41.4.tar.xz
	# One switch for all three fdisks, and cfdisk wants ncurses
	sed -i 's/^enable_cfdisk=\$enable_fdisks/enable_cfdisk=no/' configure
	./configure -q --host=$host --disable-all-programs --enable-fdisks --enable-libfdisk \
		--enable-libsmartcols --enable-libblkid --enable-libuuid --enable-static-programs=sfdisk --disable-shared \
		--disable-nls --without-readline --without-python \
		--without-systemd --without-udev
	make -s -j6 sfdisk.static
	cp sfdisk.static "$out/bin/sfdisk"
	cp Documentation/licenses/COPYING.GPL-2.0-or-later "$out/util-linux-COPYING.txt"
	cp Documentation/licenses/COPYING.LGPL-2.1-or-later "$out/glibc-COPYING.txt" # the same LGPL 2.1
)
# Side by side, each with its own log
for one in xz exfat ul; do
	( set -e; $one ) > "$work/$one.log" 2>&1 &
	eval "$one=$!"
done
for one in xz exfat ul; do
	eval "wait \$$one" || { tail -20 "$work/$one.log"; echo "$one didn't build" >&2; exit 1; }
done
for tool in "$out"/bin/*; do
	$host-strip "$tool"
	$host-readelf -l "$tool" | grep -q INTERP && { echo "$tool isn't static" >&2; exit 1; }
done
rm -rf "$work"
