/* TCP/UDP over the firmware's own IPv4 stack, TLS with BearSSL, and a WebSocket client. All polled. */
#include "uv.h"
#include <bearssl.h>

#ifdef UV_LINUX
#include "../../linux/src/net_linux.c"
#else
static EFI_GUID G_TCPSB = EFI_TCP4_SERVICE_BINDING_PROTOCOL, G_TCP = EFI_TCP4_PROTOCOL, G_UDPSB = EFI_UDP4_SERVICE_BINDING_PROTOCOL, G_UDP = EFI_UDP4_PROTOCOL,
    G_CFG2 = {0x5b446ed1, 0xe30b, 0x4faa, {0x87, 0x1a, 0x36, 0x54, 0xec, 0xa3, 0x60, 0x80}};
typedef struct CFG2 CFG2;
struct CFG2 {
    EFI_STATUS (EFIAPI *SetData)(CFG2 *, UINT32, UINTN, void *);
    EFI_STATUS (EFIAPI *GetData)(CFG2 *, UINT32, UINTN *, void *);
    EFI_STATUS (EFIAPI *Reg)(CFG2 *, UINT32, EFI_EVENT); EFI_STATUS (EFIAPI *Unreg)(CFG2 *, UINT32, EFI_EVENT);
};
typedef struct { CHAR16 Name[32]; UINT8 IfType; UINT32 HwAddrSize; UINT8 HwAddr[32]; UINT8 Ip[4], Mask[4]; UINT32 RouteSize; void *Route; } IFINFO;

uint8_t my_ip[4], my_mac[6];
int net_up;
static CFG2 *cfgs[8]; static EFI_HANDLE nics[8]; static int nnic, nic = -1;
static EFI_SERVICE_BINDING *tcp_sb, *udp_sb;

static uint8_t ifbuf[4096];
static int ip_set(const uint8_t *a) { return a[0] | a[1] | a[2] | a[3]; }
/* A change of policy is what starts DHCP, so go static, then DHCP. Asking for DHCP when it already says DHCP does nothing. */
static void dhcp_kick(int i) {
    UINT32 was = 9, pol = 0; UINTN sz = sizeof was; EFI_STATUS g = cfgs[i]->GetData(cfgs[i], 1, &sz, &was);
    EFI_STATUS a = cfgs[i]->SetData(cfgs[i], 1, sizeof pol, &pol); pol = 1; EFI_STATUS b = cfgs[i]->SetData(cfgs[i], 1, sizeof pol, &pol);
    logf_("Asking for a network address on card %d (was %d/%d, %d, %d)", i + 1, (int)was, (int)(g & 255), (int)(a & 255), (int)(b & 255));
}
int net_cable(void) {                                                   /* 0 only if every card says it is unplugged */
    static EFI_GUID g = EFI_SIMPLE_NETWORK_PROTOCOL_GUID; EFI_HANDLE *hs = 0; UINTN n = 0; int r = 0;
    if (BS->LocateHandleBuffer(ByProtocol, &g, 0, &n, &hs) != EFI_SUCCESS || !n) return 1;
    for (UINTN i = 0; i < n; i++) { EFI_SIMPLE_NETWORK *s = 0; if (BS->HandleProtocol(hs[i], &g, (void **)&s) == EFI_SUCCESS && s && s->Mode && (!s->Mode->MediaPresentSupported || s->Mode->MediaPresent)) r = 1; }
    BS->FreePool(hs); return r;
}
void net_init(void) {
    EFI_HANDLE *hs = 0; UINTN n = 0;
    if (BS->LocateHandleBuffer(ByProtocol, &G_CFG2, 0, &n, &hs) != EFI_SUCCESS) { logf_("No network driver in this firmware (turn on Network Stack in the BIOS)"); return; }
    for (UINTN i = 0; i < n && nnic < 8; i++) {
        if (BS->HandleProtocol(hs[i], &G_CFG2, (void **)&cfgs[nnic]) != EFI_SUCCESS) continue;
        nics[nnic] = hs[i];
        nnic++;
    }
    BS->FreePool(hs);
    logf_("%d network card(s)", nnic);
    for (int i = 0; i < nnic; i++) { UINTN sz = sizeof ifbuf; IFINFO *f = (IFINFO *)ifbuf; if (cfgs[i]->GetData(cfgs[i], 0, &sz, ifbuf) != EFI_SUCCESS || !ip_set(f->Ip)) dhcp_kick(i); }
}
/* second way to learn the address, for firmware whose configuration protocol does not report it */
static int ip_from_udp(int i, uint8_t ip[4]) {
    EFI_SERVICE_BINDING *sb = 0; EFI_HANDLE h = 0; EFI_UDP4 *u = 0; EFI_IP4_MODE_DATA m; int ok = 0;
    if (BS->HandleProtocol(nics[i], &G_UDPSB, (void **)&sb) != EFI_SUCCESS || sb->CreateChild(sb, &h) != EFI_SUCCESS) return 0;
    EFI_UDP4_CONFIG_DATA c; memset(&c, 0, sizeof c); c.TimeToLive = 64; c.UseDefaultAddress = TRUE; c.AllowDuplicatePort = TRUE; c.StationPort = 40001;
    if (BS->HandleProtocol(h, &G_UDP, (void **)&u) == EFI_SUCCESS && u->Configure(u, &c) == EFI_SUCCESS) {
        memset(&m, 0, sizeof m);
        if (u->GetModeData(u, 0, &m, 0, 0) == EFI_SUCCESS) {
            memcpy(ip, &m.ConfigData.StationAddress, 4); ok = ip_set(ip);
            if (m.GroupTable) BS->FreePool(m.GroupTable);
            if (m.RouteTable) BS->FreePool(m.RouteTable);
            if (m.IcmpTypeList) BS->FreePool(m.IcmpTypeList);
        }
        u->Configure(u, 0);
    }
    sb->DestroyChild(sb, h);
    return ok;
}
static void nic_check(void) {
    static uint64_t next, kick_at = 20000, wait = 20000; static int info_bad = -1, cable = 1; uint8_t *buf = ifbuf, u[4];
    if (now_ms() < next) return;
    next = now_ms() + 500;
    int found = 0;
    for (int i = 0; i < nnic; i++) {
        if (nic >= 0 && i != nic) continue;
        UINTN sz = sizeof ifbuf; IFINFO *f = (IFINFO *)buf; EFI_STATUS st = cfgs[i]->GetData(cfgs[i], 0, &sz, buf);
        if (st != EFI_SUCCESS) { if (info_bad != (int)(st & 255)) { info_bad = (int)(st & 255); logf_("The network card's settings cannot be read (%d)", info_bad); } if (now_ms() < 5000) continue; memset(ifbuf, 0, sizeof(IFINFO)); }
        if (st == EFI_SUCCESS && (i == 0 || nic == i)) memcpy(my_mac, f->HwAddr, 6);
        if (!ip_set(f->Ip)) { if (now_ms() < 5000 || !ip_from_udp(i, u)) continue; memcpy(f->Ip, u, 4); if (memcmp(my_ip, u, 4)) logf_("Address found the second way"); }
        found = 1;
        if (nic < 0) {
            nic = i; if (st == EFI_SUCCESS) memcpy(my_mac, f->HwAddr, 6);
            BS->HandleProtocol(nics[i], &G_TCPSB, (void **)&tcp_sb);
            BS->HandleProtocol(nics[i], &G_UDPSB, (void **)&udp_sb);
            if (!tcp_sb || !udp_sb) logf_("This network card has no TCP/UDP driver");
        }
        if (memcmp(my_ip, f->Ip, 4)) { memcpy(my_ip, f->Ip, 4); logf_("Network address %d.%d.%d.%d", my_ip[0], my_ip[1], my_ip[2], my_ip[3]); }
        break;
    }
    net_up = found && tcp_sb && udp_sb;
    if (found) { kick_at = now_ms() + 20000; wait = 20000; return; }
    int c = net_cable();
    if (c && !cable) { kick_at = now_ms() + 5000; wait = 20000; }
    cable = c;
    if (c && now_ms() > kick_at) {                                      /* less and less often: each try is saved in the firmware's memory */
        for (int i = 0; i < nnic; i++) dhcp_kick(i);
        wait = MIN(wait * 2, 1800000); kick_at = now_ms() + wait;
    }
}

