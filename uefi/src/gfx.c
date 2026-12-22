#include "uv.h"
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#define STBTT_ifloor(x) ((int)floor(x))
#define STBTT_iceil(x) ((int)ceil(x))
#define STBTT_sqrt(x) sqrt(x)
#define STBTT_pow(x, y) pow(x, y)
#define STBTT_fmod(x, y) fmod(x, y)
#define STBTT_cos(x) cos(x)
#define STBTT_acos(x) acos(x)
#define STBTT_fabs(x) fabs(x)
#define STBTT_malloc(x, u) ((void)(u), malloc(x))
#define STBTT_free(x, u) ((void)(u), free(x))
#define STBTT_assert(x) ((void)0)
#define STBTT_strlen(x) strlen(x)
#define STBTT_memcpy memcpy
#define STBTT_memset memset
#include <math.h>
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "stb_truetype.h"
#pragma clang diagnostic pop
__asm__(".section .rdata,\"dr\"\n.balign 16\n.globl font_data\nfont_data:\n.incbin \"assets/Inter-Medium.otf\"\n.text\n");
extern const uint8_t font_data[];

int SW, SH; uint32_t *fb;
static stbtt_fontinfo font;
/* Every real display output. Firmware may replace these while running (drivers restarting, a TV being switched
 * on), and then the old ones silently stop drawing, so gfx_check() looks again. */
typedef EFI_GRAPHICS_OUTPUT_PROTOCOL Gop;
static Gop *out[8]; static int nout; static Gop *seen[16]; static int nseen; static int broken;

