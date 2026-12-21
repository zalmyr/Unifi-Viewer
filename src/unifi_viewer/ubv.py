"""UBV record parser used by Viewport live streams and Protect recordings.

Layout (big-endian), from public reverse-engineering of .ubv files:
  magic 0xA0 | track u16 | checksum | format u16 | sequence u16
  optional extended header fields selected by format flags
  payload size u32 | payload | pad to 4 bytes | back_size u32
"""

from __future__ import annotations

import struct
from dataclasses import dataclass

MAGIC = 0xA0
TRACK_H264 = 0x0007
TRACK_AAC = 0x03E8
TRACK_HEVC = 0x03EB
TRACK_CLOCK = 0xDA7E
TRACK_PARTITION = 0x0009
TRACK_SKIP = 0x0006
TRACK_INDEX = 0x000A

# Keyframe + extended + 64-bit DTS + sample-rate flag + always-on bits, 90 kHz video.
FORMAT_VIDEO_KEY = 0xED0C
FORMAT_VIDEO_DELTA = 0xCD0C
FORMAT_AUDIO = 0xFD06
FORMAT_UNTIMED = 0xF100


class UbvError(ValueError):
    """Malformed UBV record."""


@dataclass(frozen=True)
class UbvRecord:
    track: int
    format_code: int
    sequence: int
    keyframe: bool
    dts: int | None
    payload: bytes
    size: int


def checksum(track: int) -> int:
    return MAGIC ^ ((track >> 8) & 0xFF) ^ (track & 0xFF)


def _clock_index(format_code: int) -> int:
    return format_code & 0x0F


def _extended(format_code: int) -> bool:
    return bool(format_code & 0x8000)


def _has_64bit_dts(format_code: int) -> bool:
    return bool(format_code & 0x0400)


def _has_cts_field(format_code: int) -> bool:
    # CTS adds bytes only when the 64-bit DTS flag is clear.
    return bool(format_code & 0x1000) and not _has_64bit_dts(format_code)


def encode_record(
    track: int,
    payload: bytes,
    *,
    sequence: int = 0,
    format_code: int = FORMAT_VIDEO_KEY,
    dts: int = 0,
) -> bytes:
    header = bytes([MAGIC, (track >> 8) & 0xFF, track & 0xFF, checksum(track)])
    header += struct.pack(">HH", format_code, sequence & 0xFFFF)
    if format_code == FORMAT_UNTIMED:
        body = header + struct.pack(">I", len(payload)) + payload
    else:
        ext = b""
        if _extended(format_code) and _clock_index(format_code) == 1:
            ext += struct.pack(">I", 90000)
        if _extended(format_code):
            if _has_64bit_dts(format_code):
                ext += struct.pack(">Q", dts)
            else:
                ext += struct.pack(">I", dts & 0xFFFFFFFF)
            if _has_cts_field(format_code):
                ext += struct.pack(">I", 0)
        body = header + ext + struct.pack(">I", len(payload)) + payload
    pad = (4 - (len(body) % 4)) % 4
    body += b"\x00" * pad
    back = len(body)
    return body + struct.pack(">I", back)


def parse_record(buf: bytes, offset: int = 0) -> tuple[UbvRecord, int]:
    if offset + 8 > len(buf):
        raise UbvError("truncated UBV header")
    if buf[offset] != MAGIC:
        raise UbvError(f"bad UBV magic {buf[offset]:02x}")
    track = struct.unpack_from(">H", buf, offset + 1)[0]
    if buf[offset + 3] != checksum(track):
        raise UbvError("bad UBV checksum")
    format_code, sequence = struct.unpack_from(">HH", buf, offset + 4)
    cursor = offset + 8
    dts: int | None = None
    if format_code == FORMAT_UNTIMED:
        if cursor + 4 > len(buf):
            raise UbvError("truncated untimed size")
        size = struct.unpack_from(">I", buf, cursor)[0]
        cursor += 4
    else:
        if _extended(format_code) and _clock_index(format_code) == 1:
            cursor += 4
        if _extended(format_code):
            if _has_64bit_dts(format_code):
                if cursor + 8 > len(buf):
                    raise UbvError("truncated DTS")
                dts = struct.unpack_from(">Q", buf, cursor)[0]
                cursor += 8
            else:
                if cursor + 4 > len(buf):
                    raise UbvError("truncated DTS")
                dts = struct.unpack_from(">I", buf, cursor)[0]
                cursor += 4
            if _has_cts_field(format_code):
                cursor += 4
        if cursor + 4 > len(buf):
            raise UbvError("truncated payload size")
        size = struct.unpack_from(">I", buf, cursor)[0]
        cursor += 4
    if size > 8 * 1024 * 1024:
        raise UbvError("UBV payload too large")
    payload_end = cursor + size
    if payload_end > len(buf):
        raise UbvError("truncated UBV payload")
    payload = bytes(buf[cursor:payload_end])
    padded = payload_end + ((4 - ((payload_end - offset) % 4)) % 4)
    if padded + 4 > len(buf):
        raise UbvError("truncated UBV trailer")
    back = struct.unpack_from(">I", buf, padded)[0]
    record_end = padded + 4
    if back != padded - offset:
        raise UbvError("UBV back_size mismatch")
    keyframe = bool(format_code & 0x2000) if format_code != FORMAT_UNTIMED else False
    return (
        UbvRecord(
            track=track,
            format_code=format_code,
            sequence=sequence,
            keyframe=keyframe,
            dts=dts,
            payload=payload,
            size=record_end - offset,
        ),
        record_end,
    )


def iter_records(buf: bytes) -> list[UbvRecord]:
    records: list[UbvRecord] = []
    offset = 0
    while offset < len(buf):
        if buf[offset] == 0:
            break
        record, offset = parse_record(buf, offset)
        records.append(record)
    return records


def length_prefixed_to_annexb(payload: bytes) -> bytes:
    """Convert length-prefixed NAL units to Annex-B start codes."""
    out = bytearray()
    offset = 0
    while offset + 4 <= len(payload):
        size = struct.unpack_from(">I", payload, offset)[0]
        offset += 4
        if size <= 0 or offset + size > len(payload):
            # Already Annex-B, or a raw access unit.
            if payload.startswith(b"\x00\x00\x00\x01") or payload.startswith(b"\x00\x00\x01"):
                return payload
            return payload
        out += b"\x00\x00\x00\x01"
        out += payload[offset : offset + size]
        offset += size
    return bytes(out) if out else payload


def annexb_to_length_prefixed(annexb: bytes) -> bytes:
    nals: list[bytes] = []
    data = annexb
    starts: list[int] = []
    i = 0
    while i + 3 <= len(data):
        if data[i : i + 4] == b"\x00\x00\x00\x01":
            starts.append(i + 4)
            i += 4
        elif data[i : i + 3] == b"\x00\x00\x01":
            starts.append(i + 3)
            i += 3
        else:
            i += 1
    if not starts:
        return struct.pack(">I", len(annexb)) + annexb
    bounds = starts + [len(data)]
    for idx, start in enumerate(starts):
        end = bounds[idx + 1]
        # Trim the next start code from the end of this NAL.
        nal_end = end
        if idx + 1 < len(starts):
            next_start = starts[idx + 1]
            nal_end = next_start - (4 if data[next_start - 4 : next_start] == b"\x00\x00\x00\x01" else 3)
        nal = data[start:nal_end]
        if nal:
            nals.append(nal)
    return b"".join(struct.pack(">I", len(nal)) + nal for nal in nals)