/* ---- TCP ---- */
#define RXSZ 65536
#define TXSZ 16384
typedef struct {
    EFI_HANDLE h; EFI_TCP4 *t;
    EFI_TCP4_CONNECTION_TOKEN ct; EFI_TCP4_IO_TOKEN rt, wt; EFI_TCP4_CLOSE_TOKEN xt;
    EFI_TCP4_RECEIVE_DATA rd; EFI_TCP4_TRANSMIT_DATA wd;
    uint8_t *rx, *tx; size_t rn, ro; int rbusy, wbusy, open, dead;
} Tcp;
static int fired(EFI_EVENT e) { return BS->CheckEvent(e) == EFI_SUCCESS; }
static EFI_EVENT mkev(void) { EFI_EVENT e = 0; BS->CreateEvent(0, 0, 0, 0, &e); return e; }
static Tcp *tcp_wrap(EFI_HANDLE h) {
    Tcp *t = calloc(1, sizeof *t);
    if (!t) return 0;
    t->h = h; t->rx = malloc(RXSZ); t->tx = malloc(TXSZ);
    t->ct.CompletionToken.Event = mkev(); t->rt.CompletionToken.Event = mkev(); t->wt.CompletionToken.Event = mkev(); t->xt.CompletionToken.Event = mkev();
    if (!t->rx || !t->tx || BS->HandleProtocol(h, &G_TCP, (void **)&t->t) != EFI_SUCCESS) t->dead = 1;
    return t;
}
static void tcp_free(Tcp *t) {
    if (t->t) { t->t->Cancel(t->t, 0); t->t->Configure(t->t, 0); }
    tcp_sb->DestroyChild(tcp_sb, t->h);
    BS->CloseEvent(t->ct.CompletionToken.Event); BS->CloseEvent(t->rt.CompletionToken.Event);
    BS->CloseEvent(t->wt.CompletionToken.Event); BS->CloseEvent(t->xt.CompletionToken.Event);
    free(t->rx); free(t->tx); free(t);
}
static EFI_TCP4_OPTION tcp_opt(void) {
    EFI_TCP4_OPTION o; memset(&o, 0, sizeof o);
    o.ReceiveBufferSize = 1 << 20; o.SendBufferSize = 1 << 17; o.MaxSynBackLog = 5; o.ConnectionTimeout = 8; o.DataRetries = 8;
    o.FinTimeout = 2; o.TimeWaitTimeout = 1; o.KeepAliveProbes = 4; o.KeepAliveTime = 30; o.KeepAliveInterval = 10;
    o.EnableNagle = FALSE; o.EnableWindowScaling = TRUE; o.EnableTimeStamp = FALSE;
    return o;
}
static Tcp *tcp_dial(const uint8_t ip[4], int port) {
    EFI_HANDLE h = 0;
    if (!net_up || tcp_sb->CreateChild(tcp_sb, &h) != EFI_SUCCESS) return 0;
    Tcp *t = tcp_wrap(h);
    if (!t) { tcp_sb->DestroyChild(tcp_sb, h); return 0; }
    EFI_TCP4_OPTION o = tcp_opt();
    EFI_TCP4_CONFIG_DATA c; memset(&c, 0, sizeof c);
    c.TimeToLive = 64; c.AccessPoint.UseDefaultAddress = TRUE; c.AccessPoint.ActiveFlag = TRUE;
    memcpy(&c.AccessPoint.RemoteAddress, ip, 4); c.AccessPoint.RemotePort = (UINT16)port; c.ControlOption = &o;
    if (t->dead || t->t->Configure(t->t, &c) != EFI_SUCCESS || t->t->Connect(t->t, &t->ct) != EFI_SUCCESS) t->dead = 1;
    return t;
}
static void tcp_poll(Tcp *t) {
    if (t->dead) return;
    t->t->Poll(t->t);
    if (!t->open) {
        if (!fired(t->ct.CompletionToken.Event)) return;
        if (t->ct.CompletionToken.Status != EFI_SUCCESS) { t->dead = 1; return; }
        t->open = 1;
    }
    if (t->wbusy && fired(t->wt.CompletionToken.Event)) { t->wbusy = 0; if (t->wt.CompletionToken.Status != EFI_SUCCESS) t->dead = 1; }
    if (t->rbusy && fired(t->rt.CompletionToken.Event)) {
        t->rbusy = 0;
        if (t->rt.CompletionToken.Status == EFI_SUCCESS) { t->rn = t->rd.DataLength; t->ro = 0; }
        else { t->dead = 1; return; }
    }
    if (!t->rbusy && t->ro == t->rn && !t->dead) {
        t->rn = t->ro = 0;
        t->rd.UrgentFlag = FALSE; t->rd.DataLength = RXSZ; t->rd.FragmentCount = 1; t->rd.FragmentTable[0].FragmentLength = RXSZ; t->rd.FragmentTable[0].FragmentBuffer = t->rx;
        t->rt.Packet.RxData = &t->rd;
        if (t->t->Receive(t->t, &t->rt) == EFI_SUCCESS) t->rbusy = 1; else t->dead = 1;
    }
}
static size_t tcp_write(Tcp *t, const void *d, size_t n) {
    if (t->dead || !t->open || t->wbusy) return 0;
    n = MIN(n, TXSZ); memcpy(t->tx, d, n);
    t->wd.Push = TRUE; t->wd.Urgent = FALSE; t->wd.DataLength = (UINT32)n; t->wd.FragmentCount = 1; t->wd.FragmentTable[0].FragmentLength = (UINT32)n; t->wd.FragmentTable[0].FragmentBuffer = t->tx;
    t->wt.Packet.TxData = &t->wd;
    if (t->t->Transmit(t->t, &t->wt) != EFI_SUCCESS) { t->dead = 1; return 0; }
    t->wbusy = 1;
    return n;
}
/* graceful closes finish in the background */
static struct { Tcp *t; uint64_t until; } dying[16];
static void tcp_close(Tcp *t) {
    if (!t->dead && t->open && !t->wbusy) {
        t->xt.AbortOnClose = FALSE;
        t->t->Cancel(t->t, &t->rt.CompletionToken);
        if (t->t->Close(t->t, &t->xt) == EFI_SUCCESS)
            for (int i = 0; i < 16; i++) if (!dying[i].t) { dying[i].t = t; dying[i].until = now_ms() + 4000; return; }
    }
    tcp_free(t);
}
static void reap(void) {
    for (int i = 0; i < 16; i++) if (dying[i].t) {
        dying[i].t->t->Poll(dying[i].t->t);
        if (fired(dying[i].t->xt.CompletionToken.Event) || now_ms() > dying[i].until) { tcp_free(dying[i].t); dying[i].t = 0; }
    }
}
#define TCODE(t) (int)((t)->rt.CompletionToken.Status & 255)
#endif

