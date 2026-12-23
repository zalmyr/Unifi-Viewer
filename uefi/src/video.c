/* Camera streams: ask Protect for a stream, pull it over a WebSocket, decode with FFmpeg on the other
 * CPU cores, scale to the tile and hand the picture to the main loop. */
#include "uv.h"
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
#include <libavutil/log.h>
#include <libavutil/imgutils.h>
#ifdef UV_LINUX
#include <libavutil/hwcontext.h>
#include <pthread.h>
#include <unistd.h>
#endif

typedef struct Pkt { struct Pkt *next; size_t n; int h265, key, gen; uint8_t d[]; } Pkt;
enum { ST_WAIT, ST_ASK, ST_CONNECT, ST_LIVE };
typedef struct {
    Slot s; int cam, on; int x, y, w, h;                                /* tile on screen */
    int st; uint64_t next, cycle_at, last_video, shown_at; int tries; char err[96]; Ws ws; Buf rb; size_t roff; int ch, way; uint8_t head[64]; int hn, tracks[6]; uint32_t bytes;
    /* shared with the decoder CPU */
    volatile int lock, gen, qn; Pkt *qh, *qt; int need_key;
    uint32_t *pic[3]; int pw, ph; volatile int front, ready;            /* front: last finished picture or -1 */
    int reading, used; volatile uint32_t frames, bad; int vw, vh;
    AVCodecContext *av; AVFrame *fr; AVPacket *pk; struct SwsContext *sw; int dgen, dh265;
#ifdef UV_LINUX
    HwOut *hw; int nohw, hbad, tbad, onhw;                                    /* the graphics chip decodes unless nohw */
#endif
   
    uint32_t drawn, drops, rx; int drawn_st;
} Tile;
static Tile T[MAXSLOT]; static int ntile;
static Cam *cams; static int ncams;
int ncpu_video;

