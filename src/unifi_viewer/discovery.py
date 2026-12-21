"""UDP 10001 Ubiquiti v1 discovery responder for UP Viewport."""

from __future__ import annotations

import asyncio
import ipaddress
import logging
import socket
import struct
import uuid
from collections.abc import Callable

from .constants import (
    DEFAULT_CREDENTIALS_BITMAP,
    DEVICE_TYPE,
    DISCOVERY_FW,
    DISCOVERY_MCAST_GROUP,
    SIGNAL_CONSTANT,
    SYSTEM_ID,
    VIEWPORT_GUID,
)
from .identity import mac_bytes
from .net import is_discovery_source

LOG = logging.getLogger(__name__)
_HEADER = struct.Struct(">BBH")
_TLV = struct.Struct(">BH")
PROBE = b"\x01\x00\x00\x00"


def _tlv(kind: int, value: bytes) -> bytes:
    return _TLV.pack(kind, len(value)) + value


def build_response(
    *,
    mac: str,
    ip: str,
    uptime: int,
    adopted: bool,
    anonymous_id: str,
    console_id: str = "",
) -> bytes:
    mac_raw = mac_bytes(mac)
    addr = ipaddress.IPv4Address(ip)
    fields = [
        _tlv(0x01, mac_raw),
        _tlv(0x02, mac_raw + addr.packed),
        _tlv(0x03, DISCOVERY_FW.encode("utf-8")),
        _tlv(0x0A, struct.pack(">I", max(0, min(int(uptime), 0xFFFFFFFF)))),
        _tlv(0x0B, DEVICE_TYPE.encode("utf-8")),
        _tlv(0x0C, DEVICE_TYPE.encode("utf-8")),
        _tlv(0x17, struct.pack(">I", 0 if adopted else 1)),
        _tlv(0x2C, bytes([DEFAULT_CREDENTIALS_BITMAP])),
        _tlv(0x10, struct.pack("<H", SYSTEM_ID)),
        _tlv(0x0F, SIGNAL_CONSTANT),
        _tlv(0x20, anonymous_id.encode("utf-8")),
        _tlv(0x2B, uuid.UUID(VIEWPORT_GUID).bytes),
    ]
    if console_id:
        try:
            fields.append(_tlv(0x26, uuid.UUID(console_id).bytes))
        except ValueError:
            LOG.debug("Skipping controller id TLV; console id is not a UUID")
    payload = b"".join(fields)
    return _HEADER.pack(1, 0, len(payload)) + payload


def parse_tlvs(packet: bytes) -> dict[int, bytes]:
    if len(packet) < 4:
        raise ValueError("short discovery packet")
    version, command, length = _HEADER.unpack_from(packet)
    if version != 1 or command != 0 or len(packet) != 4 + length:
        raise ValueError("not a v1 discovery response")
    offset = 4
    out: dict[int, bytes] = {}
    while offset + 3 <= len(packet):
        kind, size = _TLV.unpack_from(packet, offset)
        offset += 3
        out[kind] = packet[offset : offset + size]
        offset += size
    return out


class DiscoveryProtocol(asyncio.DatagramProtocol):
    def __init__(self, responder: Callable[[], bytes], advertise_ip: str) -> None:
        self._responder = responder
        self._advertise_ip = advertise_ip
        self.transport: asyncio.DatagramTransport | None = None
        self.replies = 0

    def connection_made(self, transport: asyncio.BaseTransport) -> None:
        self.transport = transport  # type: ignore[assignment]

    def datagram_received(self, data: bytes, addr: tuple[str, int]) -> None:
        if self.transport is None:
            return
        if data != PROBE:
            return
        if not is_discovery_source(addr[0]):
            return
        try:
            packet = self._responder()
        except Exception:
            LOG.exception("Failed to build discovery response")
            return
        self.transport.sendto(packet, addr)
        self.replies += 1


class DiscoveryService:
    def __init__(
        self,
        *,
        port: int,
        advertise_ip: str,
        responder: Callable[[], bytes],
        multicast: bool = True,
    ) -> None:
        self.port = port
        self.advertise_ip = advertise_ip
        self.responder = responder
        self.multicast = multicast
        self._transport: asyncio.DatagramTransport | None = None
        self.protocol: DiscoveryProtocol | None = None

    async def start(self) -> None:
        loop = asyncio.get_running_loop()
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        if hasattr(socket, "SO_REUSEPORT"):
            try:
                sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEPORT, 1)
            except OSError:
                pass
        sock.bind(("0.0.0.0", self.port))
        if self.multicast:
            self._join_multicast(sock)
        sock.setblocking(False)
        self._transport, self.protocol = await loop.create_datagram_endpoint(
            lambda: DiscoveryProtocol(self.responder, self.advertise_ip),
            sock=sock,
        )
        LOG.info("Discovery listening on UDP %d as %s", self.port, self.advertise_ip)

    def _join_multicast(self, sock: socket.socket) -> None:
        for iface in (self.advertise_ip, "0.0.0.0"):
            try:
                mreq = socket.inet_aton(DISCOVERY_MCAST_GROUP) + socket.inet_aton(iface)
                sock.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP, mreq)
                return
            except OSError as exc:
                LOG.debug("Multicast join on %s failed: %s", iface, exc)

    async def stop(self) -> None:
        if self._transport is not None:
            self._transport.close()
            self._transport = None
            self.protocol = None
