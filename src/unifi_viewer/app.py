"""Wire the virtual Viewport services together."""

from __future__ import annotations

import logging
from dataclasses import dataclass
from pathlib import Path
from typing import Any

from .control import ControlClient
from .discovery import DiscoveryService, build_response
from .identity import ensure_certificate
from .management import ManagementServer
from .display import HdmiDisplay
from .store import Store
from .streams import StreamManager
from .viewer import ViewerServer

LOG = logging.getLogger(__name__)


@dataclass
class Settings:
    state_dir: Path
    advertise_ip: str
    mac: str | None = None
    mgmt_host: str = "0.0.0.0"
    mgmt_port: int = 8080
    discovery_port: int = 10001
    viewer_host: str = "0.0.0.0"
    viewer_port: int = 8090
    discovery_multicast: bool = True
    display: str = "none"


class ViewportApp:
    def __init__(self, settings: Settings) -> None:
        self.settings = settings
        self.store = Store(settings.state_dir, mac=settings.mac)
        self.cert_path, self.key_path = ensure_certificate(settings.state_dir)
        self.control = ControlClient(
            self.store,
            advertise_ip=settings.advertise_ip,
            cert_path=self.cert_path,
            key_path=self.key_path,
            on_configure=self._on_configure,
            on_reset=self._on_reset,
        )
        self.streams = StreamManager(
            self.store,
            self.control,
            cert_path=self.cert_path,
            key_path=self.key_path,
        )
        self.discovery = DiscoveryService(
            port=settings.discovery_port,
            advertise_ip=settings.advertise_ip,
            responder=self._discovery_packet,
            multicast=settings.discovery_multicast,
        )
        self.management = ManagementServer(
            self.store,
            host=settings.mgmt_host,
            port=settings.mgmt_port,
            cert_path=self.cert_path,
            key_path=self.key_path,
            on_adopt=self._on_adopt,
            on_reset=self._on_reset,
        )
        self.viewer = ViewerServer(
            self.store,
            self.streams,
            host=settings.viewer_host,
            port=settings.viewer_port,
            advertise_ip=settings.advertise_ip,
            control_connected=lambda: self.control.connected,
        )
        self.display = HdmiDisplay(
            self.store,
            self.streams,
            advertise_ip=settings.advertise_ip,
            control_connected=lambda: self.control.connected,
        ) if settings.display == "hdmi" else None

    def _discovery_packet(self) -> bytes:
        return build_response(
            mac=self.store.mac,
            ip=self.settings.advertise_ip,
            uptime=self.store.uptime,
            adopted=self.store.adopted,
            anonymous_id=str(self.store.state.get("anonymous_id") or ""),
            console_id=str(self.store.state.get("console_id") or ""),
        )

    async def start(self) -> None:
        await self.discovery.start()
        await self.management.start()
        await self.viewer.start()
        if self.display is not None:
            await self.display.start()
        await self.control.start()
        configure = self.store.load_configure()
        if self.store.adopted and configure:
            await self.streams.apply_configure(configure)
        LOG.info(
            "Virtual Viewport ready mac=%s ip=%s adopted=%s",
            self.store.mac,
            self.settings.advertise_ip,
            self.store.adopted,
        )

    async def stop(self) -> None:
        await self.streams.stop()
        await self.control.stop()
        if self.display is not None:
            await self.display.stop()
        await self.viewer.stop()
        await self.management.stop()
        await self.discovery.stop()

    async def _on_adopt(self) -> None:
        self.control.kick()

    async def _on_configure(self, body: dict[str, Any]) -> None:
        from .streams import cameras_from_configure

        if not cameras_from_configure(body):
            try:
                status = await self.control.request("getAllCameraStatus", {})
            except Exception as exc:
                LOG.warning("getAllCameraStatus failed: %s", exc)
            else:
                cameras = status.get("cameras") if isinstance(status, dict) else None
                if isinstance(cameras, list) and cameras:
                    body = dict(body)
                    body["cameras"] = cameras
        await self.streams.apply_configure(body)

    async def _on_reset(self) -> None:
        await self.streams.stop()
        self.store.factory_reset()
        self.control.kick()
