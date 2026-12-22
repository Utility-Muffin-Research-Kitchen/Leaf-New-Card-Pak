#!/bin/sh
set -eu
PAK_DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"

PLATFORM="${PLATFORM:-mlp1}"
for root in "${SDCARD_PATH:-/mnt/sdcard}" /mnt/sdcard /media/sdcard1; do
  env_sh="$root/.system/leaf/platforms/$PLATFORM/launcher/env.sh"
  if [ -f "$env_sh" ]; then . "$env_sh"; break; fi
done

DATA="${USERDATA_PATH:-${SDCARD_PATH:-/mnt/sdcard}/.userdata/$PLATFORM}"
export NEWCARD_PAK_DIR="$PAK_DIR"
# What was made, and how far: a stopped card goes on from here
export NEWCARD_STATE="$DATA/newcard"
mkdir -p "$NEWCARD_STATE"
LOG_DIR="${LOGS_PATH:-$DATA/logs}"
mkdir -p "$LOG_DIR" 2>/dev/null || LOG_DIR=/tmp

cd "$PAK_DIR"
exec "$PAK_DIR/bin/newcard" 2>"$LOG_DIR/newcard.log"
