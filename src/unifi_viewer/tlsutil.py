"""Outbound TLS helpers with SHA-256 pinning."""

from __future__ import annotations

import hashlib
import hmac
import socket
import ssl
from pathlib import Path


def fingerprint_sha256(der: bytes) -> str:
    return hashlib.sha256(der).hexdigest()


def fetch_fingerprint(host: str, port: int, timeout: float = 8.0) -> str:
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    ctx.check_hostname = False
    ctx.verify_mode = ssl.CERT_NONE
    ctx.minimum_version = ssl.TLSVersion.TLSv1_2
    with socket.create_connection((host, port), timeout=timeout) as raw:
        with ctx.wrap_socket(raw, server_hostname=host) as tls:
            der = tls.getpeercert(binary_form=True)
            if not der:
                raise ssl.SSLError("peer presented no certificate")
            return fingerprint_sha256(der)


def client_context(cert_path: Path, key_path: Path) -> ssl.SSLContext:
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    ctx.minimum_version = ssl.TLSVersion.TLSv1_2
    ctx.check_hostname = False
    ctx.verify_mode = ssl.CERT_NONE
    ctx.load_cert_chain(str(cert_path), str(key_path))
    return ctx


def pin_matches(actual: str, expected: str) -> bool:
    return hmac.compare_digest(actual.lower(), expected.lower())
