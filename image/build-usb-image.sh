#!/usr/bin/env bash
# Build a bootable x86_64 Alpine USB image for UniFi Viewer.
set -euo pipefail

ROOT_DIR=$(cd "$(dirname "$0")/.." && pwd)
IMAGE_DIR="$ROOT_DIR/image"
CACHE_DIR="$IMAGE_DIR/cache"
OUT_DIR="$IMAGE_DIR/out"
OVERLAY_DIR="$IMAGE_DIR/overlay"

ALPINE_BRANCH=${ALPINE_BRANCH:-v3.25}
ALPINE_VERSION=${ALPINE_VERSION:-3.25.1}
ALPINE_MIRROR=${ALPINE_MIRROR:-https://dl-cdn.alpinelinux.org/alpine}
MINIROOTFS="alpine-minirootfs-${ALPINE_VERSION}-x86_64.tar.gz"
MINIROOTFS_SHA256=${MINIROOTFS_SHA256:-b1382140c8e6c1b83d2aa7a1e2f1ea96d049110e9e75f79ea64af63ec0fa5a53}
IMAGE_SIZE_MB=${IMAGE_SIZE_MB:-2048}
IMAGE_NAME=${IMAGE_NAME:-unifi-viewer-alpine-x86_64.img}
ROOT_PASSWORD=${ROOT_PASSWORD:-unifi-viewer}
BUILD_VHDX=${BUILD_VHDX:-0}

while [ "$#" -gt 0 ]; do
  case "$1" in
    --vhdx) BUILD_VHDX=1 ;;
    -h|--help)
      echo "Usage: $0 [--vhdx]"
      echo "  --vhdx   also write a Hyper-V VHDX next to the raw image"
      exit 0
      ;;
    *)
      echo "unknown argument: $1" >&2
      echo "Usage: $0 [--vhdx]" >&2
      exit 1
      ;;
  esac
  shift
done

need() {
  command -v "$1" >/dev/null 2>&1
}

package_for() {
  case "$1" in
    curl) echo curl ;;
    tar) echo tar ;;
    sha256sum|truncate) echo coreutils ;;
    sgdisk) echo gdisk ;;
    losetup|partprobe|blkid|mount|umount) echo util-linux ;;
    mkfs.vfat) echo dosfstools ;;
    mkfs.ext4) echo e2fsprogs ;;
    rsync) echo rsync ;;
    python3) echo python3 ;;
    xz) echo xz-utils ;;
    grub-install) echo grub2-common ;;
    grub-mkimage) echo grub-efi-amd64-bin ;;
    grub-i386-pc) echo grub-pc-bin ;;
    grub-x86_64-efi) echo grub-efi-amd64-bin ;;
    mmd|mcopy) echo mtools ;;
    qemu-img) echo qemu-utils ;;
    *) echo "$1" ;;
  esac
}

find_grub_dir() {
  local platform=$1
  local base
  for base in /usr/lib/grub /usr/lib/grub2 /usr/share/grub; do
    if [ -f "$base/$platform/modinfo.sh" ]; then
      echo "$base/$platform"
      return 0
    fi
  done
  return 1
}

missing_tools=()
for tool in curl tar sha256sum truncate sgdisk losetup partprobe mkfs.vfat mkfs.ext4 blkid rsync python3 xz grub-install grub-mkimage; do
  if ! need "$tool"; then
    missing_tools+=("$tool")
  fi
done

# EFI files can be copied with a vfat mount. mtools is the fallback when the
# kernel cannot mount FAT, which is common in restricted build environments.
if ! grep -qw vfat /proc/filesystems && { ! need mmd || ! need mcopy; }; then
  need mmd || missing_tools+=("mmd")
  need mcopy || missing_tools+=("mcopy")
fi

# grub-install can be present while the BIOS or EFI modules are not.
# That fails late with: /usr/lib/grub/i386-pc/modinfo.sh doesn't exist.
GRUB_PC_DIR=$(find_grub_dir i386-pc || true)
GRUB_EFI_DIR=$(find_grub_dir x86_64-efi || true)
if [ -z "$GRUB_PC_DIR" ]; then
  missing_tools+=("grub-i386-pc")
