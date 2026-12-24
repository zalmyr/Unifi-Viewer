#!/bin/sh
# usage: tools/qemu.sh IMG VARS DIR [extra qemu args]; P=1808 gives web 18083 (18081 redirects), adoption 18080, discovery udp 18082, monitor DIR/mon
IMG=$1; VARS=$2; D=$3; shift 3
[ -f "$VARS" ] || cp /usr/share/OVMF/OVMF_VARS_4M.fd "$VARS"
exec qemu-system-x86_64 -machine q35 -m 1024M -cpu max -smp 4 -accel tcg,thread=multi \
  -drive if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd -drive if=pflash,format=raw,file="$VARS" \
  -device qemu-xhci -drive if=none,id=u,format=raw,file="$IMG" -device usb-storage,drive=u,removable=on,bootindex=9 \
  -netdev user,id=n0,hostfwd=tcp::${P:-1808}0-:8080,hostfwd=tcp::${P:-1808}1-:80,hostfwd=tcp::${P:-1808}3-:443,hostfwd=udp::${P:-1808}2-:10001 -device e1000,netdev=n0,mac=52:54:00:11:22:33 \
  -vga std -display none -monitor unix:"$D/mon",server,nowait -serial file:"$D/serial.txt" "$@"
