"""Stable device identity and TLS certificate."""

from __future__ import annotations

import datetime
import os
import secrets
import uuid
from pathlib import Path

from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import rsa
from cryptography.x509.oid import NameOID

from .constants import UBIQUITI_OUI


def normalize_mac(mac: str) -> str:
    cleaned = mac.replace(":", "").replace("-", "").strip().upper()
    if len(cleaned) != 12 or any(c not in "0123456789ABCDEF" for c in cleaned):
        raise ValueError(f"Invalid MAC: {mac!r}")
    return cleaned


def mac_bytes(mac: str) -> bytes:
    return bytes.fromhex(normalize_mac(mac))


def generate_mac() -> str:
    tail = secrets.token_bytes(3)
    # Unicast, locally administered bit left clear so the OUI stays Ubiquiti-like.
    raw = bytes([UBIQUITI_OUI[0] & 0xFE]) + UBIQUITI_OUI[1:] + tail
    return raw.hex().upper()


def ensure_certificate(state_dir: Path) -> tuple[Path, Path]:
    state_dir.mkdir(parents=True, exist_ok=True)
    cert_path = state_dir / "device.crt"
    key_path = state_dir / "device.key"
    if _certificate_usable(cert_path, key_path):
        return cert_path, key_path

    key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
    now = datetime.datetime.now(datetime.UTC)
    subject = x509.Name(
        [
            x509.NameAttribute(NameOID.COMMON_NAME, "UI RSA"),
            x509.NameAttribute(NameOID.ORGANIZATION_NAME, "UI"),
        ]
    )
    cert = (
        x509.CertificateBuilder()
        .subject_name(subject)
        .issuer_name(subject)
        .public_key(key.public_key())
        .serial_number(x509.random_serial_number())
        .not_valid_before(now - datetime.timedelta(days=1))
        .not_valid_after(now + datetime.timedelta(days=3650))
        .add_extension(x509.BasicConstraints(ca=False, path_length=None), critical=True)
        .sign(key, hashes.SHA256())
    )
    key_bytes = key.private_bytes(
        encoding=serialization.Encoding.PEM,
        format=serialization.PrivateFormat.TraditionalOpenSSL,
        encryption_algorithm=serialization.NoEncryption(),
    )
    fd = os.open(key_path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(fd, "wb") as handle:
        handle.write(key_bytes)
        handle.flush()
        os.fsync(handle.fileno())
    cert_bytes = cert.public_bytes(serialization.Encoding.PEM)
    fd = os.open(cert_path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o644)
    with os.fdopen(fd, "wb") as handle:
        handle.write(cert_bytes)
        handle.flush()
        os.fsync(handle.fileno())
    return cert_path, key_path


def _certificate_usable(cert_path: Path, key_path: Path) -> bool:
    try:
        cert_bytes = cert_path.read_bytes()
        key_bytes = key_path.read_bytes()
    except OSError:
        return False
    if b"BEGIN CERTIFICATE" not in cert_bytes or b"BEGIN" not in key_bytes:
        return False
    try:
        serialization.load_pem_private_key(key_bytes, password=None)
        x509.load_pem_x509_certificate(cert_bytes)
    except ValueError:
        return False
    return True


def new_anonymous_id() -> str:
    return str(uuid.uuid4())
