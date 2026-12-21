"""Minimal Protect stand-in for adoption and stream tests."""

from __future__ import annotations

import asyncio
import json
import ssl
from pathlib import Path

from aiohttp import web
from websockets.asyncio.server import serve

from unifi_viewer.identity import ensure_certificate
from unifi_viewer.tlsutil import client_context
from unifi_viewer.ubv import FORMAT_VIDEO_KEY, TRACK_H264, annexb_to_length_prefixed, encode_record
from unifi_viewer.ucp4 import decode_message, make_request, make_response


def _sample_h264() -> bytes:
    import shutil
    import subprocess

    ffmpeg = shutil.which("ffmpeg")
    fallback = b"\x00\x00\x00\x01\x67\x42\xc0\x1e\x00\x00\x00\x01\x68\xce\x06\xe2"
    if not ffmpeg:
        return fallback
    proc = subprocess.run(
        [
            ffmpeg,
            "-loglevel",
            "error",
            "-f",
            "lavfi",
            "-i",
            "testsrc=size=640x360:rate=1",
            "-frames:v",
            "1",
            "-c:v",
            "libx264",
            "-pix_fmt",
            "yuv420p",
            "-f",
            "h264",
            "pipe:1",
        ],
        check=False,
        capture_output=True,
    )
    return proc.stdout or fallback


class MockProtect:
    def __init__(self, state_dir: Path, host: str = "127.0.0.1") -> None:
        self.host = host
        self.state_dir = state_dir
        self.cert_path, self.key_path = ensure_certificate(state_dir)
        self.control_port = 0
        self.stream_port = 0
        self.mgmt_seen: list[str] = []
        self.configured = asyncio.Event()
        self.alias_requests: list[dict] = []
        self._control_server = None
        self._stream_server = None
        self._http: web.AppRunner | None = None
        self.token = "adopt-token"
        self.camera_id = "cam-1"
        self.alias = "streamalias1"

    def _ssl(self) -> ssl.SSLContext:
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.minimum_version = ssl.TLSVersion.TLSv1_2
        ctx.load_cert_chain(str(self.cert_path), str(self.key_path))
        return ctx

    async def start(self) -> None:
        self._control_server = await serve(
            self._control,
            self.host,
            0,
            ssl=self._ssl(),
            subprotocols=["ucp4"],
        )
        self.control_port = self._control_server.sockets[0].getsockname()[1]
        self._stream_server = await serve(self._stream, self.host, 0, ssl=self._ssl())
        self.stream_port = self._stream_server.sockets[0].getsockname()[1]

    async def stop(self) -> None:
        if self._control_server is not None:
            self._control_server.close()
            await self._control_server.wait_closed()
        if self._stream_server is not None:
            self._stream_server.close()
            await self._stream_server.wait_closed()

    async def adopt_device(self, device_host: str, device_port: int) -> None:
        ssl_ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
        ssl_ctx.check_hostname = False
        ssl_ctx.verify_mode = ssl.CERT_NONE
        import aiohttp

        timeout = aiohttp.ClientTimeout(total=10)
        async with aiohttp.ClientSession(timeout=timeout) as session:
            info = await session.post(
                f"https://{device_host}:{device_port}/api/info",
                json={"username": "ubnt", "password": "ubnt"},
                ssl=ssl_ctx,
            )
            assert info.status == 200, await info.text()
            body = await info.json()
            assert body["type"] == "UP Viewport"
            adopt = await session.post(
                f"https://{device_host}:{device_port}/api/adopt",
                json={
                    "username": "ubnt",
                    "password": "ubnt",
                    "hosts": [f"{self.host}:{self.control_port}"],
                    "token": self.token,
                    "protocol": "wss",
                    "consoleId": "11111111-1111-1111-1111-111111111111",
                },
                ssl=ssl_ctx,
            )
            text = await adopt.text()
            assert adopt.status == 200, text
            assert text == "Success"

    async def _control(self, ws) -> None:
        headers = ws.request.headers
        assert headers.get("x-type") == "UP Viewport"
        assert headers.get("x-adopted") == "false"
        assert headers.get("x-token") == self.token
        req_id, wire = make_request("configure", {
            "name": "Hall Viewport",
            "streamPort": self.stream_port,
            "streamProtocol": "wss",
            "cameras": [
                {
                    "id": self.camera_id,
                    "name": "Front Door",
                    "videoCodec": "h264",
                    "state": "CONNECTED",
                    "channels": [{"id": 0, "width": 640, "height": 360, "fps": 15, "enabled": True}],
                }
            ],
            "liveview": {"slots": [{"cameras": [self.camera_id], "cycleMode": "off", "cycleInterval": 10}]},
        })
        # First inbound message should be getConsoleInfo.
        raw = await ws.recv()
        msg = decode_message(raw)
        assert msg.header["action"] == "getConsoleInfo"
        await ws.send(make_response(msg.header["id"], {"consoleId": "11111111-1111-1111-1111-111111111111"}))
        await ws.send(wire)
        async for raw in ws:
            msg = decode_message(raw)
            if msg.header.get("type") == "response" and msg.header.get("id") == req_id:
                assert msg.header.get("errorCode") == 0
                self.configured.set()
                continue
            if msg.header.get("type") == "request" and msg.header.get("action") == "getStreamAlias":
                self.alias_requests.append(msg.body)
                await ws.send(make_response(msg.header["id"], {"alias": self.alias}))

    async def _stream(self, ws) -> None:
        assert ws.request.headers.get("playerId")
        annexb = await asyncio.to_thread(_sample_h264)
        payload = annexb_to_length_prefixed(annexb)
        seq = 0
        while True:
            await ws.send(
                encode_record(TRACK_H264, payload, sequence=seq, format_code=FORMAT_VIDEO_KEY, dts=seq * 6000)
            )
            seq += 1
            await asyncio.sleep(0.2)
