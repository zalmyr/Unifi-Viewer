# x86_64 bootable USB image

This builds a tiny Alpine Linux disk image that boots on an x86_64 PC and starts UniFi Viewer automatically.

The image includes:

- Alpine Linux 3.25.1
- Python 3.14, `aiohttp`, `cryptography`, `websockets`
- `ffmpeg` for camera snapshots
- HDMI output of the Viewport status and camera tiles
- BIOS and UEFI boot
- DHCP on Ethernet
- Persistent state in `/var/lib/unifi-viewer`

## Build

On an x86_64 Linux host with root:

```bash
sudo apt-get install -y curl gdisk util-linux dosfstools e2fsprogs rsync xz-utils grub-pc-bin grub-efi-amd64-bin grub-common mtools
./image/build-usb-image.sh
```

To also write a Hyper-V disk:

```bash
sudo apt-get install -y qemu-utils
./image/build-usb-image.sh --vhdx
```

`mtools` is required when the build host cannot mount a FAT EFI partition.
`grub-pc-bin` provides the BIOS modules under `/usr/lib/grub/i386-pc`.
`grub-efi-amd64-bin` provides the UEFI modules under `/usr/lib/grub/x86_64-efi`.

After GRUB installs, the script writes the EFI files and compresses the 2 GB image. That last step can take a minute with no further package output. The build is finished when it prints `Wrote .../unifi-viewer-alpine-x86_64.img`.

Outputs:

- `image/out/unifi-viewer-alpine-x86_64.img`
- `image/out/unifi-viewer-alpine-x86_64.img.xz`
- `image/out/unifi-viewer-alpine-x86_64.vhdx` when built with `--vhdx`

## Write to USB

Replace `/dev/sdX` with the USB device, not a partition:

```bash
sudo dd if=image/out/unifi-viewer-alpine-x86_64.img of=/dev/sdX bs=4M status=progress conv=fsync
```

Boot the target PC from that stick and connect the monitor with HDMI. Prefer wired Ethernet. The monitor shows the Viewport status, then the camera tiles after you adopt the device in UniFi Protect and assign a live view. Press Alt+F2 for a login shell.

If `ip -4 addr` shows only `127.0.0.1`, the Ethernet driver did not load or DHCP did not assign an address. The image enables `mdev` and `hwdrivers` so those drivers load on boot.

Press Alt+F2 for a login shell. The password is `root` / `unifi-viewer`. Change that password after first boot.

## Hyper-V

Build with `--vhdx`, then create a Generation 2 VM and attach `image/out/unifi-viewer-alpine-x86_64.vhdx` as the boot disk. Turn Secure Boot off. The VM console shows the same Viewport display as HDMI. A Generation 1 VM also boots this disk.

## Boot test

```bash
./image/test-boot.sh
```

This starts the image in QEMU and checks that the HDMI display starts and the status API answers.