/* ---- TLS identity: a self-signed RSA-2048 "UI RSA" certificate, rebuilt identically from the stored key ---- */
static uint8_t keyb[5][128], modn[256], cert_der[1024];
static br_rsa_private_key sk; static br_x509_certificate cert;
static size_t der(uint8_t *o, uint8_t tag, const void *d, size_t n) {
    size_t k = 0; o[k++] = tag;
    if (n < 128) o[k++] = (uint8_t)n; else if (n < 256) { o[k++] = 0x81; o[k++] = (uint8_t)n; } else { o[k++] = 0x82; o[k++] = (uint8_t)(n >> 8); o[k++] = (uint8_t)n; }
    memmove(o + k, d, n);
    return k + n;
}
static void cert_make(void) {
    static const uint8_t alg[] = {0x30, 13, 6, 9, 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 1, 1, 0x0b, 5, 0}, rsaalg[] = {0x30, 13, 6, 9, 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 1, 1, 1, 5, 0},
        name[] = {0x30, 0x1e, 0x31, 0x0f, 0x30, 0x0d, 6, 3, 0x55, 4, 3, 0x0c, 6, 'U', 'I', ' ', 'R', 'S', 'A', 0x31, 0x0b, 0x30, 9, 6, 3, 0x55, 4, 0x0a, 0x0c, 2, 'U', 'I'},
        ver[] = {0xa0, 3, 2, 1, 2}, ext[] = {0xa3, 0x10, 0x30, 0x0e, 0x30, 0x0c, 6, 3, 0x55, 0x1d, 0x13, 1, 1, 0xff, 4, 2, 0x30, 0};
    static uint8_t a[1024], b[1024]; uint8_t h[32]; size_t n = 0, k;
    br_sha256_context sc;
    br_sha256_init(&sc); br_sha256_update(&sc, modn, 256); br_sha256_out(&sc, h);
    uint8_t ser[8]; memcpy(ser, h, 8); ser[0] = (ser[0] & 0x3f) | 0x40;
    memcpy(a, ver, 5); n = 5;
    n += der(a + n, 2, ser, 8);
    memcpy(a + n, alg, 15); n += 15; memcpy(a + n, name, 32); n += 32;
    k = der(b, 0x17, "240101000000Z", 13); k += der(b + k, 0x17, "491231235959Z", 13); n += der(a + n, 0x30, b, k);
    memcpy(a + n, name, 32); n += 32;
    uint8_t m[257], q[600]; m[0] = 0; memcpy(m + 1, modn, 256);
    k = der(q, 2, m, 257); k += der(q + k, 2, "\1\0\1", 3);
    b[0] = 0; k = 1 + der(b + 1, 0x30, q, k);
    memcpy(q, rsaalg, 15); k = 15 + der(q + 15, 3, b, k);
    n += der(a + n, 0x30, q, k);
    memcpy(a + n, ext, 18); n += 18;
    n = der(b, 0x30, a, n);                                             /* TBSCertificate */
    br_sha256_init(&sc); br_sha256_update(&sc, b, n); br_sha256_out(&sc, h);
    memcpy(b + n, alg, 15); n += 15;
    uint8_t sig[257]; sig[0] = 0;
    br_rsa_pkcs1_sign_get_default()(BR_HASH_OID_SHA256, h, 32, &sk, sig + 1);
    n += der(b + n, 3, sig, 257);
    cert.data = cert_der; cert.data_len = der(cert_der, 0x30, b, n);
}
void tls_identity(void) {
    static uint8_t kb[BR_RSA_KBUF_PRIV_SIZE(2048)];
    uint8_t raw[640];
    sk.n_bitlen = 2048;
    if (hex_dec(S.key_hex, raw, 640) != 640) {
        br_hmac_drbg_context d; uint8_t seed[48]; rnd(seed, 48);
        br_hmac_drbg_init(&d, &br_sha256_vtable, seed, 48);
        br_rsa_private_key g;
        if (!br_rsa_keygen_get_default()(&d.vtable, &g, kb, 0, 0, 2048, 65537)) { logf_("Could not make a TLS key"); return; }
        const unsigned char *src[5] = {g.p, g.q, g.dp, g.dq, g.iq}; size_t len[5] = {g.plen, g.qlen, g.dplen, g.dqlen, g.iqlen};
        memset(raw, 0, sizeof raw);
        for (int i = 0; i < 5; i++) memcpy(raw + i * 128 + 128 - len[i], src[i], len[i]);
        hex_enc(raw, 640, S.key_hex);
        store_save();
    }
    memcpy(keyb, raw, 640);
    sk.p = keyb[0]; sk.q = keyb[1]; sk.dp = keyb[2]; sk.dq = keyb[3]; sk.iq = keyb[4];
    sk.plen = sk.qlen = sk.dplen = sk.dqlen = sk.iqlen = 128;
    br_rsa_compute_modulus_get_default()(modn, &sk);
    cert_make();
}

