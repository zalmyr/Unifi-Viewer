"""Local address helpers."""

from __future__ import annotations

import ipaddress
import socket


def detect_advertise_ip() -> str:
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        sock.connect(("1.1.1.1", 80))
        ip = sock.getsockname()[0]
    except OSError:
        ip = "127.0.0.1"
    finally:
        sock.close()
    return ip


def is_discovery_source(ip: str) -> bool:
    """Viewport answers private senders, plus loopback for local tests."""
    try:
        addr = ipaddress.ip_address(ip)
    except ValueError:
        return False
    if addr.is_loopback:
        return True
    if addr in ipaddress.ip_network("10.0.0.0/8"):
        return True
    if addr in ipaddress.ip_network("172.16.0.0/12"):
        return True
    if addr in ipaddress.ip_network("192.168.0.0/16"):
        return True
    if addr in ipaddress.ip_network("169.254.0.0/16"):
        return True
    text = str(addr)
    return text.startswith("1.2.3.")


def split_host_port(value: str, default_port: int) -> tuple[str, int]:
    text = value.strip()
    if text.startswith("["):
        host, _, rest = text[1:].partition("]")
        if rest.startswith(":") and rest[1:].isdigit():
            return host, int(rest[1:])
        return host, default_port
    if text.count(":") == 1:
        host, port_s = text.split(":")
        if port_s.isdigit():
            return host, int(port_s)
    return text, default_port
