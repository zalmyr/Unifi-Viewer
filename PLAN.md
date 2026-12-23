# UniFi Protect Viewport (UFP-Viewport / "UP Viewport", modelKey `viewer`) — adoption protocol map

*Research date: Monday, Dec 21, 2026 (ET). Primary evidence is the official Viewport firmware `v1.4.34` (Android 8.1 "protectbox", product `unifi-protect-box`), downloaded from Ubiquiti's public firmware server and decompiled (`system/app/Protect/Protect.apk`, jadx). Cross-checked against seeARMS/keystone, TNBU, uiprotect (the pyunifiprotect successor) and public discovery docs.*

## 0. Headline findings

1. **The Viewport is an Android "protectbox" appliance.** Its whole Protect protocol lives in one system app, `com.ubnt.unifi.protect.protectbox` (`Protect.apk`). Keystone does not emulate a Viewport: it emulates an **AI Key** (`UP-AI-KEY`, sysid `0xa5f0`) and an **AI Port**. Keystone is still a useful reference because the AI Key uses the same device-initiated UCP4 control pattern on `:7442`.
2. **Discovery is plain Ubiquiti v1 on UDP 10001.** The Viewport answers only the exact 4-byte probe `01 00 00 00`, only from private source addresses, and replies to the sender's address and port. Its reply carries 12 TLVs (13 when a controller id is stored), including a **little-endian SYSTEM_ID of `0xe980`** (bytes `80 e9`), platform/hostname `UP Viewport`, a constant GUID, and default-credentials bitmap `0x03`. It does **not** send TLV `0x2f`.
3. **Adoption is Protect → device over HTTPS on TCP 8080**, `POST /api/adopt`, with credentials **in the JSON body** (`username`/`password`), not in a header. Factory defaults are `ubnt:ubnt` and `ui:ui`. There is no `/api/readopt` route. A second path, `POST /api/set_inform`, starts an "L3 adoption" attempt that retries for 300 000 ms.
4. **The control channel is device-initiated.** After adoption the Viewport dials `wss://<host:port from hosts[]>` (normally port 7442) with subprotocol `ucp4` and UCP4 "BINME" binary framing, the same 8-byte record header Keystone implements. Adoption is only marked complete when Protect sends the UCP4 `configure` action.
5. **The Viewport does not use RTSP/RTSPS.** For each camera in each liveview slot it sends UCP4 request `getStreamAlias` `{"camera":…, "channel":…, "type":"ubv"}` over the control channel. It then opens a **WebSocket** (default `wss://<nvr-host>:7446/<alias>?type=ubv`, with a `playerId` header) and decodes the H.264/H.265 + AAC frames it receives. A virtual Viewport therefore **consumes** streams. It registers nothing.
6. **Naming:** the product is sold as UFP-Viewport. On the wire it calls itself `UP Viewport`, and Protect's API calls it `modelKey: "viewer"`.

## 1. End-to-end lifecycle (sequence)

```mermaid
sequenceDiagram
    autonumber
    participant P as UniFi Protect (NVR)
    participant V as Viewport (virtual)
    P->>V: UDP 10001 probe "01 00 00 00" (broadcast / 233.89.188.1)
    V-->>P: UDP v1 TLV reply (MAC, IP, "UP Viewport", sysid 0xe980 LE, MGMT_IS_DEFAULT=1, GUID, creds=3 ...)
    P->>V: HTTPS :8080 POST /api/info {username,password}
    V-->>P: 200 JSON {mac,type:"UP Viewport",version,sw_version,uptime,network.linkSpeedMbps}
    P->>V: HTTPS :8080 POST /api/adopt {username,password,hosts[],token,protocol:"wss",nvr,consoleId,auth?}
    V-->>P: 200 text/plain "Success"
    V->>P: WSS :7442 upgrade, Sec-WebSocket-Protocol ucp4, x-ident/x-type/x-token/x-adopted=false (client cert)
    V->>P: UCP4 request getConsoleInfo
    P-->>V: response {consoleId,...}
    P->>V: UCP4 request configure {cameras[], liveview{slots[]}, streamPort, streamProtocol, name, logLevel, lastUpdateId}
    V->>V: persist config, is_adopted = true
    V-->>P: UCP4 response errorCode 0
    opt Protect asks for updates channel
        P->>V: UCP4 request enableUpdatesChannel {lastUpdateId}
        V->>P: WSS upgrade, subprotocol "updates" (?lastUpdateId=...)
        P-->>V: camera updates (modelKey "camera")
    end
    loop each camera in each liveview slot
        V->>P: UCP4 request getStreamAlias {camera, channel, type:"ubv"}
        P-->>V: response {alias} or {url}
        V->>P: WSS <streamProtocol>://host:<streamPort>/<alias>?type=ubv (header playerId)
        P-->>V: binary video/audio frames (H.264/H.265 + AAC)
    end
    opt removal
        P->>V: UCP4 request factoryReset
        V->>V: Android factory reset (wipes adoption state)
    end
```