static void lk(volatile int *l) { while (__atomic_exchange_n(l, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause(); }
static void ul(volatile int *l) { __atomic_store_n(l, 0, __ATOMIC_RELEASE); }

/* ---- decoder side: runs on other CPUs, never calls the firmware ---- */
#ifdef UV_LINUX
static void hw_give_up(Tile *t, int why) { if (t->nohw) return; t->nohw = 1; t->tbad = 0; t->need_key = 1; t->dgen = -1; logf_("The graphics chip could not show this camera, the CPU takes over (%d)", why); }
#endif
static void convert(Tile *t, AVFrame *f, int gen) {
    /* a 4:3 screen size (some firmware has only 800x600) is stretched wide by the TV, so squeeze the picture to come out right */
#ifdef UV_LINUX
    int wide = SW * 3 == SH * 4 && gfx_firmware(),
#else
    int wide = SW * 3 == SH * 4,
#endif
        fw = f->width * (wide ? 3 : 1), fh = f->height * (wide ? 4 : 1);
    int W = t->w, H = t->h, w = W, h = (int)((int64_t)W * fh / fw);
    if (h > H) { h = H; w = (int)((int64_t)H * fw / fh); }
    w &= ~1; h &= ~1; if (w < 16 || h < 16) return;
    int x = (W - w) / 2, y = (H - h) / 2, b;
    lk(&t->lock); for (b = 0; b < 3 && (b == t->front || b == t->reading); b++) { } ul(&t->lock);
    if (t->vw != f->width || t->vh != f->height) for (int i = 0; i < 3; i++) if (i != t->reading) memset(t->pic[i], 0, (size_t)W * H * 4);
#ifdef UV_LINUX
    t->onhw = f->format == AV_PIX_FMT_VAAPI;
    if (t->onhw) {
        if (hw_picture(&t->hw, f, t->pic[b] + (size_t)y * W + x, W, w, h)) goto done;
        AVFrame *c = av_frame_alloc(); int ok = c && av_hwframe_transfer_data(c, f, 0) >= 0;    /* decoded there, scaled here */
        if (ok) { c->width = f->width; c->height = f->height; c->color_range = f->color_range; convert(t, c, gen); t->onhw = 1; t->tbad = 0; } else { t->bad++; if (++t->tbad > 12) hw_give_up(t, 0); }
        av_frame_free(&c); return;
    }
#endif
    enum AVPixelFormat pf = f->format == AV_PIX_FMT_YUVJ420P ? AV_PIX_FMT_YUV420P : f->format;
    int full = f->format == AV_PIX_FMT_YUVJ420P || f->color_range == AVCOL_RANGE_JPEG;
    struct SwsContext *o = t->sw;
    t->sw = sws_getCachedContext(t->sw, f->width, f->height, pf, w, h, AV_PIX_FMT_BGR0, SWS_BILINEAR, 0, 0, 0);
    if (!t->sw) return;
    if (t->sw != o || t->vw != f->width || t->vh != f->height) {
        const int *c = sws_getCoefficients(f->height >= 720 ? SWS_CS_ITU709 : SWS_CS_ITU601);
        sws_setColorspaceDetails(t->sw, c, full, c, 1, 0, 1 << 16, 1 << 16);
    }
    uint8_t *dst[4] = {(uint8_t *)(t->pic[b] + (size_t)y * W + x)}; int st[4] = {W * 4};
    sws_scale(t->sw, (const uint8_t *const *)f->data, f->linesize, 0, f->height, dst, st);
#ifdef UV_LINUX
done:
#endif
    lk(&t->lock); if (gen == t->gen) t->front = b; t->vw = f->width; t->vh = f->height; t->frames++; ul(&t->lock);
#ifdef UV_LINUX
    plat_wake();
#endif
}
static int decode_one(Tile *t) {                                        /* 1 if there was something to do */
    lk(&t->lock);
    Pkt *p = t->qh; if (p) { t->qh = p->next; if (!t->qh) t->qt = 0; t->qn--; }
    int more = t->qn;
    ul(&t->lock);
    if (!p) return 0;
    if (!t->av || t->dgen != p->gen || t->dh265 != p->h265) {
        avcodec_free_context(&t->av);
        t->av = avcodec_alloc_context3(avcodec_find_decoder(p->h265 ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264));
        if (!t->fr) t->fr = av_frame_alloc();
        if (!t->pk) t->pk = av_packet_alloc();
        if (t->av) { t->av->flags |= AV_CODEC_FLAG_LOW_DELAY; t->av->flags2 |= AV_CODEC_FLAG2_FAST; t->av->thread_count = 1;
#ifdef UV_LINUX
            if (!t->nohw) hw_attach(t->av);
            t->hbad = 0;
#endif
            if (avcodec_open2(t->av, 0, 0) < 0) avcodec_free_context(&t->av); }
        t->dgen = p->gen; t->dh265 = p->h265;
    }
    if (t->av && t->fr && t->pk) {
        t->pk->data = p->d; t->pk->size = (int)p->n;
        t->av->skip_loop_filter = more > 6 ? AVDISCARD_ALL : more > 2 ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;
        int r = avcodec_send_packet(t->av, t->pk); if (r < 0) t->bad++;
#ifdef UV_LINUX
        if (r >= 0) t->hbad = 0; else if (!t->nohw && ++t->hbad > 12) hw_give_up(t, r);
#endif
        while (avcodec_receive_frame(t->av, t->fr) >= 0) { if (p->gen == t->gen && more < 4) convert(t, t->fr, p->gen); else if (p->gen == t->gen) t->frames++; av_frame_unref(t->fr); }
    }
    free(p);
    return 1;
}
static volatile uint32_t beat[64];
#ifndef UV_LINUX
static int wdone[64];
#endif
#ifdef UV_LINUX
static void *worker(void *a) {
    int me = (int)(uintptr_t)a;
    for (;;) { int did = 0; for (int i = me; i < MAXSLOT; i += ncpu_video) did |= decode_one(&T[i]); __atomic_fetch_add(&beat[me], 1, __ATOMIC_RELAXED); if (!did) usleep(2000); }
}
void video_init(int cores) {
    long n = sysconf(_SC_NPROCESSORS_ONLN); pthread_attr_t at; pthread_t th; int hw;
    av_log_set_level(AV_LOG_QUIET);
    hw = graphics_ok && strcmp(S.decode, "cpu") && hw_init();
    for (int i = 0; i < MAXSLOT; i++) { T[i].front = T[i].reading = -1; T[i].nohw = !hw; }
    ncpu_video = (int)MIN(MAX(n, 1), MAXSLOT); pthread_attr_init(&at); pthread_attr_setstacksize(&at, 4u << 20);
    for (int i = 0; i < ncpu_video; i++) if (pthread_create(&th, &at, worker, (void *)(uintptr_t)i)) { logf_("Could not start the video threads"); reboot_in(3000); return; }
    logf_("%d CPU core(s); %s decodes", ncpu_video, hw ? "the graphics chip" : "the CPU");
}
#else
/* FFmpeg needs far more stack than the firmware gives a CPU */
static void on_stack(void (*fn)(void *), void *arg, void *top) {
    __asm__ volatile("movq %%rsp, %%rbx\n\tmovq %2, %%rsp\n\tsubq $64, %%rsp\n\tmovq %1, %%rcx\n\tcall *%0\n\tmovq %%rbx, %%rsp"
        : : "r"(fn), "r"(arg), "r"((uintptr_t)top & ~63ull) : "rax", "rbx", "rcx", "rdx", "r8", "r9", "r10", "r11", "cc", "memory",
          "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5");
}
#define STK (2u << 20)
static uint8_t *stacks[64];
static void worker(void *a) {
    int me = (int)(uintptr_t)a;
    for (;;) {
        int did = 0;
        for (int i = me; i < MAXSLOT; i += ncpu_video) did |= decode_one(&T[i]);
        beat[me]++;
        if (!did) for (int k = 0; k < 2000; k++) __builtin_ia32_pause();
    }
}
/* Firmware may leave the other CPUs without SSE/AVX turned on, or with a page table that only covers low memory.
 * Give them the main CPU's settings before any compiled code (which uses SSE) runs. */
uint64_t bsp_cr0, bsp_cr3, bsp_cr4; uint32_t bsp_xcr0;                    /* not static: the assembly below names them */
void ap_main(void *a);
static __attribute__((naked)) void EFIAPI ap_entry(void *a) {
    __asm__("cli\n\tmovq %rcx, %r9\n\tmovq bsp_cr4(%rip), %rax\n\tmovq %rax, %cr4\n\tmovq bsp_cr0(%rip), %rax\n\tmovq %rax, %cr0\n\tmovq bsp_cr3(%rip), %rax\n\tmovq %rax, %cr3\n\t"
            "movl bsp_xcr0(%rip), %eax\n\ttestl %eax, %eax\n\tjz 1f\n\txorl %edx, %edx\n\txorl %ecx, %ecx\n\txsetbv\n1:\tfninit\n\tmovq %r9, %rcx\n\tjmp ap_main");
}
static void cpu_save(void) {
    __asm__ volatile("movq %%cr0, %0\n\tmovq %%cr3, %1\n\tmovq %%cr4, %2" : "=r"(bsp_cr0), "=r"(bsp_cr3), "=r"(bsp_cr4));
    if (bsp_cr4 >> 18 & 1) { uint32_t d; __asm__ volatile("xgetbv" : "=a"(bsp_xcr0), "=d"(d) : "c"(0)); }
}
void ap_main(void *a) { __builtin_ia32_ldmxcsr(0x1F80); on_stack(worker, a, stacks[(uintptr_t)a] + STK); }
static void solo(void *a) { for (int i = 0; i < ntile; i++) decode_one(&T[i]); }

typedef struct MPS MPS;
struct MPS {
    EFI_STATUS (EFIAPI *Count)(MPS *, UINTN *, UINTN *);
    EFI_STATUS (EFIAPI *Info)(MPS *, UINTN, void *);
    EFI_STATUS (EFIAPI *StartAll)(MPS *, void (EFIAPI *)(void *), BOOLEAN, EFI_EVENT, UINTN, void *, UINTN **);
    EFI_STATUS (EFIAPI *StartOne)(MPS *, void (EFIAPI *)(void *), UINTN, EFI_EVENT, UINTN, void *, BOOLEAN *);
    EFI_STATUS (EFIAPI *Sw)(MPS *, UINTN, BOOLEAN); EFI_STATUS (EFIAPI *En)(MPS *, UINTN, BOOLEAN, UINT32 *); EFI_STATUS (EFIAPI *Who)(MPS *, UINTN *);
};
void video_init(int cores) {
    static EFI_GUID g = {0x3fdda605, 0xa76e, 0x4f46, {0xad, 0x29, 0x12, 0xf4, 0x53, 0x1b, 0x3d, 0x08}};
    MPS *mp = 0; UINTN n = 1, en = 1, me = 0;
    av_log_set_level(AV_LOG_QUIET);
    for (int i = 0; i < MAXSLOT; i++) { T[i].front = T[i].reading = -1; }
    stacks[63] = malloc(STK);
    /* touch FFmpeg once here so its shared tables and CPU detection are set up before other CPUs use them */
    for (int i = 0; i < 2; i++) { AVCodecContext *c = avcodec_alloc_context3(avcodec_find_decoder(i ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264)); if (c) { avcodec_open2(c, 0, 0); avcodec_free_context(&c); } }
    if (!cores) { logf_("One CPU core for video: starting the others stopped this PC last time"); return; }
    cpu_save();
    if (BS->LocateProtocol(&g, 0, (void **)&mp) != EFI_SUCCESS || !mp) { logf_("One CPU core for video (no multi-core support in this firmware)"); return; }
    mp->Count(mp, &n, &en); mp->Who(mp, &me);
    int want = 0; UINTN ids[MAXSLOT];
    for (UINTN i = 0; i < n && want < MAXSLOT; i++) if (i != me) {
        struct { UINT64 id; UINT32 flags; UINT32 p, c, t; UINT64 ext[4]; } inf; memset(&inf, 0, sizeof inf);
        if (mp->Info(mp, i, &inf) == EFI_SUCCESS && (inf.flags & 2) && (stacks[want] = malloc(STK))) ids[want++] = i;
    }
    ncpu_video = want;                                                  /* set before any of them starts */
    int ok = 0; logf_("%d CPUs, starting %d for video", (int)n, want); log_save(1);
    for (int i = 0; i < want; i++) { EFI_EVENT e = 0; BS->CreateEvent(0, 0, 0, 0, &e); EFI_STATUS st = mp->StartOne(mp, ap_entry, ids[i], e, 0, (void *)(uintptr_t)i, 0); if (st == EFI_SUCCESS) { ok++; wdone[i] = 1; } else logf_("CPU %d would not start (%x)", (int)ids[i], (unsigned)st); }
    if (ok != want) { logf_("Not all CPU cores started; restarting"); if (ok) { reboot_in(3000); } ncpu_video = 0; return; }
    logf_("%d CPU core(s) for video", ncpu_video);
}
#endif
int video_healthy(void) {                                               /* 0 if a decoder CPU has stopped while it has work */
    static uint32_t last[64]; static uint64_t since[64];
    for (int i = 0; i < ncpu_video; i++) {
        if (beat[i] != last[i] || !since[i]) { last[i] = beat[i]; since[i] = now_ms(); }
#ifdef UV_LINUX
        else if (now_ms() - since[i] > 20000) { hw_stuck(); return 0; }
#else
        else if (now_ms() - since[i] > 20000) return 0;
#endif
    }
    return 1;
}

/* ---- configuration ---- */
static Cam cam_of(Json *c) {
    Cam k; memset(&k, 0, sizeof k);
    scpy(k.id, json_str(c, "id", json_str(c, "_id", "")), 64); scpy(k.name, json_str(c, "name", k.id), 96);
    const char *v = json_str(c, "videoCodec", json_str(c, "codec", "h264")); k.h265 = strstr(v, "265") != 0;
    const char *st = json_str(c, "state", "CONNECTED"); k.off = !strcasecmp(st, "DISCONNECTED");
    Json *a = json_get(c, "channels");
    if (a && a->type == 'a') for (Json *e = a->child; e && k.nch < 4; e = e->next) if (e->type == 'o' && json_bool(e, "enabled", 1)) {
        k.ch[k.nch].id = (int)json_num(e, "id", json_num(e, "channelId", k.nch)); k.ch[k.nch].w = (int)json_num(e, "width", 0); k.ch[k.nch].h = (int)json_num(e, "height", 0); k.nch++;
    }
    return k;
}
static int cam_find(const char *id) { for (int i = 0; i < ncams; i++) if (!strcmp(cams[i].id, id)) return i; return -1; }
static void qclear(Tile *t) { lk(&t->lock); Pkt *p = t->qh; t->qh = t->qt = 0; t->qn = 0; ul(&t->lock); while (p) { Pkt *n = p->next; free(p); p = n; } }
static void tile_drop(Tile *t, const char *why, int wait) {
    protect_cancel(t); ws_close(&t->ws); buf_free(&t->rb); t->roff = 0; qclear(t); t->need_key = 1;
    if (why) scpy(t->err, why, sizeof t->err);
    t->st = ST_WAIT; t->next = now_ms() + wait;
}
static void tile_show(Tile *t, int cam) {                               /* switch this tile to another camera */
    tile_drop(t, "", 0); t->cam = cam; t->tries = 0;
    lk(&t->lock); t->gen++; t->front = -1; t->ready = 0; ul(&t->lock);
    t->cycle_at = now_ms() + (uint64_t)t->s.cycle_s * 1000; t->last_video = 0;
}
void video_stop(void) { for (int i = 0; i < ntile; i++) { tile_show(&T[i], -1); T[i].on = 0; } ntile = 0; gfx_rect(0, 0, SW, SH, 0); }
int video_slots(void) { return ntile; }
static void layout(void) {
    int c = 1; while (c * c < ntile) c++;
    int r = (ntile + c - 1) / c, g = ntile > 1 ? MAX(2, SW / 640) : 0;
    for (int i = 0; i < ntile; i++) {
        Tile *t = &T[i];
        t->x = (i % c) * (SW + g) / c; t->y = (i / c) * (SH + g) / r;
        t->w = ((i % c + 1) * (SW + g) / c - g - t->x) & ~1; t->h = ((i / c + 1) * (SH + g) / r - g - t->y) & ~1;
    }
}
/* A tile's buffers are only touched by a decoder CPU while it holds a packet; wait for it to finish. */
static void quiesce(void) {
    if (!ncpu_video) return;
    for (int i = 0; i < ncpu_video; i++) { uint32_t b = beat[i]; uint64_t t0 = now_ms(); while (beat[i] - b < 2 && now_ms() - t0 < 3000) __builtin_ia32_pause(); }
}
void video_configure(Json *b) {
    static Slot ns[MAXSLOT]; int n = 0; Cam *old = cams; int oldn = ncams;
    Json *c = json_get(b, "cameras"), *sl = json_get(json_get(b, "liveview"), "slots");
    int cap = 0; for (Json *e = c && c->type == 'a' ? c->child : 0; e; e = e->next) cap++;
    if (sl && sl->type == 'a') for (Json *e = sl->child; e; e = e->next) { Json *a = json_get(e, "cameras"); for (Json *k = a && a->type == 'a' ? a->child : 0; k; k = k->next) cap++; }
    if (!(cams = calloc(cap + 1, sizeof *cams))) { cams = old; return; }
    ncams = 0;
    for (Json *e = c && c->type == 'a' ? c->child : 0; e; e = e->next) if (e->type == 'o') { Cam k = cam_of(e); if (k.id[0] && cam_find(k.id) < 0) cams[ncams++] = k; }
    memset(ns, 0, sizeof ns);
    if (sl && sl->type == 'a') for (Json *e = sl->child; e && n < MAXSLOT; e = e->next) {
        Json *a = json_get(e, "cameras"); Slot *s = &ns[n];
        for (Json *k = a && a->type == 'a' ? a->child : 0; k && s->ncam < MAXSLOTCAM; k = k->next) {
            char id[64]; if (k->type == 's') scpy(id, k->str, 64); else scpy(id, json_str(k, "id", ""), 64);
            if (!id[0]) continue;
            int i = cam_find(id); if (i < 0) { i = ncams++; memset(&cams[i], 0, sizeof cams[i]); scpy(cams[i].id, id, 64); scpy(cams[i].name, id, 96); }
            s->cams[s->ncam++] = i;
        }
        s->cycle_s = (int)json_num(e, "cycleInterval", 10); if (s->cycle_s < 3) s->cycle_s = 3;
        if (s->ncam) n++;
    }
    if (!n) for (int i = 0; i < ncams && n < MAXSLOT; i++) { ns[n].cams[0] = i; ns[n].ncam = 1; ns[n++].cycle_s = 10; }
    /* nothing that matters changed: leave the running streams alone */
    int same = n == ntile;
    for (int i = 0; same && i < n; i++) {
        same = ns[i].ncam == T[i].s.ncam && ns[i].cycle_s == T[i].s.cycle_s;
        for (int k = 0; same && k < ns[i].ncam; k++) { Cam *x = &cams[ns[i].cams[k]]; int o = T[i].s.cams[k]; same = o < oldn && !strcmp(x->id, old[o].id) && !memcmp(x->ch, old[o].ch, sizeof x->ch) && x->off == old[o].off; }
    }
    if (same) { for (int i = 0; i < n; i++) { char id[64]; scpy(id, old[T[i].cam].id, 64); T[i].cam = cam_find(id); T[i].s = ns[i]; } free(old); logf_("Camera layout unchanged"); return; }
    for (int i = 0; i < ntile; i++) tile_show(&T[i], -1);
    quiesce();
    free(old); ntile = n; layout();
    for (int i = 0; i < n; i++) {
        Tile *t = &T[i]; t->s = ns[i]; t->on = 1;
        for (int k = 0; k < 3; k++) { free(t->pic[k]); t->pic[k] = calloc((size_t)t->w * t->h + 16, 4); }
        if (!t->pic[0] || !t->pic[1] || !t->pic[2]) { logf_("Out of memory for camera pictures"); ntile = i; break; }
        t->reading = -1; t->vw = t->vh = 0; t->frames = t->bad = t->drops = t->rx = 0; t->drawn = 0;
        tile_show(t, t->s.cams[0]); t->next = now_ms() + i * 150;
    }
    gfx_rect(0, 0, SW, SH, 0); gfx_flush(0, 0, SW, SH);
    logf_("%d camera(s) in %d tile(s)", ncams, ntile);
}

/* ---- network side ---- */
static int pick(Tile *t) {
    Cam *c = &cams[t->cam]; int best = -1;
    if (!c->nch) return 0;
    long want = !strcmp(S.quality, "high") ? 1L << 30 : !strcmp(S.quality, "medium") ? 1000 : !strcmp(S.quality, "low") ? 0 : t->w * 3 / 4;
    /* the smallest channel that is at least as wide as wanted, otherwise the widest */
    for (int i = 0; i < c->nch; i++) {
        int w = c->ch[i].w, b = best < 0 ? 0 : c->ch[best].w;
        if (best < 0 || (w >= want ? (b < want || w < b) : (b < want && w > b))) best = i;
    }
    return c->ch[best].id;
}
static void fail(Tile *t, const char *why) {
    if (strcmp(t->err, why) || t->tries < 4) logf_("%s: %s", cams[t->cam].name, why);
    int d = 1000 << MIN(t->tries, 3); t->tries++; tile_drop(t, why, d);
}
/* Consoles differ in what they accept, so after a failure try another way of connecting, and stay with the one that gives video. */
static const struct { const char *name; int flags, flip, host; } way[] = {
    {"TLS 1.3", DIAL_TLS13, 0, 0}, {"TLS 1.2", DIAL_TLS, 0, 0}, {"TLS 1.3, control address", DIAL_TLS13, 0, 1}, {"other protocol", DIAL_TLS13, 1, 0},
};
static int good_way; static char last_try[160];
static void on_alias(void *arg, int ok, Json *b, const char *e) {
    Tile *t = arg; char path[640], hh[64], hdr[160]; uint8_t ip[4]; int port = S.stream_port, tls = strcmp(S.stream_protocol, "ws") != 0;
    int wy = (good_way + t->tries) % 4;
    if (!ok) { fail(t, e ? e : "Protect refused the stream"); return; }
    const char *u = json_str(b, "url", ""), *a = json_str(b, "alias", json_str(b, "streamAlias", ""));
    int have = 0;
    if (!*u && strstr(a, "://")) u = a;
    while (*a == '/') a++;
    if (*u) {
        tls = !strncmp(u, "wss://", 6); const char *h = strstr(u, "://"); if (!h) { fail(t, "bad stream address"); return; }
        h += 3; const char *s = strchr(h, '/'); size_t l = s ? (size_t)(s - h) : strlen(h);
        if (l < 64) { memcpy(hh, h, l); hh[l] = 0; have = parse_ip(hh, ip, &port); const char *c = strrchr(hh, ':'); if (!have && c) port = atoi(c + 1); }
        scpy(path, s ? s : "/", sizeof path);
    } else if (*a) snprintf(path, sizeof path, "/%s%stype=ubv", a, strchr(a, '?') ? "&" : "?");
    else { fail(t, "Protect sent no stream address"); return; }
    if (way[wy].flip) tls = !tls;
    int dm; if (way[wy].host && parse_ip(protect_host(), ip, &dm)) have = 1;
    if (!have) { int dummy; if (!(S.nhosts && parse_ip(S.hosts[0], ip, &dummy)) && !parse_ip(S.adopted_from, ip, 0)) { fail(t, "no console address"); return; } }
    for (char *p = path; *p; p++) if ((unsigned char)*p <= 32) { fail(t, "bad stream address"); return; }
    snprintf(hh, 64, "%d.%d.%d.%d:%d", ip[0], ip[1], ip[2], ip[3], port); snprintf(hdr, sizeof hdr, "playerId: %s\r\nAccept-Encoding: gzip\r\nUser-Agent: okhttp/4.9.3\r\n", S.player_id);
    char tr[160]; snprintf(tr, sizeof tr, "%s: asking %s://%s, channel %d, %s (%s)", cams[t->cam].name, tls ? "wss" : "ws", hh, t->ch, *u ? "full address" : "alias", way[wy].name);
    if (strcmp(tr, last_try) && t->tries < 8) { scpy(last_try, tr, sizeof last_try); logf_("%s", tr); }
    t->way = wy;
    if (!ws_dial(&t->ws, ip, port, tls ? way[wy].flags : 0, path, hh, hdr, 0, 0)) { fail(t, "no free connection"); return; }
    t->st = ST_CONNECT; t->last_video = now_ms(); t->hn = 0; t->bytes = 0; memset(t->tracks, 0, sizeof t->tracks);
}
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static void video_rec(Tile *t, const uint8_t *d, size_t n, int h265, int key) {
    Pkt *p = malloc(sizeof *p + n + 64 + AV_INPUT_BUFFER_PADDING_SIZE);
    if (!p) return;
    size_t o = 0, i = 0; int pre = n > 4 && !(d[0] == 0 && d[1] == 0 && (d[2] == 1 || (d[2] == 0 && d[3] == 1)));
    /* length-prefixed NAL units become Annex B in place: both use 4 bytes */
    memcpy(p->d, d, n); o = n;
    if (pre) while (i + 4 <= n) { uint32_t l = be32(d + i); if (!l || l > n - i - 4) break; memcpy(p->d + i, "\0\0\0\1", 4); i += 4 + l; }
    memset(p->d + o, 0, AV_INPUT_BUFFER_PADDING_SIZE);
    for (size_t k = 0; k + 4 < n; k++) if (!p->d[k] && !p->d[k + 1] && p->d[k + 2] == 1) { int nt = h265 ? p->d[k + 3] >> 1 & 63 : p->d[k + 3] & 31; if (h265 ? nt >= 16 && nt <= 21 : nt == 5) key = 1; if (h265 ? nt < 32 : nt < 6) break; k += 3; }
    p->n = o; p->h265 = h265; p->key = key; p->next = 0; p->gen = t->gen; t->rx++; t->last_video = now_ms();
    if (key) t->need_key = 0;
    if (t->need_key) { free(p); return; }
    if (t->qn > 40 && !key) { t->need_key = 1; t->drops++; free(p); return; }   /* too slow: skip ahead to the next key frame */
    if (t->qn > 40) qclear(t);
    lk(&t->lock); if (t->qt) t->qt->next = p; else t->qh = p; t->qt = p; t->qn++; ul(&t->lock);
}
static void ubv(Tile *t) {                                              /* UBV records, see ubv.py for the layout */
    for (;;) {
        uint8_t *p = (uint8_t *)t->rb.p + t->roff; size_t n = t->rb.n - t->roff, c = 8;
        if (n < 12) break;
        if (p[0] != 0xA0 || p[3] != (uint8_t)(0xA0 ^ p[1] ^ p[2])) { t->roff++; continue; }
        int track = p[1] << 8 | p[2], f = p[4] << 8 | p[5];
        if (f != 0xF100 && (f & 0x8000)) { if ((f & 15) == 1) c += 4; c += f & 0x400 ? 8 : 4; if ((f & 0x1000) && !(f & 0x400)) c += 4; }
        if (n < c + 4) break;
        uint32_t sz = be32(p + c); c += 4;
        if (sz > 8u << 20) { t->roff++; continue; }
        size_t end = (c + sz + 3) & ~(size_t)3;
        if (n < end + 4) break;
        if (be32(p + end) != end) { t->roff++; continue; }
        for (int i = 0; i < 6; i++) if (!t->tracks[i] || t->tracks[i] == track + 1) { t->tracks[i] = track + 1; break; }
        if (track == 7 || track == 0x3EB) video_rec(t, p + c, sz, track == 0x3EB, f != 0xF100 && (f & 0x2000));
        t->roff += end + 4;
    }
    if (t->roff == t->rb.n) t->roff = t->rb.n = 0;
    else if (t->roff > 1u << 18) { memmove(t->rb.p, t->rb.p + t->roff, t->rb.n - t->roff); t->rb.n -= t->roff; t->roff = 0; }
    if (t->rb.n > 12u << 20) t->rb.n = t->roff = 0;
}
static void no_video(Tile *t) {                                         /* enough detail to see what the console sends instead */
    char h[129], k[64] = ""; int o = 0; if (t->tries > 3) return;
    for (int i = 0; i < 6 && t->tracks[i]; i++) o += snprintf(k + o, sizeof k - o, " %d", t->tracks[i] - 1);
    logf_("%s: %u bytes came, but no video; tracks:%s", cams[t->cam].name, t->bytes, o ? k : " none");
    if (t->hn) { hex_enc(t->head, t->hn, h); logf_("First bytes: %s", h); }
}
void video_poll(void) {
    uint64_t now = now_ms();
    for (int i = 0; i < ntile; i++) {
        Tile *t = &T[i];
        if (t->s.ncam > 1 && now > t->cycle_at) { int k = 0; while (k < t->s.ncam && t->s.cams[k] != t->cam) k++; tile_show(t, t->s.cams[(k + 1) % t->s.ncam]); }
        if (t->st == ST_WAIT && now >= t->next && protect_connected()) {
            Buf q = {0}; t->ch = pick(t);
            buf_str(&q, "{\"camera\":"); buf_json(&q, cams[t->cam].id); buf_fmt(&q, ",\"channel\":%d,\"type\":\"ubv\"}", t->ch);
            t->st = ST_ASK; if (!protect_request("getStreamAlias", q.p, on_alias, t)) { t->st = ST_WAIT; t->next = now + 1000; }
            buf_free(&q);
        } else if (t->st >= ST_CONNECT) {
            uint8_t *m; size_t n; int r = 0;
            for (int g = 0; g < 32 && (r = ws_poll(&t->ws, &m, &n)) > 0; g++) { t->st = ST_LIVE; t->bytes += (uint32_t)n; if (!t->hn) { t->hn = (int)MIN(n, sizeof t->head); memcpy(t->head, m, t->hn); } if (buf_add(&t->rb, m, n)) ubv(t); }
            if (r < 0) fail(t, t->ws.err);
            else if (now_ms() - t->last_video > 15000) { no_video(t); fail(t, "no video arriving"); }
            else if (t->frames && t->st == ST_LIVE && t->last_video > t->ws.t0 + 1) { if (t->tries || good_way != t->way) logf_("%s: video is arriving (%s)", cams[t->cam].name, way[t->way].name); good_way = t->way; t->tries = 0; t->err[0] = 0; }
        }
    }
#ifndef UV_LINUX
    if (!ncpu_video && ntile) on_stack(solo, 0, stacks[63] + STK);
#endif
}

/* ---- drawing ---- */
int video_draw(int force) {
    for (int i = 0; i < ntile; i++) {
        Tile *t = &T[i]; const char *name = cams[t->cam].name; int fresh = t->front >= 0 && t->frames != t->drawn;
        int stale = t->front >= 0 && t->last_video && now_ms() - t->last_video > 6000, st = t->front < 0 ? 100 + t->st : stale;
        if (!fresh && !force && st == t->drawn_st) continue;
        int px = MAX(11, MIN(t->h / 16, 26));
        if (t->front >= 0) {
            lk(&t->lock); t->reading = t->front; t->drawn = t->frames; ul(&t->lock);
            for (int y = 0; y < t->h; y++) memcpy(fb + (size_t)(t->y + y) * SW + t->x, t->pic[t->reading] + (size_t)y * t->w, (size_t)t->w * 4);
            lk(&t->lock); t->reading = -1; ul(&t->lock);
        } else {
            gfx_rect(t->x, t->y, t->w, t->h, 0x14171c);
            const char *m = cams[t->cam].off ? "Camera is offline" : !protect_connected() ? "Waiting for Protect" : t->err[0] ? t->err : "Connecting";
            gfx_text(t->x + (t->w - gfx_text_w(px, m)) / 2, t->y + t->h / 2, px, 0x9aa4b2, m);
        }
        if (S.show_names || t->front < 0 || stale) {
            char l[128]; snprintf(l, sizeof l, "%s%s", name, stale ? " - no signal" : "");
            int w = gfx_text_w(px, l) + px; gfx_rect(t->x, t->y + t->h - px * 8 / 5, MIN(w, t->w), px * 8 / 5, stale ? 0x7a1f1f : 0x101318);
            gfx_text(t->x + px / 2, t->y + t->h - px / 2, px, 0xffffff, l);
        }
        t->drawn_st = st;
        gfx_flush(t->x, t->y, t->w, t->h);
    }
    return ntile;
}
void video_status(Buf *b) {
    static const char *nm[] = {"waiting", "asking Protect", "connecting", "live"};
    buf_str(b, "[");
    for (int i = 0; i < ntile; i++) {
        Tile *t = &T[i]; if (i) buf_str(b, ",");
        buf_str(b, "{\"name\":"); buf_json(b, cams[t->cam].name); buf_fmt(b, ",\"status\":\"%s\",\"channel\":%d,\"codec\":\"%s\",\"width\":%d,\"height\":%d,\"received\":%u,\"shown\":%u,\"errors\":%u,\"skips\":%u,\"queue\":%d,\"error\":", nm[t->st], t->ch, t->dh265 ? "h265" : "h264", t->vw, t->vh, t->rx, t->frames, t->bad, t->drops, t->qn);
        buf_json(b, t->err);
#ifdef UV_LINUX
        buf_fmt(b, ",\"hardware\":%s", t->onhw ? "true" : "false");
#endif
        buf_str(b, "}");
    }
    buf_str(b, "]");
}
