/* One small HTTP server for two ports: 8080 (HTTPS) is what Protect talks to for adoption,
 * 80 (plain HTTP) is our own settings page, protected by the PIN shown on the screen. */
#include "uv.h"
#ifdef UV_LINUX
#define RO ".section .rodata\n"
#else
#define RO ".section .rdata,\"dr\"\n"
#endif
__asm__(RO ".globl page_html\npage_html:\n.incbin \"web/index.html\"\n.globl page_end\npage_end:\n.byte 0\n.text\n");
extern const char page_html[], page_end[];

typedef struct { Conn *c; int mgmt, done; uint64_t t0; } Req;
static Req rq[12]; static Listener *lm, *lw; static uint8_t lip[4]; static uint64_t lnext;
static int bad_pins; static uint64_t locked;

static void reply(Req *r, int code, const char *type, const void *d, size_t n) {
    const char *m = code == 200 ? "OK" : code == 400 ? "Bad Request" : code == 401 ? "Unauthorized" : code == 403 ? "Forbidden" : code == 404 ? "Not Found" : code == 501 ? "Not Implemented" : "Error";
    char h[256]; snprintf(h, sizeof h, "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %llu\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n", code, m, type, (unsigned long long)n);
    conn_send(r->c, h, strlen(h)); conn_send(r->c, d, n); r->done = 1; r->t0 = now_ms();
}
static void text(Req *r, int code, const char *s) { reply(r, code, "text/plain; charset=utf-8", s, strlen(s)); }
static void jbuf(Req *r, Buf *b) { reply(r, 200, "application/json", b->p ? b->p : "{}", b->n); buf_free(b); }
static void result(Req *r, int ok, const char *msg) { Buf b = {0}; buf_fmt(&b, "{\"ok\":%s,\"message\":", ok ? "true" : "false"); buf_json(&b, msg); buf_str(&b, "}"); jbuf(r, &b); }