## 2. Module-by-module blueprint

### Module 1 — Identity, hardware profile & TLS/certificates

| Item | Real Viewport value (firmware 1.4.34) | Source in firmware |
|---|---|---|
| MAC | Hardware address of `eth0` (or `wlan0` on Wi-Fi); `/api/info` returns it upper-case without colons | `c.a.c()`, `u2.d.b("eth0")` |
| Type / platform string | `UP Viewport` (discovery 0x0B and 0x0C, `/api/info.type`, WS `x-type`) | discovery builder, `c.n()`, WS headers |
| SYSTEM_ID | bytes `80 e9` → `0xe980` little-endian | `com.ubnt.unifi.protect.b` |
| Firmware version | `ro.ubnt.firmware.version` without leading `v` (e.g. `1.4.34`); WS `x-version` adds `v` back | `c.a.e()` |
| Discovery FW string | `UPV.qcs605.v<ver>.0.6164b50a1.261105.0544` | `b.e()` |
| Software version | `up-viewport-1.4.34` (`sw_version`) | `c.a.a()` |
| Device id | `ro.boot.anonymous_id` (discovery TLV 0x20, WS `x-device-id`) | `b.d()` |
| GUID | constant `1385fe74-06ad-496f-933e-c1785e3d7947` (discovery TLV 0x2B, WS `x-guid`) | discovery builder, WS headers |
| Factory credentials | `ubnt:ubnt`, `ui:ui` | auth handler |
| HTTPS server cert | Self-signed RSA-2048 generated on device in AndroidKeyStore (alias `RSA_ProtectBoxKey`), subject/issuer `CN=UI RSA, O=UI`, TLS 1.2/1.3 | keystore helper, HTTP daemon |
| Outbound WS TLS | Same keystore as **client certificate**; server cert trusted on first use (SHA-256 stored as `nvr_fingerprint_2`), then pinned; cleared on every adopt / set_inform | trust manager, WS factory |
| Persistence | Android `SharedPreferences`: `adoption_hosts`, `adoption_token`, `adoption_protocol` (default `wss`), `is_adopted`, `rest_user`/`rest_pass`, `nvr_fingerprint_2`, `stream_port` (default 7446), `stream_protocol` (default `wss`), `console_id`, `last_update_id`, device name … | repository `i2.g` |

For a virtual device: generate one self-signed RSA cert and keep it, persist identity and adoption state to disk, and use a stable MAC. Keystone notes that Protect 7.4.118+ dropped its virtual AI Key when the MAC was outside Ubiquiti OUIs. Whether the same check applies to Viewports is unverified, so a Ubiquiti-OUI unicast MAC is the safe choice.

### Module 2 — UDP 10001 discovery responder

Framing (all multi-byte integers big-endian): `version(1) | command(1) | payloadLength(2)`, then TLVs `type(1) | length(2) | value`.

