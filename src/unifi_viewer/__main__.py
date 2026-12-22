"""CLI entry point."""

from __future__ import annotations

import argparse
import asyncio
import logging
from pathlib import Path

from .app import Settings, ViewportApp
from .constants import DEFAULT_DISCOVERY_PORT, DEFAULT_MGMT_PORT, DEFAULT_VIEWER_PORT
from .net import detect_advertise_ip


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description="Virtual UniFi Protect Viewport")
    parser.add_argument("--state-dir", default="state", help="Directory for identity, certs, and adoption state")
    parser.add_argument("--advertise-ip", default="", help="LAN IPv4 address Protect should use (default: detected)")
    parser.add_argument("--mac", default="", help="Stable MAC, 12 hex digits. Generated and persisted if omitted")
    parser.add_argument("--mgmt-port", type=int, default=DEFAULT_MGMT_PORT)
    parser.add_argument("--discovery-port", type=int, default=DEFAULT_DISCOVERY_PORT)
    parser.add_argument("--viewer-port", type=int, default=DEFAULT_VIEWER_PORT)
    parser.add_argument("--viewer-host", default="0.0.0.0")
    parser.add_argument("--display", choices=("none", "hdmi"), default="none", help="Draw the live view on the HDMI framebuffer")
    parser.add_argument("--no-multicast", action="store_true", help="Do not join discovery multicast")
    parser.add_argument("--log-level", default="INFO")
    return parser


async def _run(settings: Settings) -> None:
    app = ViewportApp(settings)
    await app.start()
    stop = asyncio.Event()
    loop = asyncio.get_running_loop()
    for sig in ("SIGINT", "SIGTERM"):
        try:
            import signal

            loop.add_signal_handler(getattr(signal, sig), stop.set)
        except (NotImplementedError, RuntimeError):
            pass
    await stop.wait()
    await app.stop()


def main() -> None:
    args = build_parser().parse_args()
    logging.basicConfig(level=getattr(logging, args.log_level.upper(), logging.INFO), format="%(asctime)s %(levelname)s %(name)s: %(message)s")
    settings = Settings(
        state_dir=Path(args.state_dir),
        advertise_ip=args.advertise_ip or detect_advertise_ip(),
        mac=args.mac or None,
        mgmt_port=args.mgmt_port,
        discovery_port=args.discovery_port,
        viewer_host=args.viewer_host,
        viewer_port=args.viewer_port,
        discovery_multicast=not args.no_multicast,
        display=args.display,
    )
    asyncio.run(_run(settings))


if __name__ == "__main__":
    main()
