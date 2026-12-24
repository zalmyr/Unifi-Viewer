# UniFi Viewer without an operating system

> There is also a version with a [small Linux](../linux) inside, which decodes video on Intel graphics. Both update to each other.

The Viewport as a UEFI application: the PC powers on straight into the cameras. Same approach as ZmanimScreen. Copying, installing, updating and what is kept: [README.txt](README.txt).

The files to copy are in [`release/`](release).

## How it works

| Part | File |
| --- | --- |
| Loader with rollback | `src/loader.c` |
| Start-up, main loop, files, status screen | `src/main.c` |
| TCP/UDP on the firmware's network stack, TLS 1.2 (BearSSL), WebSocket | `src/net.c` |
| TLS 1.3 client for the camera port, on BearSSL's primitives | `src/tls13.c`, test in `tests/tls13_test.c` |
| Discovery and the UCP4 control channel | `src/protect.c` |
| Adoption API (8080) and settings page (443) | `src/web.c`, `web/index.html` |
| Stream client, H.264/H.265 decoding (FFmpeg), tiles | `src/video.c` |
| Saved identity and adoption | `src/store.c` |
| Updates, drive install | `src/install.c` |
| The small libc FFmpeg needs | `libc/` |

The main CPU core polls everything in one loop. The other cores only decode video and never call the firmware. `ExitBootServices` is never called.

There is no GPU video decoding, so the number of cameras depends on the CPU. "Automatic" quality takes the smallest stream that fits each tile.

## Build

```bash
sudo apt-get install -y clang lld llvm nasm make curl gnu-efi
```

```bash
./build.sh
```

The first build downloads FFmpeg and BearSSL (checksummed) and takes about a minute.

## Test in QEMU

Needs `qemu-system-x86 ovmf mtools dosfstools` and the Python packages from the main `requirements.txt`.

```bash
mkdir -p /tmp/uv && tools/mkimg.sh && tools/qemu.sh build/usb.img /tmp/uv/vars.fd /tmp/uv
```

In a second terminal, a stand-in Protect console adopts it and serves four moving cameras:

```bash
python3 tests/mock_console.py /tmp/uv/console --seconds 60
```

`tools/shot.sh /tmp/uv shot.png` takes a screenshot. `EXTRA_CFLAGS=-DTEST_CRASH` and `-DTEST_HANG` make builds for testing rollback.

## Not proven yet

- Not tried on a real PC or against a real Protect console. The protocol and the live stream format come from [PLAN.md](../PLAN.md).
- Camera streams use TLS 1.3, or 1.2 if the console does not offer it. The control connection and adoption are TLS 1.2 only.
- The camera port's certificate is not checked, as on the real Viewport; the control connection's is pinned.
- One uniform grid; Protect's uneven live view layouts are not copied. No audio.