Viewport behaviour:
- Binds a `MulticastSocket` on 10001, joins `233.89.188.1`, and re-creates the socket per receive loop (5 s timeout).
- Accepts a request only if it is **exactly 4 bytes** and equals `01 00 00 00`. It ignores command-4 / MAC-targeted probes.
- Replies only when the sender is private: 10/8, 172.16/12, 192.168/16, 169.254/16, or 1.2.3.x.
- Reply goes to the sender's address and source port. Header is `01 00 <len>`.

TLVs in the order the Viewport emits them:

| # | Type | Name (firmware enum) | Len | Value |
|---|---|---|---|---|
| 1 | `0x01` | DEF_MAC_ENTRY | 6 | MAC |
| 2 | `0x02` | MAC_IP_ENTRY | 10 | MAC (6) + IPv4 (4) |
| 3 | `0x03` | FW_VERSION_ENTRY | var | `UPV.qcs605.v1.4.34.0.6164b50a1.261105.0544` |
| 4 | `0x0A` | UPTIME | 4 | seconds, uint32 BE |
| 5 | `0x0B` | HOSTNAME | 11 | `UP Viewport` |
| 6 | `0x0C` | PLATFORM | 11 | `UP Viewport` |
| 7 | `0x17` | MGMT_IS_DEFAULT | 4 | uint32 BE: `1` if unadopted, `0` if adopted |
| 8 | `0x2C` | DEVICE_DEFAULT_CREDENTIALS | 1 | `0x03` (bit0 = ubnt supported, bit1 = ui supported) |
| 9 | `0x10` | SYSTEM_ID | 2 | `80 e9` (little-endian `0xe980`) |
| 10 | `0x0F` | SIGNAL (enum label) | 4 | `00 01 1f 90` (constant; meaning unknown) |
| 11 | `0x20` | ANONYMOUS_ID | var | `ro.boot.anonymous_id` string |
| 12 | `0x2B` | GUID | 16 | `1385fe74-06ad-496f-933e-c1785e3d7947` |
| 13 | `0x26` | CONTROLLER_ID | 16 | console id, only if stored |

Not sent: `0x2F` PRIMARY_ADDRESS, which Keystone says Protect 7.4+ needs for AI Keys. Whether Protect requires it for Viewports is unverified; test with and without it.

### Module 3 — HTTPS port 8080 adoption & management server

NanoHTTPD over TLS on 8080. Every `/api/*` route (except `/api/v2/*`) reads a JSON body and checks `username`/`password` **in the body**. On failure it returns 401. The router does not check the HTTP method, and the blog examples use POST. Unknown paths return 404 `Not Found`.

| Route | Auth | Request body | Response |
|---|---|---|---|
| `POST /api/adopt` | body creds | `{username,password,hosts:["ip:port",…],token,protocol?:"wss",nvr?,consoleId?,auth?:{username,passwordOld,passwordNew}}` | 200 `text/plain` `Success`; 400 with error text |
| `POST /api/info` | body creds | `{username,password}` | `{"mac","type":"UP Viewport","version","sw_version","uptime","network":{"linkSpeedMbps"}}` |
| `POST /api/set_inform` | body creds | `{username,password,inform_url}` | 200 `Attempt to connect for 300000 ms`; 400 `This device is already adopted` if adopted |
| `POST /api/settings` | body creds | `{device:{auth:{username,passwordOld,passwordNew}?, wifi?, net?, adb?, volume?}}` (blog also shows `ssh`) | 200 empty |
| `POST /api/update_fw` | body creds | `{uri}` | 200 empty |
| `/api/version` | body creds | — | `{apk,codename,base,incremental,version}` |
| `/api/services` | body creds | — | `{'tv': true}` |
| `/api/reboot` | body creds | — | `rebooting now` |
| `/api/reset_image` | body creds | — | `{"status": "performing factory reset"}` |
| `/api/snapshot` | body creds | — | PNG screenshot |
| `/api/support`, `/api/anrtrace` | body creds | `{bugreport?}` | zip |
| `/api/login`, `/api/logout` | body creds | — | 200 empty |
| `/api/status` | body creds | — | 501 |
| `/api/displayPlaybackMeasurements` | body creds | `{enable}` | `Success` |
| `GET /api/v2/status` | HTTP Basic (or localhost) | — | system status JSON |
| `GET/POST /api/v2/preferences` | HTTP Basic | — | preferences |

