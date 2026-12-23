/* The Protect side: discovery (UDP 10001), adoption (HTTPS 8080) lives in web.c, and the UCP4 control channel (WSS 7442). */
#include "uv.h"
#define GUID_STR "1385fe74-06ad-496f-933e-c1785e3d7947"

static Ws ws; static int target, connected, kicked; static uint64_t retry_at, reset_at; static char err[128], seen[65];
typedef struct { char id[33]; void (*cb)(void *, int, Json *, const char *); void *arg; uint64_t until; } Pend;
static Pend pend[48];

int protect_connected(void) { return connected; }
const char *protect_err(void) { return err; }
static char host_now[16];
const char *protect_host(void) { return host_now; }

/* ---- the Viewport firmware version, as Protect sees it ----
 * Protect's "update" is only a link, such as .../574c-android-1.4.39-82279260-....zip. A real Viewport installs it, restarts
 * and reports the new version; we take the version out of the file name, report that from then on, and reconnect. */
static uint64_t fw_at;
void protect_fw_push(const char *uri) {
    const char *f = uri ? uri : "", *end = f + strcspn(f, "?#"); char v[16] = "";
    for (const char *p = f; p < end; p++) if (*p == '/') f = p + 1;
    for (const char *p = f; p < end && !v[0]; p++) {
        if (*p < '0' || *p > '9' || (p > f && ((p[-1] >= '0' && p[-1] <= '9') || p[-1] == '.'))) continue;
        const char *q = p; int dots = 0;
        while (q < end && ((*q >= '0' && *q <= '9') || (*q == '.' && q + 1 < end && q[1] >= '0' && q[1] <= '9'))) dots += *q++ == '.';
        if (dots == 2 && q - p < 16) { memcpy(v, p, q - p); v[q - p] = 0; }
    }
    if (!v[0]) { logf_("Protect sent an update without a version in its name: %.90s", *f ? f : "(no link)"); return; }
    if (strcmp(v, S.protect_version)) { scpy(S.protect_version, v, 16); store_save(); }
    logf_("Protect sent Viewport firmware %s; it now sees us as %s", v, v);
    fw_at = now_ms() + 10000;                                           /* long enough for "updating" to show, then come back as if restarted */
}

/* ---- discovery ---- */
static size_t tlv(uint8_t *o, int k, const void *d, size_t n) { o[0] = (uint8_t)k; o[1] = (uint8_t)(n >> 8); o[2] = (uint8_t)n; memcpy(o + 3, d, n); return n + 3; }
static int uuid_bytes(const char *s, uint8_t o[16]) { char h[33]; int n = 0; for (; *s && n < 32; s++) if (*s != '-') h[n++] = *s; h[n] = 0; return n == 32 && hex_dec(h, o, 16) == 16; }
static void discovery(void) {
    static const uint8_t grp[4] = {233, 89, 188, 1}, probe[4] = {1, 0, 0, 0}; static int open; static uint8_t ip[4]; static uint64_t next;
    if (open && memcmp(ip, my_ip, 4)) { udp_close(); open = 0; }
    if (!open) { if (now_ms() < next) return; next = now_ms() + 3000; if (!udp_open(10001, grp)) return; open = 1; memcpy(ip, my_ip, 4); }
    uint8_t b[1500], src[4]; int port, n;
    for (int guard = 0; guard < 8 && (n = udp_recv(b, sizeof b, src, &port)) >= 0; guard++) {
        if (n != 4 || memcmp(b, probe, 4)) continue;
        if (!(src[0] == 10 || (src[0] == 172 && (src[1] & 0xF0) == 16) || (src[0] == 192 && src[1] == 168) || (src[0] == 169 && src[1] == 254))) continue;
        char fw[64]; snprintf(fw, sizeof fw, "UPV.qcs605.v%s.0.%s", S.protect_version, strcmp(S.protect_version, "1.4.34") ? "0cc4dfa22.261130.1221" : "6164b50a1.261105.0544");
        uint8_t o[600], mi[10], u[16], f[4]; size_t k = 4; uint32_t up = (uint32_t)(now_ms() / 1000);
        hex_dec(S.mac, mi, 6); memcpy(mi + 6, my_ip, 4);
        k += tlv(o + k, 1, mi, 6); k += tlv(o + k, 2, mi, 10); k += tlv(o + k, 3, fw, strlen(fw));
        f[0] = (uint8_t)(up >> 24); f[1] = (uint8_t)(up >> 16); f[2] = (uint8_t)(up >> 8); f[3] = (uint8_t)up; k += tlv(o + k, 0x0A, f, 4);
        k += tlv(o + k, 0x0B, "UP Viewport", 11); k += tlv(o + k, 0x0C, "UP Viewport", 11);
        f[0] = f[1] = f[2] = 0; f[3] = !S.adopted; k += tlv(o + k, 0x17, f, 4);
        k += tlv(o + k, 0x2C, "\3", 1); k += tlv(o + k, 0x10, "\x80\xE9", 2); k += tlv(o + k, 0x0F, "\x00\x01\x1f\x90", 4);
        k += tlv(o + k, 0x20, S.anonymous_id, strlen(S.anonymous_id));
        uuid_bytes(GUID_STR, u); k += tlv(o + k, 0x2B, u, 16);
        if (uuid_bytes(S.console_id, u)) k += tlv(o + k, 0x26, u, 16);
        o[0] = 1; o[1] = 0; o[2] = (uint8_t)((k - 4) >> 8); o[3] = (uint8_t)(k - 4);
        udp_send(o, k, src, port);
    }
}

