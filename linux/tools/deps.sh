#!/usr/bin/env bash
# Alpine's kernel, firmware and Intel video driver (signature-checked), and FFmpeg + BearSSL built for them, once, into build/.
set -euo pipefail
cd "$(dirname "$0")/.."
ROOT=$PWD; BR=v3.25; M=https://dl-cdn.alpinelinux.org/alpine/$BR; MR=alpine-minirootfs-3.25.1-x86_64.tar.gz
MR_SHA=b1382140c8e6c1b83d2aa7a1e2f1ea96d049110e9e75f79ea64af63ec0fa5a53
chmod +x tools/mcc; mkdir -p build/apk build/keys
if [ ! -f build/alpine/.done ]; then
  [ -f build/apk/$MR ] || { curl -fsSL --retry 3 -o build/apk/$MR.part $M/releases/x86_64/$MR; mv build/apk/$MR.part build/apk/$MR; }
  echo "$MR_SHA  build/apk/$MR" | sha256sum -c --quiet -                 # the one thing trusted by checksum: it carries Alpine's signing keys
  tar xzf build/apk/$MR -C build/keys --strip-components=4 ./etc/apk/keys
  rm -rf build/alpine
  python3 tools/apk.py build/keys build/apk build/alpine $M linux-lts linux-firmware-i915 linux-firmware-rtl_nic libva-intel-driver intel-media-driver intel-gmmlib libstdc++ libgcc libva libdrm libpciaccess musl busybox-static musl-dev linux-headers libva-dev libdrm-dev
  rm -rf build/sysroot; mkdir -p build/sysroot
  for p in musl musl-dev linux-headers libva libva-dev libdrm libdrm-dev libpciaccess; do cp -a build/alpine/$p/. build/sysroot/; done
  touch build/alpine/.done
fi
../uefi/tools/deps.sh                                                    # fetches and checks the FFmpeg and BearSSL sources
FF=$ROOT/../uefi/build/src/ffmpeg-7.1.1; BS=$ROOT/../uefi/build/src/bearssl-0.6
if [ ! -f build/ffmpeg/.done ]; then
  rm -rf build/ffmpeg; mkdir -p build/ffmpeg
  (cd build/ffmpeg
   PKG_CONFIG_LIBDIR=$ROOT/build/sysroot/usr/lib/pkgconfig PKG_CONFIG_SYSROOT_DIR=$ROOT/build/sysroot "$FF/configure" --enable-cross-compile --arch=x86_64 --target-os=linux \
     --cc="$ROOT/tools/mcc" --ar=llvm-ar --nm=llvm-nm --ranlib=llvm-ranlib --x86asmexe=nasm --pkg-config=pkg-config --disable-everything --disable-autodetect \
     --disable-programs --disable-doc --disable-network --disable-avdevice --disable-avformat --disable-avfilter --disable-swresample --disable-postproc --disable-debug \
     --enable-libdrm --enable-vaapi --enable-decoder=h264,hevc --enable-hwaccel=h264_vaapi,hevc_vaapi >configure.log 2>&1 || { tail -30 configure.log ffbuild/config.log; exit 1; }
   make -j"$(nproc)" libavcodec/libavcodec.a libavutil/libavutil.a libswscale/libswscale.a >make.log 2>&1 || { grep -E "error" make.log | head -30; exit 1; })
  touch build/ffmpeg/.done
fi
if [ ! -f build/bearssl/.done ]; then
  rm -rf build/bearssl; mkdir -p build/bearssl
  find "$BS/src" -name '*.c' | xargs -P "$(nproc)" -I{} sh -c 'tools/mcc -w -O2 -I'"$BS"'/inc -I'"$BS"'/src -c {} -o build/bearssl/$(basename {} .c).o'
  llvm-ar rcs build/bearssl/libbearssl.a build/bearssl/*.o; touch build/bearssl/.done
fi
