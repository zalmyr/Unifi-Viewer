"""Draw the Viewport status and camera tiles on the HDMI framebuffer."""

from __future__ import annotations

import argparse
import asyncio
import ctypes
import fcntl
import io
import logging
import math
import os
from collections.abc import Callable
from dataclasses import dataclass
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

from .store import Store
from .streams import StreamManager

LOG = logging.getLogger(__name__)

FBIOGET_VSCREENINFO = 0x4600
FBIOGET_FSCREENINFO = 0x4602
FBIOBLANK = 0x4611
FB_BLANK_UNBLANK = 0
KDSETMODE = 0x4B3A
KD_TEXT = 0x00
KD_GRAPHICS = 0x01

FONT_CANDIDATES = (
    "/usr/share/fonts/dejavu/DejaVuSans.ttf",
    "/usr/share/fonts/TTF/DejaVuSans.ttf",
    "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
    "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
    "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
)

BG = (15, 20, 25)
PANEL = (23, 32, 42)
TILE = (11, 16, 21)
TEXT = (231, 236, 241)
MUTED = (159, 176, 192)
OK = (125, 206, 160)
WARN = (240, 198, 116)
BAD = (224, 122, 122)


class FbBitfield(ctypes.Structure):
    _fields_ = [
        ("offset", ctypes.c_uint32),
        ("length", ctypes.c_uint32),
        ("msb_right", ctypes.c_uint32),
    ]


class FbVarScreeninfo(ctypes.Structure):
    _fields_ = [
        ("xres", ctypes.c_uint32),
        ("yres", ctypes.c_uint32),
        ("xres_virtual", ctypes.c_uint32),
        ("yres_virtual", ctypes.c_uint32),
        ("xoffset", ctypes.c_uint32),
        ("yoffset", ctypes.c_uint32),
        ("bits_per_pixel", ctypes.c_uint32),
        ("grayscale", ctypes.c_uint32),
        ("red", FbBitfield),
        ("green", FbBitfield),
        ("blue", FbBitfield),
        ("transp", FbBitfield),
        ("nonstd", ctypes.c_uint32),
        ("activate", ctypes.c_uint32),
        ("height", ctypes.c_uint32),
        ("width", ctypes.c_uint32),
        ("accel_flags", ctypes.c_uint32),
        ("pixclock", ctypes.c_uint32),
        ("left_margin", ctypes.c_uint32),
        ("right_margin", ctypes.c_uint32),
        ("upper_margin", ctypes.c_uint32),
        ("lower_margin", ctypes.c_uint32),
        ("hsync_len", ctypes.c_uint32),
        ("vsync_len", ctypes.c_uint32),
        ("sync", ctypes.c_uint32),
        ("vmode", ctypes.c_uint32),
        ("rotate", ctypes.c_uint32),
        ("colorspace", ctypes.c_uint32),
        ("reserved", ctypes.c_uint32 * 4),
    ]


class FbFixScreeninfo(ctypes.Structure):
    _fields_ = [
        ("id", ctypes.c_char * 16),
        ("smem_start", ctypes.c_ulong),
        ("smem_len", ctypes.c_uint32),
        ("type", ctypes.c_uint32),
        ("type_aux", ctypes.c_uint32),
        ("visual", ctypes.c_uint32),
        ("xpanstep", ctypes.c_uint16),
        ("ypanstep", ctypes.c_uint16),
        ("ywrapstep", ctypes.c_uint16),
        ("line_length", ctypes.c_uint32),
        ("mmio_start", ctypes.c_ulong),
        ("mmio_len", ctypes.c_uint32),
        ("accel", ctypes.c_uint32),
        ("capabilities", ctypes.c_uint16),
        ("reserved", ctypes.c_uint16 * 2),
    ]


@dataclass
class FramebufferInfo:
    width: int
    height: int
    bits_per_pixel: int
    stride: int
    red: tuple[int, int]
    green: tuple[int, int]
    blue: tuple[int, int]


@dataclass
class Tile:
    name: str
    status: str
    snapshot: bytes = b""
    detail: str = ""


@dataclass
class Screen:
    title: str
    subtitle: str
    lines: list[tuple[str, str]]
    tiles: list[Tile]
    footer: str


def find_font(size: int) -> ImageFont.ImageFont:
    for path in FONT_CANDIDATES:
        if Path(path).is_file():
            return ImageFont.truetype(path, size=size)
    return ImageFont.load_default()