/* ---- UCP4 framing: a header record and a body record, both JSON ---- */
static void rec(Buf *b, int type, const char *s) { size_t n = strlen(s); uint8_t h[8] = {(uint8_t)type, 1, 0, 0, (uint8_t)(n >> 24), (uint8_t)(n >> 16), (uint8_t)(n >> 8), (uint8_t)n}; buf_add(b, h, 8); buf_add(b, s, n); }
static void ucp_send(const char *hdr, const char *body) { Buf b = {0}; rec(&b, 1, hdr); rec(&b, 2, body); if (!b.oom) ws_send(&ws, b.p, b.n); buf_free(&b); }
int protect_request(const char *action, const char *body, void (*cb)(void *, int, Json *, const char *), void *arg) {
    if (!connected) return 0;
    for (int i = 0; i < 48; i++) if (!pend[i].cb) {
        uint8_t r[16]; char h[256]; rnd(r, 16); hex_enc(r, 16, pend[i].id);
        pend[i].cb = cb; pend[i].arg = arg; pend[i].until = now_ms() + 10000;
        snprintf(h, sizeof h, "{\"id\":\"%s\",\"type\":\"request\",\"action\":\"%s\",\"timestamp\":%llu}", pend[i].id, action, (unsigned long long)epoch_ms());
        ucp_send(h, body);
        return 1;
    }
    return 0;
}
void protect_cancel(void *arg) { for (int i = 0; i < 48; i++) if (pend[i].cb && pend[i].arg == arg) pend[i].cb = 0; }
static void pend_done(int i, int ok, Json *b, const char *e) { Pend p = pend[i]; pend[i].cb = 0; if (p.cb) p.cb(p.arg, ok, b, e); }

