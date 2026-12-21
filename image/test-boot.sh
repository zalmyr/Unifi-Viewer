#!/usr/bin/env bash
# Boot the USB image in QEMU and check that the viewer page comes up.
set -euo pipefail

ROOT_DIR=$(cd "$(dirname "$0")/.." && pwd)
IMG_PATH=${1:-"$ROOT_DIR/image/out/unifi-viewer-alpine-x86_64.img"}
LOG_PATH=${LOG_PATH:-"$ROOT_DIR/image/out/qemu-boot.log"}
VIEWER_PORT=${VIEWER_PORT:-18090}

if [ ! -f "$IMG_PATH" ]; then
  echo "missing image: $IMG_PATH" >&2
  exit 1
fi

need() {
  command -v "$1" >/dev/null 2>&1 || {
    echo "missing required tool: $1" >&2
    exit 1
  }
}
need qemu-system-x86_64
need curl

mkdir -p "$(dirname "$LOG_PATH")"
rm -f "$LOG_PATH"

ACCEL=tcg
CPU=max
if [ -e /dev/kvm ]; then
  ACCEL=kvm
  CPU=host
fi

qemu-system-x86_64 \
  -accel "$ACCEL" \
  -cpu "$CPU" \
  -m 1024 \
  -smp 2 \
  -drive "file=$IMG_PATH,format=raw,if=ide" \
  -netdev "user,id=n1,hostfwd=tcp::${VIEWER_PORT}-:8090,hostfwd=tcp::18080-:8080" \
  -device virtio-net-pci,netdev=n1 \
  -nographic \
  -serial "file:$LOG_PATH" \
  -monitor none \
  >/dev/null 2>&1 &
QEMU_PID=$!

cleanup() {
  if kill -0 "$QEMU_PID" 2>/dev/null; then
    kill "$QEMU_PID" 2>/dev/null || true
    wait "$QEMU_PID" 2>/dev/null || true
  fi
}
trap cleanup EXIT

ok=0
for _ in $(seq 1 180); do
  if curl -fsS "http://127.0.0.1:${VIEWER_PORT}/api/status" >/tmp/unifi-viewer-status.json 2>/dev/null; then
    ok=1
    break
  fi
  if ! kill -0 "$QEMU_PID" 2>/dev/null; then
    echo "QEMU exited before the viewer came up" >&2
    tail -n 80 "$LOG_PATH" >&2 || true
    exit 1
  fi
  sleep 2
done

if [ "$ok" -ne 1 ]; then
  echo "viewer did not become ready" >&2
  tail -n 120 "$LOG_PATH" >&2 || true
  exit 1
fi

python3 - <<'PY'
import json
from pathlib import Path
status = json.loads(Path("/tmp/unifi-viewer-status.json").read_text())
print(json.dumps(status, indent=2))
if not status.get("mac") or not status.get("advertiseIp"):
    raise SystemExit("status missing mac or advertiseIp")
PY

echo "Boot test passed"
