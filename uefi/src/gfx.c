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
#ifdef UV_LINUX
#define RO ".section .rodata\n"
#else
#define RO ".section .rdata,\"dr\"\n"
#endif
__asm__(RO ".balign 16\n.globl font_data\nfont_data:\n.incbin \"assets/Inter-Medium.otf\"\n.text\n");
extern const uint8_t font_data[];

int SW, SH; uint32_t *fb;
static stbtt_fontinfo font;
#ifdef UV_LINUX                                                          /* the screen itself is in linux/src/drm.c */
void gfx_open(void);
void gfx_init(void) { stbtt_InitFont(&font, font_data, 0); gfx_open(); }
#else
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
        else if (w > 1920 || h > 1200) s = 1000000000 / s;              /* up to 1080p first; more only costs CPU */
        else if (w * 9 == h * 16) s += 500000;                          /* prefer the TV's shape */
        if (s > *score) { *score = s; best = (int)i; *bw = (int)w; *bh = (int)h; }
    }
    return best;
}
static uint64_t blt_ms(void) { uint64_t t = now_ms(); for (int i = 0; i < 4; i++) gfx_flush(0, 0, SW, SH); return now_ms() - t; }
static void bind(void) {
    long s; int w = 0, h = 0;
    nseen = list(seen, 16); nout = 0; broken = 0;
    if (!SW) { long top = -1; int W = 0, H = 0; for (int i = 0; i < nseen; i++) if (best_mode(seen[i], &s, &w, &h) >= 0 && s > top) { top = s; W = w; H = h; } SW = W; SH = H; }
    if (!SW) { SW = 640; SH = 480; }
    if (!fb) fb = calloc((size_t)SW * SH, 4);
    for (int i = 0; i < nseen && nout < 8; i++) {
        Gop *g = seen[i]; int m = best_mode(g, &s, &w, &h); EFI_STATUS st = EFI_SUCCESS;
        if (m >= 0) { logf_("Display %d: %dx%d now, using %dx%d", i + 1, (int)g->Mode->Info->HorizontalResolution, (int)g->Mode->Info->VerticalResolution, w, h); log_save(1); }
        if (m >= 0 && ((UINT32)m != g->Mode->Mode || (int)g->Mode->Info->HorizontalResolution != w)) st = g->SetMode(g, m);
        if (m < 0 || st != EFI_SUCCESS) { logf_("Display %d cannot show %dx%d", i + 1, SW, SH); continue; }
        out[nout++] = g;
    }
    if (!nout) { logf_("No usable display (%d found)", nseen); return; }
    /* Screen memory is left exactly as the firmware set it up. Asking for write-combining is faster, but a real PC got stuck with it. */
    uint64_t a = blt_ms();
    logf_("Screen %dx%d on %d of %d display(s), full redraw %d ms", SW, SH, nout, nseen, (int)a / 4);
    char l[120]; int k = 0; l[0] = 0;
    for (UINT32 i = 0; i < out[0]->Mode->MaxMode && k < 100; i++) { EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *m; UINTN n; if (out[0]->QueryMode(out[0], i, &n, &m) == EFI_SUCCESS) k += snprintf(l + k, sizeof l - k, " %dx%d", (int)m->HorizontalResolution, (int)m->VerticalResolution); }
    logf_("Screen sizes:%s", l);
}
void gfx_init(void) { stbtt_InitFont(&font, font_data, 0); bind(); }
int gfx_displays(void) {                                                /* real outputs with at least one usable size */
    static EFI_GUID dp = EFI_DEVICE_PATH_PROTOCOL_GUID, g = EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID; EFI_HANDLE *hs = 0; UINTN hn = 0; int k = 0;
    if (BS->LocateHandleBuffer(ByProtocol, &g, 0, &hn, &hs) != EFI_SUCCESS) return 0;
    for (UINTN i = 0; i < hn; i++) { void *d; Gop *o = 0; if (BS->HandleProtocol(hs[i], &dp, &d) == EFI_SUCCESS && BS->HandleProtocol(hs[i], &g, (void **)&o) == EFI_SUCCESS && o && o->Mode && o->Mode->MaxMode) k++; }
    BS->FreePool(hs); return k;
}
void gfx_reset(void) { SW = SH = 0; free(fb); fb = 0; bind(); }          /* choose the screen size afresh; only before cameras are set up */
int gfx_check(void) {                                                   /* 1 if the displays changed and everything must be drawn again */
    Gop *l[16]; int n = list(l, 16), ch = n != nseen || broken;
    for (int i = 0; !ch && i < n; i++) ch = l[i] != seen[i];
    for (int i = 0; !ch && i < nout; i++) { EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *m = out[i]->Mode->Info; ch = (int)m->HorizontalResolution < SW || (int)m->VerticalResolution < SH; }
    if (ch) bind();
    return ch;
}
void gfx_flush(int x, int y, int w, int h) {
    x = MAX(x, 0); y = MAX(y, 0); w = MIN(w, SW - x); h = MIN(h, SH - y); if (w <= 0 || h <= 0) return;
    for (int i = 0; i < nout; i++) if (out[i]->Blt(out[i], (EFI_GRAPHICS_OUTPUT_BLT_PIXEL *)fb, EfiBltBufferToVideo, x, y, x, y, w, h, (UINTN)SW * 4) != EFI_SUCCESS) broken = 1;
}
#endif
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
