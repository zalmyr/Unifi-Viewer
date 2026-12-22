#include "uv.h"
#include <stdarg.h>
#include <bearssl.h>

int buf_add(Buf *b, const void *d, size_t n) {
    if (b->n + n + 1 > b->cap) {
        size_t c = b->cap ? b->cap : 256;
        while (c < b->n + n + 1) c *= 2;
        char *p = realloc(b->p, c);
        if (!p) { b->oom = 1; return 0; }
        b->p = p; b->cap = c;
    }
    if (n) memcpy(b->p + b->n, d, n);
    b->n += n; b->p[b->n] = 0;
    return 1;
}
void buf_str(Buf *b, const char *s) { buf_add(b, s, strlen(s)); }
void buf_fmt(Buf *b, const char *f, ...) {
    char t[1024]; va_list a; va_start(a, f); int n = vsnprintf(t, sizeof t, f, a); va_end(a);
    buf_add(b, t, MIN((size_t)n, sizeof t - 1));
}
void buf_json(Buf *b, const char *s) {
    buf_str(b, "\"");
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { char t[2] = {'\\', (char)c}; buf_add(b, t, 2); }
        else if (c < 32) buf_fmt(b, "\\u%04x", c);
        else buf_add(b, s, 1);
    }
    buf_str(b, "\"");
}
void buf_free(Buf *b) { free(b->p); memset(b, 0, sizeof *b); }
void scpy(char *d, const char *s, size_t cap) { size_t n = strnlen(s, cap - 1); memmove(d, s, n); d[n] = 0; }

