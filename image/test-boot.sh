#!/usr/bin/env bash
# Boot the USB image in QEMU and check that the HDMI display and status API come up.
set -euo pipefail

ROOT_DIR=$(cd "$(dirname "$0")/.." && pwd)
IMG_PATH=${1:-"$ROOT_DIR/image/out/unifi-viewer-alpine-x86_64.img"}
LOG_PATH=${LOG_PATH:-"$ROOT_DIR/image/out/qemu-boot.log"}
VIEWER_PORT=${VIEWER_PORT:-18090}
MONITOR_PORT=${MONITOR_PORT:-14445}
SHOT_PATH=${SHOT_PATH:-/tmp/unifi-viewer-hdmi.ppm}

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
need python3

mkdir -p "$(dirname "$LOG_PATH")"
rm -f "$LOG_PATH" "$SHOT_PATH"

ACCEL=tcg
CPU=max
if [ -e /dev/kvm ]; then
  ACCEL=kvm
  CPU=host
fi

DISK_FORMAT=raw
case "$IMG_PATH" in
  *.vhdx) DISK_FORMAT=vhdx ;;
  *.qcow2) DISK_FORMAT=qcow2 ;;
esac

qemu-system-x86_64 \
  -accel "$ACCEL" \
  -cpu "$CPU" \
  -m 1024 \
  -smp 2 \
  -drive "file=$IMG_PATH,format=$DISK_FORMAT,if=ide" \
  -netdev "user,id=n1,hostfwd=tcp::${VIEWER_PORT}-:8090,hostfwd=tcp::18080-:8080" \
  -device virtio-net-pci,netdev=n1 \
  -vga std \
  -display none \
  -serial "file:$LOG_PATH" \
  -monitor "telnet:127.0.0.1:${MONITOR_PORT},server,nowait" \
  >/dev/null 2>&1 &
QEMU_PID=$!

cleanup() {
  if kill -0 "$QEMU_PID" 2>/dev/null; then
    python3 - "$MONITOR_PORT" <<'PY' || true
import socket
import sys
import time

port = int(sys.argv[1])
try:
    sock = socket.create_connection(("127.0.0.1", port), timeout=2)
except OSError:
    raise SystemExit(0)
sock.sendall(b"system_powerdown\n")
time.sleep(0.2)
sock.close()
PY
    for _ in $(seq 1 40); do
      kill -0 "$QEMU_PID" 2>/dev/null || break
      sleep 0.5
    done
    if kill -0 "$QEMU_PID" 2>/dev/null; then
      kill "$QEMU_PID" 2>/dev/null || true
    fi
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

for _ in $(seq 1 15); do
  if grep -q "HDMI display active" "$LOG_PATH"; then
    break
  fi
  if grep -q "HDMI display requested, but" "$LOG_PATH"; then
    echo "HDMI framebuffer is missing" >&2
    tail -n 80 "$LOG_PATH" >&2 || true
    exit 1
  fi
  sleep 1
done
if ! grep -q "HDMI display active" "$LOG_PATH"; then
  echo "HDMI display did not start" >&2
  tail -n 120 "$LOG_PATH" >&2 || true
  exit 1
fi
if ! grep -q "HDMI display unblanked" "$LOG_PATH"; then
  echo "HDMI display stayed blanked" >&2
  tail -n 120 "$LOG_PATH" >&2 || true
  exit 1
fi

python3 - "$MONITOR_PORT" "$SHOT_PATH" <<'PY'
import socket
import sys
import time
from pathlib import Path

port = int(sys.argv[1])
shot = sys.argv[2]
deadline = time.time() + 10
sock = None
while time.time() < deadline:
    try:
        sock = socket.create_connection(("127.0.0.1", port), timeout=2)
        break
    except OSError:
        time.sleep(0.2)
if sock is None:
    raise SystemExit("QEMU monitor did not open")
sock.sendall(f"screendump {shot}\n".encode())
time.sleep(1)
sock.close()
data = Path(shot).read_bytes()
if not data.startswith(b"P6"):
    raise SystemExit("HDMI screenshot was not a PPM image")
# The status screen is a dark frame with light title text, not a text console.
if data.count(b"\x0f\x14\x19") < 100 and b"UP Viewport" not in data:
    # PPM is binary, so look for a spread of non-black pixels instead.
    body = data.split(b"\n", 3)[-1]
    lit = sum(1 for i in range(0, min(len(body), 30000), 3) if body[i] > 20)
    if lit < 20:
        raise SystemExit("HDMI screenshot looks blank")
print(f"HDMI screenshot {shot} ({len(data)} bytes)")
PY

echo "Boot test passed"
