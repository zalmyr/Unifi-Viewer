/* The small libc FFmpeg and BearSSL need. Freestanding; safe to call from any CPU:
 * the heap is our own, behind a spin lock, so nothing here calls the firmware. */
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <stdio.h>
#include <ctype.h>
#include <time.h>
#include <math.h>
#include "libc_port.h"

int _fltused;
int errno;
struct uv_FILE { int x; };
static FILE f0;
FILE *stdin = &f0, *stdout = &f0, *stderr = &f0;

/* ---- memory and strings (volatile-free loops; built with -fno-builtin) ---- */
void *memcpy(void *d, const void *s, size_t n) {
    void *r = d;
    __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n) :: "memory");
    return r;
}
void *memmove(void *d, const void *s, size_t n) {
    if ((uintptr_t)d - (uintptr_t)s >= n) return memcpy(d, s, n);
    unsigned char *a = (unsigned char *)d + n; const unsigned char *b = (const unsigned char *)s + n;
    while (n >= 8) { a -= 8; b -= 8; n -= 8; uint64_t t; __builtin_memcpy(&t, b, 8); __builtin_memcpy(a, &t, 8); }
    while (n--) *--a = *--b;
    return d;
}
void *memset(void *d, int c, size_t n) {
    void *r = d;
    __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(c) : "memory");
    return r;
}
int memcmp(const void *x, const void *y, size_t n) {
    const unsigned char *a = x, *b = y;
    for (; n; n--, a++, b++) if (*a != *b) return *a - *b;
    return 0;
}
void *memchr(const void *s, int c, size_t n) {
    const unsigned char *p = s;
    for (; n; n--, p++) if (*p == (unsigned char)c) return (void *)p;
    return 0;
}
size_t strlen(const char *s) { const char *p = s; while (*p) p++; return p - s; }
size_t strnlen(const char *s, size_t m) { size_t n = 0; while (n < m && s[n]) n++; return n; }
int strcmp(const char *a, const char *b) { while (*a && *a == *b) a++, b++; return (unsigned char)*a - (unsigned char)*b; }
int strncmp(const char *a, const char *b, size_t n) {
    for (; n; n--, a++, b++) { if (*a != *b) return (unsigned char)*a - (unsigned char)*b; if (!*a) break; }
    return 0;
}
int strncasecmp(const char *a, const char *b, size_t n) {
    for (; n; n--, a++, b++) { int d = tolower((unsigned char)*a) - tolower((unsigned char)*b); if (d) return d; if (!*a) break; }
    return 0;
}
int strcasecmp(const char *a, const char *b) { return strncasecmp(a, b, (size_t)-1); }
char *strchr(const char *s, int c) { for (;; s++) { if (*s == (char)c) return (char *)s; if (!*s) return 0; } }
char *strrchr(const char *s, int c) { const char *r = 0; for (;; s++) { if (*s == (char)c) r = s; if (!*s) return (char *)r; } }
char *strstr(const char *h, const char *n) {
    size_t l = strlen(n);
    if (!l) return (char *)h;
    for (; *h; h++) if (!strncmp(h, n, l)) return (char *)h;
    return 0;
}
size_t strspn(const char *s, const char *set) { size_t n = 0; while (s[n] && strchr(set, s[n])) n++; return n; }
size_t strcspn(const char *s, const char *set) { size_t n = 0; while (s[n] && !strchr(set, s[n])) n++; return n; }
char *strcpy(char *d, const char *s) { char *r = d; while ((*d++ = *s++)); return r; }
char *strncpy(char *d, const char *s, size_t n) { size_t i = 0; for (; i < n && s[i]; i++) d[i] = s[i]; for (; i < n; i++) d[i] = 0; return d; }
char *strcat(char *d, const char *s) { strcpy(d + strlen(d), s); return d; }
char *strerror(int e) { return "error"; }

