"""Pull live camera streams the way a Viewport does: getStreamAlias, then UBV WebSocket."""

from __future__ import annotations

import asyncio
import logging
import shutil
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any
from urllib.parse import urlparse

from websockets.asyncio.client import connect

from .constants import DEFAULT_STREAM_PORT, DEFAULT_STREAM_PROTOCOL
from .control import ControlClient
from .net import split_host_port
from .store import Store
from .tlsutil import client_context
from .ubv import (
    TRACK_H264,
    TRACK_HEVC,
    UbvError,
    length_prefixed_to_annexb,
    parse_record,
)

LOG = logging.getLogger(__name__)


@dataclass
class StreamState:
    camera_id: str
    name: str
    channel: int
    codec: str
    status: str = "idle"
    alias: str = ""
    url: str = ""
    frames: int = 0
    bytes_received: int = 0
    last_error: str = ""
    snapshot: bytes = b""
    annexb: bytearray = field(default_factory=bytearray)


def pick_channel(camera: dict[str, Any]) -> int:
    channels = camera.get("channels")
    if not isinstance(channels, list) or not channels:
        return 0
    enabled: list[tuple[int, int]] = []
    for item in channels:
        if not isinstance(item, dict):
            continue
        if item.get("enabled") is False:
            continue
        channel_id = item.get("id", item.get("channelId", 0))
        try:
            cid = int(channel_id)
        except (TypeError, ValueError):
            continue
        width = int(item.get("width") or 0)
        height = int(item.get("height") or 0)
        enabled.append((width * height if width and height else 10**9, cid))
    if not enabled:
        return 0
    enabled.sort()
    return enabled[0][1]


def cameras_from_configure(configure: dict[str, Any]) -> list[dict[str, Any]]:
    cameras = configure.get("cameras")
    by_id: dict[str, dict[str, Any]] = {}
    if isinstance(cameras, list):
        for camera in cameras:
            if isinstance(camera, dict) and camera.get("id"):
                by_id[str(camera["id"])] = camera
    liveview = configure.get("liveview") if isinstance(configure.get("liveview"), dict) else {}
    slots = liveview.get("slots") if isinstance(liveview.get("slots"), list) else []
    ordered: list[dict[str, Any]] = []
    seen: set[str] = set()
    for slot in slots:
        if not isinstance(slot, dict):
            continue
        ids = slot.get("cameras")
        if not isinstance(ids, list):
            continue
        for camera_id in ids:
            key = str(camera_id)
            if key in seen:
                continue
            seen.add(key)
            ordered.append(by_id.get(key) or {"id": key, "name": key, "channels": []})
    if not ordered:
        ordered = list(by_id.values())
    return ordered


