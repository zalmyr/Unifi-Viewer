#!/bin/sh
# build/usb.img: a FAT32 stick with release/ on it. STATE=dir also copies a saved state (tests).
set -e
cd "$(dirname "$0")/.."
IMG=${1:-build/usb.img}
rm -f "$IMG"; truncate -s 256M "$IMG"; mkfs.fat -F 32 -n UVIEW "$IMG" >/dev/null
export MTOOLS_SKIP_CHECK=1
mcopy -s -i "$IMG" release/EFI release/UVIEW ::/