/* certificate check: Protect consoles are self-signed, so the leaf is pinned by SHA-256, not chained to a CA */
typedef struct { const br_x509_class *vt; br_x509_decoder_context dc; br_sha256_context sh; int idx, bad; char pin[65], seen[65]; } Pin;
static void p_start(const br_x509_class **x, const char *sn) { Pin *p = (Pin *)x; p->idx = 0; p->bad = 0; }
static void p_cert(const br_x509_class **x, uint32_t len) { Pin *p = (Pin *)x; if (!p->idx) { br_x509_decoder_init(&p->dc, 0, 0); br_sha256_init(&p->sh); } }
static void p_append(const br_x509_class **x, const unsigned char *b, size_t n) { Pin *p = (Pin *)x; if (!p->idx) { br_x509_decoder_push(&p->dc, b, n); br_sha256_update(&p->sh, b, n); } }
static void p_ecert(const br_x509_class **x) { Pin *p = (Pin *)x; if (!p->idx) { uint8_t h[32]; br_sha256_out(&p->sh, h); hex_enc(h, 32, p->seen); } p->idx++; }
static unsigned p_echain(const br_x509_class **x) { Pin *p = (Pin *)x; if (!p->idx || !br_x509_decoder_get_pkey(&p->dc)) return BR_ERR_X509_BAD_SERVER_NAME; return p->pin[0] && strcasecmp(p->pin, p->seen) ? BR_ERR_X509_NOT_TRUSTED : 0; }
static const br_x509_pkey *p_pkey(const br_x509_class *const *x, unsigned *u) { Pin *p = (Pin *)x; if (u) *u = BR_KEYTYPE_KEYX | BR_KEYTYPE_SIGN; return br_x509_decoder_get_pkey(&p->dc); }
static const br_x509_class pin_vt = {sizeof(Pin), p_start, p_cert, p_append, p_ecert, p_echain, p_pkey};