Adopt handling, in order:
1. If `auth` is present with all three fields and `passwordOld` equals the stored password, store the new username and password.
2. Take `hosts`. If a later entry's host equals the requester's remote IP, move it to position 0.
3. Store `token`, `nvr` (default `UNKNOWN`), `protocol` (default `wss`) and `consoleId`. Clear the pinned NVR fingerprint.
4. Restart the control connection and reply `Success`. On error, clear preferences and reply 400.

`set_inform` parses the host from `inform_url`, checks `http://<host>`, sets hosts to `["<host>:7442"]`, sets the "L3 adoption" flag, clears the fingerprint and reconnects. The retry loop stops after 300 000 ms.

Credential check: before any credentials are stored, `ui:ui` and `ubnt:ubnt` are accepted. After that, the stored pair is accepted, and so are `ui` or `ubnt` with the stored password.

State transitions:
- **unadopted**: `is_adopted=false`, discovery `0x17 = 1`.
- **adopting**: hosts and token stored, WS `x-adopted: false` plus `x-token`.
- **adopted**: set only when UCP4 `configure` arrives.

Unlike the AI Key in Keystone, the Viewport has no `/api/readopt`, and `/api/info` carries no `adopted` field.

### Module 4 — Control channel (UCP4 over WSS :7442)

- URL: `<adoption_protocol>://<host[:port]>` for each stored host, tried in turn with a 5 s pause between attempts. There is no path component.
- Handshake headers: `Sec-WebSocket-Protocol: ucp4`, `x-mode: 0`, `x-type: UP Viewport`, `x-ident: <MAC no colons>`, `x-ip`, `x-device-id: <anonymous_id>`, `x-version: v<fw>`, `x-adopted: true|false`, `x-token: <token or empty>`, `x-guid: 1385fe74-…`. Ping interval is 15 s.
- Framing: BINME records, each `type(1) | format(1) | compressed(1) | reserved(1) | length(4 BE)`. Type 1 = header, 2 = body. Format 1 = JSON, 2 = string, 3 = binary. One message = header record + body record.
- Header JSON: request `{id, type:"request", action, timestamp}`; response `{id, type:"response", timestamp, error, errorCode}`; event `{id, type:"event", name, timestamp}`. Other types: `httpRequest`, `httpResponse`, `log`, `error`, `cmd`, `cmdResponse`.
- On open, the Viewport starts a remote logcat stream and sends request `getConsoleInfo`, storing `consoleId` from the reply.

Requests Protect sends to the Viewport:

| Action | Body | Viewport reply |
|---|---|---|
| `configure` | `{cameras:[…], liveview:{slots:[…]}, streamPort?, streamProtocol?, logLevel?, lastUpdateId?, name?}` | saves `configure.json`, sets adopted, response 0 |
| `getInfo` | — | same JSON as `/api/info` |
| `networkStatus` | — | `{linkSpeedMbps}` |
| `changeUserPassword` | `{username,passwordNew}` | stores, response 0 |
| `setVolume` | `{volume}` | response 0 |
| `enableUpdatesChannel` | `{lastUpdateId?}` | opens second WSS with subprotocol `updates` |
| `getPreferences` / `setPreferences` | prefs | prefs |
| `updateFirmware` / `updateSoftware` | `{uri}` | OTA broadcast |
| `getSupportInfo` | `{uri,timeoutMs?,useCompression?}` | uploads support bundle |
| `reboot` | — | reboot after 1 s |
| `factoryReset` | — | factory reset after 1 s |
| event `updateTriggeredAt` | `{type:"uos"\|"protect", timestamp}` | — |

Requests the Viewport sends: `getConsoleInfo`, `getAllCameraStatus` (used by camera sync), `getStreamAlias`.

The updates channel uses the same identity headers with `Sec-WebSocket-Protocol: updates` and no `x-guid`. It delivers messages with `action: "update"`, and camera updates (`modelKey: "camera"`) refresh camera state.

