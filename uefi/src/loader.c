/* \EFI\BOOT\BOOTX64.EFI: starts \UVIEW\app\current.efi. After an update the app leaves trial.txt with
 * a start count; if the new version fails to stay up twice, the previous one is put back. Updates never touch this file. */
#include <efi.h>
void *memset(void *d, int c, unsigned long long n) { unsigned char *p = d; while (n--) *p++ = (unsigned char)c; return d; }
void *memcpy(void *d, const void *s, unsigned long long n) { unsigned char *a = d; const unsigned char *b = s; while (n--) *a++ = *b++; return d; }
#define APP L"\\UVIEW\\app\\"
static EFI_BOOT_SERVICES *BS; static EFI_FILE_HANDLE root;
static int rd(const CHAR16 *p, char **o, UINTN *n) {
    EFI_FILE_HANDLE f; UINT64 sz = 0; if (root->Open(root, &f, (CHAR16 *)p, EFI_FILE_MODE_READ, 0) != EFI_SUCCESS) return 0;
    f->SetPosition(f, ~0ull); f->GetPosition(f, &sz); f->SetPosition(f, 0); *n = sz; void *b = 0;
    int ok = BS->AllocatePool(EfiLoaderData, sz + 1, &b) == EFI_SUCCESS && f->Read(f, n, b) == EFI_SUCCESS && *n == sz; f->Close(f); *o = b; return ok;
}
static void rm(const CHAR16 *p) { EFI_FILE_HANDLE f; if (root->Open(root, &f, (CHAR16 *)p, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0) == EFI_SUCCESS) f->Delete(f); }
static int wr(const CHAR16 *p, const void *d, UINTN n) {
    EFI_FILE_HANDLE f; UINTN k = n; rm(p); if (root->Open(root, &f, (CHAR16 *)p, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0) != EFI_SUCCESS) return 0;
    int ok = f->Write(f, &k, (void *)d) == EFI_SUCCESS && k == n; f->Flush(f); f->Close(f); return ok;
}
static void start(EFI_HANDLE self, EFI_HANDLE dev, const CHAR16 *p) {
    static EFI_GUID gl = EFI_LOADED_IMAGE_PROTOCOL_GUID; static CHAR16 opt[] = L"uvload"; char *b; UINTN n; EFI_HANDLE h = 0; EFI_LOADED_IMAGE *li;
    if (!rd(p, &b, &n)) return;
    EFI_STATUS s = BS->LoadImage(FALSE, self, 0, b, n, &h); BS->FreePool(b); if (s != EFI_SUCCESS) return;
    if (BS->HandleProtocol(h, &gl, (void **)&li) == EFI_SUCCESS) { li->DeviceHandle = dev; li->LoadOptions = opt; li->LoadOptionsSize = sizeof opt; }
    BS->SetWatchdogTimer(120, 0x10000, 0, 0); BS->StartImage(h, 0, 0);
}
static void rollback(void) { char *b; UINTN n; if (rd(APP L"previous.efi", &b, &n) && wr(APP L"current.efi", b, n)) { rm(APP L"trial.txt"); wr(APP L"rolledback.txt", "1", 1); } }
EFI_STATUS EFIAPI efi_main(EFI_HANDLE img, EFI_SYSTEM_TABLE *ST) {
    static EFI_GUID gl = EFI_LOADED_IMAGE_PROTOCOL_GUID, gs = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID; EFI_LOADED_IMAGE *li; EFI_FILE_IO_INTERFACE *fs; char *t; UINTN n;
    BS = ST->BootServices;
    if (BS->HandleProtocol(img, &gl, (void **)&li) != EFI_SUCCESS || BS->HandleProtocol(li->DeviceHandle, &gs, (void **)&fs) != EFI_SUCCESS || fs->OpenVolume(fs, &root) != EFI_SUCCESS) return EFI_LOAD_ERROR;
    if (rd(APP L"trial.txt", &t, &n)) { char c = n ? t[0] : '0'; if (c >= '2') rollback(); else { c++; wr(APP L"trial.txt", &c, 1); } }
    start(img, li->DeviceHandle, APP L"current.efi");
    rollback(); start(img, li->DeviceHandle, APP L"current.efi");      /* it returned or would not load */
    ST->ConOut->OutputString(ST->ConOut, (CHAR16 *)L"UniFi Viewer could not start. Copy the release files onto the drive again.\r\n");
    BS->Stall(20000000);
    return EFI_LOAD_ERROR;
}