/* ---- connections ---- */
struct Conn {
    Tcp *t; int tls; T13pub *t13; char err[80];                          /* tls: 0 none, 1 client, 2 server, 3 client with TLS 1.3 */ char *seen_out; uint8_t peer[4];
    br_ssl_engine_context *eng;
    union { br_ssl_client_context cl; br_ssl_server_context sv; } u;
    br_x509_minimal_context xm; Pin pin; uint8_t *io;
    Buf in, out; size_t ioff, ooff, xoff, got; int up, closed;
};
static void conn_tls(Conn *c, const char *pin) {
    uint8_t seed[32]; rnd(seed, 32);
    if (c->tls == 3) { if (!(c->t13 = t13_new())) c->closed = 1; return; }
    if (!(c->io = malloc(BR_SSL_BUFSIZE_BIDI))) { c->closed = 1; return; }
    if (c->tls == 1) {
        br_ssl_client_init_full(&c->u.cl, &c->xm, 0, 0);
        c->eng = &c->u.cl.eng; c->pin.vt = &pin_vt; scpy(c->pin.pin, pin ? pin : "", 65);
        br_ssl_engine_set_x509(c->eng, &c->pin.vt);
        br_ssl_client_set_single_rsa(&c->u.cl, &cert, 1, &sk, br_rsa_pkcs1_sign_get_default());
    } else {
        br_ssl_server_init_full_rsa(&c->u.sv, &cert, 1, &sk);
        static br_ssl_session_cache_lru lru; static uint8_t mem[4096]; static int have;      /* a browser asks every few seconds; only the first time needs the slow part */
        if (!have) { have = 1; br_ssl_session_cache_lru_init(&lru, mem, sizeof mem); }
        br_ssl_server_set_cache(&c->u.sv, &lru.vtable);
        c->eng = &c->u.sv.eng;
    }
    br_ssl_engine_set_versions(c->eng, BR_TLS12, BR_TLS12);
    br_ssl_engine_set_buffer(c->eng, c->io, BR_SSL_BUFSIZE_BIDI, 1);
    br_ssl_engine_inject_entropy(c->eng, seed, 32);
    if (c->tls == 1) br_ssl_client_reset(&c->u.cl, 0, 0); else br_ssl_server_reset(&c->u.sv);
}
Conn *conn_dial(const uint8_t ip[4], int port, int tls, const char *pin, char *seen) {
    Conn *c = calloc(1, sizeof *c);
    if (!c) return 0;
    memcpy(c->peer, ip, 4); c->seen_out = seen; c->tls = tls & DIAL_TLS13 ? 3 : tls ? 1 : 0;
    if (!(c->t = tcp_dial(ip, port))) { free(c); return 0; }
    if (tls) conn_tls(c, pin);
    return c;
}
static void conn_fail(Conn *c, const char *why) { if (!c->closed) { c->closed = 1; scpy(c->err, why, sizeof c->err); } }
void conn_poll(Conn *c) {
    if (c->closed) return;
    for (int round = 0; round < 64; round++) {
        int moved = 0; Tcp *t = c->t;
        tcp_poll(t);
        if (!c->tls) {
            if (t->rn > t->ro) { if (!buf_add(&c->in, t->rx + t->ro, t->rn - t->ro)) conn_fail(c, "out of memory"); c->got += t->rn - t->ro; t->ro = t->rn; moved = 1; }
            if (t->open) c->up = 1;
            if (c->out.n > c->ooff) { size_t w = tcp_write(t, c->out.p + c->ooff, c->out.n - c->ooff); c->ooff += w; moved |= w > 0; }
        } else if (c->tls == 3) {
            T13pub *x = c->t13;
            if (t->rn > t->ro) { c->got += t->rn - t->ro; t13_feed(x, t->rx + t->ro, t->rn - t->ro); t->ro = t->rn; moved = 1; }
            if (x->in.n) { if (!buf_add(&c->in, x->in.p, x->in.n)) conn_fail(c, "out of memory"); x->in.n = 0; }
            c->up |= x->up;
            if (x->up && !x->closed && c->out.n > c->ooff) { if (!t13_send(x, c->out.p + c->ooff, c->out.n - c->ooff)) conn_fail(c, "out of memory"); c->ooff = c->out.n; }
            if (x->out.n > c->xoff) { size_t w = tcp_write(t, x->out.p + c->xoff, x->out.n - c->xoff); c->xoff += w; moved |= w > 0; if (c->xoff == x->out.n) c->xoff = x->out.n = 0; }
            if (x->closed) { conn_fail(c, x->err); return; }
        } else {
            unsigned st = br_ssl_engine_current_state(c->eng); size_t n; unsigned char *b;
            if (st & BR_SSL_CLOSED) {
                int e = br_ssl_engine_last_error(c->eng); char m[80];
                if (e == BR_ERR_X509_NOT_TRUSTED) scpy(m, "the console's certificate changed", 80);
                else if (e) snprintf(m, 80, "TLS error %d", e); else scpy(m, "closed", 80);
                conn_fail(c, m); return;
            }
            if (st & BR_SSL_SENDREC) { b = br_ssl_engine_sendrec_buf(c->eng, &n); size_t w = tcp_write(t, b, n); if (w) { br_ssl_engine_sendrec_ack(c->eng, w); moved = 1; } }
            if ((st & BR_SSL_RECVREC) && t->rn > t->ro) { b = br_ssl_engine_recvrec_buf(c->eng, &n); n = MIN(n, t->rn - t->ro); memcpy(b, t->rx + t->ro, n); t->ro += n; c->got += n; br_ssl_engine_recvrec_ack(c->eng, n); moved = 1; }
            st = br_ssl_engine_current_state(c->eng);
            if (st & BR_SSL_RECVAPP) { b = br_ssl_engine_recvapp_buf(c->eng, &n); if (!buf_add(&c->in, b, n)) conn_fail(c, "out of memory"); br_ssl_engine_recvapp_ack(c->eng, n); moved = 1; }
            if (st & BR_SSL_SENDAPP) {
                if (!c->up) { c->up = 1; if (c->seen_out) scpy(c->seen_out, c->pin.seen, 65); }
                if (c->out.n > c->ooff) { b = br_ssl_engine_sendapp_buf(c->eng, &n); n = MIN(n, c->out.n - c->ooff); memcpy(b, c->out.p + c->ooff, n); br_ssl_engine_sendapp_ack(c->eng, n); c->ooff += n; moved = 1; if (c->ooff == c->out.n) br_ssl_engine_flush(c->eng, 0); }
            }
        }
        if (c->ooff && c->ooff == c->out.n) c->ooff = c->out.n = 0;
        if (t->dead && t->ro >= t->rn && !(c->tls && moved)) { 
            char m[80]; br_ssl_session_parameters sp; unsigned suite = 0; if (c->tls == 3) suite = c->t13->suite; else if (c->tls && c->up) { br_ssl_engine_get_session_parameters(c->eng, &sp); suite = sp.cipher_suite; }
            if (!t->open) scpy(m, "no answer", 80);
            else if (c->tls && !c->up) snprintf(m, 80, "console hung up during TLS (got %u bytes, code %d)", (unsigned)c->got, TCODE(t));
            else snprintf(m, 80, "console hung up (got %u bytes, code %d, suite %04x)", (unsigned)c->got, TCODE(t), suite);
            conn_fail(c, m); return;
        }
        if (!moved) return;
        if (c->in.n - c->ioff > 4u << 20) return;                       /* let the reader catch up */
    }
}
int conn_state(Conn *c) { return c->closed ? C_CLOSED : c->up ? C_OPEN : C_CONNECTING; }
const char *conn_err(Conn *c) { return c->err; }
char *conn_in(Conn *c, size_t *n) { *n = c->in.n - c->ioff; return c->in.p + c->ioff; }
void conn_consume(Conn *c, size_t n) {
    c->ioff += n;
    if (c->ioff == c->in.n) c->ioff = c->in.n = 0;
    else if (c->ioff > 1u << 18) { memmove(c->in.p, c->in.p + c->ioff, c->in.n - c->ioff); c->in.n -= c->ioff; c->ioff = 0; }
}
void conn_send(Conn *c, const void *d, size_t n) { if (!c->closed && !buf_add(&c->out, d, n)) conn_fail(c, "out of memory"); }
int conn_drained(Conn *c) { return c->closed || (c->ooff == c->out.n && !c->t->wbusy && !(c->tls == 3 && c->t13->out.n) && !((c->tls == 1 || c->tls == 2) && (br_ssl_engine_current_state(c->eng) & BR_SSL_SENDREC))); }
static void conn_drop(Conn *c) { t13_free(c->t13); buf_free(&c->in); buf_free(&c->out); if (c->io) { memset(c->io, 0, BR_SSL_BUFSIZE_BIDI); free(c->io); } free(c); }
void conn_close(Conn *c) { tcp_close(c->t); conn_drop(c); }
void conn_abort(Conn *c) { tcp_free(c->t); conn_drop(c); }
const uint8_t *conn_peer(Conn *c) { return c->peer; }