fi
if [ -z "$GRUB_EFI_DIR" ]; then
  missing_tools+=("grub-x86_64-efi")
fi

if [ "${#missing_tools[@]}" -gt 0 ]; then
  echo "missing required tools: ${missing_tools[*]}" >&2
  packages=""
  for tool in "${missing_tools[@]}"; do
    pkg=$(package_for "$tool")
    case " $packages " in
      *" $pkg "*) ;;
      *) packages="$packages $pkg" ;;
    esac
  done
  echo "Install them with: sudo apt-get install -y${packages}" >&2
  exit 1
fi

if [ "$BUILD_VHDX" = 1 ] && ! need qemu-img; then
  echo "missing required tool: qemu-img" >&2
  echo "Install it with: sudo apt-get install -y qemu-utils" >&2
  exit 1
fi

export BUILD_VHDX
if [ "$(id -u)" -ne 0 ]; then
  exec sudo -E "$0" "$@"
fi

mkdir -p "$CACHE_DIR" "$OUT_DIR"
WORKDIR=$(mktemp -d /tmp/unifi-viewer-image.XXXXXX)
ROOTFS="$WORKDIR/rootfs"
LOOP=""

cleanup() {
  set +e
  if [ -n "${ESP_MNT:-}" ] && mountpoint -q "$ESP_MNT"; then umount "$ESP_MNT"; fi
  if mountpoint -q "$ROOTFS/dev"; then umount "$ROOTFS/dev"; fi
  if mountpoint -q "$ROOTFS/proc"; then umount "$ROOTFS/proc"; fi
  if mountpoint -q "$ROOTFS/sys"; then umount "$ROOTFS/sys"; fi
  if mountpoint -q "$ROOTFS"; then umount "$ROOTFS"; fi
  if [ -n "$LOOP" ]; then losetup -d "$LOOP"; fi
  rm -rf "$WORKDIR"
}
trap cleanup EXIT

MINIROOTFS_PATH="$CACHE_DIR/$MINIROOTFS"
if [ ! -f "$MINIROOTFS_PATH" ]; then
  curl -fL "$ALPINE_MIRROR/$ALPINE_BRANCH/releases/x86_64/$MINIROOTFS" -o "$MINIROOTFS_PATH"
fi
echo "$MINIROOTFS_SHA256  $MINIROOTFS_PATH" | sha256sum -c -

IMG_PATH="$OUT_DIR/$IMAGE_NAME"
rm -f "$IMG_PATH" "$IMG_PATH.xz"
truncate -s "${IMAGE_SIZE_MB}M" "$IMG_PATH"

sgdisk -og \
  -n1:0:+1M -t1:ef02 -c1:bios \
  -n2:0:+64M -t2:ef00 -c2:efi \
  -n3:0:0 -t3:8300 -c3:root \
  "$IMG_PATH" >/dev/null

LOOP=$(losetup -fP --show "$IMG_PATH")
partprobe "$LOOP" || true
for _ in $(seq 1 20); do
  if [ -b "${LOOP}p2" ] && [ -b "${LOOP}p3" ]; then
    break
  fi
  sleep 0.2
done
if [ ! -b "${LOOP}p2" ] || [ ! -b "${LOOP}p3" ]; then
  echo "partition devices did not appear for $LOOP" >&2
  ls -l /dev/loop* >&2 || true
  exit 1
fi
mkfs.vfat -F32 -n UVIEW_EFI "${LOOP}p2" >/dev/null
mkfs.ext4 -F -L unifi-root "${LOOP}p3" >/dev/null

mkdir -p "$ROOTFS"
mount "${LOOP}p3" "$ROOTFS"

tar -xzf "$MINIROOTFS_PATH" -C "$ROOTFS"
cp /etc/resolv.conf "$ROOTFS/etc/resolv.conf"
mount -t proc proc "$ROOTFS/proc"
mount -t sysfs sys "$ROOTFS/sys"
mount --bind /dev "$ROOTFS/dev"

