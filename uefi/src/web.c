/* One small HTTP server for two ports: 8080 (HTTPS) is what Protect talks to for adoption,
 * 443 (HTTPS) is our own settings page; 80 only sends browsers there.
 * The page shows nothing before signing in. The PIN on the screen is only good for choosing the password, once.
 * After that the password is the only way in, until somebody at the PC resets it with the keyboard. */
#include "uv.h"
#include "bearssl.h"
#ifdef UV_LINUX
#define RO ".section .rodata\n"
#else
#define RO ".section .rdata,\"dr\"\n"
#endif
__asm__(RO ".globl page_html\npage_html:\n.incbin \"web/index.html\"\n.globl page_end\npage_end:\n.byte 0\n.text\n");
extern const char page_html[], page_end[];

enum { MGMT, PAGE, HOP };
typedef struct { Conn *c; int kind, done; uint64_t t0; } Req;
static Req rq[12]; static Listener *ls[3]; static uint8_t lip[4]; static uint64_t lnext;

static void reply(Req *r, int code, const char *type, const void *d, size_t n) {
    const char *m = code == 200 ? "OK" : code == 400 ? "Bad Request" : code == 401 ? "Unauthorized" : code == 403 ? "Forbidden" : code == 404 ? "Not Found" : code == 501 ? "Not Implemented" : "Error";
    static const char guard[] = "X-Frame-Options: DENY\r\nX-Content-Type-Options: nosniff\r\nReferrer-Policy: no-referrer\r\nContent-Security-Policy: default-src 'none'; style-src 'unsafe-inline'; script-src 'unsafe-inline'; connect-src 'self'; form-action 'none'; base-uri 'none'; frame-ancestors 'none'\r\n";
    char h[700]; snprintf(h, sizeof h, "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %llu\r\nCache-Control: no-store\r\n%sConnection: close\r\n\r\n", code, m, type, (unsigned long long)n, r->kind == PAGE ? guard : "");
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
/* ---- signing in ---- */
#define ROUNDS 50000
static struct { char id[33]; uint64_t used; } ses[4];
static int wrong; static uint64_t locked;                               /* counted for everybody together, so more addresses don't give more tries */
static int same(const char *a, const char *b, size_t n) { int d = 0; for (size_t i = 0; i < n; i++) d |= a[i] ^ b[i]; return !d; }
static void stretch(const char *pw, const uint8_t salt[16], int rounds, uint8_t out[32]) {      /* PBKDF2-HMAC-SHA256, one block */
    br_hmac_key_context k; br_hmac_context h; uint8_t u[32]; br_hmac_key_init(&k, &br_sha256_vtable, pw, strlen(pw));
    br_hmac_init(&h, &k, 0); br_hmac_update(&h, salt, 16); br_hmac_update(&h, "\0\0\0\1", 4); br_hmac_out(&h, u); memcpy(out, u, 32);
    for (int i = 1; i < rounds; i++) { br_hmac_init(&h, &k, 0); br_hmac_update(&h, u, 32); br_hmac_out(&h, u); for (int j = 0; j < 32; j++) out[j] ^= u[j]; }
}
static void password_set(const char *pw) {
    uint8_t salt[16], h[32]; char a[33], b[65]; rnd(salt, 16); stretch(pw, salt, ROUNDS, h); hex_enc(salt, 16, a); hex_enc(h, 32, b);
    snprintf(S.web_pass, sizeof S.web_pass, "%d$%s$%s", ROUNDS, a, b); store_save();
}
static int password_ok(const char *pw) {
    uint8_t salt[16], h[32]; char s[33] = "", b[65]; const char *a = strchr(S.web_pass, '$'), *c = a ? strchr(a + 1, '$') : 0; int n = atoi(S.web_pass);
    if (!c || c - a != 33 || strlen(c + 1) != 64 || n < 1 || n > 1000000) return 0;
    memcpy(s, a + 1, 32); if (hex_dec(s, salt, 16) != 16) return 0;
    stretch(pw, salt, n, h); hex_enc(h, 32, b); return same(b, c + 1, 64);
}
static int signed_in(const char *id, int touch) {                       /* half an hour after the last thing somebody did, not the page's own refreshing */
    if (!id || strcspn(id, " \r\n") != 32) return 0;
    for (int i = 0; i < 4; i++) if (ses[i].id[0] && now_ms() - ses[i].used < 1800000 && same(ses[i].id, id, 32)) { if (touch) ses[i].used = now_ms(); return i + 1; }
    return 0;
}
static void session(Req *r) {
    int k = 0; for (int i = 1; i < 4; i++) if (!ses[i].id[0] || (ses[k].id[0] && ses[i].used < ses[k].used)) k = i;
    uint8_t x[16]; rnd(x, 16); hex_enc(x, 16, ses[k].id); ses[k].used = now_ms(); wrong = 0; locked = 0;
    Buf b = {0}; buf_fmt(&b, "{\"ok\":true,\"session\":\"%s\"}", ses[k].id); jbuf(r, &b);
}
static int may_try(Req *r) {
    if (now_ms() >= locked) return 1;
    int m = (int)((locked - now_ms() + 59999) / 60000); char t[100]; snprintf(t, sizeof t, "Too many wrong tries. Try again in %d minute%s.", m, m == 1 ? "" : "s"); result(r, 0, t); return 0;
}
static void refuse(Req *r, const char *msg) {
    const uint8_t *p = conn_peer(r->c); logf_("Settings page: wrong PIN or password from %d.%d.%d.%d", p[0], p[1], p[2], p[3]);
    if (++wrong >= 5) locked = now_ms() + 60000ull * MIN(60, 1 << MIN(wrong - 5, 6));       /* 1, 2, 4 ... 60 minutes */
    result(r, 0, msg);
}
void web_password_reset(void) { S.web_pass[0] = 0; store_new_pin(); store_save(); memset(ses, 0, sizeof ses); wrong = 0; locked = 0; logf_("The settings password was reset at the PC"); }
static void sign_in(Req *r, const char *path, Json *j, const char *id) {
    const char *pw = json_str(j, "password", ""), *nw = json_str(j, "new", ""); int setup = !S.web_pass[0], in = signed_in(id, 1);
    if (!strcmp(path, "/api/logout")) { if (in) memset(&ses[in - 1], 0, sizeof ses[0]); result(r, 1, "Signed out"); return; }
    if (!may_try(r)) return;
    if (!strcmp(path, "/api/login")) {
        if (setup) result(r, 0, "Choose a password first.");
        else if (strlen(pw) > 128 || !password_ok(pw)) refuse(r, "Wrong password.");
        else session(r);
        return;
    }
    if (strcmp(path, setup ? "/api/setup" : "/api/password")) { result(r, 0, setup ? "Choose a password first." : "A password is already set."); return; }
    if (strlen(nw) < 8 || strlen(nw) > 128) { result(r, 0, "Use at least 8 characters."); return; }
    if (setup) { const char *pin = json_str(j, "pin", ""); if (strlen(pin) != 6 || strlen(S.pin) != 6 || !same(pin, S.pin, 6)) { refuse(r, "Wrong PIN. It is shown on the PC's screen; press I on its keyboard to see it."); return; } }
    else if (!in) { result(r, 0, "Sign in first."); return; }
    else if (strlen(pw) > 128 || !password_ok(pw)) { refuse(r, "The current password is wrong."); return; }
    password_set(nw); memset(ses, 0, sizeof ses); logf_("Settings page: new password"); session(r);
}

/* ---- erasing a drive needs somebody in front of the PC: a code on its screen, for that drive, for two minutes ---- */
static struct { char code[8], drive[40], what[80]; uint64_t until; int tries; } wipe;
const char *web_code(const char **what) { if (wipe.until && now_ms() > wipe.until) wipe.until = 0; *what = wipe.what; return wipe.until ? wipe.code : 0; }
static int wipe_ok(Req *r, const char *drive, const char *code) {
    const char *w; int on = web_code(&w) && !strcmp(wipe.drive, drive);
    if (!*code) {
        uint32_t x; rnd(&x, 4); snprintf(wipe.code, 8, "%06u", x % 1000000); scpy(wipe.drive, drive, sizeof wipe.drive); snprintf(wipe.what, sizeof wipe.what, "Code to erase %s", wipe.drive);
        wipe.until = now_ms() + 120000; wipe.tries = 0; Buf b = {0}; buf_str(&b, "{\"ok\":false,\"need_code\":true}"); jbuf(r, &b); return 0;
    }
    if (!on) { result(r, 0, "That code has expired. Start again."); return 0; }
    if (strlen(code) != 6 || !same(code, wipe.code, 6)) { if (++wipe.tries >= 3) wipe.until = 0; result(r, 0, wipe.until ? "Wrong code. Nothing was erased." : "Wrong code three times. Nothing was erased. Start again."); return 0; }
    wipe.until = 0; return 1;
}
static void web(Req *r, const char *method, const char *path, const char *id, const char *body, size_t n) {
    int in = signed_in(id, !strcmp(method, "POST"));
    if (!strcmp(method, "GET")) {
        if (!strcmp(path, "/")) reply(r, 200, "text/html; charset=utf-8", page_html, page_end - page_html);
        else if (!strcmp(path, "/api/state")) { Buf b = {0}; buf_fmt(&b, "{\"app\":\"unifi-viewer\",\"setup\":%s,\"signed_in\":%s}", S.web_pass[0] ? "false" : "true", in ? "true" : "false"); jbuf(r, &b); }
        else if (!strcmp(path, "/api/status") && !in) text(r, 401, "Sign in first");
        else if (!strcmp(path, "/api/status")) status(r);
        else text(r, 404, "Not Found");
        return;
    }
    if (strcmp(method, "POST")) { text(r, 400, "Bad request"); return; }
    int door = !strcmp(path, "/api/login") || !strcmp(path, "/api/logout") || !strcmp(path, "/api/setup") || !strcmp(path, "/api/password");
    if (!in && !door) { text(r, 401, "Sign in first"); return; }
    char msg[200] = "";
    if (!strcmp(path, "/api/update")) { int ok = update_apply(body, n, msg, sizeof msg); result(r, ok, msg); if (ok) reboot_in(2500); return; }
    if (!strcmp(path, "/api/back")) { int ok = update_back(msg, sizeof msg); result(r, ok, msg); if (ok) reboot_in(2500); return; }
    if (!strcmp(path, "/api/reboot")) { result(r, 1, "Restarting"); reboot_in(1500); return; }
    if (!strcmp(path, "/api/forget")) { factory_reset(); result(r, 1, "Forgotten. Adopt it again in Protect."); return; }
    if (!strcmp(path, "/api/drives")) { Buf b = {0}; install_list(&b); jbuf(r, &b); return; }
    Json *j = json_parse(n ? body : "{}", n ? n : 2);
    if (!j || j->type != 'o') result(r, 0, "Bad request");
    else if (door) sign_in(r, path, j, id);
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
    } else if (!strcmp(path, "/api/install")) {
        const char *d = json_str(j, "drive", ""); int e = json_bool(j, "erase", 0);
        if (!e || wipe_ok(r, d, json_str(j, "code", ""))) { int ok = install_run(d, e, d, msg, sizeof msg); result(r, ok, msg); }
    }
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
        if (r->kind == HOP) { char h[200]; int k = snprintf(h, sizeof h, "HTTP/1.1 302 Found\r\nLocation: https://%d.%d.%d.%d/\r\nContent-Length: 0\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n", my_ip[0], my_ip[1], my_ip[2], my_ip[3]); conn_send(r->c, h, k); r->done = 1; r->t0 = now_ms(); return; }
        const char *cl = header(p, e, "content-length"); size_t want = cl ? (size_t)atoi(cl) : 0, have = n - (e - p);
        if (want > (r->kind == MGMT ? 1u << 18 : signed_in(header(p, e, "x-session"), 0) ? 64u << 20 : 4096)) { text(r, 400, "Too large"); return; }
        const char *te = header(p, e, "transfer-encoding"); Buf un = {0}; int ready = have >= want;
        if (te && !strncasecmp(te, "chunked", 7)) {
            char *q = e, *end = p + n; ready = 0;
            for (;;) { char *nl = q; while (nl + 1 < end && !(nl[0] == '\r' && nl[1] == '\n')) nl++; if (nl + 1 >= end) break; size_t c = strtoul(q, 0, 16); q = nl + 2; if (!c) { ready = 1; break; } if (c > 1u << 18 || un.n > 1u << 18 || (size_t)(end - q) < c + 2) break; buf_add(&un, q, c); q += c + 2; }
        }
        if (ready) {
            char m[8] = "", path[200] = ""; size_t k = strcspn(p, " "); scpy(m, p, MIN(k + 1, 8)); const char *u = p + k + 1; size_t ul = strcspn(u, " ?\r"); scpy(path, u, MIN(ul + 1, 200));
            const char *body = te ? (un.p ? un.p : "") : e; size_t bn = te ? un.n : want;
            if (r->kind == MGMT) mgmt(r, m, path, header(p, e, "authorization"), body, bn); else web(r, m, path, header(p, e, "x-session"), body, bn);
            buf_free(&un); return;
        }
        buf_free(&un);
        const char *x = header(p, e, "expect"); if (x && !have && !strncmp(x, "100", 3) && now_ms() - r->t0 < 1000) { conn_send(r->c, "HTTP/1.1 100 Continue\r\n\r\n", 25); r->t0 -= 1000; }
    } else if (n > 16384) { text(r, 400, "Bad request"); return; }
    if (conn_state(r->c) == C_CLOSED || now_ms() - r->t0 > (e && r->kind == PAGE ? 180000 : 20000)) { conn_abort(r->c); r->c = 0; }
}
static int nearby(const uint8_t *a) { return a[0] == 10 || a[0] == 127 || (a[0] == 172 && (a[1] & 0xF0) == 16) || (a[0] == 192 && a[1] == 168) || (a[0] == 169 && a[1] == 254) || (a[0] == 100 && (a[1] & 0xC0) == 64); }
void web_poll(void) {
    static const int port[3] = {8080, 443, 80};
    for (int i = 0; i < 12; i++) if (rq[i].c) serve(&rq[i]);
    if (!net_up) return;
    int moved = memcmp(lip, my_ip, 4), shut = 0;
    for (int k = 0; k < 3; k++) { if (ls[k] && moved) { listener_close(ls[k]); ls[k] = 0; } shut |= !ls[k]; }
    if (shut && now_ms() >= lnext) {
        lnext = now_ms() + 3000; memcpy(lip, my_ip, 4); int bad = 0;
        for (int k = 0; k < 3; k++) if (!ls[k] && !(ls[k] = net_listen(port[k], k != HOP))) bad = 1;
        if (bad) logf_("Could not open the web ports yet");
    }
    int slot = -1, pages = 0; for (int i = 0; i < 12; i++) if (!rq[i].c) slot = i; else pages += rq[i].kind != MGMT;
    for (int k = 0; k < (pages < 8 ? 3 : 1) && slot >= 0; k++) {         /* browsers can't use up the places Protect needs */
        Conn *c = ls[k] ? net_accept(ls[k]) : 0;
        if (c && k != MGMT && !nearby(conn_peer(c))) { conn_abort(c); break; }          /* the settings page is for the local network */
        if (c) { rq[slot].c = c; rq[slot].kind = k; rq[slot].done = 0; rq[slot].t0 = now_ms(); break; }
    }
}
