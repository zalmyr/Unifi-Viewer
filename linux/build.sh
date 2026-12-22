#!/usr/bin/env bash
# Builds release/: the same stick layout as ../uefi, with a small Linux inside viewer.efi. The loader is the one from ../uefi.
# release/unifi-viewer.vhdx is the same thing as a disk for a Generation 2 Hyper-V VM, which cannot start from a stick.
# Needs: clang lld llvm nasm make gnu-efi curl python3 openssl xz cpio pkg-config gcc mtools dosfstools gdisk qemu-utils
set -euo pipefail
cd "$(dirname "$0")"
VERSION=$(cat VERSION); tools/deps.sh
U=../uefi; FF=$U/build/src/ffmpeg-7.1.1; A=build/alpine; K=$(ls $A/linux-lts/lib/modules)
mkdir -p build/obj
C="-std=gnu11 -D_GNU_SOURCE -DUV_LINUX -fshort-wchar -O2 -g0 -Wall -Wno-unused-parameter -Wno-misleading-indentation -Wno-empty-body -Wno-unused-function -I$U/src -I$U/build/src/bearssl-0.6/inc -isystem build/ffmpeg -isystem $FF -DAPP_VERSION=\"$VERSION\" ${EXTRA_CFLAGS:-}"
(cd $U && for f in main util net tls13 store protect video gfx web install; do ../linux/tools/mcc $(sed "s# $U/# #g;s#-I$U/#-I#g;s#-isystem $U/#-isystem #g;s#-isystem build/ffmpeg#-isystem ../linux/build/ffmpeg#" <<<"$C") -c src/$f.c -o ../linux/build/obj/$f.o & done; r=0; for j in $(jobs -p); do wait "$j" || r=1; done; exit $r)
for f in drm hw; do tools/mcc $C -c src/$f.c -o build/obj/$f.o; done
tools/mcc -o build/viewer build/obj/*.o build/ffmpeg/libavcodec/libavcodec.a build/ffmpeg/libswscale/libswscale.a build/ffmpeg/libavutil/libavutil.a build/bearssl/libbearssl.a -lva-drm -lva -ldrm
llvm-strip build/viewer
# the files in memory
R=build/root; rm -rf $R; mkdir -p $R/{bin,dev,proc,sys,run,tmp,etc,mods,lib/dri,lib/firmware/i915,lib/firmware/rtl_nic,usr/lib}
cp $A/busybox-static/bin/busybox.static $R/bin/busybox; cp build/viewer $R/viewer; cp src/init $R/init; cp src/udhcpc.sh $R/etc/; chmod 755 $R/init $R/etc/udhcpc.sh $R/viewer $R/bin/busybox
cp $A/musl/lib/ld-musl-x86_64.so.1 $R/lib/
for l in libva/usr/lib/libva.so.2 libva/usr/lib/libva-drm.so.2 libdrm/usr/lib/libdrm.so.2 libdrm/usr/lib/libdrm_intel.so.1 libpciaccess/usr/lib/libpciaccess.so.0; do cp -L $A/$l $R/usr/lib/; done
mkdir -p $R/usr/lib/dri; cp $A/libva-intel-driver/usr/lib/dri/i965_drv_video.so $A/intel-media-driver/usr/lib/dri/iHD_drv_video.so $R/usr/lib/dri/                  # Intel up to about 2019, and newer
for l in intel-gmmlib/usr/lib/libigdgmm.so.12 libstdc++/usr/lib/libstdc++.so.6 libgcc/usr/lib/libgcc_s.so.1; do cp -L $A/$l $R/usr/lib/; done
gzip -dc $A/linux-lts/lib/modules/$K/kernel/drivers/gpu/drm/i915/i915.ko.gz | strings | grep -oE "^i915/[a-z0-9_.]+\.bin$" | grep -vE "/(dg|bmg|xe)" | sort -u | while read -r f; do [ ! -e $A/linux-firmware-i915/lib/firmware/$f.zst ] || cp -L $A/linux-firmware-i915/lib/firmware/$f.zst $R/lib/firmware/i915/; done
 cp -L $A/linux-firmware-rtl_nic/lib/firmware/rtl_nic/* $R/lib/firmware/rtl_nic/
python3 tools/mods.py $A/linux-lts/lib/modules/$K $R/mods
[ -z "${EXTRA_ROOT:-}" ] || cp -a "$EXTRA_ROOT/." $R/
find $R -exec touch -h -d @1700000000 {} +
(cd $R; find . | LC_ALL=C sort | cpio -o -H newc --quiet --reproducible -R 0:0) | xz -9e --check=crc32 -T1 > build/initrd.xz
cp $A/linux-lts/boot/vmlinuz-lts build/vmlinuz
clang --target=x86_64-unknown-windows -ffreestanding -fshort-wchar -mno-red-zone -fno-stack-protector -mno-stack-arg-probe -O2 -Wall -Wno-unused-parameter ${STUB_CFLAGS:-} -I/usr/include/efi -I/usr/include/efi/x86_64 -c src/stub.c -o build/stub.o
lld-link -brepro -subsystem:efi_application -entry:efi_main -nodefaultlib -out:build/viewer.efi build/stub.o
[ -n "${NO_RELEASE:-}" ] && { ls -la build/viewer.efi; exit 0; }
rm -rf release; mkdir -p release/EFI/BOOT release/UVIEW/app
cp $U/release/EFI/BOOT/BOOTX64.EFI release/EFI/BOOT/; cp build/viewer.efi release/UVIEW/app/current.efi; cp build/viewer.efi release/viewer.efi; tools/vhdx.sh release/unifi-viewer.vhdx
cp $A/versions.txt README.txt release/ 2>/dev/null || true; cp -r $U/licenses release/ 2>/dev/null || true
ls -la build/viewer build/initrd.xz build/vmlinuz build/viewer.efi
