import uuid

from unifi_viewer.constants import SYSTEM_ID, VIEWPORT_GUID
from unifi_viewer.discovery import PROBE, build_response, parse_tlvs
from unifi_viewer.ubv import (
    FORMAT_VIDEO_KEY,
    TRACK_H264,
    annexb_to_length_prefixed,
    encode_record,
    iter_records,
    length_prefixed_to_annexb,
    parse_record,
)
from unifi_viewer.ucp4 import decode_message, encode_message, make_request, make_response


def test_ucp4_roundtrip():
    req_id, wire = make_request("getConsoleInfo", {"x": 1}, req_id="abc")
    msg = decode_message(wire)
    assert req_id == "abc"
    assert msg.header["action"] == "getConsoleInfo"
    assert msg.header["type"] == "request"
    assert msg.body == {"x": 1}
    reply = decode_message(make_response("abc", {"consoleId": "c1"}))
    assert reply.header["type"] == "response"
    assert reply.header["errorCode"] == 0
    assert reply.body["consoleId"] == "c1"
    assert decode_message(encode_message({"id": "1"}, {})).header["id"] == "1"


def test_discovery_response_matches_viewport_tlvs():
    packet = build_response(
        mac="7483C2AABBCC",
        ip="192.168.1.40",
        uptime=12,
        adopted=False,
        anonymous_id="anon-1",
    )
    assert packet[:2] == b"\x01\x00"
    tlvs = parse_tlvs(packet)
    assert tlvs[0x01] == bytes.fromhex("7483C2AABBCC")
    assert tlvs[0x0B] == b"UP Viewport"
    assert tlvs[0x0C] == b"UP Viewport"
    assert tlvs[0x10] == SYSTEM_ID.to_bytes(2, "little")
    assert tlvs[0x17] == (1).to_bytes(4, "big")
    assert tlvs[0x2B] == uuid.UUID(VIEWPORT_GUID).bytes
    assert tlvs[0x2C] == b"\x03"
    assert 0x2F not in tlvs
    adopted = parse_tlvs(
        build_response(
            mac="7483C2AABBCC",
            ip="192.168.1.40",
            uptime=12,
            adopted=True,
            anonymous_id="anon-1",
            console_id="1385fe74-06ad-496f-933e-c1785e3d7947",
        )
    )
    assert adopted[0x17] == (0).to_bytes(4, "big")
    assert 0x26 in adopted
    assert PROBE == b"\x01\x00\x00\x00"


def test_ubv_record_roundtrip():
    annexb = b"\x00\x00\x00\x01\x67\x42\x00\x00\x00\x01\x68\xce"
    payload = annexb_to_length_prefixed(annexb)
    record = encode_record(TRACK_H264, payload, sequence=3, format_code=FORMAT_VIDEO_KEY, dts=9000)
    parsed, end = parse_record(record)
    assert end == len(record)
    assert parsed.track == TRACK_H264
    assert parsed.sequence == 3
    assert parsed.keyframe
    assert parsed.dts == 9000
    assert length_prefixed_to_annexb(parsed.payload).startswith(b"\x00\x00\x00\x01")
    assert len(iter_records(record + record)) == 2
