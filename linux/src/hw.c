/* Decoding and scaling on Intel's graphics chip through VA-API. Everything here may fail, and then video.c uses the CPU. */
#include "uv.h"
#include <errno.h>
#include <fcntl.h>
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_vaapi.h>
#include <pthread.h>
#include <smmintrin.h>
#include <unistd.h>
#include <va/va.h>
#include <va/va_drm.h>
#include <va/va_drmcommon.h>
#include <va/va_vpp.h>
#include <xf86drm.h>
#define STUCK UVDIR L"gpu-stuck.txt"
static VADisplay dpy; static AVBufferRef *dev; static char nm[96]; static VAConfigID vpp = VA_INVALID_ID; static int bad_vpp;
static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
struct HwOut { VAContextID cx; VASurfaceID s; int w, h; };

static void quiet(void *c, const char *m) { static int n; char l[120]; if (n++ > 12) return; scpy(l, m, sizeof l); l[strcspn(l, "\n")] = 0; if (l[0]) logf_("Video driver: %s", l); }
static int stuck_count(void) { char *t; size_t n; int k = 0; if (file_read(boot_root, STUCK, &t, &n)) { k = atoi(t); free(t); } return k; }
void hw_stuck(void) { char b[8]; int k = stuck_count() + 1; snprintf(b, sizeof b, "%d", k); file_write(boot_root, STUCK, b, strlen(b)); }
void hw_forget_trouble(void) { file_delete(boot_root, STUCK); file_delete(boot_root, UVDIR L"basic-video.txt"); }
const char *hw_name(void) { return nm; }
int hw_init(void) {
    int maj, min, fd = -1; char p[40]; VAStatus st;
    if (stuck_count() >= 2) { logf_("The graphics chip got stuck twice, so the CPU decodes. Save \"Automatic\" on the settings page to try it again."); return 0; }
    for (int i = 128; i < 136 && fd < 0; i++) { snprintf(p, sizeof p, "/dev/dri/renderD%d", i); fd = open(p, O_RDWR | O_CLOEXEC); }
    if (fd < 0) { logf_("No graphics chip for video, the CPU decodes"); return 0; }
    static const char *const dn[] = {"i965", "iHD"}; drmVersion *v = drmGetVersion(fd); int intel = v && !strcmp(v->name, "i915"); if (v) drmFreeVersion(v);
    for (int i = 0; i < (intel ? 2 : 1); i++) {                          /* the older driver knows its own chips and turns down newer ones */
        if (!(dpy = vaGetDisplayDRM(fd))) { close(fd); return 0; }
        vaSetErrorCallback(dpy, quiet, 0); vaSetInfoCallback(dpy, 0, 0); if (intel) vaSetDriverName(dpy, (char *)dn[i]);
        if ((st = vaInitialize(dpy, &maj, &min)) == VA_STATUS_SUCCESS) break;
        logf_("Video driver %s did not start: %s", intel ? dn[i] : "", vaErrorStr(st)); vaTerminate(dpy); dpy = 0;
    }
    if (!dpy) { close(fd); return 0; }
    scpy(nm, vaQueryVendorString(dpy), sizeof nm);
    VAProfile *pr = malloc(sizeof *pr * (size_t)vaMaxNumProfiles(dpy)); int n = 0, a = 0, h = 0; if (pr && vaQueryConfigProfiles(dpy, pr, &n) == VA_STATUS_SUCCESS)
        for (int i = 0; i < n; i++) { VAEntrypoint e[16]; int k = 0; if (vaMaxNumEntrypoints(dpy) > 16 || vaQueryConfigEntrypoints(dpy, pr[i], e, &k)) continue; for (int j = 0; j < k; j++) if (e[j] == VAEntrypointVLD) { a |= pr[i] == VAProfileH264High; h |= pr[i] == VAProfileHEVCMain; } }
    free(pr); logf_("%s", nm); logf_("The graphics chip decodes:%s%s%s", a ? " H.264" : "", h ? " H.265" : "", a | h ? "" : " nothing");
    AVBufferRef *d = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_VAAPI); if (!d) return 0;
    ((AVVAAPIDeviceContext *)((AVHWDeviceContext *)d->data)->hwctx)->display = dpy;
    int r = av_hwdevice_ctx_init(d); if (r < 0) { logf_("The video driver is not usable (%d)", r); av_buffer_unref(&d); return 0; }
    if ((st = vaCreateConfig(dpy, VAProfileNone, VAEntrypointVideoProc, 0, 0, &vpp)) != VA_STATUS_SUCCESS) { logf_("The graphics chip cannot scale: %s", vaErrorStr(st)); bad_vpp = 1; }
    if (a | h) dev = d; else av_buffer_unref(&d);
    return dev != 0;
}
static enum AVPixelFormat pick(AVCodecContext *c, const enum AVPixelFormat *f) {
    for (const enum AVPixelFormat *p = f; *p != AV_PIX_FMT_NONE; p++) if (*p == AV_PIX_FMT_VAAPI) return *p;
    for (const enum AVPixelFormat *p = f; *p != AV_PIX_FMT_NONE; p++) if (*p == AV_PIX_FMT_YUV420P || *p == AV_PIX_FMT_YUVJ420P) return *p;
    return f[0];
}
void hw_attach(AVCodecContext *c) { if (dev) { c->hw_device_ctx = av_buffer_ref(dev); c->get_format = pick; c->extra_hw_frames = 4; } }

