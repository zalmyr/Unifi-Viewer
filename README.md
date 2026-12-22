# Unifi-Viewer

Virtual UniFi Protect Viewport. This process presents itself as a `UP Viewport` (`modelKey: viewer`) so a local Protect console can discover it, adopt it, and send a live view.

The wire protocol is documented in [PLAN.md](PLAN.md).

## What it does

1. Answers Ubiquiti discovery on UDP 10001.
2. Serves HTTPS adoption and management on port 8080 (`ubnt`/`ubnt` or `ui`/`ui` until Protect rotates the password).
3. Dials Protect on WSS 7442 with UCP4 framing. Adoption completes when Protect sends `configure`.
4. Requests a UBV stream alias for each live-view camera and pulls the stream over WebSocket (default port 7446).
5. Draws the adoption status and camera tiles on the HDMI display. A local status API remains on port 8090.

## Run

```bash
python3 -m pip install -r requirements.txt
python3 -m pip install -e .
python3 -m unifi_viewer --advertise-ip <this-host-lan-ip> --state-dir ./state
```

On the USB image, the live view is drawn on the HDMI monitor. Adopt the device in UniFi Protect under UniFi Devices.

Ports Protect needs:

| Direction | Port | Purpose |
| --- | --- | --- |
| Protect → viewer | UDP 10001 | Discovery |
| Protect → viewer | TCP 8080 | HTTPS `/api/info` and `/api/adopt` |
| Viewer → Protect | TCP 7442 | UCP4 control |
| Viewer → Protect | TCP 7446 | UBV live stream |

The process must run on the same LAN as Protect, or on a host whose UDP 10001 and TCP 8080 Protect can reach. Discovery multicast is `233.89.188.1`.

## Without an operating system (UEFI)

The viewer also exists as a UEFI application that boots straight into the cameras: copy a folder to a FAT32 stick, or install it on the PC's own drive. See [uefi/README.md](uefi/README.md).

## Bootable USB (x86_64)

A tiny Alpine Linux image can boot a PC and start this viewer automatically. See [image/README.md](image/README.md).

```bash
sudo apt-get install -y curl gdisk util-linux dosfstools e2fsprogs rsync xz-utils grub-pc-bin grub-efi-amd64-bin grub-common mtools
./image/build-usb-image.sh
sudo dd if=image/out/unifi-viewer-alpine-x86_64.img of=/dev/sdX bs=4M status=progress conv=fsync
```

For Hyper-V, build a VHDX with `./image/build-usb-image.sh --vhdx` and attach that disk to a Generation 2 VM with Secure Boot off.

## Test

```bash
python3 -m pytest
```

The adoption test uses a mock Protect. It does not talk to a real console.

## Limits

- Protect-side requirements were inferred from Viewport firmware 1.4.34. A real console has not been used to confirm this build.
- Live UBV framing follows the public `.ubv` record layout. If a console sends a different live wrapper, the stream client will stay connected and count bytes, and snapshots may stay empty.
- `/api/reboot` reconnects the control channel. It does not reboot the host.
