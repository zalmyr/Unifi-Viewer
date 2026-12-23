/* Updates of the app itself, and installing onto the PC's own drive.
 * Neither ever writes \UVIEW\state except to carry it along to a new drive. */
#include "uv.h"
#define APP UVDIR L"app\\"
#define LDR L"\\EFI\\UVIEW\\loader.efi"
#define DEFBOOT L"\\EFI\\BOOT\\BOOTX64.EFI"
const char app_marker[] = "UVIEW-APP-X64";
#ifndef UV_LINUX
static EFI_GUID G_SFS = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID, G_BIO = EFI_BLOCK_IO_PROTOCOL_GUID, G_DP = EFI_DEVICE_PATH_PROTOCOL_GUID, G_VAR = EFI_GLOBAL_VARIABLE;
#endif

static int pe_ok(const char *d, size_t n) {
    if (n < 4096 || d[0] != 'M' || d[1] != 'Z') return 0;
    uint32_t o; memcpy(&o, d + 60, 4);
    if (o > n - 256 || memcmp(d + o, "PE\0\0\x64\x86", 6)) return 0;
    uint16_t sub; memcpy(&sub, d + o + 24 + 68, 2);
    if (sub != 10) return 0;
    size_t l = sizeof app_marker - 1; char m[32]; memcpy(m, app_marker, l);
    for (size_t i = 0; i + l < n; i++) if (d[i] == 'U' && !memcmp(d + i, m, l)) return 1;
    return 0;
}
static int update_have = -1;                                             /* is there a previous version? -1: not looked yet */
int update_apply(const char *d, size_t n, char *msg, size_t cap) {
    char *chk; size_t kn;
    if (!via_loader) { scpy(msg, "This copy was not started by the loader, so it can't update itself.", cap); return 0; }
    if (!pe_ok(d, n)) { scpy(msg, "That is not a UniFi Viewer update file (viewer.efi).", cap); return 0; }
#ifdef UV_LINUX
    if (drive_room(boot_root) < n + (1u << 20)) { file_delete(boot_root, APP L"previous.efi"); update_have = 0; }                 /* a small drive has room for two versions, not three */
#endif
    if (!file_write(boot_root, APP L"new.efi", d, n)) { scpy(msg, "Could not write to the drive. Is it full?", cap); return 0; }
    int ok = file_read(boot_root, APP L"new.efi", &chk, &kn); if (ok) { ok = kn == n && !memcmp(chk, d, n); free(chk); }
    if (!ok) { file_delete(boot_root, APP L"new.efi"); scpy(msg, "The file did not read back correctly. Nothing was changed.", cap); return 0; }
#ifdef UV_LINUX
    /* only names change from here; if the power goes in between, the loader finds no current version and puts the previous one back */
    ok = file_write(boot_root, APP L"trial.txt", "0", 1) && file_move(boot_root, APP L"current.efi", APP L"previous.efi");
    if (ok && !file_move(boot_root, APP L"new.efi", APP L"current.efi")) { ok = 0; file_move(boot_root, APP L"previous.efi", APP L"current.efi"); }
    if (!ok) { file_delete(boot_root, APP L"trial.txt"); file_delete(boot_root, APP L"new.efi"); }
    scpy(msg, ok ? "Updated. Restarting now; adoption and settings are kept." : "Writing failed; kept the running version.", cap); return ok;
#else
    char *cur; size_t cn;
    if (!file_read(boot_root, APP L"current.efi", &cur, &cn)) { scpy(msg, "Could not read the running version.", cap); return 0; }
    ok = file_write(boot_root, APP L"previous.efi", cur, cn); 
    if (ok) ok = file_write(boot_root, APP L"trial.txt", "0", 1) && file_write(boot_root, APP L"current.efi", d, n);
    if (!ok) file_write(boot_root, APP L"current.efi", cur, cn);
    free(cur); file_delete(boot_root, APP L"new.efi");
    scpy(msg, ok ? "Updated. Restarting now; adoption and settings are kept." : "Writing failed; kept the running version.", cap);
    return ok;
#endif
}
int update_back(char *msg, size_t cap) {                                /* swaps with the version before; msg 0: only says whether there is one */
    char *c, *p; size_t cn, pn;
    if (!msg) { if (update_have < 0) { update_have = via_loader && file_read(boot_root, APP L"previous.efi", &p, &pn); if (update_have) { update_have = pe_ok(p, pn); free(p); } } return update_have; }
    if (!via_loader || !file_read(boot_root, APP L"previous.efi", &p, &pn)) { scpy(msg, "There is no earlier version on this drive.", cap); return 0; }
    if (!pe_ok(p, pn) || !file_read(boot_root, APP L"current.efi", &c, &cn)) { free(p); scpy(msg, "The earlier version is damaged. Nothing was changed.", cap); return 0; }
#ifdef UV_LINUX
    int ok = file_move(boot_root, APP L"previous.efi", APP L"new.efi") && file_move(boot_root, APP L"current.efi", APP L"previous.efi") && file_move(boot_root, APP L"new.efi", APP L"current.efi");
    if (ok) file_delete(boot_root, APP L"trial.txt");
    free(c); free(p); scpy(msg, ok ? "Going back to the version before. Restarting now." : "Writing failed; kept the running version.", cap); return ok;
#else
    int ok = file_write(boot_root, APP L"current.efi", p, pn);
    if (ok) { file_write(boot_root, APP L"previous.efi", c, cn); file_delete(boot_root, APP L"trial.txt"); } else file_write(boot_root, APP L"current.efi", c, cn);
    free(c); free(p); scpy(msg, ok ? "Going back to the version before. Restarting now." : "Writing failed; kept the running version.", cap); return ok;
#endif
}
void update_confirm(void) { char *t; size_t n; if (file_read(boot_root, APP L"trial.txt", &t, &n)) { free(t); file_delete(boot_root, APP L"trial.txt"); logf_("This version is working; update confirmed"); } }

