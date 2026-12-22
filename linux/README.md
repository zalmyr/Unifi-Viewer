# UniFi Viewer on a small Linux

The viewer from [`../uefi`](../uefi) with Linux underneath instead of the PC's firmware: Intel graphics decode the
video, the screen runs at the TV's own size (up to 1080p), and network cards use real drivers. Everything is one 35 MB file,
`viewer.efi`, so installing, updating and rolling back work exactly as before, and either version can be updated to the other.

| Part | Where |
| --- | --- |
| Starter: kernel + files in one EFI program, settings copy in firmware memory | `src/stub.c` |
| Start-up script, DHCP script | `src/init`, `src/udhcpc.sh` |
| Clock, files, boot drive, watchdog | `src/start.c` |
| Network | `src/net_linux.c`, `src/net_linux2.c` |
| Screen (KMS, two buffers, no tearing) | `src/drm.c` |
| Decoding and scaling on the graphics chip (VA-API) | `src/hw.c` |
| Drives and boot entry | `src/install_linux.c` |
| Protect, TLS, cameras, settings page | shared with `../uefi/src` (`UV_LINUX`) |

Nothing on the drive is written except `\UVIEW`; Linux itself runs from memory.

## Build

```bash
sudo apt-get install -y clang lld llvm nasm make gnu-efi curl python3 openssl xz-utils cpio pkg-config gcc
./build.sh
```

Alpine packages are checked against Alpine's signing keys, which come from a release archive pinned by checksum.

## Which computers

| | |
| --- | --- |
| PC | 64-bit x86 with UEFI, 2 GB of memory; not ARM, not BIOS-only |
| Video decoding | Intel graphics: `i965` driver first, `iHD` for chips it doesn't know (N100 and similar). Others: CPU |
| Screen | Intel, Hyper-V, VMware, VirtualBox, QEMU: own driver. AMD, Nvidia: the firmware's picture size |
| Network | Intel, Realtek, Broadcom, Marvell, Atheros and others by cable, common USB adapters; no Wi-Fi |
| Virtual machines | Hyper-V Generation 2 from `release/unifi-viewer.vhdx`; its drivers are in every build |

The list of drivers is in `tools/mods.py`.

## When something fails

| What | Then |
| --- | --- |
| Scaling on the graphics chip | the CPU scales |
| Decoding on the graphics chip | the CPU decodes that camera |
| The graphics chip hangs for 20 s | restart; after the second time, CPU only until "Automatic" is saved again |
| The viewer stops | started again; after 5 times, restart |
| A graphics driver takes the screen and fails | restart with the firmware's picture |
| Linux hangs | hardware watchdog restarts the PC, if it has one |
| An update doesn't start | the loader puts the previous version back |

## Tests

`tests/fake_drv_video.c` stands in for Intel's video driver in QEMU, which has no video hardware.
`fakeva=vpp|decode|noread|hang` in `linux-options.txt` makes a step fail.

## Not proven yet

- Not tried on a real PC: Intel's own video driver, i915 and the watchdog have only been loaded, not used.
- One viewer, the same picture on every connected display.
- Wired network only.