def render_screen(width: int, height: int, screen: Screen) -> Image.Image:
    image = Image.new("RGB", (width, height), BG)
    draw = ImageDraw.Draw(image)
    title_font = find_font(max(22, height // 28))
    body_font = find_font(max(16, height // 42))
    small_font = find_font(max(14, height // 52))

    margin = max(16, width // 64)
    draw.text((margin, margin), screen.title, font=title_font, fill=TEXT)
    draw.text((margin, margin + height // 22), screen.subtitle, font=body_font, fill=MUTED)

    y = margin + height // 12
    for label, value in screen.lines:
        draw.text((margin, y), f"{label}: {value}", font=body_font, fill=TEXT)
        y += height // 28

    footer_top = height - margin - height // 28
    draw.text((margin, footer_top), screen.footer, font=small_font, fill=MUTED)

    if not screen.tiles:
        return image

    grid_top = y + margin // 2
    grid_bottom = footer_top - margin // 2
    grid_height = max(1, grid_bottom - grid_top)
    count = len(screen.tiles)
    cols = max(1, math.ceil(math.sqrt(count)))
    rows = max(1, math.ceil(count / cols))
    gap = max(8, width // 160)
    cell_w = max(1, (width - margin * 2 - gap * (cols - 1)) // cols)
    cell_h = max(1, (grid_height - gap * (rows - 1)) // rows)
    label_h = max(22, cell_h // 8)

    for index, tile in enumerate(screen.tiles):
        col = index % cols
        row = index // cols
        x = margin + col * (cell_w + gap)
        top = grid_top + row * (cell_h + gap)
        draw.rectangle((x, top, x + cell_w, top + cell_h), fill=TILE)
        picture_h = max(1, cell_h - label_h)
        if tile.snapshot:
            try:
                snap = Image.open(io.BytesIO(tile.snapshot)).convert("RGB")
                snap.thumbnail((cell_w, picture_h))
                px = x + (cell_w - snap.width) // 2
                py = top + (picture_h - snap.height) // 2
                image.paste(snap, (px, py))
            except OSError:
                draw.text((x + 12, top + 12), "snapshot unreadable", font=small_font, fill=BAD)
        else:
            draw.text((x + 12, top + 12), tile.status, font=body_font, fill=WARN)
            if tile.detail:
                draw.text((x + 12, top + 12 + height // 28), tile.detail[:80], font=small_font, fill=MUTED)
        tone = OK if tile.status == "live" else BAD if tile.status == "error" else WARN
        draw.text((x + 10, top + picture_h + 2), tile.name, font=small_font, fill=TEXT)
        status_w = draw.textlength(tile.status, font=small_font)
        draw.text((x + cell_w - 10 - status_w, top + picture_h + 2), tile.status, font=small_font, fill=tone)
    return image


def _raw_mode(info: FramebufferInfo) -> str | None:
    if info.bits_per_pixel == 16 and info.red == (11, 5) and info.green == (5, 6) and info.blue == (0, 5):
        return "BGR;16"
    if info.bits_per_pixel != 32:
        return None
    channels = {"R": info.red, "G": info.green, "B": info.blue}
    if any(length != 8 or offset % 8 for offset, length in channels.values()):
        return None
    order = ["X", "X", "X", "X"]
    for name, (offset, _length) in channels.items():
        order[offset // 8] = name
    mode = "".join(order)
    if mode.count("X") == 1 and all(mode.count(name) == 1 for name in "RGB"):
        return mode
    return None


def image_to_framebuffer(image: Image.Image, info: FramebufferInfo) -> bytes:
    rgb = image.convert("RGB")
    if rgb.size != (info.width, info.height):
        rgb = rgb.resize((info.width, info.height))
    mode = _raw_mode(info)
    if mode is None:
        raise RuntimeError(
            f"unsupported framebuffer format {info.bits_per_pixel}bpp "
            f"r{info.red} g{info.green} b{info.blue}"
        )
    packed = rgb.tobytes("raw", mode)
    row_bytes = info.width * (info.bits_per_pixel // 8)
    if info.stride == row_bytes:
        return packed
    if info.stride < row_bytes:
        raise RuntimeError("framebuffer stride is shorter than one row")
    out = bytearray(info.stride * info.height)
    for y in range(info.height):
        src = y * row_bytes
        dst = y * info.stride
        out[dst : dst + row_bytes] = packed[src : src + row_bytes]
    return bytes(out)


class Framebuffer:
    def __init__(
        self,
        device: str = "/dev/fb0",
        *,
        tty: str = "/dev/tty1",
        info: FramebufferInfo | None = None,
    ) -> None:
        self.device = device
        self.tty = tty
        self._forced_info = info
        self._fd: int | None = None
        self._tty_fd: int | None = None
        self.info = info or FramebufferInfo(0, 0, 32, 0, (16, 8), (8, 8), (0, 8))

    def open(self) -> None:
        self._fd = os.open(self.device, os.O_RDWR)
        self.info = self._forced_info or self._read_info()
        self._enter_graphics()
        # KD_GRAPHICS blanks the console. The picture stays black until the
        # framebuffer is unblanked, even after pixels are written.
        self.unblank()

    def close(self) -> None:
        if self._tty_fd is not None:
            try:
                fcntl.ioctl(self._tty_fd, KDSETMODE, KD_TEXT)
            except OSError:
                pass
            os.close(self._tty_fd)
            self._tty_fd = None
        if self._fd is not None:
            os.close(self._fd)
            self._fd = None

    def blit(self, image: Image.Image) -> None:
        if self._fd is None:
            raise RuntimeError("framebuffer is not open")
        if self._forced_info is None:
            current = self._read_info()
            if (current.width, current.height, current.stride) != (
                self.info.width,
                self.info.height,
                self.info.stride,
            ):
                self.info = current
        payload = image_to_framebuffer(image, self.info)
        os.lseek(self._fd, 0, os.SEEK_SET)
        written = os.write(self._fd, payload)
        if written != len(payload):
            raise RuntimeError("short framebuffer write")
        self.unblank()

    def unblank(self) -> bool:
        if self._fd is None:
            raise RuntimeError("framebuffer is not open")
        try:
            fcntl.ioctl(self._fd, FBIOBLANK, FB_BLANK_UNBLANK)
            return True
        except OSError:
            pass
        blank = Path("/sys/class/graphics") / Path(self.device).name / "blank"
        try:
            blank.write_text("0\n", encoding="utf-8")
            return True
        except OSError:
            LOG.warning("Could not unblank %s", self.device)
            return False

    def _read_info(self) -> FramebufferInfo:
        if self._fd is None:
            raise RuntimeError("framebuffer is not open")
        var = FbVarScreeninfo()
        fix = FbFixScreeninfo()
        fcntl.ioctl(self._fd, FBIOGET_VSCREENINFO, var)
        fcntl.ioctl(self._fd, FBIOGET_FSCREENINFO, fix)
        stride = int(fix.line_length) or (var.xres * max(1, var.bits_per_pixel // 8))
        return FramebufferInfo(
            width=int(var.xres),
            height=int(var.yres),
            bits_per_pixel=int(var.bits_per_pixel),
            stride=stride,
            red=(int(var.red.offset), int(var.red.length)),
            green=(int(var.green.offset), int(var.green.length)),
            blue=(int(var.blue.offset), int(var.blue.length)),
        )

    def _enter_graphics(self) -> None:
        for path in (self.tty, "/dev/tty0", "/dev/tty"):
            try:
                fd = os.open(path, os.O_RDWR)
            except OSError:
                continue
            try:
                fcntl.ioctl(fd, KDSETMODE, KD_GRAPHICS)
            except OSError:
                os.close(fd)
                continue
            self._tty_fd = fd
            return


def framebuffer_available(device: str = "/dev/fb0") -> bool:
    return Path(device).exists()


def preferred_framebuffer() -> str | None:
    devices = sorted(Path("/dev").glob("fb[0-9]*"), key=lambda path: int(path.name[2:]))
    if not devices:
        return None
    ranked: list[tuple[int, int, str]] = []
    for dev in devices:
        try:
            name = (Path("/sys/class/graphics") / dev.name / "name").read_text(encoding="utf-8").strip().lower()
        except OSError:
            name = ""
        if "hyperv" in name or "drm" in name:
            score = 2
        elif any(token in name for token in ("efi", "simple", "vesa", "boot")):
            score = 0
        else:
            score = 1
        ranked.append((score, int(dev.name[2:]), f"/dev/{dev.name}"))
    ranked.sort()
    return ranked[-1][2]


def announce(message: str) -> None:
    LOG.info(message)
    for path in ("/dev/console", "/dev/ttyS0"):
        try:
            with open(path, "w", encoding="utf-8") as console:
                console.write(message + "\n")
                console.flush()
            return
        except OSError:
            continue


def build_screen(
    store: Store,
    streams: StreamManager,
    *,
    advertise_ip: str,
    control_connected: bool,
    message: str = "",
) -> Screen:
    adopted = store.adopted
    if message:
        subtitle = message
    elif not adopted:
        subtitle = "Adopt this device in UniFi Protect, then assign a live view."
    elif not streams.streams:
        subtitle = "Adopted. Assign a live view to this Viewport in UniFi Protect."
    elif any(item.snapshot for item in streams.streams.values()):
        subtitle = "Live view"
    else:
        subtitle = "Adopted. Waiting for camera video."
    lines = [
        ("Name", str(store.state.get("name") or "UP Viewport")),
        ("Address", advertise_ip or "waiting for network"),
        ("MAC", store.mac),
        ("Adoption", "adopted" if adopted else "unadopted"),
        ("Control", "connected" if control_connected else "disconnected"),
    ]
    tiles = [
        Tile(
            name=item.name,
            status=item.status,
            snapshot=item.snapshot,
            detail=item.last_error or (f"{item.frames} frames, {item.bytes_received} bytes" if not item.snapshot else ""),
        )
        for item in streams.streams.values()
    ]
    return Screen(
        title="UP Viewport",
        subtitle=subtitle,
        lines=lines,
        tiles=tiles,
        footer="Alt+F2 opens a login shell. Serial console stays on ttyS0.",
    )


class HdmiDisplay:
    def __init__(
        self,
        store: Store,
        streams: StreamManager,
        *,
        advertise_ip: str,
        control_connected: Callable[[], bool],
        device: str = "/dev/fb0",
    ) -> None:
        self.store = store
        self.streams = streams
        self.advertise_ip = advertise_ip
        self.control_connected = control_connected
        self.device = device
        self._task: asyncio.Task[None] | None = None
        self._fb: Framebuffer | None = None

    async def start(self) -> None:
        chosen = preferred_framebuffer() or self.device
        self.device = chosen
        if not framebuffer_available(self.device):
            announce(f"HDMI display requested, but {self.device} is missing")
            return
        self._fb = Framebuffer(self.device)
        self._fb.open()
        self._draw()
        self._task = asyncio.create_task(self._run(), name="hdmi-display")
        announce(f"HDMI display active on {self.device}")
        if self._fb is not None and self._fb.unblank():
            announce(f"HDMI display unblanked on {self.device}")

    async def stop(self) -> None:
        if self._task is not None:
            self._task.cancel()
            await asyncio.gather(self._task, return_exceptions=True)
            self._task = None
        if self._fb is not None:
            self._fb.close()
            self._fb = None

    async def _run(self) -> None:
        while True:
            await asyncio.sleep(0.5)
            try:
                self._draw()
            except Exception:
                LOG.exception("HDMI display update failed")

    def _draw(self) -> None:
        chosen = preferred_framebuffer()
        if chosen and chosen != self.device:
            if self._fb is not None:
                self._fb.close()
            self.device = chosen
            self._fb = Framebuffer(self.device)
            self._fb.open()
            announce(f"HDMI display active on {self.device}")
        if self._fb is None:
            return
        screen = build_screen(
            self.store,
            self.streams,
            advertise_ip=self.advertise_ip,
            control_connected=bool(self.control_connected()),
        )
        frame = render_screen(self._fb.info.width, self._fb.info.height, screen)
        self._fb.blit(frame)


def show_message(message: str, device: str = "/dev/fb0") -> bool:
    device = preferred_framebuffer() or device
    if not framebuffer_available(device):
        return False
    fb = Framebuffer(device)
    try:
        fb.open()
        screen = Screen(
            title="UP Viewport",
            subtitle=message,
            lines=[],
            tiles=[],
            footer="The live view appears on this HDMI display.",
        )
        fb.blit(render_screen(fb.info.width, fb.info.height, screen))
        return True
    finally:
        # Leave graphics mode set so the console does not flash between screens.
        if fb._tty_fd is not None:
            os.close(fb._tty_fd)
            fb._tty_fd = None
        if fb._fd is not None:
            os.close(fb._fd)
            fb._fd = None


def main() -> None:
    parser = argparse.ArgumentParser(description="Draw a Viewport status screen on HDMI")
    parser.add_argument("--message", required=True)
    parser.add_argument("--device", default="/dev/fb0")
    args = parser.parse_args()
    if not show_message(args.message, args.device):
        print(args.message)


if __name__ == "__main__":
    main()