void update_restart_ok(void) { char *t; size_t n; if (file_read(boot_root, APP L"trial.txt", &t, &n)) { free(t); file_write(boot_root, APP L"trial.txt", "0", 1); } }

/* Our loader on this drive: the file that started us, or else the usual names. On a drive shared with other programs
 * \EFI\BOOT\BOOTX64.EFI can be somebody else's, so look inside: only our loader has "uvload" and is not the viewer itself. */
static const CHAR16 *own_loader(void) {
    static const char mark[] = "u\0v\0l\0o\0a\0d"; const CHAR16 *c[3] = {loader_path, LDR, DEFBOOT};
    for (int i = 0; i < 3; i++) {
        char *d; size_t n; int ok = 0; if (!c[i][0] || !file_read(boot_root, c[i], &d, &n)) continue;
        if (n > 4096 && n < 1u << 20 && d[0] == 'M' && d[1] == 'Z') for (size_t k = 0; !ok && k + 12 < n; k++) ok = d[k] == 'u' && !memcmp(d + k, mark, 12);
        ok = ok && !pe_ok(d, n); free(d); if (ok) return c[i];
    }
    return 0;
}

#ifdef UV_LINUX
#include "../../linux/src/install_linux.c"
#else
/* ---- drives ---- */
static EFI_DEVICE_PATH *dp_of(EFI_HANDLE h) { EFI_DEVICE_PATH *d = 0; BS->HandleProtocol(h, &G_DP, (void **)&d); return d; }
static size_t dp_len(EFI_DEVICE_PATH *d) { size_t n = 0; if (!d) return 0; for (uint8_t *p = (uint8_t *)d; p[0] != 0x7F; ) { size_t l = p[2] | p[3] << 8; if (l < 4) break; n += l; p += l; } return n; }
static int on_disk(EFI_HANDLE part, EFI_HANDLE disk) { EFI_DEVICE_PATH *a = dp_of(part), *b = dp_of(disk); size_t n = dp_len(b); return a && b && dp_len(a) >= n && !memcmp(a, b, n); }
typedef struct { EFI_HANDLE h; EFI_BLOCK_IO *b; char id[40]; uint64_t bytes; int boot; EFI_HANDLE esp; } Drv;
static Drv dv[16]; static int ndv;
static void root_close(EFI_FILE_HANDLE r) { r->Close(r); }
static int has(EFI_FILE_HANDLE r, const CHAR16 *p) { EFI_FILE_HANDLE f; if (r->Open(r, &f, (CHAR16 *)p, EFI_FILE_MODE_READ, 0) != EFI_SUCCESS) return 0; f->Close(f); return 1; }
static void scan(void) {
    EFI_HANDLE *hs = 0, *fs = 0; UINTN n = 0, fn = 0; ndv = 0;
    if (BS->LocateHandleBuffer(ByProtocol, &G_BIO, 0, &n, &hs) != EFI_SUCCESS) return;
    if (BS->LocateHandleBuffer(ByProtocol, &G_SFS, 0, &fn, &fs) != EFI_SUCCESS) { fn = 0; fs = 0; }
    for (UINTN i = 0; i < n && ndv < 16; i++) {
        EFI_BLOCK_IO *b = 0; BS->HandleProtocol(hs[i], &G_BIO, (void **)&b);
        if (!b || b->Media->LogicalPartition || !b->Media->MediaPresent || b->Media->ReadOnly || !dp_of(hs[i])) continue;
        Drv *d = &dv[ndv]; memset(d, 0, sizeof *d);
        d->h = hs[i]; d->b = b; d->bytes = (b->Media->LastBlock + 1) * b->Media->BlockSize; d->boot = on_disk(boot_dev, hs[i]);
        if (d->bytes < 64u << 20) continue;
        snprintf(d->id, 40, "%s%d-%lluGB", b->Media->RemovableMedia ? "usb" : "drive", ndv + 1, (unsigned long long)((d->bytes + 500000000) / 1000000000));
        for (UINTN k = 0; k < fn && !d->esp; k++) if (on_disk(fs[k], hs[i])) { EFI_FILE_HANDLE r = open_root(fs[k]); if (r) { if (has(r, L"\\EFI")) d->esp = fs[k]; r->Close(r); } }
        ndv++;
    }
    BS->FreePool(hs); if (fs) BS->FreePool(fs);
}
int install_is_internal(void) { static int v = -1; if (v < 0) { scan(); v = 0; for (int i = 0; i < ndv; i++) if (dv[i].boot) v = !dv[i].b->Media->RemovableMedia; } return v; }
void install_list(Buf *b) {
    scan(); buf_str(b, "{\"drives\":[");
    for (int i = 0, k = 0; i < ndv; i++) { if (k++) buf_str(b, ","); buf_fmt(b, "{\"id\":\"%s\",\"gb\":%.1f,\"running\":%s,\"alongside\":%s,\"removable\":%s}", dv[i].id, (double)dv[i].bytes / 1e9, dv[i].boot ? "true" : "false", dv[i].esp ? "true" : "false", dv[i].b->Media->RemovableMedia ? "true" : "false"); }
    buf_str(b, "]}");
}

