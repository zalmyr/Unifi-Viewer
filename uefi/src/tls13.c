/* TLS 1.3 client (RFC 8446) on BearSSL's primitives; BearSSL itself stops at 1.2, and Protect's camera port only takes 1.3.
 * One round trip, X25519, no resumption. Like the real Viewport it accepts whatever certificate the camera port shows: the
 * address and the one-time stream name come over the control connection, whose certificate is pinned. */
#ifndef T13_TEST
#include "uv.h"
#endif
#include <bearssl.h>
typedef struct T13 T13;
#define MAXREC (16384 + 256)
typedef struct { br_aes_gen_ctr_keys aes; const br_block_ctr_class *cv; uint8_t key[32], iv[12]; uint64_t seq; uint8_t sec[48]; int on; } Dir;
struct T13 {
    T13pub pub; int state, suite, hl, kl, want_cert; const br_hash_class *hc; br_hash_compat_context tr;
    uint8_t priv[32], sid[32], hs[48], c_ap[48]; Dir rx, tx; Buf ch, msg; uint8_t rec[5 + MAXREC]; size_t rn;
};
enum { WAIT_SH, WAIT_EE, WAIT_CERT, WAIT_CV, WAIT_FIN, OPEN };

static int bad(T13 *t, const char *e) { if (!t->pub.closed) { t->pub.closed = 1; scpy(t->pub.err, e, sizeof t->pub.err); } return 0; }
static void hmac(const br_hash_class *h, const void *k, size_t kn, const void *a, size_t an, const void *b, size_t bn, const void *c, size_t cn, uint8_t *o) {
    br_hmac_key_context kc; br_hmac_context x; br_hmac_key_init(&kc, h, k, kn); br_hmac_init(&x, &kc, 0);
    if (an) br_hmac_update(&x, a, an);
    if (bn) br_hmac_update(&x, b, bn);
    if (cn) br_hmac_update(&x, c, cn);
    br_hmac_out(&x, o);
}
/* HKDF-Expand-Label; every output here fits in one hash block */
static void label(T13 *t, const uint8_t *sec, const char *l, const uint8_t *ctx, int cn, uint8_t *o, int n) {
    uint8_t i[128], r[64], one = 1; int k = 0, ll = (int)strlen(l);
    i[k++] = 0; i[k++] = (uint8_t)n; i[k++] = (uint8_t)(6 + ll); memcpy(i + k, "tls13 ", 6); k += 6; memcpy(i + k, l, ll); k += ll;
    i[k++] = (uint8_t)cn; if (cn) memcpy(i + k, ctx, cn);
    k += cn; hmac(t->hc, sec, t->hl, i, k, &one, 1, 0, 0, r); memcpy(o, r, n);
}
static void thash(T13 *t, uint8_t *o) { br_hash_compat_context c = t->tr; t->hc->out(&c.vtable, o); }
static void keys(T13 *t, Dir *d, const uint8_t *sec) {
    memcpy(d->sec, sec, t->hl); d->seq = 0; d->on = 1;
    label(t, sec, "key", 0, 0, d->key, t->kl); label(t, sec, "iv", 0, 0, d->iv, 12);
    if (t->suite != 0x1303) { d->cv = br_aes_x86ni_ctr_get_vtable(); if (!d->cv) d->cv = &br_aes_ct64_ctr_vtable; d->cv->init(&d->aes.vtable, d->key, t->kl); }
}
static void seal(T13 *t, Dir *d, int enc, const uint8_t hdr[5], uint8_t *p, size_t n, uint8_t tag[16]) {
    uint8_t iv[12]; memcpy(iv, d->iv, 12); for (int i = 0; i < 8; i++) iv[4 + i] ^= (uint8_t)(d->seq >> (56 - 8 * i));
    d->seq++;
    if (t->suite == 0x1303) { br_chacha20_run f = br_chacha20_sse2_get(); br_poly1305_ctmul_run(d->key, iv, p, n, hdr, 5, tag, f ? f : br_chacha20_ct_run, enc); return; }
    br_ghash gh = br_ghash_pclmul_get(); br_gcm_context g; br_gcm_init(&g, &d->aes.vtable, gh ? gh : br_ghash_ctmul64);
    br_gcm_reset(&g, iv, 12); br_gcm_aad_inject(&g, hdr, 5); br_gcm_flip(&g); br_gcm_run(&g, enc, p, n); br_gcm_get_tag(&g, tag);
}
static int put(T13 *t, int type, const void *d, size_t n) {             /* one record out */
    if (!t->tx.on) { uint8_t h[5] = {(uint8_t)type, 3, t->suite ? 3 : 1, (uint8_t)(n >> 8), (uint8_t)n}; return buf_add(&t->pub.out, h, 5) && buf_add(&t->pub.out, d, n); }
    size_t l = n + 17; uint8_t h[5] = {23, 3, 3, (uint8_t)(l >> 8), (uint8_t)l}, ty = (uint8_t)type, tag[16] = {0}; Buf *o = &t->pub.out;
    if (!buf_add(o, h, 5) || !buf_add(o, d, n) || !buf_add(o, &ty, 1) || !buf_add(o, tag, 16)) return bad(t, "out of memory");
    uint8_t *p = (uint8_t *)o->p + o->n - l; seal(t, &t->tx, 1, h, p, n + 1, p + n + 1); return 1;
}
int t13_send(T13pub *p, const void *d, size_t n) {
    T13 *t = (T13 *)p; const uint8_t *s = d;
    while (n) { size_t k = n < 16000 ? n : 16000; if (!put(t, 23, s, k)) return 0; s += k; n -= k; }
    return 1;
}
T13pub *t13_new(void) {
    T13 *t = calloc(1, sizeof *t); uint8_t b[256], r[32], pk[32]; int k = 0; if (!t) return 0;
    rnd(t->priv, 32); rnd(r, 32); rnd(t->sid, 32); br_ec_get_default()->mulgen(pk, t->priv, 32, BR_EC_curve25519);
    static const uint8_t suites[] = {0, 6, 0x13, 1, 0x13, 2, 0x13, 3, 1, 0}, ext[] = {0, 43, 0, 3, 2, 3, 4,  0, 10, 0, 4, 0, 2, 0, 29,
        0, 13, 0, 20, 0, 18, 8, 4, 8, 5, 8, 6, 4, 3, 5, 3, 6, 3, 4, 1, 5, 1, 6, 1,  0, 51, 0, 38, 0, 36, 0, 29, 0, 32};
    int en = (int)sizeof ext + 32, bn = 2 + 32 + 33 + (int)sizeof suites + 2 + en;
    b[k++] = 1; b[k++] = 0; b[k++] = (uint8_t)(bn >> 8); b[k++] = (uint8_t)bn; b[k++] = 3; b[k++] = 3; memcpy(b + k, r, 32); k += 32;
    b[k++] = 32; memcpy(b + k, t->sid, 32); k += 32; memcpy(b + k, suites, sizeof suites); k += sizeof suites;
    b[k++] = (uint8_t)(en >> 8); b[k++] = (uint8_t)en; memcpy(b + k, ext, sizeof ext); k += sizeof ext; memcpy(b + k, pk, 32); k += 32;
    if (!buf_add(&t->ch, b, k) || !put(t, 22, b, k)) bad(t, "out of memory");
    return &t->pub;
}
void t13_free(T13pub *p) { T13 *t = (T13 *)p; if (!t) return; buf_free(&t->ch); buf_free(&t->msg); buf_free(&p->in); buf_free(&p->out); memset(t, 0, sizeof *t); free(t); }