#ifdef UV_LINUX
#include "../../linux/src/net_linux2.c"
#else
struct Listener { EFI_HANDLE h; EFI_TCP4 *t; EFI_TCP4_LISTEN_TOKEN tok; int busy, tls; };
Listener *net_listen(int port, int tls) {
    Listener *l = calloc(1, sizeof *l);
    if (!l || !net_up || tcp_sb->CreateChild(tcp_sb, &l->h) != EFI_SUCCESS) { free(l); return 0; }
    l->tls = tls; l->tok.CompletionToken.Event = mkev();
    EFI_TCP4_OPTION o = tcp_opt(); EFI_TCP4_CONFIG_DATA c; memset(&c, 0, sizeof c);
    c.TimeToLive = 64; c.AccessPoint.UseDefaultAddress = TRUE; c.AccessPoint.StationPort = (UINT16)port; c.ControlOption = &o;
    if (BS->HandleProtocol(l->h, &G_TCP, (void **)&l->t) != EFI_SUCCESS || l->t->Configure(l->t, &c) != EFI_SUCCESS) { listener_close(l); return 0; }
    return l;
}
void listener_close(Listener *l) { if (l->t) { l->t->Cancel(l->t, 0); l->t->Configure(l->t, 0); } tcp_sb->DestroyChild(tcp_sb, l->h); BS->CloseEvent(l->tok.CompletionToken.Event); free(l); }
Conn *net_accept(Listener *l) {
    l->t->Poll(l->t);
    if (!l->busy) { if (l->t->Accept(l->t, &l->tok) != EFI_SUCCESS) return 0; l->busy = 1; }
    if (!fired(l->tok.CompletionToken.Event)) return 0;
    l->busy = 0;
    if (l->tok.CompletionToken.Status != EFI_SUCCESS) return 0;
    Conn *c = calloc(1, sizeof *c);
    if (!c || !(c->t = tcp_wrap(l->tok.NewChildHandle))) { free(c); tcp_sb->DestroyChild(tcp_sb, l->tok.NewChildHandle); return 0; }
    c->t->open = 1;
    EFI_TCP4_CONFIG_DATA cd; memset(&cd, 0, sizeof cd);
    if (!c->t->dead && c->t->t->GetModeData(c->t->t, 0, &cd, 0, 0, 0) == EFI_SUCCESS) memcpy(c->peer, &cd.AccessPoint.RemoteAddress, 4);
    if (l->tls) { c->tls = 2; conn_tls(c, 0); }
    return c;
}