static int wr(Drv *d, uint64_t lba, const void *p, size_t n) { return d->b->WriteBlocks(d->b, d->b->Media->MediaId, lba, n, (void *)p) == EFI_SUCCESS; }
#define BSZ(d) (d)->b->Media->BlockSize
#define LASTB(d) (d)->b->Media->LastBlock
#define CRC(p, n, o) BS->CalculateCrc32(p, n, o)
#endif
/* one FAT32 system partition of up to 1 GB on a fresh GPT */
static void p16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void p32(uint8_t *p, uint32_t v) { p16(p, v); p16(p + 2, v >> 16); }
static void p64(uint8_t *p, uint64_t v) { p32(p, (uint32_t)v); p32(p + 4, (uint32_t)(v >> 32)); }
static int format(Drv *d) {
    uint32_t bs = BSZ(d); uint64_t last = LASTB(d);
    if ((bs != 512 && bs != 4096) || d->bytes < 600u << 20) return 0;
    uint32_t start = (1u << 20) / bs, tbl = 16384 / bs; uint64_t cnt = MIN((uint64_t)(1u << 30) / bs, last - start - tbl - 1);
#ifdef UV_LINUX
    void *raw = malloc(1u << 20); if (!raw) return 0;
#else
    void *raw; if (BS->AllocatePages(AllocateAnyPages, EfiBootServicesData, 256, (EFI_PHYSICAL_ADDRESS *)&raw) != EFI_SUCCESS) return 0;
#endif
    uint8_t *z = raw; int ok = 1; size_t big = 1u << 20; memset(z, 0, big);
    static const uint8_t esp[16] = {0x28, 0x73, 0x2a, 0xc1, 0x1f, 0xf8, 0xd2, 0x11, 0xba, 0x4b, 0, 0xa0, 0xc9, 0x3e, 0xc9, 0x3b};
    /* wipe the old tables at both ends first */
    ok &= wr(d, 0, z, big); ok &= wr(d, last + 1 - (tbl + 1), z, (size_t)(tbl + 1) * bs);
    /* FAT32 */
    uint32_t spc = 4096 / bs, res = 32, fat = 0, clusters = 0;
    for (int i = 0; i < 4; i++) { clusters = (uint32_t)((cnt - res - 2 * fat) / spc); fat = ((clusters + 2) * 4 + bs - 1) / bs; }
    uint64_t meta = res + 2ull * fat + spc;
    for (uint64_t o = 0; ok && o < meta; o += big / bs) ok &= wr(d, start + o, z, big);
    uint8_t *b = z; uint8_t vid[4]; rnd(vid, 4);
    memcpy(b, "\xEB\x58\x90UVIEW1.0", 11); p16(b + 11, bs); b[13] = (uint8_t)spc; p16(b + 14, res); b[16] = 2; b[21] = 0xF8; p16(b + 24, 63); p16(b + 26, 255);
    p32(b + 28, start); p32(b + 32, (uint32_t)cnt); p32(b + 36, fat); p32(b + 44, 2); p16(b + 48, 1); p16(b + 50, 6); b[64] = 0x80; b[66] = 0x29; memcpy(b + 67, vid, 4); memcpy(b + 71, "UVIEW      FAT32   ", 19); b[510] = 0x55; b[511] = 0xAA;
    ok &= wr(d, start, z, bs) && wr(d, start + 6, z, bs); memset(z, 0, bs);
    p32(b, 0x41615252); p32(b + 484, 0x61417272); p32(b + 488, clusters - 1); p32(b + 492, 3); p32(b + 508, 0xAA550000);
    ok &= wr(d, start + 1, z, bs) && wr(d, start + 7, z, bs); memset(z, 0, bs);
    p32(b, 0x0FFFFFF8); p32(b + 4, 0x0FFFFFFF); p32(b + 8, 0x0FFFFFFF);
    ok &= wr(d, start + res, z, bs) && wr(d, start + res + fat, z, bs); memset(z, 0, bs);
    /* GPT */
    uint8_t *t = z + 65536; memcpy(t, esp, 16); rnd(t + 16, 16); p64(t + 32, start); p64(t + 40, start + cnt - 1); for (int i = 0; "UniFi Viewer"[i]; i++) t[56 + i * 2] = (uint8_t)"UniFi Viewer"[i];
    UINT32 tc = 0, hc = 0; CRC(t, 16384, &tc);
    uint8_t disk[16]; rnd(disk, 16);
    for (int k = 1; k >= 0; k--) {                                      /* backup first, primary last */
        uint64_t me = k ? last : 1; memset(z, 0, bs);
        memcpy(b, "EFI PART", 8); p32(b + 8, 0x10000); p32(b + 12, 92); p64(b + 24, me); p64(b + 32, k ? 1 : last); p64(b + 40, 2 + tbl); p64(b + 48, last - tbl - 1); memcpy(b + 56, disk, 16);
        p64(b + 72, k ? last - tbl : 2); p32(b + 80, 128); p32(b + 84, 128); p32(b + 88, tc); CRC(b, 92, &hc); p32(b + 16, hc);
        ok &= wr(d, k ? last - tbl : 2, t, 16384) && wr(d, me, z, bs);
    }
    memset(z, 0, bs); b[446 + 1] = 0; b[446 + 2] = 2; b[446 + 4] = 0xEE; b[446 + 5] = b[446 + 6] = b[446 + 7] = 0xFF; p32(b + 454, 1); p32(b + 458, (uint32_t)MIN(last, 0xFFFFFFFFull)); b[510] = 0x55; b[511] = 0xAA;
    ok &= wr(d, 0, z, bs);
#ifdef UV_LINUX
    free(raw);
#else
    d->b->FlushBlocks(d->b); BS->FreePages((EFI_PHYSICAL_ADDRESS)(uintptr_t)raw, 256);
#endif
    return ok;
}
static int copy(EFI_FILE_HANDLE to, const CHAR16 *src, const CHAR16 *dst) {
    char *d, *c; size_t n, m; if (!file_read(boot_root, src, &d, &n)) return 0;
    int ok = file_write(to, dst, d, n) && file_read(to, dst, &c, &m); if (ok) { ok = m == n && !memcmp(c, d, n); free(c); }
    free(d); return ok;
}
/* put "UniFi Viewer" first in the firmware's boot menu */
#ifdef UV_LINUX
static int boot_entry(Drv *d, const char *part) {
#else
static int var_get(const CHAR16 *n, void *v, size_t *l) { UINTN k = *l; EFI_STATUS s = RS->GetVariable((CHAR16 *)n, &G_VAR, 0, &k, v); *l = k; return s == EFI_SUCCESS ? 1 : s == EFI_NOT_FOUND ? 0 : -1; }
static int var_set(const CHAR16 *n, const void *v, size_t l) { return RS->SetVariable((CHAR16 *)n, &G_VAR, EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS, l, (void *)v) == EFI_SUCCESS; }
static int boot_entry(EFI_HANDLE part) {
#endif
    static const CHAR16 desc[] = L"UniFi Viewer", path[] = LDR; UINT16 ord[128]; size_t on = sizeof ord; int num = -1;
    if (var_get(L"BootOrder", ord, &on) != 1) on = 0;
    CHAR16 nm[9] = L"Boot0000"; static uint8_t v[2048];
    for (int i = 0; i < 0x200; i++) {
        for (int k = 0; k < 4; k++) nm[4 + k] = L"0123456789ABCDEF"[i >> (12 - 4 * k) & 15];
        size_t n = sizeof v; int s = var_get(nm, v, &n);
        if (!s) { if (num < 0) num = i; } else if (s == 1 && n > 6 + sizeof desc && !memcmp(v + 6, desc, sizeof desc)) { num = i; break; }
    }
    size_t k = 6, pn = sizeof path;
#ifdef UV_LINUX
    uint8_t hd[42]; size_t hl = 42; if (num < 0 || !hd_node(d, part, hd)) return 0;
#else
    EFI_DEVICE_PATH *dp = dp_of(part); size_t dl = dp_len(dp);
    if (num < 0 || !dp || dl > 1500) return 0;
    /* the partition's own node is enough and survives moving the drive to another port */
    uint8_t *hd = 0; size_t hl = 0; for (uint8_t *p = (uint8_t *)dp; p[0] != 0x7F; p += p[2] | p[3] << 8) if (p[0] == 4 && p[1] == 1) { hd = p; hl = p[2] | p[3] << 8; }
    if (!hd) { hd = (uint8_t *)dp; hl = dl; }
#endif
    p32(v, 1); memcpy(v + k, desc, sizeof desc); k += sizeof desc; size_t s0 = k;
    memcpy(v + k, hd, hl); k += hl; v[k] = 4; v[k + 1] = 4; p16(v + k + 2, (uint32_t)(4 + pn)); memcpy(v + k + 4, path, pn); k += 4 + pn; memcpy(v + k, "\x7F\xFF\4\0", 4); k += 4;
    p16(v + 4, (uint32_t)(k - s0));
    for (int i = 0; i < 4; i++) nm[4 + i] = L"0123456789ABCDEF"[num >> (12 - 4 * i) & 15];
    if (!var_set(nm, v, k)) return 0;
    UINT16 no[129]; int c = 0; no[c++] = (UINT16)num; for (size_t i = 0; i < on / 2; i++) if (ord[i] != num) no[c++] = ord[i];
    return var_set(L"BootOrder", no, (size_t)c * 2);
}
int install_run(const char *id, int erase, const char *confirm, char *msg, size_t cap) {
    scan(); Drv *d = 0; for (int i = 0; i < ndv; i++) if (!strcmp(dv[i].id, id)) d = &dv[i];
    if (!d) { scpy(msg, "That drive is not there any more.", cap); return 0; }
    if (d->boot) { scpy(msg, "That is the drive it is running from now.", cap); return 0; }
    const CHAR16 *ls = own_loader(); if (!ls) { scpy(msg, "The viewer's own loader is not on this drive, so nothing was changed. Copy the release files onto it again.", cap); return 0; }
#ifdef UV_LINUX
    char part[32]; scpy(part, d->esp, 32);
#define NOPART !part[0]
#else
    EFI_HANDLE part = d->esp;
#define NOPART !part
#endif
    if (erase) {
        if (strcmp(confirm, id)) { scpy(msg, "To erase it, type the drive's name exactly.", cap); return 0; }
#ifdef UV_LINUX
        int ok = d->fd >= 0 ? 0 : drive_open(d); if (ok) { ok = format(d); part[0] = 0; ok &= drive_done(d, part); }
        if (!ok) { scpy(msg, "Could not write to that drive.", cap); return 0; }
#else
        BS->DisconnectController(d->h, 0, 0);
        int ok = format(d); d->b->Reset(d->b, FALSE);
        BS->ConnectController(d->h, 0, 0, TRUE);
        if (!ok) { scpy(msg, "Could not write to that drive.", cap); return 0; }
        EFI_HANDLE *fs = 0; UINTN fn = 0; part = 0;
        if (BS->LocateHandleBuffer(ByProtocol, &G_SFS, 0, &fn, &fs) == EFI_SUCCESS) { for (UINTN k = 0; k < fn; k++) if (on_disk(fs[k], d->h)) part = fs[k]; BS->FreePool(fs); }
#endif
    }
    if (NOPART) { scpy(msg, erase ? "The firmware can't open the new partition." : "That drive has no boot partition to add to. Use erase instead.", cap); return 0; }
    EFI_FILE_HANDLE r = open_root(part);
    if (!r) { scpy(msg, "Could not open that drive.", cap); return 0; }
#ifdef UV_LINUX
    if (!erase && d->room < install_need()) { root_close(r); snprintf(msg, cap, "Its boot partition has %d MB free and %d MB are needed, so nothing was copied. Use erase, or keep the stick.", (int)(d->room >> 20), (int)(install_need() >> 20)); return 0; }
    int had = has(r, LDR);
    if (drive_room(r) < install_need() / 2) file_delete(r, APP L"previous.efi");
#endif
    file_mkdir(r, L"\\EFI"); file_mkdir(r, L"\\EFI\\UVIEW"); file_mkdir(r, L"\\UVIEW"); file_mkdir(r, L"\\UVIEW\\app");
    int ok = copy(r, ls, LDR) && copy(r, APP L"current.efi", APP L"current.efi");
    if (ok && !has(r, DEFBOOT)) { file_mkdir(r, L"\\EFI\\BOOT"); copy(r, ls, DEFBOOT); }     /* never replaces another system's */
    if (ok) { file_delete(r, APP L"trial.txt"); store_copy_to(r); gpu_copy_to(r); }
#ifdef UV_LINUX
    else if (!had) { file_delete(r, LDR); file_delete(r, APP L"current.efi"); }
#endif
    root_close(r);
    if (!ok) { scpy(msg, "Copying failed. The log says why.", cap); return 0; }
#ifdef UV_LINUX
    int be = boot_entry(d, part);
#else
    int be = boot_entry(part);
#endif
    scpy(msg, be ? "Installed, with the adoption and settings. Take the USB stick out and restart." : "Installed, but the firmware refused the boot entry. Choose this drive in the BIOS boot menu.", cap);
    logf_("Installed on %s", id);
    return 1;
}