static void respond(const char *id, const char *body) {
    Buf h = {0}; buf_str(&h, "{\"id\":"); buf_json(&h, id); buf_fmt(&h, ",\"type\":\"response\",\"timestamp\":%llu,\"error\":null,\"errorCode\":0}", (unsigned long long)epoch_ms());
    ucp_send(h.p, body); buf_free(&h);
}
static void on_console(void *a, int ok, Json *b, const char *e) { const char *c = ok ? json_str(b, "consoleId", 0) : 0; if (c && *c && strcmp(c, S.console_id)) { scpy(S.console_id, c, 64); store_save(); } }
static uint64_t cams_at;
static void on_cams(void *a, int ok, Json *b, const char *e) {
    Json *c = json_get(b, "cameras"); static char last[96]; char m[96];
    cams_at = now_ms() + 15000;
    if (!ok) snprintf(m, sizeof m, "Asking Protect for cameras failed: %s", e ? e : "error");
    else { int k = 0; for (Json *x = c && c->type == 'a' ? c->child : 0; x; x = x->next) k++; snprintf(m, sizeof m, "Protect listed %d camera(s)", k); }
    if (strcmp(m, last)) { scpy(last, m, sizeof last); logf_("%s", m); }
    if (ok && c && c->type == 'a' && c->child) {                        /* keep it, so a restart shows the same cameras */
        Buf t = {0}; buf_str(&t, "{\"cameras\":"); buf_add(&t, c->raw, c->rawlen); buf_str(&t, "}");
        store_save_configure(t.p, t.n); buf_free(&t); video_configure(b);
    }
}
static int set_str(char *dst, size_t cap, const char *v) { if (!v || !*v || !strncmp(dst, v, cap - 1)) return 0; scpy(dst, v, cap); return 1; }
static void do_request(Json *h, Json *b) {
    const char *act = json_str(h, "action", ""), *id = json_str(h, "id", "");
    if (!strcmp(act, "configure")) {
        int ch = !S.adopted; S.adopted = 1;
        Json *p = json_get(b, "streamPort");
        if (p && p->type == 'n' && p->num > 0 && p->num < 65536 && S.stream_port != (int)p->num) { S.stream_port = (int)p->num; ch = 1; }
        ch |= set_str(S.stream_protocol, sizeof S.stream_protocol, json_str(b, "streamProtocol", 0));
        ch |= set_str(S.name, sizeof S.name, json_str(b, "name", 0));
        ch |= set_str(S.last_update_id, sizeof S.last_update_id, json_str(b, "lastUpdateId", 0));
        if (ch) store_save();
        respond(id, "{}");
        logf_("Configured by Protect as \"%s\"", S.name);
        Json *c = json_get(b, "cameras"), *l = json_get(json_get(b, "liveview"), "slots");
        int nc = 0, ns = 0; for (Json *x = c && c->type == 'a' ? c->child : 0; x; x = x->next) nc++; for (Json *x = l && l->type == 'a' ? l->child : 0; x; x = x->next) ns++;
        logf_("Protect sent %d camera(s) and %d live view slot(s)", nc, ns);
        if ((c && c->child) || (l && l->child)) { store_save_configure(b->raw, b->rawlen); video_configure(b); }
        else cams_at = 1;
        return;
    }
    if (!strcmp(act, "getInfo")) { Buf i = {0}; store_info(&i); respond(id, i.p); buf_free(&i); return; }
    if (!strcmp(act, "networkStatus")) { respond(id, "{\"linkSpeedMbps\":1000}"); return; }
    if (!strcmp(act, "changeUserPassword")) { const char *u = json_str(b, "username", 0), *p = json_str(b, "passwordNew", 0); if (u && p && *p) store_rotate(u, p); }
    else if (!strcmp(act, "setVolume")) { int v = (int)json_num(b, "volume", S.volume); if (v != S.volume) { S.volume = v; store_save(); } }
    else if (!strcmp(act, "getPreferences")) { respond(id, S.preferences ? S.preferences : "{}"); return; }
    else if (!strcmp(act, "setPreferences")) {
        if (b->type == 'o') { char *p = malloc(b->rawlen + 1); if (p) { memcpy(p, b->raw, b->rawlen); p[b->rawlen] = 0; free(S.preferences); S.preferences = p; store_save(); } }
        respond(id, S.preferences ? S.preferences : "{}"); return;
    }
    else if (!strcmp(act, "reboot")) reboot_in(1500);
    else if (!strcmp(act, "factoryReset")) reset_at = now_ms() + 1000;
    else if (!strcmp(act, "updateFirmware") || !strcmp(act, "updateSoftware")) protect_fw_push(json_str(b, "uri", 0));
    else if (strcmp(act, "getSupportInfo") && strcmp(act, "enableUpdatesChannel")) logf_("Protect asked for \"%s\", which is not supported", act);
    respond(id, "{}");
}
static void on_message(const uint8_t *m, size_t n) {
    Json *r[2] = {0}; Buf z[2] = {{0}};
    for (int i = 0; i < 2; i++) {
        if (n < 8) goto out;
        size_t l = (size_t)m[4] << 24 | (size_t)m[5] << 16 | (size_t)m[6] << 8 | m[7]; int fmt = m[1], comp = m[2];
        if (m[0] != i + 1 || l > n - 8) goto out;
        const char *p = (const char *)m + 8;
        if (comp) { if (!inflate_zlib(m + 8, l, &z[i], 4u << 20)) { logf_("Bad compressed message from Protect"); goto out; } p = z[i].p; }
        r[i] = fmt == 1 ? json_parse(p, comp ? z[i].n : l) : i ? json_parse("{}", 2) : 0;
        m += 8 + l; n -= 8 + l;
        if (!r[i]) goto out;
    }
    double ts = json_num(r[0], "timestamp", 0);
    if (ts > 1.6e12) epoch_set((uint64_t)ts);                           /* the console's clock beats the PC's */
    const char *t = json_str(r[0], "type", "");
    if (!strcmp(t, "request")) do_request(r[0], r[1]);
    else if (!strcmp(t, "response")) {
        const char *id = json_str(r[0], "id", ""); double ec = json_num(r[0], "errorCode", 0);
        for (int i = 0; i < 48; i++) if (pend[i].cb && !strcmp(pend[i].id, id)) { pend_done(i, ec == 0, r[1], json_str(r[0], "error", "error")); break; }
    }
out:
    json_free(r[0]); json_free(r[1]); buf_free(&z[0]); buf_free(&z[1]);
}

