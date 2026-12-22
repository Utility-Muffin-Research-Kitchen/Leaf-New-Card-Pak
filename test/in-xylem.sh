#!/bin/sh
# In xylem's root: storage start and leaf-install on build/test/card.img
set -e
mount -t devtmpfs devtmpfs /dev
mount -t proc proc /proc 2>/dev/null || :
mount -t sysfs sysfs /sys 2>/dev/null || :
C=/tmp/card.img; cp /w/build/test/card.img $C
N=$(($(wc -c < $C) / 512))
D=$(losetup -f); losetup -P "$D" $C; DISK=${D#/dev/}; sleep 1
sum() { { dd if=$C bs=1M count=80 2>/dev/null; dd if=$C bs=512 skip=$((N - 33)) count=33 2>/dev/null; } | sha256sum; }
before=$(sum)
mkdir -p /tmp/data /tmp/sd /tmp/run; : > /tmp/kmsg
export XYLEM_STORAGE_DISK=$DISK XYLEM_STORAGE_DATA=/tmp/data XYLEM_STORAGE_MOUNT=/tmp/sd XYLEM_STORAGE_KMSG=/tmp/kmsg \
	XYLEM_STORAGE_ROMS_DEV=none XYLEM_STORAGE_USB=/tmp/run/usb XYLEM_STORAGE_ADDED=/tmp/run/added
S=/src/buildroot/common/rootfs-overlay/etc/init.d/storage
sh $S start; echo "storage start: $?"
grep "$DISK" /proc/mounts; echo "xylem's messages: [$(cat /tmp/kmsg)]"
export LEAF_CARD=/tmp/sd LEAF_PLATFORM=mlp1 LEAF_NOTICE="" LEAF_RUN=/tmp/run/leaf LEAF_DATA=/tmp/data/xylem LEAF_HOLD=0
mkdir -p /tmp/run/leaf /tmp/data/xylem
r=0; sh /src/buildroot/common/leaf-overlay/usr/sbin/leaf-install || r=$?
echo "leaf-install: $r"; cat /tmp/sd/xylem.log 2>/dev/null
ls -A /tmp/sd; cat /tmp/sd/.umrk/mlp1/release.json; ls /tmp/sd/Apps/mlp1
df -h /tmp/sd | tail -1
sh $S stop; umount /tmp/data 2>/dev/null || :
[ "$before" = "$(sum)" ] && echo "boot area and both tables: unchanged" || { echo "boot area CHANGED"; exit 1; }
fsck.exfat -n "/dev/${DISK}p6"; echo "xylem's fsck: $?"
losetup -d "$D"
[ "$r" = 0 ]
