/* A pretend VA-API driver for the emulator, which has no video hardware. "Decoded" pictures are a moving grey pattern; scaling is real.
 * fakeva=vpp, decode, hang or noread (neither scaling nor reading back) on the kernel command line makes that step fail. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <va/va_backend.h>
#include <va/va_backend_vpp.h>
#define N 512
typedef struct { int used, w, h, rgb; unsigned char *p; } Sf; typedef struct { int used; size_t n; void *p; int own, type; } Bf;
static Sf sf[N]; static Bf bf[N]; static VAImage im[N]; static int vppctx[N], cur[N], mode, tick; static VAProcPipelineParameterBuffer pp[N];
#define OK VA_STATUS_SUCCESS
#define V(n) static VAStatus n
static int slot(int *u, size_t st) { for (int i = 1; i < N; i++) { int *x = (int *)((char *)u + st * (size_t)i); if (__sync_bool_compare_and_swap(x, 0, 1)) return i; } abort(); }
V(term)(VADriverContextP c) { return OK; }
V(profs)(VADriverContextP c, VAProfile *l, int *n) { l[0] = VAProfileH264Main; l[1] = VAProfileH264High; l[2] = VAProfileH264ConstrainedBaseline; l[3] = VAProfileHEVCMain; l[4] = VAProfileNone; *n = 5; return OK; }
V(ents)(VADriverContextP c, VAProfile p, VAEntrypoint *l, int *n) { l[0] = p == VAProfileNone ? VAEntrypointVideoProc : VAEntrypointVLD; *n = 1; return OK; }
V(gattr)(VADriverContextP c, VAProfile p, VAEntrypoint e, VAConfigAttrib *a, int n) { for (int i = 0; i < n; i++) a[i].value = a[i].type == VAConfigAttribRTFormat ? VA_RT_FORMAT_YUV420 | VA_RT_FORMAT_RGB32 : VA_ATTRIB_NOT_SUPPORTED; return OK; }
V(mkcfg)(VADriverContextP c, VAProfile p, VAEntrypoint e, VAConfigAttrib *a, int n, VAConfigID *o) { *o = p == VAProfileNone ? 2 : 1; return OK; }
V(rmcfg)(VADriverContextP c, VAConfigID i) { return OK; }
V(qcfg)(VADriverContextP c, VAConfigID i, VAProfile *p, VAEntrypoint *e, VAConfigAttrib *a, int *n) { *p = i == 2 ? VAProfileNone : VAProfileH264High; *e = i == 2 ? VAEntrypointVideoProc : VAEntrypointVLD; *n = 0; return OK; }
V(mksf2)(VADriverContextP c, unsigned f, unsigned w, unsigned h, VASurfaceID *s, unsigned n, VASurfaceAttrib *a, unsigned na) { for (unsigned i = 0; i < n; i++) { int k = slot(&sf[0].used, sizeof *sf); sf[k].w = (int)w; sf[k].h = (int)h; sf[k].rgb = f == VA_RT_FORMAT_RGB32; int P = ((int)w + 127) & ~127; sf[k].p = calloc((size_t)P * ((h + 31) & ~31u), sf[k].rgb ? 4 : 2); s[i] = (VASurfaceID)k; } return OK; }
V(mksf)(VADriverContextP c, int w, int h, int f, int n, VASurfaceID *s) { return mksf2(c, (unsigned)f, (unsigned)w, (unsigned)h, s, (unsigned)n, 0, 0); }
V(rmsf)(VADriverContextP c, VASurfaceID *s, int n) { for (int i = 0; i < n; i++) { free(sf[s[i]].p); sf[s[i]].used = 0; } return OK; }
V(mkctx)(VADriverContextP c, VAConfigID g, int w, int h, int f, VASurfaceID *s, int n, VAContextID *o) { static int k; *o = (VAContextID)(__sync_add_and_fetch(&k, 1) % N); vppctx[*o] = g == 2; return OK; }
V(rmctx)(VADriverContextP c, VAContextID i) { return OK; }
V(mkbuf)(VADriverContextP c, VAContextID x, VABufferType t, unsigned s, unsigned n, void *d, VABufferID *o) { int k = slot(&bf[0].used, sizeof *bf); bf[k].n = (size_t)s * n; bf[k].p = calloc(1, bf[k].n); bf[k].own = 1; bf[k].type = (int)t; if (d) memcpy(bf[k].p, d, bf[k].n); *o = (VABufferID)k; return OK; }
V(bufn)(VADriverContextP c, VABufferID b, unsigned n) { return OK; }
V(map)(VADriverContextP c, VABufferID b, void **p) { *p = bf[b].p; return OK; }
V(unmap)(VADriverContextP c, VABufferID b) { return OK; }
V(rmbuf)(VADriverContextP c, VABufferID b) { if (bf[b].own) free(bf[b].p); bf[b].used = 0; return OK; }
V(begin)(VADriverContextP c, VAContextID x, VASurfaceID s) { cur[x] = (int)s; return OK; }
V(render)(VADriverContextP c, VAContextID x, VABufferID *b, int n) { for (int i = 0; i < n; i++) if (bf[b[i]].type == VAProcPipelineParameterBufferType) pp[x] = *(VAProcPipelineParameterBuffer *)bf[b[i]].p; return OK; }
#define PITCH(s) ((((s)->w + 127) & ~127) * ((s)->rgb ? 4 : 1))
V(end)(VADriverContextP c, VAContextID x) {
    Sf *d = &sf[cur[x]]; int P = PITCH(d);
    if (!vppctx[x]) { if (mode == 2) return VA_STATUS_ERROR_DECODING_ERROR; int t = __sync_add_and_fetch(&tick, 1); for (int y = 0; y < d->h; y++) memset(d->p + y * P, 16 + (y / 4 + t) % 220, (size_t)d->w); memset(d->p + P * ((d->h + 31) & ~31), 128, (size_t)P * (size_t)d->h / 2); return OK; }
    if (mode == 1 || mode == 4) return VA_STATUS_ERROR_OPERATION_FAILED;
    Sf *s = &sf[pp[x].surface]; const VARectangle *r = pp[x].surface_region; int Q = PITCH(s);
    for (int y = 0; y < d->h; y++) for (int i = 0; i < d->w; i++) { int l = s->p[(y * r->height / d->h) * Q + i * r->width / d->w]; l = (l - 16) * 255 / 219; l = l < 0 ? 0 : l > 255 ? 255 : l; unsigned char *o = d->p + y * P + i * 4; o[0] = (unsigned char)(l / 2); o[1] = o[2] = (unsigned char)l; o[3] = 255; }
    return OK;
}
V(sync1)(VADriverContextP c, VASurfaceID s) { if (mode == 3 && tick > 60) for (;;) sleep(1); return OK; }
V(stat)(VADriverContextP c, VASurfaceID s, VASurfaceStatus *o) { *o = VASurfaceReady; return OK; }
static VAImageFormat NV = {VA_FOURCC_NV12, VA_LSB_FIRST, 12}, BG = {VA_FOURCC_BGRX, VA_LSB_FIRST, 32, 24, 0xff0000, 0xff00, 0xff, 0};
V(imf)(VADriverContextP c, VAImageFormat *l, int *n) { l[0] = NV; l[1] = BG; *n = 2; return OK; }
V(derive)(VADriverContextP c, VASurfaceID s, VAImage *o) { static int k; Sf *f = &sf[s]; int b = slot(&bf[0].used, sizeof *bf), P = PITCH(f); bf[b].p = f->p; bf[b].own = 0; memset(o, 0, sizeof *o); o->image_id = (VAImageID)(1 + __sync_add_and_fetch(&k, 1) % (N - 1)); o->format = f->rgb ? BG : NV; o->buf = (VABufferID)b; o->width = (unsigned short)f->w; o->height = (unsigned short)f->h; o->num_planes = f->rgb ? 1 : 2; o->pitches[0] = o->pitches[1] = (unsigned)P; o->offsets[1] = (unsigned)(P * ((f->h + 31) & ~31)); o->data_size = o->offsets[1] * 3 / 2; im[o->image_id] = *o; return OK; }
V(rmim)(VADriverContextP c, VAImageID i) { int b = (int)im[i].buf; if (bf[b].own) free(bf[b].p); bf[b].used = 0; return OK; }
V(mkim)(VADriverContextP c, VAImageFormat *f, int w, int h, VAImage *o) { VASurfaceID s; if (mode == 4) return VA_STATUS_ERROR_OPERATION_FAILED; mksf2(c, f->fourcc == VA_FOURCC_BGRX ? VA_RT_FORMAT_RGB32 : 1, (unsigned)w, (unsigned)h, &s, 1, 0, 0); derive(c, s, o); bf[o->buf].own = 1; sf[s].used = 0; return OK; }
V(getim)(VADriverContextP c, VASurfaceID s, int x, int y, unsigned w, unsigned h, VAImageID i) { if (mode == 4) return VA_STATUS_ERROR_OPERATION_FAILED; Sf *f = &sf[s]; int P = PITCH(f); for (unsigned k = 0; k < h; k++) memcpy((char *)bf[im[i].buf].p + k * im[i].pitches[0], f->p + k * (unsigned)P, w); for (unsigned k = 0; k < h / 2; k++) memcpy((char *)bf[im[i].buf].p + im[i].offsets[1] + k * im[i].pitches[1], f->p + P * ((f->h + 31) & ~31) + k * (unsigned)P, w); return OK; }
V(sattr)(VADriverContextP c, VAConfigID g, VASurfaceAttrib *a, unsigned *n) { if (a) { memset(a, 0, 2 * sizeof *a); for (int i = 0; i < 2; i++) { a[i].type = VASurfaceAttribPixelFormat; a[i].flags = VA_SURFACE_ATTRIB_GETTABLE | VA_SURFACE_ATTRIB_SETTABLE; a[i].value.type = VAGenericValueTypeInteger; a[i].value.value.i = i ? VA_FOURCC_BGRX : VA_FOURCC_NV12; } } *n = 2; return OK; }
static VAStatus none() { return VA_STATUS_ERROR_UNIMPLEMENTED; }
VAStatus __vaDriverInit_1_0(VADriverContextP c) {
    char l[1024] = ""; FILE *f = fopen("/proc/cmdline", "r"); if (f) { if (fgets(l, sizeof l, f)) { } fclose(f); } mode = strstr(l, "fakeva=vpp") ? 1 : strstr(l, "fakeva=decode") ? 2 : strstr(l, "fakeva=hang") ? 3 : strstr(l, "fakeva=noread") ? 4 : 0;
    struct VADriverVTable *v = c->vtable; for (size_t i = 0; i < offsetof(struct VADriverVTable, reserved) / sizeof(void *); i++) ((void **)v)[i] = (void *)none; for (int i = 0; i < 2; i++) ((void **)&c->vtable_vpp->vaQueryVideoProcFilters)[i] = (void *)none;
    c->version_major = 1; c->version_minor = 24; c->max_profiles = 8; c->max_entrypoints = 4; c->max_attributes = 8; c->max_image_formats = 4; c->max_subpic_formats = 1; c->max_display_attributes = 1; c->str_vendor = "Pretend video driver";
    v->vaTerminate = term; v->vaQueryConfigProfiles = profs; v->vaQueryConfigEntrypoints = ents; v->vaGetConfigAttributes = gattr; v->vaCreateConfig = mkcfg; v->vaDestroyConfig = rmcfg; v->vaQueryConfigAttributes = qcfg; v->vaCreateSurfaces = mksf; v->vaCreateSurfaces2 = mksf2; v->vaDestroySurfaces = rmsf;
    v->vaCreateContext = mkctx; v->vaDestroyContext = rmctx; v->vaCreateBuffer = mkbuf; v->vaBufferSetNumElements = bufn; v->vaMapBuffer = map; v->vaUnmapBuffer = unmap; v->vaDestroyBuffer = rmbuf; v->vaBeginPicture = begin; v->vaRenderPicture = render; v->vaEndPicture = end; v->vaSyncSurface = sync1; v->vaQuerySurfaceStatus = stat;
    v->vaQueryImageFormats = imf; v->vaDeriveImage = derive; v->vaDestroyImage = rmim; v->vaCreateImage = mkim; v->vaGetImage = getim; v->vaQuerySurfaceAttributes = sattr; v->vaMapBuffer2 = 0; v->vaSyncBuffer = 0; v->vaSyncSurface2 = 0; return OK;
}
