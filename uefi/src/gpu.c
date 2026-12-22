/* Better screen sizes on firmware that only offers a small one: load a graphics driver from \UVIEW\drivers, and
 * copy out the drivers the firmware itself carries (\UVIEW\found) so there is something that fits the PC.
 * Intel's driver also wants the board's display table (VBT) from the firmware; vbt.bin stands in when it is missing. */
#include "uv.h"
#define DRV UVDIR L"drivers\\"
#define FOUND UVDIR L"found\\"
#define MARK DRV L"skipped.txt"
static EFI_GUID G_PCI = {0x4cf5b200, 0x68b8, 0x4ca5, {0x9e, 0xec, 0xb2, 0x3e, 0x3f, 0x50, 0x02, 0x9a}}, G_FV = {0x220e73b6, 0x6bdb, 0x4413, {0x84, 0x05, 0xb9, 0x74, 0xb1, 0x08, 0x61, 0x9a}},
    G_POL = {0xec2e931b, 0x3281, 0x48a5, {0x81, 0x07, 0xdf, 0x8a, 0x8b, 0xed, 0x3c, 0x5d}}, G_CSM = {0xdb9a1e3d, 0x45cb, 0x4abb, {0x85, 0x3b, 0xe5, 0x38, 0x7f, 0xdb, 0x2e, 0x2d}},
    G_CN2 = {0x6a7a5cff, 0xe8d9, 0x4f70, {0xba, 0xda, 0x75, 0xab, 0x30, 0x25, 0xce, 0x14}}, G_CN = {0x107a772c, 0xd5e1, 0x11d4, {0x9a, 0x46, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d}},
    G_EA = {0xbd8c1056, 0x9f36, 0x44ec, {0x92, 0xa8, 0xa6, 0x33, 0x7f, 0x81, 0x79, 0x86}}, G_ED = {0x1c0c34f6, 0xd380, 0x41fa, {0xa0, 0x49, 0x8a, 0xd0, 0x6c, 0x1a, 0x66, 0xaa}};
typedef EFI_STATUS (EFIAPI *PCIRD)(void *, int width, UINT32 off, UINTN count, void *);
typedef struct FV FV;
struct FV {
    void *attr, *setattr, *readfile;
    EFI_STATUS (EFIAPI *ReadSection)(FV *, EFI_GUID *, UINT8, UINTN, void **, UINTN *, UINT32 *);
    void *write;
    EFI_STATUS (EFIAPI *GetNextFile)(FV *, void *key, UINT8 *type, EFI_GUID *name, UINT32 *attr, UINTN *size);
    UINT32 KeySize; EFI_HANDLE Parent; void *getinfo, *setinfo;
};
static uint32_t pci32(EFI_HANDLE h, uint32_t off) { void **io = 0; uint32_t v = 0xFFFFFFFF; if (BS->HandleProtocol(h, &G_PCI, (void **)&io) == EFI_SUCCESS && io) ((PCIRD)io[6])(io, 2, off, 1, &v); return v; }
static int gpus(EFI_HANDLE *o, int cap) {
    EFI_HANDLE *hs = 0; UINTN n = 0; int k = 0;
    if (BS->LocateHandleBuffer(ByProtocol, &G_PCI, 0, &n, &hs) != EFI_SUCCESS) return 0;
    for (UINTN i = 0; i < n && k < cap; i++) if (pci32(hs[i], 0) != 0xFFFFFFFF && pci32(hs[i], 8) >> 24 == 3) o[k++] = hs[i];
    BS->FreePool(hs); return k;
}
static void narrow(char *o, const CHAR16 *s, size_t cap) { size_t i = 0; for (; s && s[i] && i + 1 < cap; i++) o[i] = s[i] < 127 && s[i] > 31 ? (char)s[i] : '?'; o[i] = 0; }
static void widen(CHAR16 *o, const char *s) { while ((*o++ = (CHAR16)(unsigned char)*s++)) { } }

