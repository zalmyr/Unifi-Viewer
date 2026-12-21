# x86_64 bootable USB image

This builds a tiny Alpine Linux disk image that boots on an x86_64 PC and starts UniFi Viewer automatically.

The image includes:

- Alpine Linux 3.25.1
- Python 3.14, `aiohttp`, `cryptography`, `websockets`
- `ffmpeg` for camera snapshots
- BIOS and UEFI boot
- DHCP on Ethernet
- Persistent state in `/var/lib/unifi-viewer`

## Build

On an x86_64 Linux host with root:

```bash
sudo apt-get install -y curl gdisk util-linux dosfstools e2fsprogs rsync xz-utils grub-pc-bin grub-efi-amd64-bin grub-common mtools
./image/build-usb-image.sh
```

`mtools` is required when the build host cannot mount a FAT EFI partition.
`grub-pc-bin` provides the BIOS modules under `/usr/lib/grub/i386-pc`.
`grub-efi-amd64-bin` provides the UEFI modules under `/usr/lib/grub/x86_64-efi`.

After GRUB installs, the script writes the EFI files and compresses the 2 GB image. That last step can take a minute with no further package output. The build is finished when it prints `Wrote .../unifi-viewer-alpine-x86_64.img`.

Outputs:

- `image/out/unifi-viewer-alpine-x86_64.img`
- `image/out/unifi-viewer-alpine-x86_64.img.xz`

## Write to USB

Replace `/dev/sdX` with the USB device, not a partition:

```bash
sudo dd if=image/out/unifi-viewer-alpine-x86_64.img of=/dev/sdX bs=4M status=progress conv=fsync
```

Boot the target PC from that stick. Prefer wired Ethernet. After DHCP, the console prints the viewer URL. Open that address and adopt the device in UniFi Protect.

If `ip -4 addr` shows only `127.0.0.1`, the Ethernet driver did not load or DHCP did not assign an address. The image enables `mdev` and `hwdrivers` so those drivers load on boot.

Console login is `root` / `unifi-viewer`. Change that password after first boot.

## Boot test

```bash
./image/test-boot.sh
```

This starts the image in QEMU and checks `http://127.0.0.1:18090/api/status`.