/* ---- what Protect calls ---- */
static void auth_rotate(Json *a) {
    const char *u = json_str(a, "username", 0), *o = json_str(a, "passwordOld", 0), *n = json_str(a, "passwordNew", 0);
    if (u && o && n && *n && !strcmp(o, S.password)) store_rotate(u, n);
}
static void adopt(Req *r, Json *b) {
    Json *h = json_get(b, "hosts"); const char *tok = json_str(b, "token", ""); int n = 0;
    if (h && h->type == 'a') for (Json *e = h->child; e; e = e->next) { if (e->type != 's' || !*e->str) { n = 0; break; } n++; }
    if (!n) { text(r, 400, "hosts required"); return; }
    if (!*tok) { text(r, 400, "token required"); return; }
    auth_rotate(json_get(b, "auth"));
    const uint8_t *p = conn_peer(r->c); snprintf(S.adopted_from, 16, "%d.%d.%d.%d", p[0], p[1], p[2], p[3]);
    S.nhosts = 0;
    for (Json *e = h->child; e && S.nhosts < 8; e = e->next) scpy(S.hosts[S.nhosts++], e->str, 80);
    size_t l = strlen(S.adopted_from);
    for (int i = 1; i < S.nhosts; i++) if (!strncmp(S.hosts[i], S.adopted_from, l) && (!S.hosts[i][l] || S.hosts[i][l] == ':')) { char t[80]; memcpy(t, S.hosts[i], 80); memmove(S.hosts[1], S.hosts[0], i * 80); memcpy(S.hosts[0], t, 80); break; }
    scpy(S.token, tok, sizeof S.token); scpy(S.protocol, json_str(b, "protocol", "wss"), sizeof S.protocol); scpy(S.nvr, json_str(b, "nvr", "UNKNOWN"), sizeof S.nvr);
    const char *c = json_str(b, "consoleId", ""); if (*c) scpy(S.console_id, c, sizeof S.console_id);
    S.fingerprint[0] = 0; S.adopted = strcmp(S.protect_version, "1.4.34") != 0;   /* 1.4.39 counts as adopted from here on, 1.4.34 only once configured */
    store_save(); protect_kick(); logf_("Adoption request from %s", S.adopted_from);
    text(r, 200, "Success");
}
static void mgmt(Req *r, const char *method, char *path, const char *hdr_auth, const char *body, size_t n) {
    size_t pl = strlen(path); while (pl > 1 && path[pl - 1] == '/') path[--pl] = 0;
    if (!strncmp(path, "/api/v2/", 8)) {
        char d[256] = ""; if (hdr_auth && !strncmp(hdr_auth, "Basic ", 6)) b64_dec(hdr_auth + 6, strcspn(hdr_auth + 6, "\r\n"), d, sizeof d);
        char *c = strchr(d, ':'); if (c) *c = 0;
        if (!c || !store_creds_ok(d, c + 1)) { text(r, 401, "Unauthorized"); return; }
        Buf b = {0};
        if (!strcmp(path, "/api/v2/status")) { buf_fmt(&b, "{\"adopted\":%s,\"mac\":\"%s\",\"uptime\":%llu}", S.adopted ? "true" : "false", S.mac, (unsigned long long)(now_ms() / 1000)); jbuf(r, &b); }
        else if (!strcmp(path, "/api/v2/preferences")) {
            Json *j = !strcmp(method, "POST") ? json_parse(body, n) : 0;
            if (j && j->type == 'o') { char *p = malloc(n + 1); if (p) { memcpy(p, body, n); p[n] = 0; free(S.preferences); S.preferences = p; store_save(); } }
            json_free(j); buf_str(&b, S.preferences ? S.preferences : "{}"); jbuf(r, &b);
        } else text(r, 404, "Not Found");
        return;
    }
    Json *j = json_parse(n ? body : "{}", n ? n : 2);
    if (!j || j->type != 'o') { json_free(j); text(r, 400, "Invalid JSON"); return; }
    Buf b = {0};
    if (!store_creds_ok(json_str(j, "username", 0), json_str(j, "password", 0))) text(r, 401, "Unauthorized");
    else if (!strcmp(path, "/api/info")) { store_info(&b); jbuf(r, &b); }
    else if (!strcmp(path, "/api/adopt")) adopt(r, j);
    else if (!strcmp(path, "/api/set_inform")) {
        const char *u = json_str(j, "inform_url", ""), *h = strstr(u, "://"); h = h ? h + 3 : u;
        if (S.adopted) text(r, 400, "This device is already adopted");
        else if (!*h) text(r, 400, "inform_url required");
        else { char t[64]; size_t k = strcspn(h, ":/"); k = MIN(k, 63); memcpy(t, h, k); t[k] = 0; snprintf(S.hosts[0], 80, "%s:7442", t); S.nhosts = 1; scpy(S.protocol, "wss", 8); S.fingerprint[0] = 0; store_save(); protect_kick(); text(r, 200, "Attempt to connect for 300000 ms"); }
    } else if (!strcmp(path, "/api/settings")) {
        Json *d = json_get(j, "device"); auth_rotate(json_get(d, "auth"));
        int v = (int)json_num(d, "volume", S.volume); if (v != S.volume) { S.volume = v; store_save(); }
        text(r, 200, "");
    } else if (!strcmp(path, "/api/version")) { buf_fmt(&b, "{\"apk\":\"up-viewport-%s\",\"codename\":\"REL\",\"base\":\"8.1.0\",\"incremental\":\"%d\",\"version\":\"%s\"}", S.protect_version, 980 + atoi(strrchr(S.protect_version, '.') ? strrchr(S.protect_version, '.') + 1 : "0"), S.protect_version); jbuf(r, &b); }
    else if (!strcmp(path, "/api/services")) reply(r, 200, "application/json", "{'tv': true}", 12);
    else if (!strcmp(path, "/api/status")) text(r, 501, "Not Implemented");
    else if (!strcmp(path, "/api/login") || !strcmp(path, "/api/logout")) text(r, 200, "");
    else if (!strcmp(path, "/api/update_fw") || !strcmp(path, "/api/update")) { protect_fw_push(json_str(j, "uri", 0)); text(r, 200, ""); }
    else if (!strcmp(path, "/api/reboot")) { text(r, 200, "rebooting now"); reboot_in(2000); }
    else if (!strcmp(path, "/api/reset_image")) { factory_reset(); buf_str(&b, "{\"status\":\"performing factory reset\"}"); jbuf(r, &b); }
    else if (!strcmp(path, "/api/snapshot")) reply(r, 200, "image/png", "", 0);
    else if (!strcmp(path, "/api/support") || !strcmp(path, "/api/anrtrace")) reply(r, 200, "application/zip", "", 0);
    else if (!strcmp(path, "/api/displayPlaybackMeasurements")) text(r, 200, "Success");
    else text(r, 404, "Not Found");
    json_free(j);
}