### Module 5 — Liveview & stream consumption (not RTSP)

- `configure.cameras` is a list of camera objects: `id`, `channels` (each with id, width, height, fps, enabled), `videoCodec` (`h264`/`h265`), `state`, `name`, and more.
- `configure.liveview.slots` is a list of slots: `cameras`, `cycleMode`, `cycleInterval`, `dewarpState`.
- For each displayed camera the player picks a channel (decoder-capacity aware) and sends UCP4 request `getStreamAlias` with `{"camera":<cameraId>,"channel":<channelId>,"type":"ubv"}`.
- The response carries either `url` (used as is) or `alias`, which becomes `<streamProtocol>://<first-adoption-host-without-port>:<streamPort>/<alias>?type=ubv`. The defaults are `wss` and `7446`.
- Failures retry with exponential backoff `min(1000·2^n, 8000)` ms.
- The stream socket is a WebSocket with header `playerId`, 15 s pings and a permissive TLS trust. Frames carry video (H.264/H.265) and AAC audio, decoded with MediaCodec.

Implication: a virtual Viewport needs a UBV-over-WebSocket client, or a translator from UBV to whatever display it drives. Plain RTSP (`rtsps://…:7441`) is not what the real device uses.

### Module 6 — State machine, persistence & caveats

- Adoption completes on `configure`, not on `/api/adopt`. Until then the device reports `x-adopted: false` and discovery `0x17 = 1`.
- `factoryReset` (UCP4) and `/api/reset_image` trigger an Android master clear, which wipes prefs and adoption. A virtual device should clear its persisted adoption state, token, credentials and pinned fingerprint.
- Persistence to keep across restarts: hosts, token, protocol, adopted flag, rotated credentials, pinned NVR fingerprint, stream port/protocol, console id, last update id, device name, and `configure.json`.
- Firmware 1.4.39 (built Nov 30, 2026), compared with 1.4.34 by `tools/firmware/check.sh`:
  - Same: control channel, stream address and connection, discovery reply, `set_inform`, sign-in, TLS trust.
  - `is_adopted` is set by `/api/adopt` itself, so the first connection already sends `x-adopted: true`. The viewer does this once it reports 1.4.39.
  - `/api/settings` is gone; `/api/debug` (signed), `/api/update` (same as `/api/update_fw`) and `/metrics` are new. The viewer keeps the first, answers `/api/update`, and leaves the others out.
  - Discovery string: `UPV.qcs605.v1.4.39.0.0cc4dfa22.261130.1221`.
- Firmware pushed by Protect is only a link (`{uri}`). The viewer downloads nothing: it takes the version from the file name, reports that version to Protect from then on, and reconnects.
- Version caveat: the first evidence was firmware 1.4.34 (built Nov 2026 UTC). Protect-side behaviour (which TLVs it insists on, whether it checks MAC OUI for Viewports) was not observed on the wire.

## 3. How Viewport adoption differs from other UniFi flows

| Aspect | UniFi Network (TNBU inform) | Protect camera | AI Key (Keystone) | Viewport |
|---|---|---|---|---|
| Discovery | UDP 10001 v1/v2 TLV | UDP 10001 v1 TLV | UDP 10001 v1 TLV (+0x2F) | UDP 10001 v1 TLV, exact `01 00 00 00` only |
| Adoption transport | Device POSTs TNBU-encrypted inform to controller `/inform` (8080) | Controller → camera HTTPS 443 `/api/1.2/manage` | Controller → device HTTPS 8080 `/api/adopt` | **Controller → device HTTPS 8080 `/api/adopt`**, creds in JSON body |
| Control channel | Periodic HTTP inform | Device → controller WSS 7442 `/camera/1.0/ws`, `secure_transfer`, JSON envelopes | Device → controller WSS 7442, `ucp4` | **Device → controller WSS 7442, `ucp4` BINME** |
| Media | — | Camera pushes extendedFlv to 7550 | — | **Device pulls UBV over WSS 7446** |
| Adopted marker | inform `setparam` authkey | hello/paramAgreement | timeSync response | **`configure` request** |

