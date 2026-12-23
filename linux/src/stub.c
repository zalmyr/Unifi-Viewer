/* viewer.efi: the Linux kernel, its files and this small starter in one file, so it is updated and rolled back exactly like
 * the version without Linux. It tells Linux which drive it came from, and keeps the copy of the settings in the PC's
 * firmware memory (a variable that only programs started before an operating system can read). */
#include <efi.h>
void *memset(void *d, int c, unsigned long long n) { unsigned char *p = d; while (n--) *p++ = (unsigned char)c; return d; }
void *memcpy(void *d, const void *s, unsigned long long n) { __asm__ volatile("rep movsb" : "=D"(d), "=S"(s), "=c"(n) : "0"(d), "1"(s), "2"(n) : "memory"); return d; }
int memcmp(const void *a, const void *b, unsigned long long n) { const unsigned char *x = a, *y = b; for (; n; n--, x++, y++) if (*x != *y) return *x - *y; return 0; }
__asm__(".section .rdata,\"dr\"\n.balign 4096\n.globl kern\nkern:\n.incbin \"build/vmlinuz\"\n.globl kern_end\nkern_end:\n.balign 4096\n.globl rd\nrd:\n.incbin \"build/initrd.xz\"\n.globl rd_end\nrd_end:\n.byte 0\n.text\n");
extern const UINT8 kern[], kern_end[], rd[], rd_end[];
__attribute__((used)) const char app_marker[] = "UVIEW-APP-X64";
static EFI_BOOT_SERVICES *BS; static EFI_FILE_HANDLE root;

static int rdf(const CHAR16 *p, char **o, UINTN *n) {
    EFI_FILE_HANDLE f; UINT64 sz = 0; if (!root || root->Open(root, &f, (CHAR16 *)p, EFI_FILE_MODE_READ, 0) != EFI_SUCCESS) return 0;
    f->SetPosition(f, ~0ull); f->GetPosition(f, &sz); f->SetPosition(f, 0); *n = sz; void *b = 0;
    int ok = sz < 1u << 20 && BS->AllocatePool(EfiLoaderData, sz + 1, &b) == EFI_SUCCESS && f->Read(f, n, b) == EFI_SUCCESS && *n == sz; f->Close(f); *o = b; if (ok) (*o)[sz] = 0; return ok;
}
static char *find(char *t, const char *k) { UINTN n = 0; while (k[n]) n++; for (; *t; t++) if (!memcmp(t, k, n)) return t; return 0; }
static int gen(char *t) { char *p = t ? find(t, "\"gen\":") : 0; int g = 0; if (!p) return -1; for (p += 6; *p == ' '; p++) { } if (*p < '0' || *p > '9') return -1; while (*p >= '0' && *p <= '9') g = g * 10 + *p++ - '0'; return g; }
static int same_hw(char *a, char *b) { char *x = find(a, "\"hw\":\""), *y = find(b, "\"hw\":\""); return x && y && !memcmp(x, y, 6 + 12); }

/* files for Linux: a small cpio archive in front of the real one */
static UINT8 *head; static UINTN hn;
static void hex(UINT8 *o, UINT32 v) { for (int i = 7; i >= 0; i--, v >>= 4) o[i] = (UINT8)"0123456789abcdef"[v & 15]; }
static void cpio(const char *name, UINT32 mode, const void *d, UINT32 n) {
    static UINT32 ino = 700; UINT32 nl = 1; while (name[nl - 1]) nl++; UINT8 *h = head + hn; UINT32 f[13] = {ino++, mode, 0, 0, 1, 0, n, 0, 0, 0, 0, nl, 0};
    memcpy(h, "070701", 6); for (int i = 0; i < 13; i++) hex(h + 6 + i * 8, f[i]);
    hn += 110; memcpy(head + hn, name, nl); hn = (hn + nl + 3) & ~3ull; if (n) memcpy(head + hn, d, n); hn = (hn + n + 3) & ~3ull;
}
typedef struct LF2 LF2; struct LF2 { EFI_STATUS (EFIAPI *Load)(LF2 *, EFI_DEVICE_PATH *, BOOLEAN, UINTN *, void *); };
static EFI_STATUS EFIAPI load(LF2 *t, EFI_DEVICE_PATH *p, BOOLEAN pol, UINTN *n, void *b) {
    UINTN r = (UINTN)(rd_end - rd), need = hn + r; if (pol) return EFI_UNSUPPORTED; if (!b || *n < need) { *n = need; return EFI_BUFFER_TOO_SMALL; }
    memcpy(b, head, hn); memcpy((UINT8 *)b + hn, rd, r); *n = need; return EFI_SUCCESS;
}
static LF2 lf2 = {load};
static struct { UINT8 t, s, l[2]; EFI_GUID g; UINT8 e[4]; } __attribute__((packed)) lfp = {4, 3, {20, 0}, {0x5568e427, 0x68fc, 0x4f3d, {0xac, 0x74, 0xca, 0x55, 0x52, 0x31, 0xcc, 0x68}}, {0x7f, 0xff, 4, 0}};