/* ---- JSON ---- */
typedef struct { const char *p, *e; int depth; } JP;
static void ws(JP *j) { while (j->p < j->e && (*j->p == ' ' || *j->p == '\n' || *j->p == '\r' || *j->p == '\t')) j->p++; }
static int hex4(const char *p) { int v = 0; for (int i = 0; i < 4; i++) { int c = p[i] | 32, d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; if (d < 0) return -1; v = v * 16 + d; } return v; }
static char *jstr(JP *j) {
    if (j->p >= j->e || *j->p != '"') return 0;
    const char *q = ++j->p;
    while (q < j->e && *q != '"') q += *q == '\\' ? 2 : 1;
    if (q >= j->e) return 0;
    char *out = malloc(q - j->p + 1), *o = out;
    if (!out) return 0;
    for (const char *p = j->p; p < q; p++) {
        if (*p != '\\') { *o++ = *p; continue; }
        switch (*++p) {
        case 'n': *o++ = '\n'; break; case 't': *o++ = '\t'; break; case 'r': *o++ = '\r'; break;
        case 'b': *o++ = 8; break; case 'f': *o++ = 12; break;
        case 'u': {
            int v = q - p > 4 ? hex4(p + 1) : -1;
            if (v < 0) { free(out); return 0; }
            p += 4;
            if (v >= 0xD800 && v < 0xDC00 && q - p > 6 && p[1] == '\\' && p[2] == 'u') { int l = hex4(p + 3); if (l >= 0xDC00 && l < 0xE000) { v = 0x10000 + ((v - 0xD800) << 10) + (l - 0xDC00); p += 6; } }
            if (v < 0x80) *o++ = (char)v;
            else if (v < 0x800) { *o++ = (char)(0xC0 | v >> 6); *o++ = (char)(0x80 | (v & 63)); }
            else if (v < 0x10000) { *o++ = (char)(0xE0 | v >> 12); *o++ = (char)(0x80 | (v >> 6 & 63)); *o++ = (char)(0x80 | (v & 63)); }
            else { *o++ = (char)(0xF0 | v >> 18); *o++ = (char)(0x80 | (v >> 12 & 63)); *o++ = (char)(0x80 | (v >> 6 & 63)); *o++ = (char)(0x80 | (v & 63)); }
            break; }
        default: *o++ = *p;
        }
    }
    *o = 0; j->p = q + 1;
    return out;
}
static Json *jval(JP *j) {
    ws(j);
    if (j->p >= j->e || j->depth > 64) return 0;
    Json *v = calloc(1, sizeof *v);
    if (!v) return 0;
    v->raw = j->p;
    char c = *j->p;
    if (c == '{' || c == '[') {
        v->type = c == '{' ? 'o' : 'a';
        char end = c == '{' ? '}' : ']';
        Json **tail = &v->child;
        j->p++; j->depth++; ws(j);
        if (j->p < j->e && *j->p == end) j->p++;
        else for (;;) {
            char *k = 0;
            if (end == '}') {
                ws(j); k = jstr(j); ws(j);
                if (!k || j->p >= j->e || *j->p != ':') { free(k); goto bad; }
                j->p++;
            }
            Json *ch = jval(j);
            if (!ch) { free(k); goto bad; }
            ch->key = k; *tail = ch; tail = &ch->next;
            ws(j);
            if (j->p >= j->e) goto bad;
            if (*j->p == ',') { j->p++; continue; }
            if (*j->p == end) { j->p++; break; }
            goto bad;
        }
        j->depth--;
    } else if (c == '"') { v->type = 's'; if (!(v->str = jstr(j))) goto bad; }
    else if (j->e - j->p >= 4 && !memcmp(j->p, "true", 4)) { v->type = 't'; v->num = 1; j->p += 4; }
    else if (j->e - j->p >= 5 && !memcmp(j->p, "false", 5)) { v->type = 'f'; j->p += 5; }
    else if (j->e - j->p >= 4 && !memcmp(j->p, "null", 4)) { v->type = 'z'; j->p += 4; }
    else {
        char t[40]; int n = 0;
        while (j->p < j->e && n < 39 && ((*j->p >= '0' && *j->p <= '9') || strchr("+-.eE", *j->p))) t[n++] = *j->p++;
        t[n] = 0;
        if (!n) goto bad;
        v->type = 'n'; v->num = strtod(t, 0);
    }
    v->rawlen = j->p - v->raw;
    return v;
bad:
    json_free(v);
    return 0;
}
Json *json_parse(const char *s, size_t n) {
    JP j = {s, s + n, 0};
    Json *v = jval(&j);
    if (v) { ws(&j); if (j.p != j.e) { json_free(v); return 0; } }
    return v;
}
void json_free(Json *j) { while (j) { Json *n = j->next; json_free(j->child); free(j->key); free(j->str); free(j); j = n; } }
Json *json_get(const Json *o, const char *key) {
    if (!o || o->type != 'o') return 0;
    for (Json *c = o->child; c; c = c->next) if (!strcmp(c->key, key)) return c;
    return 0;
}
const char *json_str(const Json *o, const char *k, const char *d) { Json *v = json_get(o, k); return v && v->type == 's' ? v->str : d; }
double json_num(const Json *o, const char *k, double d) { Json *v = json_get(o, k); return v && v->type == 'n' ? v->num : d; }
int json_bool(const Json *o, const char *k, int d) { Json *v = json_get(o, k); return v && (v->type == 't' || v->type == 'f') ? v->type == 't' : d; }

/* ---- encodings ---- */
void hex_enc(const void *d, size_t n, char *out) { const uint8_t *p = d; for (size_t i = 0; i < n; i++) { out[i * 2] = "0123456789abcdef"[p[i] >> 4]; out[i * 2 + 1] = "0123456789abcdef"[p[i] & 15]; } out[n * 2] = 0; }
size_t hex_dec(const char *s, void *out, size_t cap) {
    uint8_t *o = out; size_t n = 0;
    while (n < cap && s[0] && s[1]) {
        int v = 0; for (int i = 0; i < 2; i++) { int c = s[i] | 32, d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; if (d < 0) return n; v = v * 16 + d; }
        o[n++] = (uint8_t)v; s += 2;
    }
    return n;
}
static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
void b64_enc(const void *d, size_t n, char *out) {
    const uint8_t *p = d;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = p[i] << 16 | (i + 1 < n ? p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
        *out++ = B64[v >> 18]; *out++ = B64[v >> 12 & 63]; *out++ = i + 1 < n ? B64[v >> 6 & 63] : '='; *out++ = i + 2 < n ? B64[v & 63] : '=';
    }
    *out = 0;
}
size_t b64_dec(const char *s, size_t n, char *out, size_t cap) {
    uint32_t v = 0; int bits = 0; size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        const char *q = s[i] ? strchr(B64, s[i]) : 0;
        if (!q) break;
        v = v << 6 | (uint32_t)(q - B64); bits += 6;
        if (bits >= 8) { bits -= 8; if (o + 1 >= cap) break; out[o++] = (char)(v >> bits); }
    }
    out[o] = 0;
    return o;
}
int parse_ip(const char *s, uint8_t ip[4], int *port) {
    for (int i = 0; i < 4; i++) {
        int v = 0, n = 0;
        while (*s >= '0' && *s <= '9' && n < 3) { v = v * 10 + *s++ - '0'; n++; }
        if (!n || v > 255) return 0;
        ip[i] = (uint8_t)v;
        if (i < 3 && *s++ != '.') return 0;
    }
    if (*s == ':') { int p = atoi(s + 1); if (p > 0 && p < 65536 && port) *port = p; }
    else if (*s) return 0;
    return 1;
}