## 4. pyunifiprotect / uiprotect Viewer fields

`ModelType.VIEWPORT = "viewer"`. `Viewer` extends `ProtectAdoptableDeviceModel` and adds `liveview_id` (wire key `liveview`).

| Wire key | Notes |
|---|---|
| `id`, `mac`, `name`, `type` (`UP Viewport`), `marketName` (`UP ViewPort`), `modelKey` (`viewer`) | identity |
| `host`, `connectionHost` | addresses |
| `state` (`CONNECTED`/`CONNECTING`/`DISCONNECTED`), `isConnected`, `isAdopting`, `isAdopted`, `isAdoptedByOther`, `canAdopt`, `isAttemptingToConnect`, `isProvisioned` | adoption/connection state |
| `firmwareVersion`, `firmwareBuild`, `latestFirmwareVersion`, `softwareVersion`, `hardwareRevision`, `isUpdating`, `isRebooting`, `isSshEnabled` | firmware/system |
| `upSince`, `uptime`, `lastSeen`, `connectedSince` | timing |
| `wiredConnectionState.phyRate` | link |
| `streamLimit` (16 in sample) | max streams |
| `liveview` | assigned liveview id |

The public API exposes `PublicViewer {name, liveview, streamLimit}` at `/v1/viewers`. `PATCH /v1/viewers/{id}` takes `name` and/or `liveview` (nullable). A liveview has `name, isDefault, isGlobal, owner, layout, slots[{cameras[], cycleMode, cycleInterval}]`. uiprotect notes that changing a viewer's liveview does not emit a WS message. In current uiprotect 25.9.2 the private `Liveview` model only declares `name`, while older pyunifiprotect declared the full slot structure.

## 5. Source provenance

| Source | What it contributed | Status |
|---|---|---|
| Viewport firmware v1.4.34 `Protect.apk` (fw-download.ubnt.com, product `unifi-protect-box`) | All Viewport wire details above | Decompiled; primary |
| seeARMS/keystone (commit 656d946, 2026-12-20) | AI Key/AI Port emulation: v1 discovery incl. 0x2F, `/api/info`/`/api/adopt`/`/api/readopt` on 8080, UCP4 framing, WSS 7442 headers, OUI caveat | Cloned and read; **no Viewport code** |
| TNBU (JohnKiller/TNBU, authrequest/TNBU) `Docs/DiscoveryType.md` | Discovery TLV names | Read; UniFi Network only |
| uilibs/uiprotect 25.9.2, bdraco/pyunifiprotect | Viewer / Liveview models, sample JSON | Cloned and read |
| rjmotion/pyunifiwire `SPEC.md` | Camera discovery and control channel for comparison | Read |
| oddparts/unifi-emu `docs/PROTOCOL.md`, jeffreykog/unifi-inform-protocol | TNBU inform and discovery framing | Read |
| mcd1992 blog "Unifi Protect Viewport API" (Apr 2025) | Confirms 8080, `/api/settings`, `/api/update_fw`, `/api/set_inform`, default creds | Read |
| j4zzcat/viewport, Samuel1698/fakeViewport, jsetsuda/unifi-viewport | Kiosk players of Protect streams; they do not emulate the device | Checked, not protocol sources |

## 6. Open questions / verification gaps

- No packet capture of a real Viewport ↔ Protect exchange was available. Everything device-side comes from firmware code. Protect-side expectations are inferred.
- Whether Protect requires TLV `0x2F` or a Ubiquiti-OUI MAC for Viewports is unknown.
- The meaning of the constant `0x0F` value `00 01 1f 90` is unknown.
- The exact binary layout of UBV stream frames was not decoded. Only the URL, query `type=ubv` and codecs are confirmed.
- Whether the `hosts` entries always include `:7442` is assumed from `set_inform`, which builds `host:7442`.
- The adopt `auth` rotation logic comes from partially decompiled bytecode. The field names are confirmed; the exact conditions are likely but not certain.
