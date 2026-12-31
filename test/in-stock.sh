#!/bin/sh
# In a container: the pak on a made-up card, started the way Leaf starts it
bad=0
ok() { if [ "$2" = 0 ]; then echo "  ok   $1"; else echo "  FAIL $1"; bad=1; fi; }
mkdir /stock && mount -o ro,noload,loop /stock.img /stock || exit 1
echo "== $(grep -hiE "version" /stock/etc/version /stock/etc/os-release 2>/dev/null | head -2 | tr '\n' ' ')"
mount -t tmpfs tmpfs /stock/mnt; mount -t tmpfs tmpfs /stock/tmp; mount -t proc proc /stock/proc
mount --rbind /dev /stock/dev; mount -t sysfs sysfs /stock/sys
C=/stock/mnt/sdcard PAK=/mnt/sdcard/Apps/mlp1/NewCard.pak
mkdir -p $C/Apps/mlp1 $C/.umrk/mlp1 $C/.system/leaf/platforms/mlp1/launcher $C/Roms/GBA
cp -R /w/build/mlp1/package/NewCard.pak $C/Apps/mlp1/
cp -R /w/build/catastrophe/res $C/res
echo '{"version": "0.14.0"}' > $C/.umrk/mlp1/release.json
echo 'export SDCARD_PATH=/mnt/sdcard USERDATA_PATH=/mnt/sdcard/.userdata/mlp1 LOGS_PATH=/mnt/sdcard/.userdata/mlp1/logs' \
	> $C/.system/leaf/platforms/mlp1/launcher/env.sh
# The payload's names and sizes are all the first screens look at
while IFS="$(printf '\t')" read -r _ name _ size _; do truncate -s "$size" "$C/$name"; done < $C/Apps/mlp1/NewCard.pak/res/pair
in_stock() { chroot /stock /usr/bin/env -i PATH=/usr/bin:/bin:/usr/sbin:/sbin HOME=/tmp "$@"; }
for tool in "sfdisk --version" "mkfs.exfat -V" "fsck.exfat -V"; do
	in_stock $PAK/bin/$tool > /tmp/said 2>&1; grep -qE "2\.41\.4|1\.2\.9" /tmp/said; ok "$tool runs" $?
done
# Offers HTTP/2 as GitHub does, which stock's libcurl can't live with
mkdir /tmp/www; echo "all of it" > /tmp/www/a
openssl req -x509 -newkey rsa:2048 -nodes -days 2 -subj /CN=127.0.0.1 -addext subjectAltName=IP:127.0.0.1 -keyout /tmp/key -out /stock/tmp/cert 2> /dev/null
(cd /tmp/www && exec openssl s_server -accept 4433 -key /tmp/key -cert /stock/tmp/cert -alpn h2,http/1.1 -WWW -quiet > /dev/null 2>&1) &
server=$!
sleep 1
in_stock $PAK/bin/newcard-get https://127.0.0.1:4433/a /tmp/a 10 /tmp/cert > /tmp/said 2>&1 && cmp /tmp/www/a /stock/tmp/a
ok "newcard-get downloads with stock's libcurl $(cat /tmp/said)" $?
kill $server
in_stock $PAK/bin/newcard-engine card --leaf /mnt/sdcard --state /tmp > /tmp/said 2>&1
r=$?; ok "the engine looks for a card: $(tr '\t\n' '  ' < /tmp/said)" $r
in_stock SDL_VIDEODRIVER=dummy SDL_RENDER_DRIVER=software SDL_VIDEO_DUMMY_SAVE_FRAMES=1 CAT_WINDOW_WIDTH=960 CAT_WINDOW_HEIGHT=720 \
	CAT_FONTS_DIR=/mnt/sdcard/res/fonts CAT_FONT_PATH=Nunito/Nunito-Bold.ttf CAT_STATUS_ASSETS_DIR=/mnt/sdcard/res/assets \
	CAT_COLOR_ACCENT='#1E331E' CAT_COLOR_BACKGROUND='#0F160E' CAT_COLOR_TEXT='#E8F1E3' CAT_COLOR_HINT='#7E9579' CAT_COLOR_HIGHLIGHT='#7FB069' \
	CAT_COLOR_BUTTON_LABEL='#0F160E' CAT_COLOR_BUTTON_GLYPH_BG='#7FB069' /bin/sh $PAK/launch.sh &
app=$!
sleep 6
kill -0 $app; ok "the app runs" $?
for p in /proc/[0-9]*; do case $(readlink $p/exe) in */NewCard.pak/bin/newcard) pid=${p#/proc/} ;; esac; done
kill -TERM $pid; ( sleep 5; kill -KILL $pid 2>/dev/null ) & wait $app; r=$?; ok "SIGTERM closes it (exit $r)" $r
log=$C/.userdata/mlp1/logs/newcard.log
[ -f $log ] && ! grep -iE "error|undefined|not found" $log; ok "its log is in Leaf's log folder, with no errors" $?
[ -d $C/.userdata/mlp1/newcard ]; ok "its state folder is there" $?
last=$(ls $C/Apps/mlp1/NewCard.pak/SDL_window*.bmp 2>/dev/null | tail -1)
[ -n "$last" ] && cp "$last" /out/$N.bmp; ok "it drew something" $?
exit $bad