static char info[512]; static UINTN in;
static void put(const char *s) { while (*s && in < 500) info[in++] = *s++; }
static void putn(UINT64 v) { char b[24]; int i = 24; do b[--i] = (char)('0' + v % 10); while (v /= 10); while (i < 24 && in < 500) info[in++] = b[i++]; }
static void where(EFI_HANDLE dev) {
    static EFI_GUID gb = EFI_BLOCK_IO_PROTOCOL_GUID, gd = EFI_DEVICE_PATH_PROTOCOL_GUID; EFI_BLOCK_IO *b = 0; EFI_DEVICE_PATH *d = 0; void *s; UINT32 c = ~0u;
    if (BS->HandleProtocol(dev, &gb, (void **)&b) != EFI_SUCCESS || BS->AllocatePages(AllocateAnyPages, EfiLoaderData, 2, (EFI_PHYSICAL_ADDRESS *)&s) != EFI_SUCCESS || b->ReadBlocks(b, b->Media->MediaId, 0, b->Media->BlockSize, s) != EFI_SUCCESS) return;
    for (int i = 0; i < 512; i++) { c ^= ((UINT8 *)s)[i]; for (int k = 0; k < 8; k++) c = c >> 1 ^ (0xEDB88320u & -(c & 1)); }
    UINT8 h[9]; hex(h, ~c); h[8] = 0; put("vbr="); put((char *)h); put("\n");
    if (BS->HandleProtocol(dev, &gd, (void **)&d) == EFI_SUCCESS) for (UINT8 *p = (UINT8 *)d; p[0] != 0x7F; p += p[2] | p[3] << 8) if (p[0] == 4 && p[1] == 1) { UINT64 st; memcpy(&st, p + 8, 8); put("start="); putn(st * (b->Media->BlockSize / 512)); put("\n"); }
}
static EFI_STATUS fail(EFI_SYSTEM_TABLE *ST, const CHAR16 *what, EFI_STATUS s) {
    CHAR16 b[8]; int i = 7; UINT64 v = s & 0xFFFF; b[7] = 0; do b[--i] = (CHAR16)(L'0' + v % 10); while (v /= 10);
    ST->ConOut->OutputString(ST->ConOut, (CHAR16 *)what); ST->ConOut->OutputString(ST->ConOut, (CHAR16 *)L": error "); ST->ConOut->OutputString(ST->ConOut, b + i); ST->ConOut->OutputString(ST->ConOut, (CHAR16 *)L"\r\n"); return s ? s : EFI_LOAD_ERROR;
}
EFI_STATUS EFIAPI efi_main(EFI_HANDLE img, EFI_SYSTEM_TABLE *ST) {
    static EFI_GUID gl = EFI_LOADED_IMAGE_PROTOCOL_GUID, gs = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID, gf2 = {0x4006c0c1, 0xfcb3, 0x403e, {0x99, 0x6d, 0x4a, 0x6c, 0x87, 0x24, 0xe0, 0x6d}},
        gdp = EFI_DEVICE_PATH_PROTOCOL_GUID, guv = {0x7c1f3f0a, 0x5d3e, 0x4b53, {0x9a, 0x61, 0x5e, 0x0d, 0x27, 0xb4, 0x88, 0x11}};
    static CHAR16 var[] = L"UnifiViewerState", cmd[512] = L"quiet loglevel=3 consoleblank=0 vt.global_cursor_default=0 panic=15";
    EFI_LOADED_IMAGE *li = 0; EFI_FILE_IO_INTERFACE *fs = 0; char *st = 0, *nv = 0, *x; UINTN sn = 0, nn = 0, xn; EFI_HANDLE k = 0, lh = 0; EFI_STATUS s;
    BS = ST->BootServices; BS->SetWatchdogTimer(120, 0x10000, 0, 0);
#ifdef TEST_CRASH
    ST->RuntimeServices->ResetSystem(EfiResetCold, EFI_SUCCESS, 0, 0);
#endif
    if (BS->HandleProtocol(img, &gl, (void **)&li) != EFI_SUCCESS) return EFI_LOAD_ERROR;
    if (li->LoadOptions && li->LoadOptionsSize >= 14 && !memcmp(li->LoadOptions, L"uvload", 14)) {
        EFI_LOADED_IMAGE *pl = 0; put("loader=1\n");                    /* and which file the loader is; it can have any name */
        if (BS->HandleProtocol(li->ParentHandle, &gl, (void **)&pl) == EFI_SUCCESS && pl->FilePath) {
            put("path="); for (UINT8 *p = (UINT8 *)pl->FilePath; p[0] != 0x7F; p += p[2] | p[3] << 8) {
                int l = p[2] | p[3] << 8; if (l < 4) break; if (p[0] != 4 || p[1] != 4) continue;
                for (int i = 4; i + 1 < l; i += 2) {
                    int c = p[i] | p[i + 1] << 8; char s[2] = {(char)(c > 31 && c < 127 ? c : '?'), 0}; if (!c) break;
                    if (i == 4 && c != '\\') put("\\"); if (c != '\\' || info[in - 1] != '\\') put(s);
                }
            }
            put("\n");
        }
    }
    if (BS->HandleProtocol(li->DeviceHandle, &gs, (void **)&fs) != EFI_SUCCESS || fs->OpenVolume(fs, &root) != EFI_SUCCESS) root = 0;
    where(li->DeviceHandle);
    /* newer settings on the drive go into the firmware's memory, unless the drive came from another PC */
    if (ST->RuntimeServices->GetVariable(var, &guv, 0, &nn, 0) == EFI_BUFFER_TOO_SMALL && BS->AllocatePool(EfiLoaderData, nn + 1, (void **)&nv) == EFI_SUCCESS) { if (ST->RuntimeServices->GetVariable(var, &guv, 0, &nn, nv) == EFI_SUCCESS) nv[nn] = 0; else nv = 0; } else nv = 0;
    if (!nv) nn = 0;                                                    /* some firmware leaves nonsense here when there is no such variable */
    if (rdf(L"\\UVIEW\\state\\state.json", &st, &sn) && gen(st) > gen(nv) && (!nv || same_hw(st, nv))) {
        char *p = find(st, ",\n\"preferences\":"); if (p) { p[0] = '}'; p[1] = '\n'; p[2] = 0; sn = (UINTN)(p + 2 - st); }
        if (sn > 2 && st[sn - 2] == '}' && ST->RuntimeServices->SetVariable(var, &guv, EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS, sn, st) == EFI_SUCCESS) { nv = st; nn = sn; }
    }
    if (BS->AllocatePool(EfiLoaderData, nn + 4096, (void **)&head) != EFI_SUCCESS) return fail(ST, L"finding memory", EFI_OUT_OF_RESOURCES);
    memset(head, 0, nn + 4096); cpio("uvboot", 040755, 0, 0); cpio("uvboot/info", 0100600, info, (UINT32)in); if (nv) cpio("uvboot/nv.json", 0100600, nv, (UINT32)nn); cpio("TRAILER!!!", 0, 0, 0); hn = (hn + 511) & ~511ull;
    if (rdf(L"\\UVIEW\\linux-options.txt", &x, &xn)) { UINTN i = 0; while (cmd[i]) i++; cmd[i++] = ' '; for (UINTN j = 0; j < xn && i < 510; j++) cmd[i++] = x[j] < 32 ? ' ' : (CHAR16)x[j]; cmd[i] = 0; }
    if (rdf(L"\\UVIEW\\basic-video.txt", &x, &xn)) { UINTN i = 0; while (cmd[i]) i++; if (i < 500) for (const CHAR16 *q = L" nomodeset"; (cmd[i++] = *q++);) { } }
    s = BS->LoadImage(FALSE, img, 0, (void *)kern, (UINTN)(kern_end - kern), &k); if (s != EFI_SUCCESS) return fail(ST, L"loading Linux", s);
    if (BS->HandleProtocol(k, &gl, (void **)&li) != EFI_SUCCESS) return fail(ST, L"preparing Linux", EFI_LOAD_ERROR);
    UINTN n = 0; while (cmd[n]) n++; li->LoadOptions = cmd; li->LoadOptionsSize = (UINT32)(n + 1) * 2;
    s = BS->InstallMultipleProtocolInterfaces(&lh, &gdp, &lfp, &gf2, &lf2, NULL); if (s != EFI_SUCCESS) return fail(ST, L"handing over the files", s);
    return fail(ST, L"starting Linux", BS->StartImage(k, 0, 0));
}