/* ---- settings page ---- */
static void status(Req *r) {
    Buf b = {0};
    buf_str(&b, "{\"app\":\"unifi-viewer\",\"version\":\"" APP_VERSION "\",\"protect_version\":"); buf_json(&b, S.protect_version); buf_str(&b, ",\"name\":"); buf_json(&b, S.name);
    buf_fmt(&b, ",\"mac\":\"%s\",\"ip\":\"%d.%d.%d.%d\",\"adopted\":%s,\"connected\":%s,\"uptime\":%llu,\"screen\":\"%dx%d\",\"cores\":%d,\"memory_mb\":%d,\"settings_from\":\"%s\",\"quality\":\"%s\",\"show_names\":%s,\"internal\":%s,\"can_update\":%s,\"decode\":\"%s\",\"linux\":%s,\"can_go_back\":%s,\"error\":", S.mac, my_ip[0], my_ip[1], my_ip[2], my_ip[3], S.adopted ? "true" : "false", protect_connected() ? "true" : "false", (unsigned long long)(now_ms() / 1000), SW, SH, ncpu_video, (int)(heap_used() >> 20), store_from, S.quality, S.show_names ? "true" : "false", install_is_internal() ? "true" : "false", via_loader ? "true" : "false", S.decode, IS_LINUX ? "true" : "false", update_back(0, 0) ? "true" : "false");
    buf_json(&b, protect_err()); buf_str(&b, ",\"streams\":"); video_status(&b); buf_str(&b, ",\"log\":[");
    for (int i = 0; i < 40; i++) { const char *l = log_line(i); if (!*l) break; if (i) buf_str(&b, ","); buf_json(&b, l); }
    buf_str(&b, "]}"); jbuf(r, &b);
}
static int pin_ok(Req *r, const char *pin) {
    if (now_ms() < locked) { result(r, 0, "Too many wrong PINs. Try again in a few minutes."); return 0; }
    size_t l = strlen(S.pin);
    if (pin && !strncmp(pin, S.pin, l) && (pin[l] == '\r' || pin[l] == ' ')) { bad_pins = 0; return 1; }
    if (++bad_pins >= 5) { bad_pins = 0; locked = now_ms() + 300000; }
    result(r, 0, "Wrong PIN. It is shown on the screen; press I on a keyboard to see it.");
    return 0;
}
static void web(Req *r, const char *method, const char *path, const char *pin, const char *body, size_t n) {
    if (!strcmp(method, "GET")) {
        if (!strcmp(path, "/")) reply(r, 200, "text/html; charset=utf-8", page_html, page_end - page_html);
        else if (!strcmp(path, "/api/status")) status(r);
        else text(r, 404, "Not Found");
        return;
    }
    if (strcmp(method, "POST")) { text(r, 400, "Bad request"); return; }
    if (!pin_ok(r, pin)) return;
    char msg[200] = "";
    if (!strcmp(path, "/api/update")) { int ok = update_apply(body, n, msg, sizeof msg); result(r, ok, msg); if (ok) reboot_in(2500); return; }
    if (!strcmp(path, "/api/back")) { int ok = update_back(msg, sizeof msg); result(r, ok, msg); if (ok) reboot_in(2500); return; }
    if (!strcmp(path, "/api/reboot")) { result(r, 1, "Restarting"); reboot_in(1500); return; }
    if (!strcmp(path, "/api/forget")) { factory_reset(); result(r, 1, "Forgotten. Adopt it again in Protect."); return; }
    if (!strcmp(path, "/api/drives")) { Buf b = {0}; install_list(&b); jbuf(r, &b); return; }
    Json *j = json_parse(n ? body : "{}", n ? n : 2);
    if (!j || j->type != 'o') result(r, 0, "Bad request");
    else if (!strcmp(path, "/api/settings")) {
        const char *q = json_str(j, "quality", S.quality); char old[8]; memcpy(old, S.quality, 8);
        if (!strcmp(q, "auto") || !strcmp(q, "low") || !strcmp(q, "medium") || !strcmp(q, "high")) scpy(S.quality, q, 8);
        S.show_names = json_bool(j, "show_names", S.show_names);
#ifdef UV_LINUX
        const char *d = json_str(j, "decode", S.decode); int again = 0;
        if (!strcmp(d, "auto") || !strcmp(d, "cpu")) { again = strcmp(d, S.decode) || (!strcmp(d, "auto") && !hw_name()[0]); scpy(S.decode, d, 8); if (again) hw_forget_trouble(); }
        store_save(); if (again) { result(r, 1, "Saved. Restarting to change how video is decoded."); reboot_in(2000); json_free(j); return; }
#else
        store_save();
#endif
        if (strcmp(old, S.quality)) { char *c; size_t cn; if (store_load_configure(&c, &cn)) { Json *k = json_parse(c, cn); if (k) { video_stop(); video_configure(k); json_free(k); } free(c); } }
        result(r, 1, "Saved");
    } else if (!strcmp(path, "/api/install")) { int ok = install_run(json_str(j, "drive", ""), json_bool(j, "erase", 0), json_str(j, "confirm", ""), msg, sizeof msg); result(r, ok, msg); }
    else text(r, 404, "Not Found");
    json_free(j);
}

