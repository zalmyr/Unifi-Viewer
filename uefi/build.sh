#!/usr/bin/env bash
# Builds release/ : a folder to copy onto a FAT32 USB stick.
#   EFI/BOOT/BOOTX64.EFI   loader, never changed by updates
#   UVIEW/app/current.efi  the app (viewer.efi is the same file, for the settings page's Update)
# Needs: clang lld llvm nasm make gnu-efi curl
set -euo pipefail
cd "$(dirname "$0")"
VERSION=$(cat VERSION)
tools/deps.sh
FF=build/src/ffmpeg-7.1.1
T="--target=x86_64-unknown-windows -ffreestanding -fshort-wchar -mno-red-zone -fno-stack-protector -mno-stack-arg-probe -O2 -Wall -Wno-unused-parameter -Wno-misleading-indentation -Wno-empty-body"
EFI="-I/usr/include/efi -I/usr/include/efi/x86_64"
C="$T -U_MSC_VER -isystem libc $EFI -Ibuild/src/bearssl-0.6/inc -isystem build/ffmpeg -isystem $FF -DAPP_VERSION=\"$VERSION\" ${EXTRA_CFLAGS:-}"
LINK="lld-link -brepro -subsystem:efi_application -entry:efi_main -nodefaultlib"
mkdir -p build/obj
clang $C -fno-builtin -c libc/libc.c -o build/obj/libc.o &
for f in main util net tls13 store protect video gfx gpu web install; do clang $C -c src/$f.c -o build/obj/$f.o & done
clang $T $EFI -c src/loader.c -o build/loader.o &
for j in $(jobs -p); do wait "$j"; done
$LINK -out:build/viewer.efi build/obj/*.o build/ffmpeg/libavcodec/libavcodec.a build/ffmpeg/libswscale/libswscale.a build/ffmpeg/libavutil/libavutil.a build/bearssl/libbearssl.a
$LINK -out:build/BOOTX64.EFI build/loader.o
rm -rf release; mkdir -p release/EFI/BOOT release/UVIEW/app
cp build/BOOTX64.EFI release/EFI/BOOT/; cp build/viewer.efi release/UVIEW/app/current.efi; cp build/viewer.efi release/viewer.efi
cp -r licenses README.txt release/ 2>/dev/null || true
ls -la build/viewer.efi build/BOOTX64.EFI