/* ---- control connection ---- */
static void drop(const char *why, int wait) {
    if (connected || strcmp(err, why)) logf_("Protect connection: %s", why);
    scpy(err, why, sizeof err);
    connected = 0; ws_close(&ws);
    for (int i = 0; i < 48; i++) if (pend[i].cb) pend_done(i, 0, 0, "control channel closed");
    retry_at = now_ms() + wait;
}
void protect_kick(void) { kicked = 1; }
void protect_poll(void) {
    if (reset_at && now_ms() > reset_at) { reset_at = 0; factory_reset(); }
    if (fw_at && now_ms() > fw_at) { fw_at = 0; kicked = 1; }
    if (!net_up) { if (ws.c) drop("network lost", 1000); return; }
    discovery();
    if (kicked) { kicked = 0; target = 0; if (ws.c) drop("reconnecting", 0); retry_at = 0; err[0] = 0; }
    if (!S.nhosts) return;
    if (!ws.c) {
        if (now_ms() < retry_at) return;
        uint8_t ip[4]; int port = 7442; const char *h = S.hosts[target % S.nhosts];
        if (!parse_ip(h, ip, &port)) {                                  /* a host name: use the console that adopted us */
            const char *c = strrchr(h, ':'); if (c) { int p = atoi(c + 1); if (p > 0 && p < 65536) port = p; }
            if (!parse_ip(S.adopted_from, ip, 0)) { target++; retry_at = now_ms() + 5000; return; }
        }
        Buf q = {0};
        buf_fmt(&q, "Sec-WebSocket-Protocol: ucp4\r\nx-mode: 0\r\nx-type: UP Viewport\r\nx-ident: %s\r\nx-ip: %d.%d.%d.%d\r\nx-device-id: %s\r\nx-version: v%s\r\nx-adopted: %s\r\nx-guid: " GUID_STR "\r\nx-token: ", S.mac, my_ip[0], my_ip[1], my_ip[2], my_ip[3], S.anonymous_id, S.protect_version, S.adopted ? "true" : "false");
        for (const char *t = S.token; *t; t++) if ((unsigned char)*t >= 32) buf_add(&q, t, 1);
        buf_str(&q, "\r\n");
        snprintf(host_now, 16, "%d.%d.%d.%d", ip[0], ip[1], ip[2], ip[3]);
        char host[32]; snprintf(host, 32, "%d.%d.%d.%d:%d", ip[0], ip[1], ip[2], ip[3], port);
        seen[0] = 0;
        int ok = ws_dial(&ws, ip, port, strcmp(S.protocol, "ws") != 0, "/", host, q.p, S.fingerprint, seen);
        buf_free(&q);
        if (!ok) { target++; retry_at = now_ms() + 5000; return; }
    }
    uint8_t *m; size_t n; int r = 0;
    for (int guard = 0; guard < 16; guard++) {
        r = ws_poll(&ws, &m, &n);
        if (ws.up && !connected && r >= 0) {
            connected = 1; err[0] = 0; logf_("Connected to Protect at %s", S.hosts[target % S.nhosts]);
            if (seen[0] && !S.fingerprint[0]) { scpy(S.fingerprint, seen, 65); store_save(); }
            protect_request("getConsoleInfo", "{}", on_console, 0);
        }
        if (r <= 0) break;
        on_message(m, n);
        if (kicked || !ws.c) return;
    }
    if (r < 0) { char e[96]; scpy(e, ws.err, 96); target++; drop(e, connected ? 1000 : 5000); return; }
    if (connected && S.adopted && !video_slots() && cams_at && now_ms() > cams_at) { cams_at = now_ms() + 15000; protect_request("getAllCameraStatus", "{}", on_cams, 0); }
    for (int i = 0; i < 48; i++) if (pend[i].cb && now_ms() > pend[i].until) pend_done(i, 0, 0, "no answer from Protect");
}