/* ---- plumbing ---- */
static const char *header(const char *h, const char *end, const char *name) {
    size_t l = strlen(name);
    for (const char *p = h; p < end; ) { const char *e = p; while (e < end && *e != '\n') e++; if ((size_t)(e - p) > l && !strncasecmp(p, name, l) && p[l] == ':') { p += l + 1; while (*p == ' ') p++; return p; } p = e + 1; }
    return 0;
}
static void serve(Req *r) {
    conn_poll(r->c);
    if (r->done) { if (conn_drained(r->c) || now_ms() - r->t0 > 20000) { conn_close(r->c); r->c = 0; } return; }
    size_t n; char *p = conn_in(r->c, &n), *e = 0;
    for (size_t i = 0; i + 4 <= n && i < 16384; i++) if (!memcmp(p + i, "\r\n\r\n", 4)) { e = p + i + 4; break; }
    if (e) {
        const char *cl = header(p, e, "content-length"); size_t want = cl ? (size_t)atoi(cl) : 0, have = n - (e - p);
        if (want > (r->mgmt ? 1u << 18 : 64u << 20)) { text(r, 400, "Too large"); return; }
        const char *te = header(p, e, "transfer-encoding"); Buf un = {0}; int ready = have >= want;
        if (te && !strncasecmp(te, "chunked", 7)) {
            char *q = e, *end = p + n; ready = 0;
            for (;;) { char *nl = q; while (nl + 1 < end && !(nl[0] == '\r' && nl[1] == '\n')) nl++; if (nl + 1 >= end) break; size_t c = strtoul(q, 0, 16); q = nl + 2; if (!c) { ready = 1; break; } if (c > 1u << 18 || un.n > 1u << 18 || (size_t)(end - q) < c + 2) break; buf_add(&un, q, c); q += c + 2; }
        }
        if (ready) {
            char m[8] = "", path[200] = ""; size_t k = strcspn(p, " "); scpy(m, p, MIN(k + 1, 8)); const char *u = p + k + 1; size_t ul = strcspn(u, " ?\r"); scpy(path, u, MIN(ul + 1, 200));
            const char *body = te ? (un.p ? un.p : "") : e; size_t bn = te ? un.n : want;
            if (r->mgmt) mgmt(r, m, path, header(p, e, "authorization"), body, bn); else web(r, m, path, header(p, e, "x-pin"), body, bn);
            buf_free(&un); return;
        }
        buf_free(&un);
        const char *x = header(p, e, "expect"); if (x && !have && !strncmp(x, "100", 3) && now_ms() - r->t0 < 1000) { conn_send(r->c, "HTTP/1.1 100 Continue\r\n\r\n", 25); r->t0 -= 1000; }
    } else if (n > 16384) { text(r, 400, "Bad request"); return; }
    if (conn_state(r->c) == C_CLOSED || now_ms() - r->t0 > (e && !r->mgmt ? 180000 : 20000)) { conn_abort(r->c); r->c = 0; }
}
void web_poll(void) {
    for (int i = 0; i < 12; i++) if (rq[i].c) serve(&rq[i]);
    if (!net_up) return;
    if ((lm || lw) && memcmp(lip, my_ip, 4)) { if (lm) listener_close(lm); if (lw) listener_close(lw); lm = lw = 0; }
    if ((!lm || !lw) && now_ms() >= lnext) { lnext = now_ms() + 3000; memcpy(lip, my_ip, 4); if (!lm) lm = net_listen(8080, 1); if (!lw) lw = net_listen(80, 0); if (!lm || !lw) logf_("Could not open the web ports yet"); }
    int slot = -1; for (int i = 0; i < 12; i++) if (!rq[i].c) slot = i;
    for (int k = 0; k < 2 && slot >= 0; k++) {
        Listener *l = k ? lw : lm; Conn *c = l ? net_accept(l) : 0;
        if (c) { rq[slot].c = c; rq[slot].mgmt = !k; rq[slot].done = 0; rq[slot].t0 = now_ms(); break; }
    }
}