cat > "$ROOTFS/etc/apk/repositories" <<EOF
$ALPINE_MIRROR/$ALPINE_BRANCH/main
$ALPINE_MIRROR/$ALPINE_BRANCH/community
EOF

chroot "$ROOTFS" /sbin/apk update
chroot "$ROOTFS" /sbin/apk add --no-cache \
  alpine-base linux-lts linux-firmware-intel linux-firmware-amd-ucode \
  linux-firmware-rtl_nic linux-firmware-realtek linux-firmware-rtlwifi \
  linux-firmware-rtw88 linux-firmware-rtw89 linux-firmware-brcm \
  linux-firmware-ath10k linux-firmware-amdgpu mkinitfs \
  dhcpcd openrc busybox-openrc python3 py3-aiohttp py3-cryptography \
  py3-websockets py3-pillow ffmpeg font-dejavu ca-certificates tzdata util-linux e2fsprogs

mkdir -p "$ROOTFS/opt/unifi-viewer" "$ROOTFS/var/lib/unifi-viewer" "$ROOTFS/var/log"
rsync -a --delete \
  --exclude '__pycache__' \
  --exclude '*.pyc' \
  "$ROOT_DIR/src/" "$ROOTFS/opt/unifi-viewer/src/"
rsync -a "$OVERLAY_DIR/" "$ROOTFS/"

chmod 755 \
  "$ROOTFS/usr/local/sbin/unifi-viewer-start" \
  "$ROOTFS/etc/init.d/unifi-viewer" \
  "$ROOTFS/etc/local.d/unifi-viewer-banner.start"

ROOT_UUID=$(blkid -s UUID -o value "${LOOP}p3")

cat > "$ROOTFS/etc/fstab" <<EOF
UUID=$ROOT_UUID / ext4 rw,relatime 0 1
proc /proc proc defaults 0 0
sysfs /sys sysfs defaults 0 0
devtmpfs /dev devtmpfs defaults 0 0
EOF

