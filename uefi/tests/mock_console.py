"""Stand-in Protect console for QEMU tests: adopts the viewer, then serves moving H.264/H.265 cameras.
usage: mock_console.py WORKDIR [--no-adopt] [--seconds N] [--cams N] [--push URI [--push-http]]"""
import argparse, asyncio, json, ssl, subprocess, sys, time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE.parent.parent / "src"), str(HERE)]
import aiohttp
from page import page
from websockets.asyncio.server import serve
from unifi_viewer.identity import ensure_certificate
from unifi_viewer.ubv import annexb_to_length_prefixed, encode_record
from unifi_viewer.ucp4 import decode_message, make_request, make_response

ap = argparse.ArgumentParser()
ap.add_argument("dir"); ap.add_argument("--no-adopt", action="store_true"); ap.add_argument("--seconds", type=int, default=30); ap.add_argument("--cams", type=int, default=4)
ap.add_argument("--push", help="send this firmware link once, as Protect's update button does"); ap.add_argument("--push-http", action="store_true", help="over port 8080 instead of the control channel")
ap.add_argument("--img", help="the stick image, to add the settings page's status to the result")
a = ap.parse_args(); D = Path(a.dir); D.mkdir(exist_ok=True)
CAMS = [("cam-1", "Front Door", "h264", "640x360"), ("cam-2", "Driveway", "h265", "640x360"), ("cam-3", "Back Yard", "h264", "1280x720"), ("cam-4", "Lobby", "h264", "640x480")][: a.cams]
log = {"control": [], "alias": [], "streams": [], "configured": 0}


def video(cid, codec, size):
    out = D / f"{cid}.{codec}"
    if not out.exists():
        enc = ["libx264", "-profile:v", "high"] if codec == "h264" else ["libx265", "-x265-params", "log-level=none:keyint=30:bframes=0"]
        subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-f", "lavfi", "-i", f"testsrc2=size={size}:rate=15", "-t", "6", "-pix_fmt", "yuv420p", "-c:v", *enc, "-preset", "fast", "-g", "30", "-bf", "0", "-b:v", "1M", "-f", "h264" if codec == "h264" else "hevc", str(out)], check=True)
    raw, aus, cur, started = out.read_bytes(), [], b"", False
    parts = raw.replace(b"\0\0\0\1", b"\0\0\1").split(b"\0\0\1")[1:]
    for n in parts:                                       # group NAL units into frames
        t = n[0] & 31 if codec == "h264" else n[0] >> 1 & 63
        vcl = t < 6 if codec == "h264" else t < 32
        first = vcl and (n[1] & 128 if codec == "h264" else n[2] & 128)
        if started and (first or not vcl): aus.append(cur); cur, started = b"", False
        cur += b"\0\0\0\1" + n; started |= vcl
    aus.append(cur)
    return [annexb_to_length_prefixed(x) for x in aus]


async def main():
    vids = {c[0]: video(c[0], c[2], c[3]) for c in CAMS}
    crt, key = ensure_certificate(D / "id")
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER); ctx.load_cert_chain(crt, key)

    async def control(ws):
        h = ws.request.headers; log["control"].append({k: h.get(k) for k in ("x-type", "x-ident", "x-adopted", "x-token", "x-device-id", "x-ip", "x-version")})
        m = decode_message(await ws.recv()); assert m.header["action"] == "getConsoleInfo"
        await ws.send(make_response(m.header["id"], {"consoleId": "11111111-1111-1111-1111-111111111111"}))
        _, w = make_request("configure", {"name": "Hall Viewport", "streamPort": 17446, "streamProtocol": "wss",
            "cameras": [{"id": i, "name": n, "videoCodec": c, "state": "CONNECTED", "channels": [{"id": 0, "width": int(s.split("x")[0]), "height": int(s.split("x")[1]), "fps": 15, "enabled": True}]} for i, n, c, s in CAMS],
            "liveview": {"slots": [{"cameras": [c[0]], "cycleMode": "off", "cycleInterval": 10} for c in CAMS]}})
        await ws.send(w)
        if a.push and not a.push_http and len(log["control"]) == 1: await ws.send(make_request("updateFirmware", {"uri": a.push})[1])
        async for raw in ws:
            m = decode_message(raw)
            if m.header["type"] == "response": log["configured"] += 1
            elif m.header["action"] == "getStreamAlias": log["alias"].append(m.body); await ws.send(make_response(m.header["id"], {"alias": "alias-" + m.body["camera"]}))

    async def stream(ws):
        cid = ws.request.path.split("?")[0][7:]; log["streams"].append([cid, ws.request.headers.get("playerId")]); aus = vids[cid]; codec = {c[0]: c[2] for c in CAMS}[cid]; i = 0; t0 = time.time()
        while True:
            k = i % len(aus)
            await ws.send(encode_record(7 if codec == "h264" else 0x3EB, aus[k], sequence=i, format_code=0xED0C if k % 30 == 0 else 0xCD0C, dts=i * 6000)); i += 1
            await asyncio.sleep(max(0, t0 + i / 15 - time.time()))

    async with serve(control, "0.0.0.0", 17442, ssl=ctx, subprotocols=["ucp4"]), serve(stream, "0.0.0.0", 17446, ssl=ctx):
        if not a.no_adopt:
            async with aiohttp.ClientSession(timeout=aiohttp.ClientTimeout(total=20)) as s:
                u = "https://127.0.0.1:18080/api/"; cr = {"username": "ubnt", "password": "ubnt"}
                r = await s.post(u + "info", json=cr, ssl=False); log["info"] = await r.json()
                r = await s.post(u + "info", json={"username": "ubnt", "password": "nope"}, ssl=False); assert r.status == 401
                r = await s.post(u + "adopt", json={**cr, "hosts": ["10.0.2.2:17442"], "token": "adopt-token", "protocol": "wss", "auth": {"username": "admin", "passwordOld": "ubnt", "passwordNew": "s3cret"}}, ssl=False)
                assert await r.text() == "Success"
                if a.push_http: r = await s.post(u + "update_fw", json={**cr, "password": "s3cret", "uri": a.push}, ssl=False); assert r.status == 200
        await asyncio.sleep(a.seconds)
    if a.img: log["status"] = json.loads(await asyncio.to_thread(page, 18083, a.img, "status"))
    print(json.dumps(log, indent=1))

asyncio.run(main())