class StreamManager:
    def __init__(
        self,
        store: Store,
        control: ControlClient,
        *,
        cert_path: Path,
        key_path: Path,
    ) -> None:
        self.store = store
        self.control = control
        self.cert_path = cert_path
        self.key_path = key_path
        self.streams: dict[str, StreamState] = {}
        self._tasks: dict[str, asyncio.Task[None]] = {}
        self._ffmpeg = shutil.which("ffmpeg")

    def status(self) -> list[dict[str, Any]]:
        return [
            {
                "cameraId": item.camera_id,
                "name": item.name,
                "channel": item.channel,
                "codec": item.codec,
                "status": item.status,
                "frames": item.frames,
                "bytes": item.bytes_received,
                "error": item.last_error,
                "hasSnapshot": bool(item.snapshot),
            }
            for item in self.streams.values()
        ]

    async def apply_configure(self, configure: dict[str, Any]) -> None:
        wanted = cameras_from_configure(configure)
        wanted_ids = {str(camera.get("id")) for camera in wanted}
        for camera_id in list(self._tasks):
            if camera_id not in wanted_ids:
                self._tasks[camera_id].cancel()
                self._tasks.pop(camera_id, None)
                self.streams.pop(camera_id, None)
        for camera in wanted:
            camera_id = str(camera.get("id"))
            state = StreamState(
                camera_id=camera_id,
                name=str(camera.get("name") or camera_id),
                channel=pick_channel(camera),
                codec=str(camera.get("videoCodec") or "h264"),
            )
            self.streams[camera_id] = state
            existing = self._tasks.get(camera_id)
            if existing is not None:
                existing.cancel()
            self._tasks[camera_id] = asyncio.create_task(self._run_camera(state), name=f"stream-{camera_id}")

    async def stop(self) -> None:
        for task in self._tasks.values():
            task.cancel()
        if self._tasks:
            await asyncio.gather(*self._tasks.values(), return_exceptions=True)
        self._tasks.clear()

    def _stream_url(self, alias_body: dict[str, Any]) -> str:
        url = alias_body.get("url")
        if isinstance(url, str) and url:
            return url
        alias = alias_body.get("alias")
        if not isinstance(alias, str) or not alias:
            raise RuntimeError("getStreamAlias returned neither url nor alias")
        hosts = self.store.state.get("hosts") or []
        if not hosts:
            raise RuntimeError("no adoption host for stream URL")
        host, _ = split_host_port(str(hosts[0]), 7442)
        protocol = str(self.store.state.get("stream_protocol") or DEFAULT_STREAM_PROTOCOL)
        port = int(self.store.state.get("stream_port") or DEFAULT_STREAM_PORT)
        return f"{protocol}://{host}:{port}/{alias}?type=ubv"

    async def _run_camera(self, state: StreamState) -> None:
        attempt = 0
        while True:
            try:
                state.status = "requesting"
                body = await self.control.request(
                    "getStreamAlias",
                    {"camera": state.camera_id, "channel": state.channel, "type": "ubv"},
                )
                state.alias = str(body.get("alias") or "")
                state.url = self._stream_url(body)
                state.status = "connecting"
                await self._consume(state)
                attempt = 0
            except asyncio.CancelledError:
                state.status = "stopped"
                raise
            except Exception as exc:
                state.status = "error"
                state.last_error = str(exc)
                LOG.warning("Stream %s failed: %s", state.camera_id, exc)
                delay = min(1000 * (2**attempt), 8000) / 1000
                attempt += 1
                await asyncio.sleep(delay)

    async def _consume(self, state: StreamState) -> None:
        ssl_ctx = client_context(self.cert_path, self.key_path)
        parsed = urlparse(state.url)
        use_ssl = parsed.scheme == "wss"
        headers = {"playerId": str(self.store.state.get("player_id") or "")}
        async with connect(
            state.url,
            additional_headers=headers,
            ssl=ssl_ctx if use_ssl else None,
            ping_interval=15,
            ping_timeout=15,
            max_size=8 * 1024 * 1024,
            open_timeout=10,
        ) as ws:
            state.status = "live"
            state.last_error = ""
            buffer = bytearray()
            async for message in ws:
                if isinstance(message, str):
                    continue
                state.bytes_received += len(message)
                buffer += message
                buffer = await self._drain(state, buffer)

    async def _drain(self, state: StreamState, buffer: bytearray) -> bytearray:
        offset = 0
        data = bytes(buffer)
        while offset < len(data):
            if data[offset] != 0xA0:
                # Not a UBV record boundary we understand yet; keep a short tail.
                break
            try:
                record, next_offset = parse_record(data, offset)
            except UbvError:
                break
            offset = next_offset
            if record.track in {TRACK_H264, TRACK_HEVC}:
                state.frames += 1
                annexb = length_prefixed_to_annexb(record.payload)
                state.annexb += annexb
                if record.keyframe and len(state.annexb) > 0:
                    snapshot = await self._snapshot(state)
                    if snapshot:
                        state.snapshot = snapshot
                        state.annexb.clear()
                    elif len(state.annexb) > 2_000_000:
                        state.annexb.clear()
        return bytearray(data[offset:])

    async def _snapshot(self, state: StreamState) -> bytes:
        if not self._ffmpeg or not state.annexb:
            return b""
        fmt = "hevc" if state.codec == "h265" or "265" in state.codec else "h264"
        proc = await asyncio.create_subprocess_exec(
            self._ffmpeg,
            "-loglevel",
            "error",
            "-f",
            fmt,
            "-i",
            "pipe:0",
            "-frames:v",
            "1",
            "-f",
            "image2",
            "-vcodec",
            "mjpeg",
            "pipe:1",
            stdin=asyncio.subprocess.PIPE,
            stdout=asyncio.subprocess.PIPE,
            stderr=asyncio.subprocess.PIPE,
        )
        try:
            stdout, _ = await asyncio.wait_for(proc.communicate(bytes(state.annexb)), timeout=4)
        except TimeoutError:
            proc.kill()
            await proc.wait()
            return b""
        if proc.returncode == 0 and stdout.startswith(b"\xff\xd8"):
            return stdout
        return b""
