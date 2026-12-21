"""Device-initiated UCP4 control channel."""

from __future__ import annotations

import asyncio
import logging
import ssl
from collections.abc import Awaitable, Callable
from pathlib import Path
from typing import Any
from urllib.parse import urlparse

import websockets
from websockets.asyncio.client import connect

from .constants import (
    DEFAULT_CONTROL_PORT,
    DEVICE_TYPE,
    FIRMWARE_VERSION,
    VIEWPORT_GUID,
)
from .net import split_host_port
from .store import Store
from .tlsutil import client_context, fetch_fingerprint, pin_matches
from .ucp4 import UCP4Error, decode_message, make_request, make_response

LOG = logging.getLogger(__name__)

OnConfigure = Callable[[dict[str, Any]], Awaitable[None]]
OnReset = Callable[[], Awaitable[None]]


class ControlClient:
    def __init__(
        self,
        store: Store,
        *,
        advertise_ip: str,
        cert_path: Path,
        key_path: Path,
        on_configure: OnConfigure,
        on_reset: OnReset,
    ) -> None:
        self.store = store
        self.advertise_ip = advertise_ip
        self.cert_path = cert_path
        self.key_path = key_path
        self.on_configure = on_configure
        self.on_reset = on_reset
        self.connected = False
        self.last_error: str | None = None
        self._ws: Any = None
        self._task: asyncio.Task[None] | None = None
        self._wake = asyncio.Event()
        self._pending: dict[str, asyncio.Future[dict[str, Any]]] = {}
        self._stop = False
        self._generation = 0

    def headers(self) -> dict[str, str]:
        token = str(self.store.state.get("token") or "")
        headers = {
            "x-mode": "0",
            "x-type": DEVICE_TYPE,
            "x-ident": self.store.mac,
            "x-ip": self.advertise_ip,
            "x-device-id": str(self.store.state.get("anonymous_id") or ""),
            "x-version": f"v{FIRMWARE_VERSION}",
            "x-adopted": "true" if self.store.adopted else "false",
            "x-token": token,
            "x-guid": VIEWPORT_GUID,
        }
        return headers

    def kick(self) -> None:
        self._generation += 1
        self._wake.set()
        ws = self._ws
        if ws is not None:
            asyncio.create_task(self._close_ws(ws))

    async def _close_ws(self, ws: Any) -> None:
        try:
            await ws.close()
        except Exception:
            pass

    async def start(self) -> None:
        self._stop = False
        if self._task is None or self._task.done():
            self._task = asyncio.create_task(self._run(), name="viewport-control")

    async def stop(self) -> None:
        self._stop = True
        self._wake.set()
        if self._ws is not None:
            await self._close_ws(self._ws)
        if self._task is not None:
            self._task.cancel()
            try:
                await self._task
            except asyncio.CancelledError:
                pass
            self._task = None

    async def request(self, action: str, body: dict[str, Any] | None = None, timeout: float = 10.0) -> dict[str, Any]:
        ws = self._ws
        if ws is None:
            raise ConnectionError("control channel is not connected")
        req_id, wire = make_request(action, body or {})
        loop = asyncio.get_running_loop()
        fut: asyncio.Future[dict[str, Any]] = loop.create_future()
        self._pending[req_id] = fut
        await ws.send(wire)
        try:
            return await asyncio.wait_for(fut, timeout)
        finally:
            self._pending.pop(req_id, None)

    def _targets(self) -> list[tuple[str, int, str]]:
        protocol = str(self.store.state.get("protocol") or "wss")
        hosts = self.store.state.get("hosts") or []
        out: list[tuple[str, int, str]] = []
        for entry in hosts:
            if not isinstance(entry, str):
                continue
            host, port = split_host_port(entry, DEFAULT_CONTROL_PORT)
            out.append((host, port, protocol))
        return out

    async def _run(self) -> None:
        while not self._stop:
            targets = self._targets()
            if not targets:
                self._wake.clear()
                try:
                    await asyncio.wait_for(self._wake.wait(), timeout=5)
                except TimeoutError:
                    pass
                continue
            generation = self._generation
            connected_any = False
            for host, port, protocol in targets:
                if self._stop or generation != self._generation:
                    break
                try:
                    await self._session(host, port, protocol, generation)
                    connected_any = True
                    break
                except asyncio.CancelledError:
                    raise
                except Exception as exc:
                    self.last_error = str(exc)
                    self.connected = False
                    LOG.warning("Control connection to %s:%d failed: %s", host, port, exc)
            if generation != self._generation:
                continue
            await asyncio.sleep(5 if not connected_any else 1)

    async def _session(self, host: str, port: int, protocol: str, generation: int) -> None:
        expected = str(self.store.state.get("nvr_fingerprint") or "")
        actual = await asyncio.to_thread(fetch_fingerprint, host, port)
        if expected:
            if not pin_matches(actual, expected):
                raise ssl.SSLError("NVR certificate pin mismatch")
        else:
            self.store.state["nvr_fingerprint"] = actual
            self.store.save()
            LOG.info("Pinned NVR certificate for %s:%d", host, port)

        url = f"{protocol}://{host}:{port}"
        ssl_ctx = client_context(self.cert_path, self.key_path)
        async with connect(
            url,
            additional_headers=self.headers(),
            subprotocols=["ucp4"],
            ssl=ssl_ctx,
            ping_interval=15,
            ping_timeout=15,
            max_size=4 * 1024 * 1024,
            open_timeout=10,
        ) as ws:
            if generation != self._generation:
                return
            self._ws = ws
            self.connected = True
            self.last_error = None
            LOG.info("Control channel connected to %s (adopted=%s)", url, self.store.adopted)
            reader = asyncio.create_task(self._read_loop(ws, generation), name="viewport-control-read")
            try:
                try:
                    info = await self.request("getConsoleInfo", {})
                    console_id = info.get("consoleId")
                    if isinstance(console_id, str) and console_id:
                        self.store.state["console_id"] = console_id
                        self.store.save()
                except Exception as exc:
                    LOG.warning("getConsoleInfo failed: %s", exc)
                await reader
            finally:
                if not reader.done():
                    reader.cancel()
                    try:
                        await reader
                    except asyncio.CancelledError:
                        pass
                self.connected = False
                if self._ws is ws:
                    self._ws = None
                for fut in self._pending.values():
                    if not fut.done():
                        fut.set_exception(ConnectionError("control channel closed"))
                self._pending.clear()

    async def _read_loop(self, ws: Any, generation: int) -> None:
        async for message in ws:
            if generation != self._generation:
                break
            if isinstance(message, str):
                await ws.close(code=1003)
                raise UCP4Error("text frame on UCP4 socket")
            asyncio.create_task(self._handle(ws, message))

    async def _handle(self, ws: Any, message: bytes) -> None:
        msg = decode_message(message)
        header = msg.header
        body = msg.body
        kind = header.get("type")
        if kind == "response":
            req_id = str(header.get("id") or "")
            fut = self._pending.get(req_id)
            if fut is not None and not fut.done():
                if header.get("errorCode") not in (0, None):
                    fut.set_exception(RuntimeError(str(header.get("error") or "UCP4 error")))
                else:
                    fut.set_result(body)
            return
        if kind == "event":
            return
        if kind != "request":
            return
        action = str(header.get("action") or "")
        req_id = str(header.get("id") or "")
        try:
            reply = await self._dispatch(action, body)
            await ws.send(make_response(req_id, reply))
        except Exception as exc:
            LOG.warning("Control action %s failed: %s", action, exc)
            await ws.send(make_response(req_id, {}, error=str(exc), error_code=1))

    async def _dispatch(self, action: str, body: dict[str, Any]) -> dict[str, Any]:
        if action == "configure":
            self.store.save_configure(body)
            if isinstance(body.get("streamPort"), int):
                self.store.state["stream_port"] = body["streamPort"]
            if isinstance(body.get("streamProtocol"), str) and body["streamProtocol"]:
                self.store.state["stream_protocol"] = body["streamProtocol"]
            if isinstance(body.get("name"), str) and body["name"]:
                self.store.state["name"] = body["name"]
            if isinstance(body.get("lastUpdateId"), str):
                self.store.state["last_update_id"] = body["lastUpdateId"]
            self.store.state["adopted"] = True
            self.store.save()
            await self.on_configure(body)
            LOG.info("Viewport adopted after configure")
            return {}
        if action == "getInfo":
            return self.store.info()
        if action == "networkStatus":
            return {"linkSpeedMbps": 1000}
        if action == "changeUserPassword":
            username = body.get("username")
            new = body.get("passwordNew")
            if isinstance(username, str) and isinstance(new, str) and new:
                self.store.rotate_credentials(username, new)
            return {}
        if action == "setVolume":
            if isinstance(body.get("volume"), int):
                self.store.state["volume"] = body["volume"]
                self.store.save()
            return {}
        if action == "getPreferences":
            prefs = self.store.state.get("preferences")
            return prefs if isinstance(prefs, dict) else {}
        if action == "setPreferences":
            self.store.state["preferences"] = body
            self.store.save()
            return body
        if action in {"updateFirmware", "updateSoftware", "getSupportInfo", "enableUpdatesChannel"}:
            return {}
        if action == "reboot":
            asyncio.create_task(self._delayed_kick())
            return {}
        if action == "factoryReset":
            asyncio.create_task(self._delayed_reset())
            return {}
        LOG.info("Ignoring unsupported control action %s", action)
        return {}

    async def _delayed_kick(self) -> None:
        await asyncio.sleep(1)
        self.kick()

    async def _delayed_reset(self) -> None:
        await asyncio.sleep(1)
        await self.on_reset()


def host_from_url(url: str) -> str:
    return urlparse(url).hostname or ""