/* ---- inflate (RFC 1950/1951): Protect may compress control messages ---- */
typedef struct { const uint8_t *p, *e; uint32_t b; int n, bad; } BR;
static int bits(BR *r, int n) {
    while (r->n < n) { if (r->p >= r->e) { r->bad = 1; return 0; } r->b |= (uint32_t)*r->p++ << r->n; r->n += 8; }
    int v = (int)(r->b & ((1u << n) - 1)); r->b >>= n; r->n -= n;
    return v;
}
typedef struct { uint16_t count[16], sym[288]; } Huff;
static void hbuild(Huff *h, const uint8_t *len, int n) {
    uint16_t off[16]; memset(h->count, 0, sizeof h->count);
    for (int i = 0; i < n; i++) h->count[len[i]]++;
    h->count[0] = 0; off[1] = 0;
    for (int i = 1; i < 15; i++) off[i + 1] = off[i] + h->count[i];
    for (int i = 0; i < n; i++) if (len[i]) h->sym[off[len[i]]++] = (uint16_t)i;
}
static int hsym(BR *r, const Huff *h) {
    int code = 0, first = 0, idx = 0;
    for (int l = 1; l < 16; l++) {
        code |= bits(r, 1); if (r->bad) return -1;
        int c = h->count[l];
        if (code - c < first) return h->sym[idx + code - first];
        idx += c; first = (first + c) << 1; code <<= 1;
    }
    r->bad = 1; return -1;
}
int inflate_zlib(const uint8_t *in, size_t n, Buf *out, size_t max) {
    static const uint16_t lb[] = {3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258}, le[] = {0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0},
        db[] = {1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577}, de[] = {0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13};
    static const uint8_t ord[] = {16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15};
    static Huff hl, hd; uint8_t len[320];
    if (n < 6 || (in[0] & 15) != 8 || (in[0] << 8 | in[1]) % 31 || (in[1] & 32)) return 0;
    BR r = {in + 2, in + n - 4, 0, 0, 0};
    for (int last = 0; !last && !r.bad; ) {
        last = bits(&r, 1); int type = bits(&r, 2);
        if (type == 0) {
            r.b = 0; r.n = 0;
            if (r.e - r.p < 4) return 0;
            size_t l = r.p[0] | r.p[1] << 8; r.p += 4;
            if ((size_t)(r.e - r.p) < l || out->n + l > max || !buf_add(out, r.p, l)) return 0;
            r.p += l; continue;
        }
        if (type == 3) return 0;
        if (type == 1) {
            for (int i = 0; i < 288; i++) len[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
            hbuild(&hl, len, 288); memset(len, 5, 30); hbuild(&hd, len, 30);
        } else {
            int nl = bits(&r, 5) + 257, nd = bits(&r, 5) + 1, nc = bits(&r, 4) + 4;
            if (nl > 286 || nd > 30) return 0;
            memset(len, 0, 19); for (int i = 0; i < nc; i++) len[ord[i]] = (uint8_t)bits(&r, 3);
            hbuild(&hl, len, 19);
            for (int i = 0; i < nl + nd; ) {
                int s = hsym(&r, &hl); if (s < 0) return 0;
                if (s < 16) { len[i++] = (uint8_t)s; continue; }
                int prev = 0, rep = s == 16 ? 3 + bits(&r, 2) : s == 17 ? 3 + bits(&r, 3) : 11 + bits(&r, 7);
                if (s == 16) { if (!i) return 0; prev = len[i - 1]; }
                if (i + rep > nl + nd) return 0;
                while (rep--) len[i++] = (uint8_t)prev;
            }
            uint8_t dl[32]; memcpy(dl, len + nl, nd); hbuild(&hl, len, nl); hbuild(&hd, dl, nd);
        }
        for (;;) {
            int s = hsym(&r, &hl); if (s < 0) return 0;
            if (s == 256) break;
            if (out->n >= max) return 0;
            if (s < 256) { char c = (char)s; if (!buf_add(out, &c, 1)) return 0; continue; }
            s -= 257; if (s > 28) return 0;
            int l = lb[s] + bits(&r, le[s]), d = hsym(&r, &hd); if (d < 0 || d > 29) return 0;
            size_t dist = db[d] + bits(&r, de[d]);
            if (dist > out->n || out->n + l > max) return 0;
            while (l--) { char c = out->p[out->n - dist]; if (!buf_add(out, &c, 1)) return 0; }
        }
    }
    return !r.bad;
}

/* ---- random ---- */
static br_hmac_drbg_context drbg;
static uint64_t tsc(void) { uint32_t a, d; __asm__ volatile("rdtsc" : "=a"(a), "=d"(d)); return (uint64_t)d << 32 | a; }
#ifdef UV_LINUX
#include <sys/random.h>
void rnd_init(void) { uint8_t s[64]; size_t n = 0; while (n < sizeof s) { ssize_t k = getrandom(s + n, sizeof s - n, 0); if (k > 0) n += (size_t)k; } br_hmac_drbg_init(&drbg, &br_sha256_vtable, s, sizeof s); memset(s, 0, sizeof s); }
#else
typedef struct { EFI_STATUS (EFIAPI *GetInfo)(void *, UINTN *, EFI_GUID *); EFI_STATUS (EFIAPI *GetRNG)(void *, EFI_GUID *, UINTN, UINT8 *); } RNGP;
void rnd_init(void) {
    static EFI_GUID g = {0x3152bca5, 0xeade, 0x433d, {0x86, 0x2e, 0xc0, 0x1c, 0xdc, 0x29, 0x1f, 0x44}};
    struct { uint8_t fw[32]; uint64_t hw[8], jit[64]; EFI_TIME t; } s; memset(&s, 0, sizeof s);
    RNGP *r = 0;
    if (BS->LocateProtocol(&g, 0, (void **)&r) == EFI_SUCCESS && r) r->GetRNG(r, 0, 32, s.fw);
    uint32_t a = 1, b, c, d; __asm__("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
    if (c >> 30 & 1) for (int i = 0; i < 8; i++) for (int k = 0; k < 10; k++) { uint8_t ok; __asm__ volatile("rdrand %0; setc %1" : "=r"(s.hw[i]), "=qm"(ok)); if (ok) break; }
    for (int i = 0; i < 64; i++) { BS->Stall(20 + (tsc() & 15)); s.jit[i] = tsc(); }          /* timing jitter for boxes with neither */
    RS->GetTime(&s.t, 0);
    br_hmac_drbg_init(&drbg, &br_sha256_vtable, &s, sizeof s);
    memset(&s, 0, sizeof s);
}
#endif
void rnd(void *out, size_t n) { uint64_t t = tsc(); br_hmac_drbg_update(&drbg, &t, sizeof t); br_hmac_drbg_generate(&drbg, out, n); }
void uuid_new(char o[37]) {
    uint8_t u[16]; char h[33]; rnd(u, 16); u[6] = (u[6] & 15) | 0x40; u[8] = (u[8] & 63) | 0x80; hex_enc(u, 16, h);
    snprintf(o, 37, "%.8s-%.4s-%.4s-%.4s-%.12s", h, h + 8, h + 12, h + 16, h + 20);
}
