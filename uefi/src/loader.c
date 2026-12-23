/* \EFI\BOOT\BOOTX64.EFI: starts \UVIEW\app\current.efi. After an update the app leaves trial.txt with
 * a start count; if the new version fails to stay up twice, the previous one is put back. Updates never touch this file. */
#include <efi.h>
void *memset(void *d, int c, unsigned long long n) { unsigned char *p = d; while (n--) *p++ = (unsigned char)c; return d; }
void *memcpy(void *d, const void *s, unsigned long long n) { unsigned char *a = d; const unsigned char *b = s; while (n--) *a++ = *b++; return d; }
#define APP L"\\UVIEW\\app\\"
static EFI_BOOT_SERVICES *BS; static EFI_FILE_HANDLE root; static const CHAR16 *step = L""; static EFI_STATUS err; static UINT64 at;
/* In small pieces, into whole pages: some firmware cannot take a large file in one request (perhaps Hyper-V). */
static EFI_STATUS pull(EFI_FILE_HANDLE f, char *b, UINT64 sz) {
    UINT64 most = 256 << 10; EFI_STATUS s;
    for (at = 0; at < sz;) {
        UINTN k = sz - at < most ? sz - at : most; s = f->Read(f, &k, b + at);
#ifdef TEST_MAXREAD
        if (s == EFI_SUCCESS && k > TEST_MAXREAD) s = EFI_DEVICE_ERROR;
#endif
        if (s == EFI_SUCCESS && k) { at += k; continue; }
        if (most <= 4096) return s == EFI_SUCCESS ? EFI_END_OF_FILE : s;
        most /= 2; f->SetPosition(f, at);
    }
    return EFI_SUCCESS;
}
static int rd(const CHAR16 *p, char **o, UINTN *n) {
    EFI_FILE_HANDLE f; UINT64 sz = 0; EFI_PHYSICAL_ADDRESS a = 0; step = L"opening the program"; if ((err = root->Open(root, &f, (CHAR16 *)p, EFI_FILE_MODE_READ, 0)) != EFI_SUCCESS) return 0;
    f->SetPosition(f, ~0ull); f->GetPosition(f, &sz); f->SetPosition(f, 0); *n = sz;
    step = L"finding memory"; err = BS->AllocatePages(AllocateAnyPages, EfiLoaderData, sz / 4096 + 1, &a);
    if (err == EFI_SUCCESS) { step = L"reading the program"; err = pull(f, (char *)a, sz); if (err != EFI_SUCCESS) BS->FreePages(a, sz / 4096 + 1); }
    f->Close(f); *o = (char *)a; return err == EFI_SUCCESS;
}
static void rm(const CHAR16 *p) { EFI_FILE_HANDLE f; if (root->Open(root, &f, (CHAR16 *)p, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0) == EFI_SUCCESS) f->Delete(f); }
static int wr(const CHAR16 *p, const void *d, UINTN n) {
    EFI_FILE_HANDLE f; UINTN k; rm(p); if (root->Open(root, &f, (CHAR16 *)p, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0) != EFI_SUCCESS) return 0;
    int ok = 1; for (UINTN o = 0; ok && o < n; o += k) { k = n - o < 256 << 10 ? n - o : 256 << 10; UINTN w = k; ok = f->Write(f, &k, (char *)d + o) == EFI_SUCCESS && k == w; } f->Flush(f); f->Close(f); return ok;
}
static void start(EFI_HANDLE self, EFI_HANDLE dev, const CHAR16 *p) {
    static EFI_GUID gl = EFI_LOADED_IMAGE_PROTOCOL_GUID; static CHAR16 opt[] = L"uvload"; char *b; UINTN n; EFI_HANDLE h = 0; EFI_LOADED_IMAGE *li;
    if (!rd(p, &b, &n)) return;
    EFI_STATUS s = BS->LoadImage(FALSE, self, 0, b, n, &h); BS->FreePages((EFI_PHYSICAL_ADDRESS)b, n / 4096 + 1); step = L"loading the program"; err = s; at = n; if (s != EFI_SUCCESS) return;
    if (BS->HandleProtocol(h, &gl, (void **)&li) == EFI_SUCCESS) { li->DeviceHandle = dev; li->LoadOptions = opt; li->LoadOptionsSize = sizeof opt; }
    BS->SetWatchdogTimer(120, 0x10000, 0, 0); err = BS->StartImage(h, 0, 0); step = L"the program stopped";
}
static void num(EFI_SYSTEM_TABLE *ST, UINT64 v) { CHAR16 b[21]; int i = 20; b[i] = 0; do b[--i] = (CHAR16)(L'0' + v % 10); while (v /= 10); ST->ConOut->OutputString(ST->ConOut, b + i); }
static void rollback(void) { char *b; UINTN n; if (rd(APP L"previous.efi", &b, &n) && wr(APP L"current.efi", b, n)) { rm(APP L"trial.txt"); wr(APP L"rolledback.txt", "1", 1); } }
EFI_STATUS EFIAPI efi_main(EFI_HANDLE img, EFI_SYSTEM_TABLE *ST) {
    static EFI_GUID gl = EFI_LOADED_IMAGE_PROTOCOL_GUID, gs = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID; EFI_LOADED_IMAGE *li; EFI_FILE_IO_INTERFACE *fs; char *t; UINTN n;
    BS = ST->BootServices;
    if (BS->HandleProtocol(img, &gl, (void **)&li) != EFI_SUCCESS || BS->HandleProtocol(li->DeviceHandle, &gs, (void **)&fs) != EFI_SUCCESS || fs->OpenVolume(fs, &root) != EFI_SUCCESS) return EFI_LOAD_ERROR;
    if (rd(APP L"trial.txt", &t, &n)) { char c = n ? t[0] : '0'; if (c >= '2') rollback(); else { c++; wr(APP L"trial.txt", &c, 1); } }
    start(img, li->DeviceHandle, APP L"current.efi"); const CHAR16 *st1 = step; EFI_STATUS e1 = err; UINT64 at1 = at;
    rollback(); start(img, li->DeviceHandle, APP L"current.efi");      /* it returned or would not load */
    ST->ConOut->OutputString(ST->ConOut, (CHAR16 *)L"UniFi Viewer could not start: ");
    ST->ConOut->OutputString(ST->ConOut, (CHAR16 *)st1); ST->ConOut->OutputString(ST->ConOut, (CHAR16 *)L", error "); num(ST, e1 & 0xFFFF); ST->ConOut->OutputString(ST->ConOut, (CHAR16 *)L", at "); num(ST, at1);
    ST->ConOut->OutputString(ST->ConOut, (CHAR16 *)L".\r\nIf it stays, copy the release files onto the drive again.\r\n");
    BS->Stall(60000000);
    return EFI_LOAD_ERROR;
}
