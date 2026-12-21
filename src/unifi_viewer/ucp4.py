"""UCP4 BINME framing: two records per WebSocket message."""

from __future__ import annotations

import json
import secrets
import struct
import time
import zlib
from dataclasses import dataclass
from typing import Any

MAX_RECORD_BYTES = 2 * 1024 * 1024
_HEADER = struct.Struct(">BBBBI")
_FORMAT_JSON = 1
_FORMAT_STRING = 2
_FORMAT_BUFFER = 3
_FLAG_COMPRESSED = 1


class UCP4Error(ValueError):
    """Malformed or unsupported UCP4 message."""


@dataclass(frozen=True)
class UCP4Message:
    header: dict[str, Any]
    body: dict[str, Any]


def now_ms() -> int:
    return int(time.time() * 1000)


def _encode_json(obj: dict[str, Any]) -> bytes:
    if not isinstance(obj, dict):
        raise UCP4Error("UCP4 record must be a JSON object")
    return json.dumps(obj, ensure_ascii=False, allow_nan=False, separators=(",", ":")).encode("utf-8")


def _decode_json(raw: bytes) -> dict[str, Any]:
    try:
        parsed = json.loads(raw.decode("utf-8"))
    except (UnicodeDecodeError, ValueError) as exc:
        raise UCP4Error(f"Invalid UCP4 JSON: {exc}") from exc
    if not isinstance(parsed, dict):
        raise UCP4Error("UCP4 JSON record must be an object")
    return parsed


def encode_message(header: dict[str, Any], body: dict[str, Any]) -> bytes:
    chunks: list[bytes] = []
    for rec_type, payload in ((1, header), (2, body)):
        raw = _encode_json(payload)
        if len(raw) > MAX_RECORD_BYTES:
            raise UCP4Error("UCP4 record exceeds size limit")
        chunks.append(_HEADER.pack(rec_type, _FORMAT_JSON, 0, 0, len(raw)))
        chunks.append(raw)
    return b"".join(chunks)


def _decode_payload(raw: bytes, fmt: int, flags: int) -> dict[str, Any]:
    if flags == _FLAG_COMPRESSED:
        try:
            raw = zlib.decompress(raw)
        except zlib.error as exc:
            raise UCP4Error(f"Invalid compressed UCP4 record: {exc}") from exc
        if len(raw) > MAX_RECORD_BYTES:
            raise UCP4Error("Decompressed UCP4 record exceeds size limit")
    elif flags != 0:
        raise UCP4Error(f"Unsupported UCP4 flags: {flags}")
    if fmt == _FORMAT_JSON:
        return _decode_json(raw)
    if fmt == _FORMAT_STRING:
        return {"text": raw.decode("utf-8")}
    if fmt == _FORMAT_BUFFER:
        return {"data": raw}
    raise UCP4Error(f"Unsupported UCP4 format: {fmt}")


def decode_message(wire: bytes) -> UCP4Message:
    data = bytes(wire)
    offset = 0
    records: list[dict[str, Any]] = []
    for expected in (1, 2):
        if offset + _HEADER.size > len(data):
            raise UCP4Error("Truncated UCP4 record header")
        rec_type, fmt, flags, reserved, length = _HEADER.unpack_from(data, offset)
        offset += _HEADER.size
        if rec_type != expected:
            raise UCP4Error(f"Expected record type {expected}, got {rec_type}")
        if reserved != 0:
            raise UCP4Error("UCP4 reserved byte must be 0")
        if expected == 1 and fmt != _FORMAT_JSON:
            raise UCP4Error("UCP4 header record must be JSON")
        if length > MAX_RECORD_BYTES or offset + length > len(data):
            raise UCP4Error("Truncated or oversized UCP4 record")
        records.append(_decode_payload(data[offset : offset + length], fmt, flags))
        offset += length
    if offset != len(data):
        raise UCP4Error("Trailing bytes after UCP4 message")
    return UCP4Message(header=records[0], body=records[1])


def make_request(action: str, body: dict[str, Any] | None = None, *, req_id: str | None = None) -> tuple[str, bytes]:
    rid = req_id or secrets.token_hex(16)
    header = {"id": rid, "type": "request", "action": action, "timestamp": now_ms()}
    return rid, encode_message(header, body or {})


def make_response(
    req_id: str,
    body: dict[str, Any] | None = None,
    *,
    error: str | None = None,
    error_code: int = 0,
) -> bytes:
    header = {
        "id": req_id,
        "type": "response",
        "timestamp": now_ms(),
        "error": error,
        "errorCode": error_code,
    }
    return encode_message(header, body or {})