static int list(Gop **l, int cap) {
    static EFI_GUID g = EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID, dp = EFI_DEVICE_PATH_PROTOCOL_GUID; EFI_HANDLE *hs = 0; UINTN hn = 0; int n = 0; Gop *o;
    if (BS->LocateHandleBuffer(ByProtocol, &g, 0, &hn, &hs) == EFI_SUCCESS) {
        /* the firmware's combined console has no device path; it is only used when there is nothing else */
        for (UINTN i = 0; i < hn && n < cap; i++) { void *d; if (BS->HandleProtocol(hs[i], &dp, &d) == EFI_SUCCESS && BS->HandleProtocol(hs[i], &g, (void **)&o) == EFI_SUCCESS && o && o->Mode) l[n++] = o; }
        BS->FreePool(hs);
    }
    if (!n && BS->LocateProtocol(&g, 0, (void **)&o) == EFI_SUCCESS && o && o->Mode) l[n++] = o;
    return n;
}
static int best_mode(Gop *g, long *score, int *bw, int *bh) {           /* once SW and SH are set: that size, or the smallest that holds it */
    int best = -1; *score = -1;
    for (UINT32 i = 0; i < g->Mode->MaxMode; i++) {
        EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *m; UINTN n;
        if (g->QueryMode(g, i, &n, &m) != EFI_SUCCESS) continue;
        long w = m->HorizontalResolution, h = m->VerticalResolution, s = w * h;
        if (!s) continue;
        if (SW) { if (w < SW || h < SH) continue; s = 1000000000 - s; }
        else if (w > 1920 || h > 1200) s = 900000 - s / 1000;           /* 720p to 1080p first; more costs CPU, but beats 800x600 */
        else if (w * 9 == h * 16) s += 500000;                          /* prefer the TV's shape */
        if (s > *score) { *score = s; best = (int)i; *bw = (int)w; *bh = (int)h; }
    }
    return best;
}
/* What the CPU really does with screen memory after the request below: 0 uncached, 1 write-combining, 4/5/6 cached. */
static uint64_t msr(uint32_t i) { uint32_t a, d; __asm__ volatile("rdmsr" : "=a"(a), "=d"(d) : "c"(i)); return (uint64_t)d << 32 | a; }
static int mem_type(uint64_t p) {
    uint32_t a = 1, b, c, d; __asm__("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d)); if (!(d >> 12 & 1)) return -1;
    uint64_t def = msr(0x2FF); int n = (int)(msr(0xFE) & 255), t = -1;
    if (!(def >> 11 & 1)) return 0;
    for (int i = 0; i < n; i++) { uint64_t bs = msr(0x200 + i * 2), mk = msr(0x201 + i * 2); if ((mk >> 11 & 1) && ((p ^ bs) & mk & ~0xFFFull) == 0) { int k = bs & 255; t = t < 0 || k == 0 ? k : t == 0 ? 0 : MIN(t, k); } }
    return t < 0 ? (int)(def & 255) : t;
}
/* Some firmware makes screen memory cached instead of write-combining, and then a picture can stay in the
 * CPU's cache and never show. Pushing it out costs little and is harmless when it was not needed. */
static int push;
static void push_out(Gop *g, int x, int y, int w, int h) {
    EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE *m = g->Mode; size_t st = (size_t)m->Info->PixelsPerScanLine * 4;
    if (!m->FrameBufferBase || m->Info->PixelFormat == PixelBltOnly || (y + h) * st > m->FrameBufferSize) return;
    for (; h--; y++) { uintptr_t p = (uintptr_t)m->FrameBufferBase + y * st + (size_t)x * 4, e = p + (size_t)w * 4; for (p &= ~63ull; p < e; p += 64) __asm__ volatile("clflush (%0)" :: "r"(p) : "memory"); }
    __asm__ volatile("mfence" ::: "memory");
}
static uint64_t blt_ms(void) { uint64_t t = now_ms(); for (int i = 0; i < 4; i++) gfx_flush(0, 0, SW, SH); return now_ms() - t; }
static void bind(void) {
    static EFI_GUID cg = {0x26baccb1, 0x6f42, 0x11d4, {0xbc, 0xe7, 0x00, 0x80, 0xc7, 0x3c, 0x88, 0x81}};
    long s; int w = 0, h = 0;
    nseen = list(seen, 16); nout = 0; broken = 0;
    if (!SW) { long top = -1; int W = 0, H = 0; for (int i = 0; i < nseen; i++) if (best_mode(seen[i], &s, &w, &h) >= 0 && s > top) { top = s; W = w; H = h; } SW = W; SH = H; }
    if (!SW) { SW = 640; SH = 480; }
    if (!fb) fb = calloc((size_t)SW * SH, 4);
    for (int i = 0; i < nseen && nout < 8; i++) {
        Gop *g = seen[i]; int m = best_mode(g, &s, &w, &h); EFI_STATUS st = EFI_SUCCESS;
        if (m >= 0 && ((UINT32)m != g->Mode->Mode || (int)g->Mode->Info->HorizontalResolution != w)) st = g->SetMode(g, m);
        if (m < 0 || st != EFI_SUCCESS) { logf_("Display %d cannot show %dx%d", i + 1, SW, SH); continue; }
        out[nout++] = g;
    }
    if (!nout) { logf_("No usable display (%d found)", nseen); return; }
    uint64_t a = blt_ms(), z = a;
    if (a > 60) {                                                       /* uncached screen memory: ask for write-combining */
        struct { void *f[7]; EFI_STATUS (EFIAPI *SetAttr)(void *, EFI_PHYSICAL_ADDRESS, UINT64, UINT64); } *cpu = 0;
        if (BS->LocateProtocol(&cg, 0, (void **)&cpu) == EFI_SUCCESS) for (int i = 0; i < nout; i++) { EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE *m = out[i]->Mode; if (m->FrameBufferBase) cpu->SetAttr(cpu, m->FrameBufferBase, (m->FrameBufferSize + 0xFFFFF) & ~0xFFFFFull, EFI_MEMORY_WC); }
        push = 1;
        z = blt_ms();
    }
    logf_("Screen %dx%d on %d of %d display(s), full redraw %d -> %d ms", SW, SH, nout, nseen, (int)a / 4, (int)z / 4);
    uint64_t base = out[0]->Mode->FrameBufferBase; char l[120]; int k = 0; l[0] = 0;
    for (UINT32 i = 0; i < out[0]->Mode->MaxMode && k < 100; i++) { EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *m; UINTN n; if (out[0]->QueryMode(out[0], i, &n, &m) == EFI_SUCCESS) k += snprintf(l + k, sizeof l - k, " %dx%d", (int)m->HorizontalResolution, (int)m->VerticalResolution); }
    logf_("Screen memory type %d%s; sizes:%s", base ? mem_type(base) : -1, push ? " (changed)" : "", l);
}
void gfx_init(void) { stbtt_InitFont(&font, font_data, 0); bind(); }
int gfx_check(void) {                                                   /* 1 if the displays changed and everything must be drawn again */
    Gop *l[16]; int n = list(l, 16), ch = n != nseen || broken;
    for (int i = 0; !ch && i < n; i++) ch = l[i] != seen[i];
    for (int i = 0; !ch && i < nout; i++) { EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *m = out[i]->Mode->Info; ch = (int)m->HorizontalResolution < SW || (int)m->VerticalResolution < SH; }
    if (ch) bind();
    return ch;
}
void gfx_flush(int x, int y, int w, int h) {
    x = MAX(x, 0); y = MAX(y, 0); w = MIN(w, SW - x); h = MIN(h, SH - y); if (w <= 0 || h <= 0) return;
    for (int i = 0; i < nout; i++) if (out[i]->Blt(out[i], (EFI_GRAPHICS_OUTPUT_BLT_PIXEL *)fb, EfiBltBufferToVideo, x, y, x, y, w, h, (UINTN)SW * 4) != EFI_SUCCESS) broken = 1; else if (push) push_out(out[i], x, y, w, h);
}
void gfx_rect(int x, int y, int w, int h, uint32_t c) {
    int x1 = MIN(x + w, SW), y1 = MIN(y + h, SH); x = MAX(x, 0); y = MAX(y, 0);
    for (; y < y1; y++) for (int i = x; i < x1; i++) fb[(size_t)y * SW + i] = c;
}
typedef struct { int cp, px, w, h, ox, oy, adv; uint8_t *bm; } Gl;
static Gl gl[1024];
static Gl *glyph(int cp, int px) {
    unsigned k = (unsigned)(cp * 131 + px * 7919) % 1024;
    Gl *g = &gl[k];
    if (g->px == px && g->cp == cp) return g;
    if (g->bm) free(g->bm);
    float s = stbtt_ScaleForPixelHeight(&font, (float)px * 1.21f); int a, l;
    memset(g, 0, sizeof *g); g->cp = cp; g->px = px;
    stbtt_GetCodepointHMetrics(&font, cp, &a, &l); g->adv = (int)(a * s * 64);
    g->bm = stbtt_GetCodepointBitmap(&font, s, s, cp, &g->w, &g->h, &g->ox, &g->oy);
    return g;
}
static int utf8(const char **s) {
    const uint8_t *p = (const uint8_t *)*s; int c = *p++, n = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    if (n) c &= 0x3F >> n;
    while (n-- && (*p & 0xC0) == 0x80) c = c << 6 | (*p++ & 0x3F);
    *s = (const char *)p; return c;
}
int gfx_text(int x, int y, int px, uint32_t c, const char *s) {
    int fx = x * 64;
    while (*s) {
        Gl *g = glyph(utf8(&s), px); int gx = (fx + 32) / 64 + g->ox, gy = y + g->oy;
        for (int j = 0; j < g->h; j++) for (int i = 0; i < g->w; i++) {
            int X = gx + i, Y = gy + j; unsigned a = g->bm[j * g->w + i];
            if (!a || X < 0 || Y < 0 || X >= SW || Y >= SH) continue;
            uint32_t *d = &fb[(size_t)Y * SW + X], o = *d;
            uint32_t rb = ((c & 0xFF00FF) * a + (o & 0xFF00FF) * (255 - a)) >> 8 & 0xFF00FF, gg = ((c & 0xFF00) * a + (o & 0xFF00) * (255 - a)) >> 8 & 0xFF00;
            *d = rb | gg;
        }
        fx += g->adv;
    }
    return fx / 64 - x;
}
int gfx_text_w(int px, const char *s) { int w = 0; while (*s) w += glyph(utf8(&s), px)->adv; return w / 64; }
