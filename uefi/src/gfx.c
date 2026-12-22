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
static EFI_GRAPHICS_OUTPUT_PROTOCOL *gop; static stbtt_fontinfo font;

static uint64_t blt_ms(void) { uint64_t t = now_ms(); for (int i = 0; i < 4; i++) gfx_flush(0, 0, SW, SH); return now_ms() - t; }
void gfx_init(void) {
    static EFI_GUID g = EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID, cg = {0x26baccb1, 0x6f42, 0x11d4, {0xbc, 0xe7, 0x00, 0x80, 0xc7, 0x3c, 0x88, 0x81}};
    if (BS->LocateProtocol(&g, 0, (void **)&gop) != EFI_SUCCESS || !gop) { SW = 640; SH = 480; fb = calloc(SW * SH, 4); logf_("No display found"); return; }
    int best = -1; long bs = -1;
    for (UINT32 i = 0; i < gop->Mode->MaxMode; i++) {
        EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *m; UINTN n;
        if (gop->QueryMode(gop, i, &n, &m) != EFI_SUCCESS) continue;
        long w = m->HorizontalResolution, h = m->VerticalResolution, s = w * h;
        if (w > 1920 || h > 1200) s = 1000000000 / s;                   /* up to 1080p first; more only costs CPU */
        else if (w * 9 == h * 16) s += 500000;                          /* prefer the TV's shape */
        if (s > bs) { bs = s; best = (int)i; }
    }
    if (best >= 0 && (UINT32)best != gop->Mode->Mode) gop->SetMode(gop, best);
    SW = gop->Mode->Info->HorizontalResolution; SH = gop->Mode->Info->VerticalResolution;
    fb = calloc((size_t)SW * SH, 4);
    stbtt_InitFont(&font, font_data, 0);
    uint64_t a = blt_ms();
    if (a > 60) {                                                       /* uncached screen memory: ask for write-combining */
        struct { void *f[7]; EFI_STATUS (EFIAPI *SetAttr)(void *, EFI_PHYSICAL_ADDRESS, UINT64, UINT64); } *cpu = 0;
        if (gop->Mode->FrameBufferBase && BS->LocateProtocol(&cg, 0, (void **)&cpu) == EFI_SUCCESS) cpu->SetAttr(cpu, gop->Mode->FrameBufferBase, (gop->Mode->FrameBufferSize + 0xFFFFF) & ~0xFFFFFull, EFI_MEMORY_WC);
    }
    logf_("Screen %dx%d, %d modes, full redraw %d -> %d ms", SW, SH, (int)gop->Mode->MaxMode, (int)a / 4, a > 60 ? (int)blt_ms() / 4 : (int)a / 4);
}
void gfx_flush(int x, int y, int w, int h) { if (gop) gop->Blt(gop, (EFI_GRAPHICS_OUTPUT_BLT_PIXEL *)fb, EfiBltBufferToVideo, x, y, x, y, w, h, (UINTN)SW * 4); }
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