echo "root:${ROOT_PASSWORD}" | chroot "$ROOTFS" chpasswd
chroot "$ROOTFS" /bin/ln -sf /etc/init.d/dhcpcd /etc/runlevels/default/dhcpcd || true
chroot "$ROOTFS" /sbin/mkinitfs -c /etc/mkinitfs/mkinitfs.conf "$(basename "$(echo "$ROOTFS"/lib/modules/*)")"
test -f "$ROOTFS/boot/vmlinuz-lts"
test -f "$ROOTFS/boot/initramfs-lts"

if ! grep -q '^ttyS0:' "$ROOTFS/etc/inittab"; then
  echo 'ttyS0::respawn:/sbin/getty -L ttyS0 115200 vt100' >> "$ROOTFS/etc/inittab"
fi
# tty1 is the HDMI display. Keep a login shell on tty2.
sed -i 's/^tty1::/# tty1::/' "$ROOTFS/etc/inittab"

# minirootfs leaves the OpenRC runlevels empty. Without mdev and hwdrivers,
# real Ethernet and Wi-Fi drivers never load, so the machine has only loopback.
for svc in devfs dmesg mdev hwdrivers; do
  chroot "$ROOTFS" /sbin/rc-update add "$svc" sysinit
done
for svc in modules hwclock sysctl hostname bootmisc syslog networking; do
  chroot "$ROOTFS" /sbin/rc-update add "$svc" boot
done
chroot "$ROOTFS" /sbin/rc-update add dhcpcd default
chroot "$ROOTFS" /sbin/rc-update add local default
chroot "$ROOTFS" /sbin/rc-update add unifi-viewer default

mkdir -p "$ROOTFS/boot/grub"
cat > "$ROOTFS/boot/grub/grub.cfg" <<EOF
set timeout=3
set default=0

menuentry "UniFi Viewer" {
  search --no-floppy --fs-uuid --set=root $ROOT_UUID
  linux /boot/vmlinuz-lts root=UUID=$ROOT_UUID modules=sd-mod,usb-storage,ext4 rootfstype=ext4 console=tty0 console=ttyS0,115200
  initrd /boot/initramfs-lts
}
EOF

grub-install --target=i386-pc --directory="$GRUB_PC_DIR" --boot-directory="$ROOTFS/boot" --recheck "$LOOP"

ESP_CFG="$WORKDIR/esp.cfg"
cat > "$ESP_CFG" <<EOF
search --no-floppy --fs-uuid --set=root $ROOT_UUID
set prefix=(\$root)/boot/grub
configfile /boot/grub/grub.cfg
EOF
grub-mkimage -O x86_64-efi -d "$GRUB_EFI_DIR" -o "$WORKDIR/BOOTX64.EFI" -p /EFI/BOOT \
  part_gpt part_msdos fat ext2 normal boot linux configfile search search_fs_uuid \
  echo ls cat gzio

echo "Writing EFI boot files"
ESP_MNT="$WORKDIR/esp"
mkdir -p "$ESP_MNT"
if mount -t vfat "${LOOP}p2" "$ESP_MNT" 2>/dev/null; then
  mkdir -p "$ESP_MNT/EFI/BOOT"
  cp "$WORKDIR/BOOTX64.EFI" "$ESP_MNT/EFI/BOOT/BOOTX64.EFI"
  cp "$ESP_CFG" "$ESP_MNT/EFI/BOOT/grub.cfg"
  umount "$ESP_MNT"
else
  if ! need mmd || ! need mcopy; then
    echo "cannot write EFI boot files: vfat mount failed and mtools is missing" >&2
    echo "Install them with: sudo apt-get install -y mtools" >&2
    exit 1
  fi
  export MTOOLS_SKIP_CHECK=1
  # mtools warns on loop devices even when the copy succeeds.
  mtools_copy() {
    local err
    err=$(mktemp)
    if ! "$@" 2>"$err"; then
      cat "$err" >&2
      rm -f "$err"
      return 1
    fi
    grep -v 'Could not get geometry of device' "$err" >&2 || true
    rm -f "$err"
  }
  mtools_copy mmd -i "${LOOP}p2" ::/EFI ::/EFI/BOOT
  mtools_copy mcopy -i "${LOOP}p2" "$WORKDIR/BOOTX64.EFI" ::/EFI/BOOT/BOOTX64.EFI
  mtools_copy mcopy -i "${LOOP}p2" "$ESP_CFG" ::/EFI/BOOT/grub.cfg
fi

sync
umount "$ROOTFS/dev"
umount "$ROOTFS/proc"
umount "$ROOTFS/sys"
umount "$ROOTFS"
losetup -d "$LOOP"
LOOP=""

echo "Compressing image"
xz -T0 -k -f "$IMG_PATH"
VHDX_PATH="$OUT_DIR/${IMAGE_NAME%.img}.vhdx"
if [ "$BUILD_VHDX" = 1 ]; then
  echo "Writing Hyper-V VHDX"
  qemu-img convert -f raw -O vhdx -o subformat=dynamic "$IMG_PATH" "$VHDX_PATH"
fi
if [ -n "${SUDO_USER:-}" ]; then
  chown "$SUDO_USER":"$SUDO_USER" "$IMG_PATH" "$IMG_PATH.xz" "$OUT_DIR"
  if [ -f "$VHDX_PATH" ]; then
    chown "$SUDO_USER":"$SUDO_USER" "$VHDX_PATH"
  fi
fi
chmod 644 "$IMG_PATH" "$IMG_PATH.xz"
ls -lh "$IMG_PATH" "$IMG_PATH.xz"
if [ -f "$VHDX_PATH" ]; then
  chmod 644 "$VHDX_PATH"
  ls -lh "$VHDX_PATH"
fi
echo "Wrote $IMG_PATH"
echo "Write it to a USB stick with: sudo dd if=$IMG_PATH of=/dev/sdX bs=4M status=progress conv=fsync"
if [ -f "$VHDX_PATH" ]; then
  echo "Hyper-V disk: $VHDX_PATH"
  echo "Attach it to a Generation 2 VM and turn Secure Boot off."
fi
echo "Login shell: Alt+F2 or serial, root / $ROOT_PASSWORD"
