#!/usr/bin/env bash
# Downloads (checksummed) and builds FFmpeg's H.264/H.265 decoders and BearSSL for UEFI, once, into build/.
set -euo pipefail
cd "$(dirname "$0")/.."
ROOT=$PWD
FF=ffmpeg-7.1.1; FF_SHA=733984395e0dbbe5c046abda2dc49a5544e7e0e1e2366bba849222ae9e3a03b1
BR=bearssl-0.6;  BR_SHA=6705bba1714961b41a728dfc5debbe348d2966c117649392f8c8139efc83ff14
mkdir -p build/src
fetch() { # url sha file
  [ -f "$3" ] || { curl -fL --retry 3 -o "$3.part" "$1"; mv "$3.part" "$3"; }
  echo "$2  $3" | sha256sum -c --quiet -
}
UEFI="--target=x86_64-unknown-windows -ffreestanding -mno-red-zone -fno-stack-protector -mno-stack-arg-probe -U_MSC_VER -isystem $ROOT/libc"
STAMP=$(cat libc/*.h libc/sys/*.h tools/deps.sh | sha256sum | cut -c1-16)

if [ ! -f "build/ffmpeg/.done-$STAMP" ]; then
  fetch "https://ffmpeg.org/releases/$FF.tar.xz" $FF_SHA build/src/$FF.tar.xz
  [ -d build/src/$FF ] || tar xf build/src/$FF.tar.xz -C build/src
  rm -rf build/ffmpeg; mkdir -p build/ffmpeg
  chmod +x tools/ld-check.sh
  (cd build/ffmpeg
   ../src/$FF/configure --enable-cross-compile --arch=x86_64 --target-os=win64 --objcc=false \
     --cc="clang --target=x86_64-unknown-windows" --ld="$ROOT/tools/ld-check.sh" \
     --ar=llvm-ar --nm=llvm-nm --ranlib=llvm-ranlib --x86asmexe=nasm \
     --extra-cflags="$UEFI -U_WIN32 -U_WIN64" \
     --disable-everything --disable-autodetect --disable-programs --disable-doc --disable-network \
     --disable-pthreads --disable-w32threads --disable-avdevice --disable-avformat --disable-avfilter \
     --disable-swresample --disable-postproc --disable-debug \
     --enable-decoder=h264,hevc >configure.log 2>&1 || { tail -20 ffbuild/config.log; exit 1; }
   make -k -j"$(nproc)" libavcodec/libavcodec.a libavutil/libavutil.a libswscale/libswscale.a >make.log 2>&1 \
     || { grep -E "error" make.log | head -30; exit 1; })
  touch "build/ffmpeg/.done-$STAMP"
fi

if [ ! -f "build/bearssl/.done-$STAMP" ]; then
  fetch "https://bearssl.org/$BR.tar.gz" $BR_SHA build/src/$BR.tar.gz
  [ -d build/src/$BR ] || tar xf build/src/$BR.tar.gz -C build/src
  rm -rf build/bearssl; mkdir -p build/bearssl
  find build/src/$BR/src -name '*.c' | xargs -P "$(nproc)" -I{} sh -c \
    'clang '"$UEFI"' -U_WIN32 -U_WIN64 -w -O2 -Ibuild/src/'$BR'/inc -Ibuild/src/'$BR'/src -DBR_USE_UNIX_TIME=0 -DBR_USE_WIN32_TIME=0 -DBR_USE_URANDOM=0 -DBR_USE_WIN32_RAND=0 -DBR_RDRAND=0 -c {} -o build/bearssl/$(basename {} .c).o'
  llvm-ar rcs build/bearssl/libbearssl.a build/bearssl/*.o
  touch "build/bearssl/.done-$STAMP"
fi