int isdigit(int c) { return c >= '0' && c <= '9'; }
int isspace(int c) { return c == ' ' || (c >= 9 && c <= 13); }
int isupper(int c) { return c >= 'A' && c <= 'Z'; }
int islower(int c) { return c >= 'a' && c <= 'z'; }
int isalpha(int c) { return isupper(c) || islower(c); }
int isalnum(int c) { return isalpha(c) || isdigit(c); }
int isxdigit(int c) { return isdigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
int isprint(int c) { return c >= 32 && c < 127; }
int isgraph(int c) { return c > 32 && c < 127; }
int ispunct(int c) { return isgraph(c) && !isalnum(c); }
int toupper(int c) { return islower(c) ? c - 32 : c; }
int tolower(int c) { return isupper(c) ? c + 32 : c; }

/* ---- heap: size-class free lists over one arena ---- */
#define CLASSES 64
typedef struct hdr { size_t cls; struct hdr *next; char pad[48]; } hdr;   /* 64 bytes: payloads stay 64-aligned for SIMD */            
static unsigned char *arena, *arena_end, *brk_;
static hdr *freel[CLASSES];
static volatile int hlock;
static size_t used;
static void lock(void) { while (__atomic_exchange_n(&hlock, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause(); }
static void unlock(void) { __atomic_store_n(&hlock, 0, __ATOMIC_RELEASE); }
void heap_init(void *base, size_t size) { arena = brk_ = (unsigned char *)(((uintptr_t)base + 63) & ~63ull); arena_end = (unsigned char *)base + size; }
size_t heap_used(void) { return used; }
size_t heap_free(void) { return arena_end - brk_; }
/* classes: 128, 192, 256, 384, ... (two per power of two) */
static size_t cls_size(size_t c) { return (c & 1 ? 192ull : 128ull) << (c / 2); }
static size_t cls_of(size_t n) { size_t c = 0; while (cls_size(c) < n) c++; return c; }
void *malloc(size_t n) {
    if (n > ((size_t)1 << 40)) return 0;
    size_t c = cls_of(n + sizeof(hdr));
    if (c >= CLASSES) return 0;
    lock();
    hdr *h = freel[c];
    if (h) freel[c] = h->next;
    else {
        size_t sz = cls_size(c);
        if ((size_t)(arena_end - brk_) < sz) { unlock(); return 0; }
        h = (hdr *)brk_; brk_ += sz;
    }
    used += cls_size(c);
    unlock();
    h->cls = c;
    return h + 1;
}
void free(void *p) {
    if (!p) return;
    hdr *h = (hdr *)p - 1;
    lock();
    used -= cls_size(h->cls);
    h->next = freel[h->cls]; freel[h->cls] = h;
    unlock();
}
void *calloc(size_t a, size_t b) {
    if (b && a > (size_t)-1 / b) return 0;
    void *p = malloc(a * b);
    if (p) memset(p, 0, a * b);
    return p;
}
void *realloc(void *p, size_t n) {
    if (!p) return malloc(n);
    size_t have = cls_size(((hdr *)p - 1)->cls) - sizeof(hdr);
    if (n <= have) return p;
    void *q = malloc(n);
    if (q) { memcpy(q, p, have); free(p); }
    return q;
}
void abort(void) { port_panic("abort"); for (;;) __asm__("hlt"); }
void exit(int c) { abort(); }

int abs(int x) { return x < 0 ? -x : x; }
long labs(long x) { return x < 0 ? -x : x; }
long long llabs(long long x) { return x < 0 ? -x : x; }
unsigned long long strtoull(const char *s, char **end, int base) {
    const char *p = s; int neg = 0; unsigned long long v = 0;
    while (isspace((unsigned char)*p)) p++;
    if (*p == '-' || *p == '+') neg = *p++ == '-';
    if ((base == 0 || base == 16) && p[0] == '0' && (p[1] | 32) == 'x' && isxdigit((unsigned char)p[2])) { p += 2; base = 16; }
    else if (!base) base = *p == '0' ? 8 : 10;
    const char *st = p;
    for (;; p++) {
        int d = isdigit((unsigned char)*p) ? *p - '0' : isalpha((unsigned char)*p) ? (*p | 32) - 'a' + 10 : 99;
        if (d >= base) break;
        v = v * base + d;
    }
    if (end) *end = (char *)(p == st ? s : p);
    return neg ? -v : v;
}
long long strtoll(const char *s, char **e, int b) { return (long long)strtoull(s, e, b); }
long strtol(const char *s, char **e, int b) { return (long)strtoull(s, e, b); }
unsigned long strtoul(const char *s, char **e, int b) { return (unsigned long)strtoull(s, e, b); }
int atoi(const char *s) { return (int)strtoull(s, 0, 10); }
double strtod(const char *s, char **end) {
    const char *p = s; double v = 0; int neg = 0, ex = 0;
    while (isspace((unsigned char)*p)) p++;
    if (*p == '-' || *p == '+') neg = *p++ == '-';
    while (isdigit((unsigned char)*p)) v = v * 10 + (*p++ - '0');
    if (*p == '.') { p++; while (isdigit((unsigned char)*p)) { v = v * 10 + (*p++ - '0'); ex--; } }
    if ((*p | 32) == 'e') { char *q; long e = strtol(p + 1, &q, 10); if (q != p + 1) { ex += e; p = q; } }
    while (ex > 0) { v *= 10; ex--; }
    while (ex < 0) { v /= 10; ex++; }
    if (end) *end = (char *)p;
    return neg ? -v : v;
}
double atof(const char *s) { return strtod(s, 0); }
void qsort(void *base, size_t n, size_t sz, int (*cmp)(const void *, const void *)) {
    unsigned char *a = base;                                           /* heap sort: no recursion */
#define SWP(i, j) do { unsigned char *x = a + (i) * sz, *y = a + (j) * sz; for (size_t q = 0; q < sz; q++) { unsigned char t = x[q]; x[q] = y[q]; y[q] = t; } } while (0)
    if (n < 2) return;
    size_t start = n / 2, end = n;
    while (end > 1) {
        if (start) start--; else { end--; SWP(0, end); }
        for (size_t r = start; r * 2 + 1 < end; ) {
            size_t c = r * 2 + 1;
            if (c + 1 < end && cmp(a + c * sz, a + (c + 1) * sz) < 0) c++;
            if (cmp(a + r * sz, a + c * sz) >= 0) break;
            SWP(r, c); r = c;
        }
    }
}
void *bsearch(const void *k, const void *base, size_t n, size_t sz, int (*cmp)(const void *, const void *)) {
    const char *b = base;
    while (n) { const char *m = b + (n / 2) * sz; int c = cmp(k, m); if (!c) return (void *)m; if (c > 0) { b = m + sz; n -= n / 2 + 1; } else n /= 2; }
    return 0;
}

/* ---- printf ---- */
int vsnprintf(char *out, size_t cap, const char *f, va_list ap) {
    size_t n = 0;
#define PUT(c) do { char ch_ = (c); if (n + 1 < cap) out[n] = ch_; n++; } while (0)
    for (; *f; f++) {
        if (*f != '%') { PUT(*f); continue; }
        int left = 0, zero = 0, plus = 0, width = 0, prec = -1, lng = 0; f++;
        for (;; f++) { if (*f == '-') left = 1; else if (*f == '0') zero = 1; else if (*f == '+') plus = 1; else if (*f != ' ' && *f != '#') break; }
        if (*f == '*') { width = va_arg(ap, int); f++; } else while (isdigit(*f)) width = width * 10 + *f++ - '0';
        if (*f == '.') { f++; prec = 0; if (*f == '*') { prec = va_arg(ap, int); f++; } else while (isdigit(*f)) prec = prec * 10 + *f++ - '0'; }
        for (;; f++) { if (*f == 'l') lng++; else if (*f == 'z' || *f == 'j' || *f == 't') lng = 2; else if (*f != 'h') break; }
        char b[72]; const char *s = b; int len = 0; char sign = 0;
        switch (*f) {
        case 'd': case 'i': case 'u': case 'x': case 'X': case 'p': case 'o': {
            unsigned long long v; int base = *f == 'x' || *f == 'X' || *f == 'p' ? 16 : *f == 'o' ? 8 : 10;
            if (*f == 'p') v = (uintptr_t)va_arg(ap, void *);
            else if (*f == 'd' || *f == 'i') { long long x = lng >= 2 ? va_arg(ap, long long) : va_arg(ap, int); if (x < 0) { sign = '-'; v = -(unsigned long long)x; } else { v = x; if (plus) sign = '+'; } }
            else v = lng >= 2 ? va_arg(ap, unsigned long long) : va_arg(ap, unsigned);
            char *e = b + sizeof b; const char *dg = *f == 'X' ? "0123456789ABCDEF" : "0123456789abcdef";
            do { *--e = dg[v % base]; v /= base; len++; } while (v);
            while (len < prec && len < 64) { *--e = '0'; len++; }
            s = e; break; }
        case 'f': case 'g': case 'e': {
            double v = va_arg(ap, double); if (v < 0) { sign = '-'; v = -v; }
            if (prec < 0) prec = 6;
            if (prec > 9) prec = 9;
            double m = 1; for (int i = 0; i < prec; i++) m *= 10;
            if (!(v < 1e9)) { s = "inf"; len = 3; break; }
            unsigned long long t = (unsigned long long)(v * m + 0.5); char *e = b + sizeof b;
            for (int i = 0; i < prec; i++) { *--e = '0' + t % 10; t /= 10; len++; }
            if (prec) { *--e = '.'; len++; }
            do { *--e = '0' + t % 10; t /= 10; len++; } while (t);
            s = e; break; }
        case 'c': b[0] = (char)va_arg(ap, int); len = 1; zero = 0; break;
        case 's': s = va_arg(ap, const char *); if (!s) s = "(null)"; len = (int)(prec >= 0 ? strnlen(s, prec) : strlen(s)); zero = 0; break;
        case '%': b[0] = '%'; len = 1; break;
        default: PUT('%'); PUT(*f); if (!*f) f--; continue;
        }
        int pad = width - len - (sign != 0);
        if (!left && !zero) while (pad-- > 0) PUT(' ');
        if (sign) PUT(sign);
        if (!left && zero) while (pad-- > 0) PUT('0');
        for (int i = 0; i < len; i++) PUT(s[i]);
        if (left) while (pad-- > 0) PUT(' ');
    }
    if (cap) out[n < cap ? n : cap - 1] = 0;
    return (int)n;
}
int snprintf(char *o, size_t c, const char *f, ...) { va_list a; va_start(a, f); int r = vsnprintf(o, c, f, a); va_end(a); return r; }
int printf(const char *f, ...) { return 0; }
int fprintf(FILE *x, const char *f, ...) { return 0; }
int vfprintf(FILE *x, const char *f, va_list a) { return 0; }
int sscanf(const char *s, const char *f, ...) { return 0; }
int fputs(const char *s, FILE *f) { return 0; }
int setvbuf(FILE *f, char *b, int m, size_t n) { return 0; }
int fflush(FILE *f) { return 0; }
int fclose(FILE *f) { return 0; }
FILE *fopen(const char *n, const char *m) { return 0; }
FILE *fdopen(int d, const char *m) { return 0; }
size_t fread(void *p, size_t a, size_t b, FILE *f) { return 0; }
size_t fwrite(const void *p, size_t a, size_t b, FILE *f) { return 0; }
int open(const char *p, int fl, ...) { return -1; }
int close(int d) { return -1; }
long long read(int d, void *b, size_t n) { return -1; }
long long write(int d, const void *b, size_t n) { return -1; }
int unlink(const char *p) { return -1; }
struct stat; int fstat(int d, struct stat *s) { return -1; }
int stat(const char *p, struct stat *s) { return -1; }

/* ---- time: only used by FFmpeg for logging and seeds ---- */
time_t time(time_t *t) { time_t v = (time_t)(port_ms() / 1000); if (t) *t = v; return v; }
clock_t clock(void) { return (clock_t)port_ms(); }
struct timeval; int gettimeofday(struct timeval *tv, void *z) { long *p = (long *)tv; uint64_t m = port_ms(); p[0] = (long)(m / 1000); p[1] = (long)(m % 1000) * 1000; return 0; }
static struct tm tm0;
struct tm *gmtime(const time_t *t) { return &tm0; }
struct tm *localtime(const time_t *t) { return &tm0; }
time_t mktime(struct tm *t) { return 0; }
size_t strftime(char *o, size_t n, const char *f, const struct tm *t) { if (n) *o = 0; return 0; }

/* ---- math: table setup only, so x87 is accurate and fast enough ---- */
double sqrt(double x) { __asm__("sqrtsd %0, %0" : "+x"(x)); return x; }
float sqrtf(float x) { __asm__("sqrtss %0, %0" : "+x"(x)); return x; }
double fabs(double x) { return x < 0 ? -x : x == 0 ? 0 : x; }
float fabsf(float x) { return (float)fabs(x); }
double trunc(double x) { return fabs(x) < 4503599627370496.0 ? (double)(long long)x : x; }
double floor(double x) { double t = trunc(x); return t > x ? t - 1 : t; }
double ceil(double x) { double t = trunc(x); return t < x ? t + 1 : t; }
double round(double x) { return x < 0 ? -floor(-x + 0.5) : floor(x + 0.5); }
long long llrint(double x) { long long r; __asm__("cvtsd2si %1, %0" : "=r"(r) : "x"(x)); return r; }
double rint(double x) { return fabs(x) < 4503599627370496.0 ? (double)llrint(x) : x; }
double nearbyint(double x) { return rint(x); }
long lrint(double x) { return (long)llrint(x); }
long lrintf(float x) { return (long)llrint(x); }
long long llrintf(float x) { return llrint(x); }
long lround(double x) { return (long)round(x); }
long lroundf(float x) { return (long)round(x); }
long long llround(double x) { return (long long)round(x); }
float truncf(float x) { return (float)trunc(x); } float floorf(float x) { return (float)floor(x); }
float ceilf(float x) { return (float)ceil(x); } float roundf(float x) { return (float)round(x); }
float rintf(float x) { return (float)rint(x); } float nearbyintf(float x) { return (float)rint(x); }
/* x87 via memory operands: the UEFI target has 64-bit long double, so go through double */
#define X87_1(name, code) double name(double x) { double r; __asm__("fldl %1\n\t" code "\n\tfstpl %0" : "=m"(r) : "m"(x) : "st", "st(1)", "st(2)"); return r; } float name##f(float x) { return (float)name(x); }
X87_1(sin, "fsin") X87_1(cos, "fcos") X87_1(tan, "fptan\n\tfstp %%st(0)") X87_1(atan, "fld1\n\tfpatan")
X87_1(log2, "fld1\n\tfxch\n\tfyl2x") X87_1(log, "fldln2\n\tfxch\n\tfyl2x") X87_1(log10, "fldlg2\n\tfxch\n\tfyl2x")
X87_1(exp2, "fld %%st(0)\n\tfrndint\n\tfsubr %%st(0), %%st(1)\n\tfxch\n\tf2xm1\n\tfld1\n\tfaddp\n\tfscale\n\tfstp %%st(1)")
double exp(double x) { return x < -745 ? 0 : exp2(x * 1.4426950408889634074); } float expf(float x) { return (float)exp(x); }
double log1p(double x) { return log(1 + x); } double expm1(double x) { return exp(x) - 1; }
double pow(double x, double y) {
    if (y == 0) return 1;
    if (y == trunc(y) && fabs(y) < 64) { int n = (int)fabs(y); double r = 1; while (n--) r *= x; return y < 0 ? 1 / r : r; }
    if (x == 0) return 0;
    if (x < 0) { double r = exp2(y * log2(-x)); return ((long long)y & 1) ? -r : r; }
    return exp2(y * log2(x));
}
float powf(float x, float y) { return (float)pow(x, y); }
double atan2(double y, double x) { double r; __asm__("fldl %1\n\tfldl %2\n\tfpatan\n\tfstpl %0" : "=m"(r) : "m"(y), "m"(x) : "st", "st(1)"); return r; }
float atan2f(float y, float x) { return (float)atan2(y, x); }
double asin(double x) { return atan2(x, sqrt(1 - x * x)); } double acos(double x) { return atan2(sqrt(1 - x * x), x); }
double sinh(double x) { return (exp(x) - exp(-x)) / 2; } double cosh(double x) { return (exp(x) + exp(-x)) / 2; }
double tanh(double x) { return x > 20 ? 1 : x < -20 ? -1 : sinh(x) / cosh(x); }
double fmod(double x, double y) { return y == 0 ? 0 : x - trunc(x / y) * y; } float fmodf(float x, float y) { return (float)fmod(x, y); }
double copysign(double x, double y) { return (y < 0) == (x < 0) ? x : -x; }
double fmin(double a, double b) { return a < b ? a : b; } double fmax(double a, double b) { return a > b ? a : b; }
float fminf(float a, float b) { return a < b ? a : b; } float fmaxf(float a, float b) { return a > b ? a : b; }
double cbrt(double x) { return x < 0 ? -pow(-x, 1.0 / 3) : x == 0 ? 0 : pow(x, 1.0 / 3); } float cbrtf(float x) { return (float)cbrt(x); }
double ldexp(double x, int e) { while (e > 1000) { x *= 0x1p1000; e -= 1000; } while (e < -1000) { x *= 0x1p-1000; e += 1000; } union { uint64_t u; double d; } v = { (uint64_t)(1023 + e) << 52 }; return x * v.d; }
double scalbn(double x, int e) { return ldexp(x, e); } float ldexpf(float x, int e) { return (float)ldexp(x, e); }
double frexp(double x, int *e) { union { double d; uint64_t u; } v = { x }; if (x == 0) { *e = 0; return 0; } *e = (int)((v.u >> 52) & 2047) - 1022; v.u = (v.u & ~(2047ull << 52)) | (1022ull << 52); return v.d; }
double modf(double x, double *i) { *i = trunc(x); return x - *i; }
double erf(double x) { double t = 1 / (1 + 0.3275911 * fabs(x)), y = 1 - (((((1.061405429 * t - 1.453152027) * t) + 1.421413741) * t - 0.284496736) * t + 0.254829592) * t * exp(-x * x); return x < 0 ? -y : y; }