/* Graphics memory is not cached, so plain reads crawl; these reads fetch a cache line at a time. */
__attribute__((target("sse4.1"))) static void copy_row(uint32_t *d, const uint8_t *s, int n, int swap) {
    const __m128i mask = _mm_setr_epi8(2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15); int i = 0;
    for (; i < n && ((uintptr_t)(s + i * 4) & 15); i++) { uint32_t v; memcpy(&v, s + i * 4, 4); d[i] = swap ? (v & 0xFF00) | (v >> 16 & 255) | (v & 255) << 16 : v; }
    for (; i + 16 <= n; i += 16) {
        __m128i *p = (__m128i *)(uintptr_t)(s + i * 4), a = _mm_stream_load_si128(p), b = _mm_stream_load_si128(p + 1), c = _mm_stream_load_si128(p + 2), e = _mm_stream_load_si128(p + 3);
        if (swap) { a = _mm_shuffle_epi8(a, mask); b = _mm_shuffle_epi8(b, mask); c = _mm_shuffle_epi8(c, mask); e = _mm_shuffle_epi8(e, mask); }
        __m128i *q = (__m128i *)(d + i); _mm_storeu_si128(q, a); _mm_storeu_si128(q + 1, b); _mm_storeu_si128(q + 2, c); _mm_storeu_si128(q + 3, e);
    }
    for (; i < n; i++) { uint32_t v; memcpy(&v, s + i * 4, 4); d[i] = swap ? (v & 0xFF00) | (v >> 16 & 255) | (v & 255) << 16 : v; }
}
static void drop(HwOut *o) { if (o->cx != VA_INVALID_ID) vaDestroyContext(dpy, o->cx); if (o->s != VA_INVALID_ID) vaDestroySurfaces(dpy, &o->s, 1); free(o); }
void hw_out_free(HwOut **o) { if (*o) { pthread_mutex_lock(&mx); drop(*o); pthread_mutex_unlock(&mx); *o = 0; } }
static VAStatus make(HwOut **out, int w, int h) {
    HwOut *o = *out; VAStatus st; if (o && o->w == w && o->h == h) return VA_STATUS_SUCCESS;
    if (o) drop(o); *out = 0; if (!(o = calloc(1, sizeof *o))) return VA_STATUS_ERROR_ALLOCATION_FAILED;
    o->cx = VA_INVALID_ID; o->s = VA_INVALID_ID; o->w = w; o->h = h;
    VASurfaceAttrib a = {.type = VASurfaceAttribPixelFormat, .flags = VA_SURFACE_ATTRIB_SETTABLE, .value = {.type = VAGenericValueTypeInteger, .value.i = VA_FOURCC_BGRX}};
    if ((st = vaCreateSurfaces(dpy, VA_RT_FORMAT_RGB32, (unsigned)w, (unsigned)h, &o->s, 1, &a, 1)) != VA_STATUS_SUCCESS || (st = vaCreateContext(dpy, vpp, w, h, VA_PROGRESSIVE, &o->s, 1, &o->cx)) != VA_STATUS_SUCCESS) { drop(o); return st; }
    *out = o; return st;
}
int hw_picture(HwOut **op, AVFrame *f, uint32_t *dst, int stride, int w, int h) {
    static int said; VAStatus st; const char *at = "set-up"; VABufferID b = VA_INVALID_ID; VAImage im; void *m = 0; int ok = 0;
    if (__atomic_load_n(&bad_vpp, __ATOMIC_RELAXED) > 0) return 0;
    im.image_id = VA_INVALID_ID;
    pthread_mutex_lock(&mx);
    if ((st = make(op, w, h)) != VA_STATUS_SUCCESS) goto out;
    HwOut *o = *op; VARectangle in = {0, 0, (uint16_t)f->width, (uint16_t)f->height}, to = {0, 0, (uint16_t)w, (uint16_t)h};
    VAProcPipelineParameterBuffer p; memset(&p, 0, sizeof p);
    p.surface = (VASurfaceID)(uintptr_t)f->data[3]; p.surface_region = &in; p.output_region = &to; p.output_background_color = 0xff000000; p.filter_flags = VA_FILTER_SCALING_DEFAULT;
    p.surface_color_standard = f->height >= 720 ? VAProcColorStandardBT709 : VAProcColorStandardBT601; p.output_color_standard = VAProcColorStandardNone;
    p.input_color_properties.color_range = f->color_range == AVCOL_RANGE_JPEG ? VA_SOURCE_RANGE_FULL : VA_SOURCE_RANGE_REDUCED; p.output_color_properties.color_range = VA_SOURCE_RANGE_FULL;
    at = "scaling";
    if ((st = vaCreateBuffer(dpy, o->cx, VAProcPipelineParameterBufferType, sizeof p, 1, &p, &b)) != VA_STATUS_SUCCESS || (st = vaBeginPicture(dpy, o->cx, o->s)) != VA_STATUS_SUCCESS) goto out;
    VAStatus a1 = vaRenderPicture(dpy, o->cx, &b, 1), a2 = vaEndPicture(dpy, o->cx); if ((st = a1 ? a1 : a2) != VA_STATUS_SUCCESS) goto out;
    pthread_mutex_unlock(&mx); at = "waiting"; st = vaSyncSurface(dpy, o->s); pthread_mutex_lock(&mx); if (st != VA_STATUS_SUCCESS) goto out;
    at = "reading"; if ((st = vaDeriveImage(dpy, o->s, &im)) != VA_STATUS_SUCCESS) { im.image_id = VA_INVALID_ID; goto out; }
    if (im.format.bits_per_pixel != 32 || im.num_planes != 1) { st = VA_STATUS_ERROR_INVALID_IMAGE_FORMAT; goto out; }
    if ((st = vaMapBuffer(dpy, im.buf, &m)) != VA_STATUS_SUCCESS) { m = 0; goto out; }
    int swap = im.format.fourcc == VA_FOURCC_RGBX || im.format.fourcc == VA_FOURCC_RGBA;
    pthread_mutex_unlock(&mx);
    for (int y = 0; y < h; y++) copy_row(dst + (size_t)y * stride, (uint8_t *)m + im.offsets[0] + (size_t)y * im.pitches[0], w, swap);
    pthread_mutex_lock(&mx); ok = 1;
out:
    if (m) vaUnmapBuffer(dpy, im.buf);
    if (im.image_id != VA_INVALID_ID) vaDestroyImage(dpy, im.image_id);
    if (b != VA_INVALID_ID) vaDestroyBuffer(dpy, b);
    if (ok) bad_vpp = 0; else { if (said++ < 4) logf_("Scaling on the graphics chip failed at %s: %s", at, vaErrorStr(st)); if (--bad_vpp < -20) { bad_vpp = 1; logf_("The CPU scales the pictures instead"); } }
    pthread_mutex_unlock(&mx); return ok;
}

/* only the version without Linux loads display drivers from the stick */
void gpu_ok(void) { }
void gpu_copy_to(EFI_FILE_HANDLE root) { }