/* ---- UDP (discovery) ---- */
static EFI_HANDLE uh; static EFI_UDP4 *ud; static EFI_UDP4_COMPLETION_TOKEN ur, ut; static EFI_UDP4_TRANSMIT_DATA utd; static EFI_UDP4_SESSION_DATA uts; static int urb, utb; static uint8_t utbuf[1500];
int udp_open(int port, const uint8_t group[4]) {
    if (!net_up || udp_sb->CreateChild(udp_sb, &uh) != EFI_SUCCESS) return 0;
    EFI_UDP4_CONFIG_DATA c; memset(&c, 0, sizeof c);
    c.AcceptBroadcast = TRUE; c.AllowDuplicatePort = TRUE; c.TimeToLive = 64; c.UseDefaultAddress = TRUE; c.StationPort = (UINT16)port;
    if (BS->HandleProtocol(uh, &G_UDP, (void **)&ud) != EFI_SUCCESS || ud->Configure(ud, &c) != EFI_SUCCESS) { udp_sb->DestroyChild(udp_sb, uh); ud = 0; return 0; }
    EFI_IPv4_ADDRESS g; memcpy(&g, group, 4);
    if (ud->Groups(ud, TRUE, &g) != EFI_SUCCESS) logf_("Could not join the discovery multicast group");
    if (!ur.Event) { ur.Event = mkev(); ut.Event = mkev(); }
    urb = utb = 0;
    return 1;
}
void udp_close(void) { if (ud) { ud->Cancel(ud, 0); ud->Configure(ud, 0); udp_sb->DestroyChild(udp_sb, uh); ud = 0; fired(ur.Event); fired(ut.Event); } }
int udp_recv(uint8_t *buf, size_t cap, uint8_t src[4], int *sport) {
    if (!ud) return -1;
    ud->Poll(ud);
    if (!urb) { ur.Packet.RxData = 0; if (ud->Receive(ud, &ur) != EFI_SUCCESS) return -1; urb = 1; }
    if (!fired(ur.Event)) return -1;
    urb = 0;
    EFI_UDP4_RECEIVE_DATA *r = ur.Packet.RxData;
    if (ur.Status != EFI_SUCCESS || !r) return -1;
    size_t n = 0;
    for (UINT32 i = 0; i < r->FragmentCount; i++) { size_t k = MIN(r->FragmentTable[i].FragmentLength, cap - n); memcpy(buf + n, r->FragmentTable[i].FragmentBuffer, k); n += k; }
    memcpy(src, &r->UdpSession.SourceAddress, 4); *sport = r->UdpSession.SourcePort;
    BS->SignalEvent(r->RecycleSignal);
    return (int)n;
}
void udp_send(const void *d, size_t n, const uint8_t dst[4], int dport) {
    if (!ud || n > sizeof utbuf) return;
    if (utb && !fired(ut.Event)) return;
    memcpy(utbuf, d, n); memset(&uts, 0, sizeof uts); memcpy(&uts.DestinationAddress, dst, 4); uts.DestinationPort = (UINT16)dport;
    utd.UdpSessionData = &uts; utd.GatewayAddress = 0; utd.DataLength = (UINT32)n; utd.FragmentCount = 1; utd.FragmentTable[0].FragmentLength = (UINT32)n; utd.FragmentTable[0].FragmentBuffer = utbuf;
    ut.Packet.TxData = &utd;
    utb = ud->Transmit(ud, &ut) == EFI_SUCCESS;
}
void net_poll(void) { nic_check(); if (tcp_sb) reap(); }
#endif