/* ---- what is driving the screen now, and what else the firmware has ---- */
static void producers(Buf *b, EFI_HANDLE gpu) {
    EFI_OPEN_PROTOCOL_INFORMATION_ENTRY *e = 0; UINTN n = 0;
    if (BS->OpenProtocolInformation(gpu, &G_PCI, (void *)&e, &n) != EFI_SUCCESS) return;
    for (UINTN i = 0; i < n; i++) {
        struct { EFI_STATUS (EFIAPI *Name)(void *, const char *, CHAR16 **); } *c = 0; CHAR16 *w = 0; char t[80] = "";
        if (!(e[i].Attributes & 0x10)) continue;                        /* BY_DRIVER */
        if (BS->HandleProtocol(e[i].AgentHandle, &G_CN2, (void **)&c) == EFI_SUCCESS && c->Name(c, "en", &w) != EFI_SUCCESS) c->Name(c, "en-US", &w);
        if (!w && BS->HandleProtocol(e[i].AgentHandle, &G_CN, (void **)&c) == EFI_SUCCESS) c->Name(c, "eng", &w);
        narrow(t, w, 80); buf_fmt(b, "  driver in use: %s\r\n", t[0] ? t : "(no name)"); logf_("Graphics driver in use: %s", t[0] ? t : "(no name)");
    }
    BS->FreePool(e);
}
static void edid(Buf *b, EFI_GUID *g, const char *nm) {
    EFI_HANDLE *hs = 0; UINTN n = 0; if (BS->LocateHandleBuffer(ByProtocol, g, 0, &n, &hs) != EFI_SUCCESS) { buf_fmt(b, "%s: none\r\n", nm); return; }
    for (UINTN i = 0; i < n; i++) {
        struct { UINT32 size; UINT8 *d; } *p = 0; if (BS->HandleProtocol(hs[i], g, (void **)&p) != EFI_SUCCESS || !p) continue;
        buf_fmt(b, "%s: %u bytes ", nm, p->size); if (p->d) for (UINT32 k = 0; k < p->size && k < 256; k++) buf_fmt(b, "%02x", p->d[k]);
        buf_str(b, "\r\n");
    }
    BS->FreePool(hs);
}
static int has_i(const char *s, const char *w) { size_t l = strlen(w); for (; *s; s++) if (!strncasecmp(s, w, l)) return 1; return 0; }
static int has16(const uint8_t *d, size_t n, const char *w) { size_t l = strlen(w); for (size_t i = 0; i + l * 2 <= n; i++) { size_t k = 0; while (k < l && d[i + k * 2] == (uint8_t)w[k] && !d[i + k * 2 + 1]) k++; if (k == l) return 1; } return 0; }
static void keep(Buf *b, const char *name, const void *d, size_t n) {
    char p[80]; CHAR16 w[120]; snprintf(p, sizeof p, "\\UVIEW\\found\\%s", name); widen(w, p);
    file_mkdir(boot_root, UVDIR L"found"); int ok = file_write(boot_root, w, d, n);
    buf_fmt(b, "  %s, %u bytes%s\r\n", name, (unsigned)n, ok ? "" : " (could not be saved)"); logf_("Found in the firmware: %s", name);
}
static void firmware_scan(Buf *b) {
    EFI_HANDLE *hs = 0; UINTN hn = 0; int files = 0, vbts = 0, drv = 0;
    buf_str(b, "graphics files in the firmware (copied to UVIEW\\found):\r\n");
    if (BS->LocateHandleBuffer(ByProtocol, &G_FV, 0, &hn, &hs) != EFI_SUCCESS) { buf_str(b, "  the firmware's files cannot be read\r\n"); return; }
    for (UINTN i = 0; i < hn; i++) {
        FV *fv = 0; static uint8_t key[256]; memset(key, 0, sizeof key);
        if (BS->HandleProtocol(hs[i], &G_FV, (void **)&fv) != EFI_SUCCESS || !fv || fv->KeySize > sizeof key) continue;
        for (int guard = 0; guard < 2000; guard++) {
            UINT8 ty = 0; EFI_GUID nm; UINT32 at, au; UINTN sz = 0; char t[48] = "";
            if (fv->GetNextFile(fv, key, &ty, &nm, &at, &sz) != EFI_SUCCESS) break;
            files++;
            void *d = 0; UINTN n = 0;
            if (fv->ReadSection(fv, &nm, 0x15, 0, &d, &n, &au) == EFI_SUCCESS && d) { narrow(t, d, sizeof t); BS->FreePool(d); }
            if (ty == 7 || ty == 5 || ty == 8) {                        /* drivers */
                d = 0; n = 0;
                if (fv->ReadSection(fv, &nm, 0x10, 0, &d, &n, &au) != EFI_SUCCESS || !d) continue;
                if (!has_i(t, "console") && !has_i(t, "resourcetable") && (has_i(t, "gop") || has_i(t, "video") || has_i(t, "graphics") || has16(d, n, "GOP Driver") || has16(d, n, "GOP driver"))) {
                    char f[64]; for (char *p = t; *p; p++) if (!((*p >= '0' && *p <= '9') || (*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z'))) *p = '_';
                    if (t[0]) snprintf(f, sizeof f, "%s.efi", t); else snprintf(f, sizeof f, "%08x.efi", nm.Data1);
                    keep(b, f, d, n); drv++;
                }
                BS->FreePool(d);
            } else if (ty == 1 || ty == 2) for (UINTN k = 0; k < 8; k++) {   /* data: look for the display table */
                d = 0; n = 0; if (fv->ReadSection(fv, &nm, 0x19, k, &d, &n, &au) != EFI_SUCCESS || !d) break;
                uint8_t *p = d; for (size_t o = 0; o + 48 < n; o++) if (!memcmp(p + o, "$VBT", 4)) {
                    size_t l = p[o + 24] | p[o + 25] << 8; char f[32]; if (l < 100 || l > n - o) continue;
                    snprintf(f, sizeof f, "vbt%d.bin", ++vbts); keep(b, f, p + o, l); o += l - 1;
                }
                BS->FreePool(d);
            }
        }
    }
    BS->FreePool(hs);
    buf_fmt(b, "%d files looked at, %d graphics driver(s), %d display table(s)\r\n", files, drv, vbts); if (!drv) logf_("No graphics driver found in the firmware");
}
void gpu_report(void) {                                                 /* once per version, and only where the screen is small */
    char *o; size_t on; void *x; EFI_HANDLE g[4]; int n; Buf b = {0};
    if (SW >= 1280) return;
    if (file_read(boot_root, UVDIR L"graphics.txt", &o, &on)) { int same = !strncmp(o, "UniFi Viewer " APP_VERSION "\r", 14 + strlen(APP_VERSION)); free(o); if (same) return; }
    stage("Starting: looking for a better graphics driver");
    buf_str(&b, "UniFi Viewer " APP_VERSION "\r\n");
    int csm = BS->LocateProtocol(&G_CSM, 0, &x) == EFI_SUCCESS;
    buf_fmt(&b, "CSM (legacy boot): %s\r\n", csm ? "on" : "off"); logf_("CSM is %s", csm ? "on; turning it off in the BIOS may give more screen sizes" : "off");
    buf_fmt(&b, "display table service: %s\r\n", BS->LocateProtocol(&G_POL, 0, &x) == EFI_SUCCESS ? "yes" : "no");
    n = gpus(g, 4); for (int i = 0; i < n; i++) { uint32_t id = pci32(g[i], 0); buf_fmt(&b, "graphics chip %04x:%04x\r\n", id & 0xFFFF, id >> 16); logf_("Graphics chip %04x:%04x", id & 0xFFFF, id >> 16); producers(&b, g[i]); }
    edid(&b, &G_EA, "display info in use"); edid(&b, &G_ED, "display info read");
    firmware_scan(&b);
    file_write(boot_root, UVDIR L"graphics.txt", b.p, b.n); buf_free(&b); log_save(1);
}

/* ---- drivers from the stick ---- */
static UINT64 vbt_at; static UINT32 vbt_n;
static EFI_STATUS EFIAPI pol_lid(UINT32 *s) { *s = 1; return EFI_SUCCESS; }
static EFI_STATUS EFIAPI pol_vbt(UINT64 *a, UINT32 *n) { *a = vbt_at; *n = vbt_n; return EFI_SUCCESS; }
static EFI_STATUS EFIAPI pol_dock(UINT32 *s) { *s = 1; return EFI_UNSUPPORTED; }
static struct { UINT32 rev; void *lid, *vbt, *dock; } pol = {1, pol_lid, pol_vbt, pol_dock};
static void give_vbt(void) {
    void *x; char *d; size_t n; EFI_PHYSICAL_ADDRESS a = 0xFFFFFFFF; EFI_HANDLE h = 0;
    if (!file_read(boot_root, DRV L"vbt.bin", &d, &n)) return;
    if (BS->LocateProtocol(&G_POL, 0, &x) == EFI_SUCCESS) logf_("The firmware has its own display table; vbt.bin is not used");
    else if (n < 100 || memcmp(d, "$VBT", 4)) logf_("vbt.bin is not a display table");
    else if (BS->AllocatePages(AllocateMaxAddress, EfiBootServicesData, (n + 4095) >> 12, &a) == EFI_SUCCESS) {
        memcpy((void *)(uintptr_t)a, d, n); vbt_at = a; vbt_n = (UINT32)n;
        logf_("Using vbt.bin (%d)", (int)(BS->InstallProtocolInterface(&h, &G_POL, EFI_NATIVE_INTERFACE, &pol) & 255));
    }
    free(d);
}
static int names(CHAR16 o[][64], int cap) {
    EFI_FILE_HANDLE f; int n = 0; static uint8_t buf[2048];
    if (!boot_root || boot_root->Open(boot_root, &f, UVDIR L"drivers", EFI_FILE_MODE_READ, 0) != EFI_SUCCESS) return 0;
    for (;;) {
        UINTN sz = sizeof buf; if (f->Read(f, &sz, buf) != EFI_SUCCESS || !sz) break;
        EFI_FILE_INFO *i = (void *)buf; char t[64]; narrow(t, i->FileName, 64); size_t l = strlen(t);
        if (!(i->Attribute & EFI_FILE_DIRECTORY) && t[0] != '.' && t[0] != '_' && l > 4 && l < 63 && n < cap && !strcasecmp(t + l - 4, ".efi")) widen(o[n++], t);
    }
    f->Close(f); return n;
}
static int tried;
int gpu_drivers(void) {                                                 /* 1 if the display may have changed */
    static CHAR16 nm[8][64]; EFI_HANDLE im[9] = {0}, g[4]; int n = names(nm, 8), k = 0; char *o; size_t on;
    if (!n) return 0;
    if (file_read(boot_root, MARK, &o, &on)) { free(o); logf_("Skipped the graphics driver: it stopped this PC last time. Delete UVIEW\\drivers\\skipped.txt to try again"); return 0; }
    stage("Starting: graphics driver from the stick");
    if (!file_write(boot_root, MARK, "The driver was being tried when the PC stopped.\r\n", 49)) { logf_("Cannot write to the stick, so the graphics driver was not tried"); return 0; }
    tried = 1; BS->SetWatchdogTimer(45, 0x10000, 0, 0);
    give_vbt();
    for (int i = 0; i < n; i++) {
        CHAR16 p[96]; char t[64], *d; size_t dn; EFI_HANDLE h = 0; narrow(t, nm[i], 64); widen(p, "\\UVIEW\\drivers\\"); memcpy(p + 15, nm[i], sizeof nm[i]);
        if (!file_read(boot_root, p, &d, &dn)) continue;
        EFI_STATUS a = BS->LoadImage(FALSE, IMG, 0, d, dn, &h), b = a == EFI_SUCCESS ? BS->StartImage(h, 0, 0) : a; free(d);
        logf_("Driver %s: load %d, start %d", t, (int)(a & 255), (int)(b & 255)); log_save(1);
        if (b == EFI_SUCCESS) im[k++] = h;
    }
    int c = k ? gpus(g, 4) : 0, got = 0;
    for (int i = 0; i < c; i++) {
        EFI_STATUS a = BS->DisconnectController(g[i], 0, 0), b = BS->ConnectController(g[i], im, 0, TRUE);
        int ok = gfx_displays() > 0; logf_("Graphics chip %04x:%04x: released %d, new driver %d, %s", pci32(g[i], 0) & 0xFFFF, pci32(g[i], 0) >> 16, (int)(a & 255), (int)(b & 255), ok ? "display found" : "no display");
        log_save(1); got |= ok;
    }
    if (c && !got) { for (int i = 0; i < c; i++) BS->ConnectController(g[i], 0, 0, TRUE); logf_("The driver gave no display; went back to the firmware's own"); }
    BS->SetWatchdogTimer(120, 0x10000, 0, 0);
    return c > 0;
}
void gpu_ok(void) { if (tried) { tried = 0; file_delete(boot_root, MARK); } }
void gpu_copy_to(EFI_FILE_HANDLE root) {
    static CHAR16 nm[9][64]; int n = names(nm, 8); if (!n) return;
    file_mkdir(root, UVDIR L"drivers"); widen(nm[n++], "vbt.bin");
    for (int i = 0; i < n; i++) { CHAR16 p[96]; char *d; size_t l; widen(p, "\\UVIEW\\drivers\\"); memcpy(p + 15, nm[i], sizeof nm[i]); if (file_read(boot_root, p, &d, &l)) { file_write(root, p, d, l); free(d); } }
}
