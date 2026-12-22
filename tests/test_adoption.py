import asyncio
import socket
from pathlib import Path

import pytest

from unifi_viewer.app import Settings, ViewportApp
from unifi_viewer.discovery import PROBE, parse_tlvs

from mock_protect import MockProtect


def _free_port(sock_type: int) -> int:
    family = socket.AF_INET
    with socket.socket(family, sock_type) as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


@pytest.mark.asyncio
async def test_discovery_adopt_configure_and_stream(tmp_path: Path):
    protect = MockProtect(tmp_path / "protect")
    await protect.start()
    mgmt_port = _free_port(socket.SOCK_STREAM)
    viewer_port = _free_port(socket.SOCK_STREAM)
    discovery_port = _free_port(socket.SOCK_DGRAM)
    app = ViewportApp(
        Settings(
            state_dir=tmp_path / "viewport",
            advertise_ip="127.0.0.1",
            mac="7483C2AABBCC",
            mgmt_host="127.0.0.1",
            mgmt_port=mgmt_port,
            discovery_port=discovery_port,
            viewer_host="127.0.0.1",
            viewer_port=viewer_port,
            discovery_multicast=False,
        )
    )
    await app.start()
    try:
        loop = asyncio.get_running_loop()
        reply = loop.create_future()

        class Probe(asyncio.DatagramProtocol):
            def datagram_received(self, data, addr):
                if not reply.done():
                    reply.set_result(data)

        transport, _ = await loop.create_datagram_endpoint(Probe, remote_addr=("127.0.0.1", discovery_port))
        transport.sendto(PROBE)
        packet = await asyncio.wait_for(reply, 3)
        transport.close()
        tlvs = parse_tlvs(packet)
        assert tlvs[0x0B] == b"UP Viewport"
        assert tlvs[0x17] == (1).to_bytes(4, "big")

        await protect.adopt_device("127.0.0.1", mgmt_port)
        await asyncio.wait_for(protect.configured.wait(), 8)
        assert app.store.adopted
        assert app.store.state["name"] == "Hall Viewport"

        deadline = asyncio.get_running_loop().time() + 6
        while asyncio.get_running_loop().time() < deadline:
            state = app.streams.streams.get(protect.camera_id)
            if state and state.snapshot.startswith(b"\xff\xd8"):
                break
            await asyncio.sleep(0.1)
        state = app.streams.streams.get(protect.camera_id)
        assert state is not None
        assert state.frames >= 1
        assert state.snapshot.startswith(b"\xff\xd8")
        assert protect.alias_requests
        assert protect.alias_requests[0]["type"] == "ubv"

        import aiohttp

        async with aiohttp.ClientSession() as session:
            status = await session.get(f"http://127.0.0.1:{viewer_port}/api/status")
            body = await status.json()
            assert body["adopted"] is True
            page = await session.get(f"http://127.0.0.1:{viewer_port}/")
            assert page.status == 200
            assert "UniFi Viewer" in await page.text()
    finally:
        await app.stop()
        await protect.stop()