/* ---- WebSocket client ---- */
int ws_dial(Ws *w, const uint8_t ip[4], int port, int tls, const char *path, const char *host, const char *headers, const char *pin, char *seen) {
    memset(w, 0, sizeof *w);
    if (!(w->c = conn_dial(ip, port, tls, pin, seen))) { scpy(w->err, "could not open a connection", sizeof w->err); return 0; }
    uint8_t k[16]; char kb[32]; rnd(k, 16); b64_enc(k, 16, kb);
    Buf b = {0};
    buf_str(&b, "GET "); buf_str(&b, path); buf_str(&b, " HTTP/1.1\r\nHost: "); buf_str(&b, host);
    buf_str(&b, "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: "); buf_str(&b, kb); buf_str(&b, "\r\n");
    buf_str(&b, headers); buf_str(&b, "\r\n");
    conn_send(w->c, b.p, b.n); buf_free(&b);
    w->t0 = w->last_rx = w->last_ping = now_ms();
    return 1;
}
static void ws_frame(Ws *w, int op, const uint8_t *d, size_t n) {
    uint8_t h[14]; int k = 2; h[0] = (uint8_t)(0x80 | op);
    if (n < 126) h[1] = (uint8_t)(0x80 | n);
    else if (n < 65536) { h[1] = 0xFE; h[2] = (uint8_t)(n >> 8); h[3] = (uint8_t)n; k = 4; }
    else { h[1] = 0xFF; for (int i = 0; i < 8; i++) h[2 + i] = (uint8_t)((uint64_t)n >> (56 - 8 * i)); k = 10; }
    uint8_t *m = h + k; rnd(m, 4); conn_send(w->c, h, k + 4);
    uint8_t *t = malloc(n + 1); if (!t) return;
    for (size_t i = 0; i < n; i++) t[i] = d[i] ^ m[i & 3];
    conn_send(w->c, t, n); free(t);
}
void ws_send(Ws *w, const void *d, size_t n) { if (w->c) ws_frame(w, 2, d, n); }
static int ws_fail(Ws *w, const char *e) { scpy(w->err, e, sizeof w->err); return -1; }
int ws_poll(Ws *w, uint8_t **msg, size_t *len) {
    if (!w->c) return -1;
    conn_poll(w->c);
    for (;;) {
        size_t n; uint8_t *p = (uint8_t *)conn_in(w->c, &n);
        if (!w->up) {
            size_t e = 0; for (size_t i = 0; i + 4 <= n; i++) if (!memcmp(p + i, "\r\n\r\n", 4)) { e = i + 4; break; }
            if (e) {
                if (n < 12 || memcmp(p + 8, " 101", 4)) { char m[64]; int k = 0; while (k < 50 && (size_t)k < n && p[k] != '\r') { m[k] = (char)p[k]; k++; } m[k] = 0; char q[96]; snprintf(q, 96, "refused: %s", m); return ws_fail(w, q); }
                conn_consume(w->c, e); w->up = 1; w->last_rx = now_ms(); continue;
            }
            if (n > 16384 || now_ms() - w->t0 > 12000) return ws_fail(w, "no WebSocket answer");
        } else if (n >= 2) {
            size_t h = 2; uint64_t l = p[1] & 127; int op = p[0] & 15, fin = p[0] >> 7;
            if (l == 126) { h = 4; l = n >= 4 ? (uint64_t)(p[2] << 8 | p[3]) : 0; }
            else if (l == 127) { h = 10; l = 0; if (n >= 10) for (int i = 0; i < 8; i++) l = l << 8 | p[2 + i]; }
            if (n >= h && l > (8u << 20)) return ws_fail(w, "message too large");
            if (n >= h && n >= h + l) {
                w->last_rx = now_ms();
                if (op >= 8) {
                    if (op == 9) ws_frame(w, 10, p + h, (size_t)l);
                    conn_consume(w->c, h + (size_t)l);
                    if (op == 8) return ws_fail(w, "closed by the console");
                    continue;
                }
                if (op == 1) { conn_consume(w->c, h + (size_t)l); continue; }  /* only binary messages mean anything here */
                if (op == 2) w->msg.n = 0;
                if (w->msg.n + l > (8u << 20)) return ws_fail(w, "message too large");
                int ok = buf_add(&w->msg, p + h, (size_t)l); conn_consume(w->c, h + (size_t)l);
                if (!ok) return ws_fail(w, "out of memory");
                if (!fin) continue;
                *msg = (uint8_t *)w->msg.p; *len = w->msg.n;
                return 1;
            }
        }
        break;
    }
    if (conn_state(w->c) == C_CLOSED) { snprintf(w->err, sizeof w->err, "%s%s", w->up ? "stream: " : "", conn_err(w->c)); return -1; }
    if (w->up && now_ms() - w->last_ping > 15000) { ws_frame(w, 9, 0, 0); w->last_ping = now_ms(); }
    if (w->up && now_ms() - w->last_rx > 40000) return ws_fail(w, "connection went quiet");
    return 0;
}
void ws_close(Ws *w) { if (w->c) conn_abort(w->c); buf_free(&w->msg); w->c = 0; w->up = 0; }
