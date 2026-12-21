"""Local status and live-view page."""

from __future__ import annotations

import logging
from pathlib import Path

from collections.abc import Callable

from aiohttp import web

from .constants import FIRMWARE_VERSION
from .store import Store
from .streams import StreamManager

LOG = logging.getLogger(__name__)
STATIC = Path(__file__).with_name("static") / "index.html"


class ViewerServer:
    def __init__(
        self,
        store: Store,
        streams: StreamManager,
        *,
        host: str,
        port: int,
        advertise_ip: str,
        control_connected: Callable[[], bool],
    ) -> None:
        self.store = store
        self.streams = streams
        self.host = host
        self.port = port
        self.advertise_ip = advertise_ip
        self.control_connected = control_connected
        self._runner: web.AppRunner | None = None

    async def start(self) -> None:
        app = web.Application()
        app.router.add_get("/", self._index)
        app.router.add_get("/api/status", self._status)
        app.router.add_get("/snapshot/{camera_id}.jpg", self._snapshot)
        self._runner = web.AppRunner(app)
        await self._runner.setup()
        site = web.TCPSite(self._runner, self.host, self.port)
        await site.start()
        LOG.info("Viewer listening on http://%s:%d", self.host, self.port)

    async def stop(self) -> None:
        if self._runner is not None:
            await self._runner.cleanup()
            self._runner = None

    async def _index(self, request: web.Request) -> web.Response:
        return web.Response(text=STATIC.read_text(encoding="utf-8"), content_type="text/html")

    async def _status(self, request: web.Request) -> web.Response:
        return web.json_response(
            {
                "mac": self.store.mac,
                "name": self.store.state.get("name"),
                "adopted": self.store.adopted,
                "hosts": self.store.state.get("hosts") or [],
                "controlConnected": bool(self.control_connected()),
                "advertiseIp": self.advertise_ip,
                "firmware": FIRMWARE_VERSION,
                "uptime": self.store.uptime,
                "streams": self.streams.status(),
                "lastError": None,
            }
        )

    async def _snapshot(self, request: web.Request) -> web.Response:
        camera_id = request.match_info["camera_id"]
        stream = self.streams.streams.get(camera_id)
        if stream is None or not stream.snapshot:
            return web.Response(status=404, text="no snapshot")
        return web.Response(body=stream.snapshot, content_type="image/jpeg")
