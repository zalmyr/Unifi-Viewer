"""HTTPS management server on port 8080."""

from __future__ import annotations

import asyncio
import json
import logging
import ssl
from collections.abc import Awaitable, Callable
from pathlib import Path
from typing import Any
from urllib.parse import urlparse

from aiohttp import web

from .constants import DEFAULT_CONTROL_PORT, FIRMWARE_VERSION
from .store import Store

LOG = logging.getLogger(__name__)

OnAdopt = Callable[[], Awaitable[None]]
OnReset = Callable[[], Awaitable[None]]


class ManagementServer:
    def __init__(
        self,
        store: Store,
        *,
        host: str,
        port: int,
        cert_path: Path,
        key_path: Path,
        on_adopt: OnAdopt,
        on_reset: OnReset,
    ) -> None:
        self.store = store
        self.host = host
        self.port = port
        self.cert_path = cert_path
        self.key_path = key_path
        self.on_adopt = on_adopt
        self.on_reset = on_reset
        self._runner: web.AppRunner | None = None

    def _ssl(self) -> ssl.SSLContext:
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.minimum_version = ssl.TLSVersion.TLSv1_2
        ctx.load_cert_chain(str(self.cert_path), str(self.key_path))
        return ctx

    async def start(self) -> None:
        app = web.Application(client_max_size=256 * 1024)
        app.router.add_route("*", "/api/{tail:.*}", self._dispatch)
        self._runner = web.AppRunner(app)
        await self._runner.setup()
        site = web.TCPSite(self._runner, self.host, self.port, ssl_context=self._ssl())
        await site.start()
        LOG.info("Management HTTPS listening on %s:%d", self.host, self.port)

    async def stop(self) -> None:
        if self._runner is not None:
            await self._runner.cleanup()
            self._runner = None

    async def _read_json(self, request: web.Request) -> dict[str, Any] | None:
        if request.can_read_body:
            raw = await request.read()
            if not raw:
                return {}
            try:
                body = json.loads(raw.decode("utf-8"))
            except (UnicodeDecodeError, ValueError):
                return None
            return body if isinstance(body, dict) else None
        return {}

    def _basic_ok(self, request: web.Request) -> bool:
        if request.remote in {"127.0.0.1", "::1"}:
            return True
        auth = request.headers.get("Authorization", "")
        if not auth.startswith("Basic "):
            return False
        import base64

        try:
            decoded = base64.b64decode(auth[6:]).decode("utf-8")
        except (ValueError, UnicodeDecodeError):
            return False
        username, _, password = decoded.partition(":")
        return self.store.credentials_ok(username, password)

    async def _dispatch(self, request: web.Request) -> web.Response:
        path = request.path.rstrip("/") or "/"
        if path.startswith("/api/v2/"):
            if not self._basic_ok(request):
                return web.Response(status=401, text="Unauthorized")
            if path == "/api/v2/status":
                return web.json_response(
                    {
                        "adopted": self.store.adopted,
                        "mac": self.store.mac,
                        "uptime": self.store.uptime,
                    }
                )
            if path == "/api/v2/preferences":
                if request.method == "POST":
                    body = await self._read_json(request) or {}
                    self.store.state["preferences"] = body
                    self.store.save()
                return web.json_response(self.store.state.get("preferences") or {})
            return web.Response(status=404, text="Not Found")

        body = await self._read_json(request)
        if body is None:
            return web.Response(status=400, text="Invalid JSON")
        if not self.store.credentials_ok(body.get("username"), body.get("password")):
            return web.Response(status=401, text="Unauthorized")

        if path == "/api/info":
            return web.json_response(self.store.info())
        if path == "/api/adopt":
            return await self._adopt(request, body)
        if path == "/api/set_inform":
            return await self._set_inform(body)
        if path == "/api/settings":
            return self._settings(body)
        if path == "/api/version":
            return web.json_response(
                {
                    "apk": FIRMWARE_VERSION,
                    "codename": "protectbox",
                    "base": FIRMWARE_VERSION,
                    "incremental": FIRMWARE_VERSION,
                    "version": FIRMWARE_VERSION,
                }
            )
        if path == "/api/services":
            return web.Response(text="{'tv': true}", content_type="application/json")
        if path == "/api/status":
            return web.Response(status=501, text="Not Implemented")
        if path in {"/api/login", "/api/logout", "/api/update_fw"}:
            return web.Response(status=200, text="")
        if path == "/api/reboot":
            return web.Response(text="rebooting now")
        if path == "/api/reset_image":
            await self.on_reset()
            return web.json_response({"status": "performing factory reset"})
        if path == "/api/snapshot":
            return web.Response(status=200, body=b"", content_type="image/png")
        if path in {"/api/support", "/api/anrtrace"}:
            return web.Response(status=200, body=b"", content_type="application/zip")
        if path == "/api/displayPlaybackMeasurements":
            return web.Response(text="Success")
        return web.Response(status=404, text="Not Found")

    async def _adopt(self, request: web.Request, body: dict[str, Any]) -> web.Response:
        hosts = body.get("hosts")
        token = body.get("token")
        if not isinstance(hosts, list) or not hosts or not all(isinstance(h, str) and h for h in hosts):
            return web.Response(status=400, text="hosts required")
        if not isinstance(token, str) or not token:
            return web.Response(status=400, text="token required")

        auth = body.get("auth")
        if isinstance(auth, dict):
            username = auth.get("username")
            old = auth.get("passwordOld")
            new = auth.get("passwordNew")
            if (
                isinstance(username, str)
                and isinstance(old, str)
                and isinstance(new, str)
                and old == self.store.state.get("password")
            ):
                self.store.rotate_credentials(username, new)

        ordered = list(hosts)
        remote = request.remote or ""
        for idx, entry in enumerate(ordered):
            host = entry.split(":")[0]
            if host == remote and idx > 0:
                ordered.insert(0, ordered.pop(idx))
                break

        protocol = body.get("protocol") if isinstance(body.get("protocol"), str) else "wss"
        nvr = body.get("nvr") if isinstance(body.get("nvr"), str) else "UNKNOWN"
        console_id = body.get("consoleId") if isinstance(body.get("consoleId"), str) else ""
        self.store.state.update(
            {
                "hosts": ordered,
                "token": token,
                "protocol": protocol or "wss",
                "nvr": nvr or "UNKNOWN",
                "console_id": console_id or self.store.state.get("console_id") or "",
                "nvr_fingerprint": "",
                "l3_adoption": False,
            }
        )
        self.store.save()
        await self.on_adopt()
        LOG.info("Adoption accepted from %s; waiting for configure", remote)
        return web.Response(text="Success")

    async def _set_inform(self, body: dict[str, Any]) -> web.Response:
        if self.store.adopted:
            return web.Response(status=400, text="This device is already adopted")
        inform_url = body.get("inform_url")
        if not isinstance(inform_url, str) or not inform_url:
            return web.Response(status=400, text="inform_url required")
        parsed = urlparse(inform_url if "://" in inform_url else f"http://{inform_url}")
        host = parsed.hostname
        if not host:
            return web.Response(status=400, text="invalid inform_url")
        self.store.state.update(
            {
                "hosts": [f"{host}:{DEFAULT_CONTROL_PORT}"],
                "protocol": "wss",
                "nvr_fingerprint": "",
                "l3_adoption": True,
            }
        )
        self.store.save()
        await self.on_adopt()
        return web.Response(text="Attempt to connect for 300000 ms")

    def _settings(self, body: dict[str, Any]) -> web.Response:
        device = body.get("device") if isinstance(body.get("device"), dict) else {}
        auth = device.get("auth") if isinstance(device.get("auth"), dict) else None
        if auth:
            username = auth.get("username")
            old = auth.get("passwordOld")
            new = auth.get("passwordNew")
            if (
                isinstance(username, str)
                and isinstance(old, str)
                and isinstance(new, str)
                and old == self.store.state.get("password")
            ):
                self.store.rotate_credentials(username, new)
        if isinstance(device.get("volume"), int):
            self.store.state["volume"] = device["volume"]
            self.store.save()
        return web.Response(status=200, text="")
