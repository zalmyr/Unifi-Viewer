from pathlib import Path

from unifi_viewer.display import (
    Framebuffer,
    FramebufferInfo,
    Screen,
    Tile,
    image_to_framebuffer,
    render_screen,
)


def test_render_screen_draws_status_and_tile():
    screen = Screen(
        title="UP Viewport",
        subtitle="Adopt this device in UniFi Protect, then assign a live view.",
        lines=[("Address", "192.168.1.20"), ("Adoption", "unadopted")],
        tiles=[Tile(name="Front door", status="live")],
        footer="HDMI",
    )
    image = render_screen(640, 360, screen)
    assert image.size == (640, 360)
    colors = image.getcolors(maxcolors=640 * 360)
    assert colors is not None
    assert len(colors) > 2


def test_blit_writes_bgrx_framebuffer(tmp_path: Path):
    info = FramebufferInfo(
        width=32,
        height=16,
        bits_per_pixel=32,
        stride=128,
        red=(16, 8),
        green=(8, 8),
        blue=(0, 8),
    )
    device = tmp_path / "fb0"
    device.write_bytes(b"\x00" * (info.stride * info.height))
    image = render_screen(
        info.width,
        info.height,
        Screen("UP Viewport", "HDMI", [], [], ""),
    )
    packed = image_to_framebuffer(image, info)
    assert len(packed) == info.stride * info.height
    assert packed != b"\x00" * len(packed)

    fb = Framebuffer(str(device), tty=str(tmp_path / "missing-tty"), info=info)
    fb.open()
    try:
        fb.blit(image)
        # A regular file is not a framebuffer, so unblank reports failure
        # and leaves the written pixels alone.
        assert fb.unblank() is False
    finally:
        fb.close()
    assert device.read_bytes() == packed