static int server_hello(T13 *t, const uint8_t *m, size_t n) {          /* m: whole message with its 4-byte header */
    static const uint8_t retry[8] = {0xCF, 0x21, 0xAD, 0x74, 0xE5, 0x9A, 0x61, 0x11}; const uint8_t *ks = 0; int ver = 0;
    if (n < 4 + 2 + 32 + 1 + 32 + 3 + 2) return bad(t, "TLS 1.3: short hello");
    if (!memcmp(m + 6, retry, 8)) return bad(t, "TLS 1.3: the console wants another key type");
    size_t o = 38, sl = m[o++]; if (sl != 32 || memcmp(m + o, t->sid, 32)) return bad(t, "the console does not speak TLS 1.3");
    o += 32; t->suite = m[o] << 8 | m[o + 1]; o += 3;
    size_t e = o + 2 + (m[o] << 8 | m[o + 1]); o += 2; if (e != n) return bad(t, "TLS 1.3: bad hello");
    while (o + 4 <= e) {
        int ty = m[o] << 8 | m[o + 1]; size_t l = m[o + 2] << 8 | m[o + 3]; o += 4; if (o + l > e) return bad(t, "TLS 1.3: bad hello");
        if (ty == 43 && l == 2) ver = m[o] << 8 | m[o + 1];
        if (ty == 51 && l == 36 && m[o + 1] == 29 && !m[o] && m[o + 3] == 32) ks = m + o + 4;
        o += l;
    }
    if (ver != 0x0304 || !ks) return bad(t, "the console does not speak TLS 1.3");
    if (t->suite == 0x1301) { t->hc = &br_sha256_vtable; t->hl = 32; t->kl = 16; }
    else if (t->suite == 0x1302) { t->hc = &br_sha384_vtable; t->hl = 48; t->kl = 32; }
    else if (t->suite == 0x1303) { t->hc = &br_sha256_vtable; t->hl = 32; t->kl = 32; }
    else return bad(t, "TLS 1.3: unknown cipher");
    t->pub.suite = t->suite;
    uint8_t z[48] = {0}, sh[32], x[48], em[48], th[48], c[48], s[48], any = 0;
    memcpy(sh, ks, 32); if (!br_ec_get_default()->mul(sh, 32, t->priv, 32, BR_EC_curve25519)) return bad(t, "TLS 1.3: bad key");
    for (int i = 0; i < 32; i++) any |= sh[i];
    if (!any) return bad(t, "TLS 1.3: bad key");
    memset(t->priv, 0, 32);
    t->hc->init(&t->tr.vtable); t->hc->out(&t->tr.vtable, em); t->hc->init(&t->tr.vtable);
    t->hc->update(&t->tr.vtable, t->ch.p, t->ch.n); t->hc->update(&t->tr.vtable, m, n); thash(t, th);
    hmac(t->hc, z, t->hl, z, t->hl, 0, 0, 0, 0, x);                     /* early secret */
    label(t, x, "derived", em, t->hl, x, t->hl);
    hmac(t->hc, x, t->hl, sh, 32, 0, 0, 0, 0, t->hs);                   /* handshake secret */
    label(t, t->hs, "c hs traffic", th, t->hl, c, t->hl); label(t, t->hs, "s hs traffic", th, t->hl, s, t->hl);
    keys(t, &t->rx, s); memcpy(t->tx.sec, c, 48);                       /* ours starts with our Finished */
    label(t, t->hs, "derived", em, t->hl, x, t->hl); hmac(t->hc, x, t->hl, z, t->hl, 0, 0, 0, 0, t->hs);   /* master secret */
    memset(sh, 0, 32); t->state = WAIT_EE; return 1;
}
static void finished(T13 *t, const uint8_t *base, uint8_t *o) { uint8_t k[48], th[48]; label(t, base, "finished", 0, 0, k, t->hl); thash(t, th); hmac(t->hc, k, t->hl, th, t->hl, 0, 0, 0, 0, o); }
static int message(T13 *t, const uint8_t *m, size_t n) {
    int ty = m[0];
    if (t->state == WAIT_SH) return ty == 2 ? server_hello(t, m, n) : bad(t, "TLS 1.3: unexpected message");
    if (t->state == OPEN) {
        if (ty == 24 && n == 5) {                                       /* key update */
            uint8_t s[48]; label(t, t->rx.sec, "traffic upd", 0, 0, s, t->hl); keys(t, &t->rx, s);
            if (m[4] == 1) { static const uint8_t ku[5] = {24, 0, 0, 1, 0}; if (!put(t, 22, ku, 5)) return 0; label(t, t->tx.sec, "traffic upd", 0, 0, s, t->hl); keys(t, &t->tx, s); }
            return 1;
        }
        return ty == 4 ? 1 : bad(t, "TLS 1.3: unexpected message");     /* 4: resumption ticket, not used */
    }
    if (t->state == WAIT_EE && ty == 8) t->state = WAIT_CERT;
    else if (t->state == WAIT_CERT && ty == 13 && !t->want_cert) t->want_cert = 1;
    else if (t->state == WAIT_CERT && ty == 11) t->state = WAIT_CV;
    else if (t->state == WAIT_CV && ty == 15) t->state = WAIT_FIN;
    else if (t->state == WAIT_FIN && ty == 20) {
        uint8_t v[48], d = 0, th[48], s[48], f[52]; finished(t, t->rx.sec, v);
        if (n != 4 + (size_t)t->hl) return bad(t, "TLS 1.3: bad finish");
        for (int i = 0; i < t->hl; i++) d |= v[i] ^ m[4 + i];
        if (d) return bad(t, "TLS 1.3: the connection was tampered with");
        t->hc->update(&t->tr.vtable, m, n); thash(t, th);
        label(t, t->hs, "s ap traffic", th, t->hl, s, t->hl); label(t, t->hs, "c ap traffic", th, t->hl, t->c_ap, t->hl);
        keys(t, &t->rx, s); static const uint8_t ccs = 1; if (!put(t, 20, &ccs, 1)) return bad(t, "out of memory");
        memcpy(s, t->tx.sec, 48); keys(t, &t->tx, s);
        if (t->want_cert) { static const uint8_t none[8] = {11, 0, 0, 4, 0, 0, 0, 0}; t->hc->update(&t->tr.vtable, none, 8); if (!put(t, 22, none, 8)) return 0; }
        f[0] = 20; f[1] = f[2] = 0; f[3] = (uint8_t)t->hl; finished(t, t->tx.sec, f + 4); if (!put(t, 22, f, 4 + t->hl)) return 0;
        keys(t, &t->tx, t->c_ap); memset(t->hs, 0, 48); t->state = OPEN; t->pub.up = 1; return 1;
    } else return bad(t, "TLS 1.3: unexpected message");
    t->hc->update(&t->tr.vtable, m, n); return 1;
}
static int record(T13 *t) {
    uint8_t *p = t->rec + 5; size_t n = t->rn - 5; int ty = t->rec[0];
    if (ty == 20) return t->state == OPEN || n != 1 ? bad(t, "TLS 1.3: unexpected record") : 1;
    if (t->rx.on) {
        uint8_t tag[16], d = 0;
        if (ty != 23 || n < 17) return ty == 21 ? bad(t, "TLS 1.3: refused by the console") : bad(t, "TLS 1.3: unexpected record");
        n -= 16; seal(t, &t->rx, 0, t->rec, p, n, tag); for (int i = 0; i < 16; i++) d |= tag[i] ^ p[n + i];
        if (d) return bad(t, "TLS 1.3: damaged record");
        while (n && !p[n - 1]) n--;
        if (!n) return bad(t, "TLS 1.3: empty record");
        ty = p[--n];
    }
    if (ty == 21) { char e[64]; if (n == 2 && !p[1]) return bad(t, "closed by the console"); snprintf(e, sizeof e, "TLS 1.3 alert %d from the console", n == 2 ? p[1] : -1); return bad(t, e); }
    if (ty == 23) { if (t->state != OPEN || t->msg.n) return bad(t, "TLS 1.3: early data"); return !n || buf_add(&t->pub.in, p, n) ? 1 : bad(t, "out of memory"); }
    if (ty != 22 || !n) return bad(t, "TLS 1.3: unexpected record");
    if (!buf_add(&t->msg, p, n)) return bad(t, "out of memory");
    size_t o = 0; const uint8_t *m = (const uint8_t *)t->msg.p;
    while (t->msg.n - o >= 4) {
        size_t l = 4 + ((size_t)m[o + 1] << 16 | m[o + 2] << 8 | m[o + 3]);
        if (l > 1u << 17) return bad(t, "TLS 1.3: message too large");
        if (t->msg.n - o < l) break;
        int on = t->rx.on, up = t->pub.up; if (!message(t, m + o, l)) return 0;
        o += l; if ((on != t->rx.on || up != t->pub.up) && o != t->msg.n) return bad(t, "TLS 1.3: data across a key change");
    }
    memmove(t->msg.p, t->msg.p + o, t->msg.n - o); t->msg.n -= o;
    return 1;
}
int t13_feed(T13pub *p, const void *d, size_t n) {
    T13 *t = (T13 *)p; const uint8_t *s = d;
    while (n && !p->closed) {
        size_t want = 5; if (t->rn >= 5) { want = 5 + (t->rec[3] << 8 | t->rec[4]); if (want > sizeof t->rec || t->rec[1] != 3) return bad(t, "not a TLS answer"); }
        size_t k = want - t->rn < n ? want - t->rn : n; memcpy(t->rec + t->rn, s, k); t->rn += k; s += k; n -= k;
        if (t->rn >= 5 && t->rn == 5 + (size_t)(t->rec[3] << 8 | t->rec[4])) { if (!record(t)) return 0; t->rn = 0; }
    }
    return !p->closed;
}
