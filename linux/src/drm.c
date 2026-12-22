/* The screen: every connected output shows the same picture, up to 1080p. gfx_flush() only notes what changed;
 * gfx_present() copies that into the hidden one of two buffers and swaps them at the next refresh, so nothing tears. */
#include "uv.h"
#include <drm_fourcc.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <poll.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#define NR 24
typedef struct { int x, y, w, h; } Rc;
typedef struct { uint32_t fb, h, pitch; uint8_t *m; size_t sz; Rc r[NR]; int n; } Bf;
typedef struct { uint32_t conn, crtc; drmModeModeInfo mode; Bf b[2]; int back, busy, noflip, shown; uint64_t since; char name[24]; } Out;
static Out out[4]; static int nout, dfd = -1, fw; static char drv[32]; static uint64_t sig;
int gfx_firmware(void) { return fw; }
int gfx_displays(void) { return nout; }

static int card(void) {                                                 /* a real driver if there is one, else the firmware's picture */
    int best = -1;
    for (int i = 0; i < 8; i++) {
        char p[32]; snprintf(p, sizeof p, "/dev/dri/card%d", i); int fd = open(p, O_RDWR | O_CLOEXEC | O_NONBLOCK); if (fd < 0) continue;
        drmVersion *v = drmGetVersion(fd); uint64_t d = 0; drmModeRes *r = drmModeGetResources(fd);
        int ok = v && r && r->count_crtcs && r->count_connectors && !drmGetCap(fd, DRM_CAP_DUMB_BUFFER, &d) && d, simple = v && strstr(v->name, "simpledrm") != 0;
        if (ok && (best < 0 || (fw && !simple))) { if (best >= 0) close(best); best = fd; fw = simple; scpy(drv, v->name, sizeof drv); } else close(fd);
        if (v) drmFreeVersion(v); if (r) drmModeFreeResources(r);
    }
    return best;
}
static uint64_t look(int probe) {                                       /* a number that changes when a display is plugged, unplugged or swapped */
    uint64_t h = 1469598103934665603ull; drmModeRes *r = drmModeGetResources(dfd); if (!r) return 0; int any = 0;
    for (int i = 0; i < r->count_connectors; i++) {
        drmModeConnector *c = probe ? drmModeGetConnector(dfd, r->connectors[i]) : drmModeGetConnectorCurrent(dfd, r->connectors[i]); if (!c) continue;
        if (c->connection == DRM_MODE_CONNECTED && c->count_modes) { any = 1; h = (h ^ c->connector_id) * 1099511628211ull; for (int k = 0; k < c->count_modes; k++) h = (h ^ (c->modes[k].hdisplay << 16 | c->modes[k].vdisplay)) * 1099511628211ull; }
        drmModeFreeConnector(c);
    }
    drmModeFreeResources(r); return any ? h : 0;
}
static long score(const drmModeModeInfo *m, int w, int h) {
    long a = (long)m->hdisplay * m->vdisplay, s; if (m->flags & DRM_MODE_FLAG_INTERLACE) return -1;
    if (w) { if (m->hdisplay != w || m->vdisplay != h) return -1; s = 1; }
    else s = m->hdisplay > 1920 || m->vdisplay > 1200 ? 1000000000 / a : a + (m->hdisplay * 9 == m->vdisplay * 16 ? 500000 : 0) + (m->type & DRM_MODE_TYPE_PREFERRED ? 600000 : 0);
    return s * 1000 + (m->vrefresh > 61 ? 0 : m->vrefresh);             /* 60 Hz is plenty for cameras */
}
static int buf_make(Bf *b, int w, int h) {
    struct drm_mode_create_dumb c = {.width = (uint32_t)w, .height = (uint32_t)h, .bpp = 32}; struct drm_mode_map_dumb m = {0};
    memset(b, 0, sizeof *b); if (drmIoctl(dfd, DRM_IOCTL_MODE_CREATE_DUMB, &c)) return 0;
    b->h = c.handle; b->pitch = c.pitch; b->sz = c.size; m.handle = c.handle; uint32_t hs[4] = {c.handle}, ps[4] = {c.pitch}, os[4] = {0};
    if (drmModeAddFB2(dfd, (uint32_t)w, (uint32_t)h, DRM_FORMAT_XRGB8888, hs, ps, os, &b->fb, 0) || drmIoctl(dfd, DRM_IOCTL_MODE_MAP_DUMB, &m)) return 0;
    b->m = mmap(0, c.size, PROT_READ | PROT_WRITE, MAP_SHARED, dfd, (off_t)m.offset); if (b->m == MAP_FAILED) { b->m = 0; return 0; }
    memset(b->m, 0, c.size); b->r[0] = (Rc){0, 0, w, h}; b->n = 1; return 1;
}
static void buf_drop(Bf *b) { if (b->m) munmap(b->m, b->sz); if (b->fb) drmModeRmFB(dfd, b->fb); struct drm_mode_destroy_dumb d = {.handle = b->h}; if (b->h) drmIoctl(dfd, DRM_IOCTL_MODE_DESTROY_DUMB, &d); memset(b, 0, sizeof *b); }
static void on_flip(int fd, unsigned s, unsigned a, unsigned b, void *p) { ((Out *)p)->busy = 0; }
static void events(int ms) { struct pollfd p = {.fd = dfd, .events = POLLIN}; drmEventContext e = {.version = 2, .page_flip_handler = on_flip}; while (poll(&p, 1, ms) > 0 && p.revents & POLLIN) { drmHandleEvent(dfd, &e); ms = 0; } }
static void setup(void) {
    static const char *const cn[] = {"Unknown", "VGA", "DVI-I", "DVI-D", "DVI-A", "Composite", "SVIDEO", "LVDS", "Component", "DIN", "DP", "HDMI-A", "HDMI-B", "TV", "eDP", "Virtual", "DSI"};
    drmModeRes *r = drmModeGetResources(dfd); drmModeConnector *cs[16]; int n = 0; uint32_t used = 0; if (!r) return;
    for (int t = 0; t < 40; t++) { int b = 0; for (int i = 0; i < nout; i++) b |= out[i].busy; if (!b) break; events(10); }
    for (int i = 0; i < nout; i++) for (int k = 0; k < 2; k++) buf_drop(&out[i].b[k]);
    memset(out, 0, sizeof out); nout = 0;
    for (int i = 0; i < r->count_connectors && n < 16; i++) { drmModeConnector *c = drmModeGetConnector(dfd, r->connectors[i]); if (!c) continue; if (c->connection == DRM_MODE_CONNECTED && c->count_modes) cs[n++] = c; else drmModeFreeConnector(c); }
    long top = -1; int W = 0, H = 0;
    for (int i = 0; i < n; i++) for (int k = 0; k < cs[i]->count_modes; k++) { long s = score(&cs[i]->modes[k], SW, SH); if (s > top) { top = s; W = cs[i]->modes[k].hdisplay; H = cs[i]->modes[k].vdisplay; } }
    if (top < 0 && SW && n) { logf_("The new display has no %dx%d; starting again to fit it", SW, SH); plat_restart(); }
    if (!SW) { SW = W ? W : 1920; SH = H ? H : 1080; fb = calloc((size_t)SW * SH, 4); }
    for (int i = 0; i < n; i++) {
        drmModeConnector *c = cs[i]; int m = -1; long s = -1; Out *o = &out[nout];
        for (int k = 0; k < c->count_modes; k++) { long v = score(&c->modes[k], SW, SH); if (v > s) { s = v; m = k; } }
        snprintf(o->name, sizeof o->name, "%s-%d", c->connector_type < sizeof cn / sizeof *cn ? cn[c->connector_type] : "Display", (int)c->connector_type_id);
        if (m < 0 || nout == 4) { logf_("%s cannot show %dx%d", o->name, SW, SH); drmModeFreeConnector(c); continue; }
        o->conn = c->connector_id; o->mode = c->modes[m];
        for (int e = 0; e < c->count_encoders && !o->crtc; e++) { drmModeEncoder *en = drmModeGetEncoder(dfd, c->encoders[e]); if (!en) continue; for (int k = 0; k < r->count_crtcs; k++) if (en->possible_crtcs >> k & 1 && !(used >> k & 1)) { used |= 1u << k; o->crtc = r->crtcs[k]; break; } drmModeFreeEncoder(en); }
        if (!o->crtc || !buf_make(&o->b[0], SW, SH) || !buf_make(&o->b[1], SW, SH)) logf_("%s: no picture memory (%d)", o->name, errno);
        else if (drmModeSetCrtc(dfd, o->crtc, o->b[0].fb, 0, 0, &o->conn, 1, &o->mode)) logf_("%s would not switch on (%d)", o->name, errno);
        else { o->back = 1; nout++; logf_("%s: %dx%d at %d Hz (%s)", o->name, SW, SH, (int)o->mode.vrefresh, drv); drmModeFreeConnector(c); continue; }
        for (int k = 0; k < 2; k++) buf_drop(&o->b[k]); drmModeFreeConnector(c);
    }
    if (!n) logf_("No display is connected");
    drmModeFreeResources(r);
}
void gfx_open(void) {
    for (int i = 0; i < 100 && (dfd = card()) < 0; i++) usleep(100000);
    for (int i = 0; i < 20 && dfd >= 0 && fw; i++) { usleep(100000); close(dfd); fw = 0; dfd = card(); }     /* the real driver may still be on its way */
    if (dfd < 0) { plat_basic_video(); logf_("No graphics driver"); SW = 1920; SH = 1080; fb = calloc((size_t)SW * SH, 4); return; }
    drmSetMaster(dfd); if (fw) logf_("Only the firmware's basic picture is available (no graphics driver)");
    for (int i = 0; i < 30 && !(sig = look(1)); i++) usleep(100000);     /* a TV can take a moment to answer */
    setup();
}
void gfx_reset(void) { }
int gfx_check(void) {
    static int t; if (dfd < 0) return 0;
    uint64_t s = look(!nout || ++t % 15 == 0); if (!s || s == sig) return 0;           /* a TV that is switched off keeps its picture for when it is back */
    sig = s; logf_("The displays changed"); setup(); return 1;
}
static void damage(Bf *b, Rc r) {
    for (int i = 0; i < b->n; i++) { Rc *q = &b->r[i]; if (r.x >= q->x && r.y >= q->y && r.x + r.w <= q->x + q->w && r.y + r.h <= q->y + q->h) return; if (q->x >= r.x && q->y >= r.y && q->x + q->w <= r.x + r.w && q->y + q->h <= r.y + r.h) { *q = b->r[--b->n]; i--; } }
    if (b->n == NR) { b->r[0] = (Rc){0, 0, SW, SH}; b->n = 1; } else b->r[b->n++] = r;
}
void gfx_flush(int x, int y, int w, int h) {
    if (x < 0) { w += x; x = 0; } if (y < 0) { h += y; y = 0; } w = MIN(w, SW - x); h = MIN(h, SH - y); if (w <= 0 || h <= 0) return;
    for (int i = 0; i < nout; i++) for (int k = 0; k < 2; k++) damage(&out[i].b[k], (Rc){x, y, w, h});
}
void gfx_present(void) {
    if (dfd < 0) return; events(0);
    for (int i = 0; i < nout; i++) {
        Out *o = &out[i]; Bf *b = &o->b[o->back];
        if (o->busy) { if (now_ms() - o->since < 2000) continue; o->busy = 0; o->noflip = 1; logf_("%s does not report its refreshes", o->name); }
        if (!o->b[!o->back].n) continue;                                /* what is showing is up to date; the hidden one catches up next time */
        for (int k = 0; k < b->n; k++) { Rc r = b->r[k]; for (int y = r.y; y < r.y + r.h; y++) memcpy(b->m + (size_t)y * b->pitch + r.x * 4, fb + (size_t)y * SW + r.x, (size_t)r.w * 4); }
        b->n = 0; int e = 0;
        if (!o->noflip) { if (!(e = drmModePageFlip(dfd, o->crtc, b->fb, DRM_MODE_PAGE_FLIP_EVENT, o))) { o->busy = 1; o->since = now_ms(); } else if (e != -EBUSY && e != -EACCES) { o->noflip = 1; logf_("%s: changing pictures the simple way (%d)", o->name, e); } }
        if (o->noflip) e = drmModeSetCrtc(dfd, o->crtc, b->fb, 0, 0, &o->conn, 1, &o->mode);
        if (e) { b->r[0] = (Rc){0, 0, SW, SH}; b->n = 1; } else o->back = !o->back;
    }
}
