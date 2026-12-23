#!/usr/bin/env bash
# usage: vhdx.sh OUT.vhdx : a 1 GB disk (grows as needed) with one FAT32 boot partition holding the loader and build/viewer.efi
set -euo pipefail
cd "$(dirname "$0")/.."
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT; export MTOOLS_SKIP_CHECK=1
truncate -s 1G "$T/d"; sgdisk -o -n1:2048:0 -t1:ef00 -c1:"UniFi Viewer" "$T/d" >/dev/null
N=$(sgdisk -i1 "$T/d" | sed -n 's/^Partition size: \([0-9]*\) sectors.*/\1/p'); truncate -s $((N * 512)) "$T/p"; mkfs.fat -F 32 -n UVIEW -h 2048 "$T/p" >/dev/null
mkdir -p "$T/f/EFI/BOOT" "$T/f/UVIEW/app"; cp ../uefi/release/EFI/BOOT/BOOTX64.EFI "$T/f/EFI/BOOT/"; cp build/viewer.efi "$T/f/UVIEW/app/current.efi"
mcopy -s -i "$T/p" "$T/f/EFI" "$T/f/UVIEW" ::/; dd if="$T/p" of="$T/d" bs=1M seek=1 conv=notrunc,sparse status=none
qemu-img convert -f raw -O vhdx -o subformat=dynamic,block_size=1M "$T/d" "$1"
