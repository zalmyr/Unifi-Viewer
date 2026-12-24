#include "uv.h"
#include <stdarg.h>
EFI_FILE_HANDLE boot_root; int via_loader; CHAR16 loader_path[200];
static int64_t epoch0; static uint64_t reboot_at;
#ifdef UV_LINUX
#include <time.h>
uint64_t now_ms(void) { static uint64_t base; struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); uint64_t n = (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000; if (!base) base = n; return n - base; }
#define UP now_ms()
#else
EFI_SYSTEM_TABLE *ST; EFI_BOOT_SERVICES *BS; EFI_RUNTIME_SERVICES *RS; EFI_HANDLE IMG, boot_dev;
static uint64_t tsc0, tsc_ms = 1;
#define UP (tsc0 ? now_ms() : 0)

static uint64_t tsc(void) { uint32_t a, d; __asm__ volatile("rdtsc" : "=a"(a), "=d"(d)); return (uint64_t)d << 32 | a; }
uint64_t now_ms(void) { return (tsc() - tsc0) / tsc_ms; }
#endif
uint64_t port_ms(void) { return now_ms(); }
uint64_t epoch_ms(void) { return epoch0 + now_ms(); }
void epoch_set(uint64_t ms) { epoch0 = (int64_t)(ms - now_ms()); }
void port_panic(const char *why) { logf_("Stopped: %s", why); }
void reboot_in(int ms) { reboot_at = now_ms() + ms; }

static char lg[64][160]; static int ln; static volatile int llk;
void logf_(const char *f, ...) {
    while (__atomic_exchange_n(&llk, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause();
    char *o = lg[ln++ % 64]; uint64_t s = UP / 1000; int n = snprintf(o, 160, "%02d:%02d:%02d ", (int)(s / 3600), (int)(s / 60 % 60), (int)(s % 60));
    va_list a; va_start(a, f); vsnprintf(o + n, 160 - n, f, a); va_end(a);
#ifdef DEBUG_SERIAL
    for (const char *p = o; ; p++) { uint8_t c = *p ? *p : '\n', st; do __asm__ volatile("inb %w1, %0" : "=a"(st) : "Nd"((uint16_t)0x3FD)); while (!(st & 32)); __asm__ volatile("outb %0, %w1" :: "a"(c), "Nd"((uint16_t)0x3F8)); if (!*p) break; }
#endif
    __atomic_store_n(&llk, 0, __ATOMIC_RELEASE);
}
const char *log_line(int b) { return b < 64 && b < ln ? lg[(ln - 1 - b) % 64] : ""; }

#ifndef UV_LINUX
/* ---- files ---- */
EFI_FILE_HANDLE open_root(EFI_HANDLE dev) { static EFI_GUID g = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID; EFI_FILE_IO_INTERFACE *s = 0; EFI_FILE_HANDLE r = 0; if (BS->HandleProtocol(dev, &g, (void **)&s) != EFI_SUCCESS || s->OpenVolume(s, &r) != EFI_SUCCESS) return 0; return r; }
int file_read(EFI_FILE_HANDLE root, const CHAR16 *path, char **out, size_t *len) {
    EFI_FILE_HANDLE f; if (!root || root->Open(root, &f, (CHAR16 *)path, EFI_FILE_MODE_READ, 0) != EFI_SUCCESS) return 0;
    UINT64 sz = 0; f->SetPosition(f, ~0ull); f->GetPosition(f, &sz); f->SetPosition(f, 0);
    char *b = sz < 256u << 20 ? malloc(sz + 1) : 0; UINTN n = 0;
    while (b && n < sz) { UINTN k = MIN(sz - n, 1u << 20); if (f->Read(f, &k, b + n) != EFI_SUCCESS || !k) break; n += k; }
    f->Close(f); if (!b || n != sz) { free(b); return 0; }
    b[n] = 0; *out = b; *len = n; return 1;
}
void file_delete(EFI_FILE_HANDLE root, const CHAR16 *p) { EFI_FILE_HANDLE f; if (root && root->Open(root, &f, (CHAR16 *)p, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0) == EFI_SUCCESS) f->Delete(f); }
void file_mkdir(EFI_FILE_HANDLE root, const CHAR16 *p) { EFI_FILE_HANDLE f; if (root && root->Open(root, &f, (CHAR16 *)p, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, EFI_FILE_DIRECTORY) == EFI_SUCCESS) f->Close(f); }
int file_write(EFI_FILE_HANDLE root, const CHAR16 *p, const void *d, size_t n) {
    EFI_FILE_HANDLE f; if (!root) return 0;
    file_delete(root, p);
    if (root->Open(root, &f, (CHAR16 *)p, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0) != EFI_SUCCESS) return 0;
    size_t o = 0; EFI_STATUS s = EFI_SUCCESS;
    while (o < n && s == EFI_SUCCESS) { UINTN k = MIN(n - o, 1u << 20); s = f->Write(f, &k, (char *)d + o); if (!k) break; o += k; }
    if (f->Flush(f) != EFI_SUCCESS) s = EFI_DEVICE_ERROR;
    f->Close(f); return s == EFI_SUCCESS && o == n;
}
#endif
/* The log on the stick shows where a PC got stuck even when nothing is on the screen. The start before this one is in log-old.txt. */
void log_save(int now) {
    static int saved; static uint64_t next; int n = ln;
    if (n == saved || (!now && now_ms() < next)) return;
    char *b = malloc(64 * 162); size_t k = 0; if (!b) return;
    for (int i = MIN(n, 64) - 1; i >= 0; i--) k += snprintf(b + k, 162, "%s\r\n", log_line(i));
    if (!saved) { char *o; size_t on; if (file_read(boot_root, UVDIR L"log.txt", &o, &on)) { file_write(boot_root, UVDIR L"log-old.txt", o, on); free(o); } }
    file_write(boot_root, UVDIR L"log.txt", b, k); free(b);
    saved = n; next = now_ms() + (now_ms() < 600000 ? 5000 : 300000);   /* rarely once it is running, to spare the stick */
}
void factory_reset(void) { logf_("Forgetting the adoption"); video_stop(); store_reset(); protect_kick(); }

/* ---- screens ---- */
static void line(int *y, int px, uint32_t c, const char *s) { gfx_text((SW - gfx_text_w(px, s)) / 2, *y, px, c, s); *y += px * 17 / 10; }
static void info_line(char *b, size_t n) { snprintf(b, n, "Settings page: https://%d.%d.%d.%d%s%s", my_ip[0], my_ip[1], my_ip[2], my_ip[3], S.web_pass[0] ? "" : "    PIN: ", S.web_pass[0] ? "" : S.pin); }
static const char *starting;
static void draw_status(void) {
    int u = SH / 36, y = SH * 3 / 10; char b[200];
    gfx_rect(0, 0, SW, SH, 0x14171c);
    line(&y, u * 3, 0xffffff, "UniFi Viewer"); y += u;
    const char *h = starting ? starting : !net_up ? net_cable() ? "Getting a network address" : "The network cable is unplugged" : !S.adopted && !S.nhosts ? "Ready to adopt" : !S.adopted ? "Adopting" : !protect_connected() ? "Connecting to Protect" : "Connected. Add cameras to this Viewport in Protect.";
    line(&y, u * 3 / 2, 0x4c9bff, h);
    if (net_up && !S.adopted && !S.nhosts) line(&y, u, 0xc4ccd8, "In UniFi Protect, open UniFi Devices and adopt \"UP Viewport\".");
    if (net_up && protect_err()[0] && !protect_connected()) { snprintf(b, 200, "Last problem: %s", protect_err()); line(&y, u, 0xe0a050, b); }
    y += u;
    if (net_up) { info_line(b, 200); line(&y, u, 0xc4ccd8, b); }
    int up = (int)(now_ms() / 1000), k = 0; b[0] = 0;
    if (S.mac[0]) k = snprintf(b, 200, "MAC %.2s:%.2s:%.2s:%.2s:%.2s:%.2s    ", S.mac, S.mac + 2, S.mac + 4, S.mac + 6, S.mac + 8, S.mac + 10);
    snprintf(b + k, 200 - k, "Version " APP_VERSION "    Running %d:%02d:%02d", up / 3600, up / 60 % 60, up % 60); line(&y, u, 0x7d8796, b);
    for (int i = 5; i >= 0; i--) gfx_text(u, SH - u - i * u, u * 2 / 3, 0x5d6776, log_line(i));   /* so a photo of the screen is enough to see what is wrong */
    gfx_flush(0, 0, SW, SH); gfx_present();
}
void stage(const char *what) { starting = what; if (what) { logf_("%s", what); log_save(1); draw_status(); } }
static void draw_info(void) {
    int u = MAX(12, SH / 50), w = SW * 3 / 4, h = u * 18, x = (SW - w) / 2, y = (SH - h) / 2, t = y + u * 2; char b[200];
    gfx_rect(x, y, w, h, 0x1c2129);
    info_line(b, 200); int l = gfx_text(x + u, t, u * 5 / 4, 0xffffff, b);
    if (S.web_pass[0]) gfx_text(x + u * 3 + l, t, u, 0x9aa4b2, "Forgot the password? Press R."); t += u * 2;
    snprintf(b, 200, "%s, version " APP_VERSION ", %dx%d, %d video core(s), settings from %s", S.name, SW, SH, ncpu_video, store_from); gfx_text(x + u, t, u, 0xc4ccd8, b); t += u * 2;
    for (int i = 7; i >= 0; i--) { gfx_text(x + u, t, u, 0x9aa4b2, log_line(i)); t += u * 8 / 5; }
    gfx_flush(x, y, w, h);
}

static int ask;                                                         /* 1: restart, 2: settings password */
static void draw_box(const char *a, const char *b) {
    int u = MAX(12, SH / 40), w = u * 26, h = u * 6, x = (SW - w) / 2, y = (SH - h) / 2, e = MAX(2, u / 10);
    gfx_rect(x, y, w, h, 0x4c9bff); gfx_rect(x + e, y + e, w - 2 * e, h - 2 * e, 0x1c2129);
    gfx_text((SW - gfx_text_w(u * 3 / 2, a)) / 2, y + u * 5 / 2, u * 3 / 2, 0xffffff, a); gfx_text((SW - gfx_text_w(u, b)) / 2, y + u * 9 / 2, u, 0xc4ccd8, b);
    gfx_flush(x, y, w, h);
}

static int guard; static void run(void);
#define GUARD UVDIR L"starting.txt"
#ifdef UV_LINUX
#include "../../linux/src/start.c"
#else
static void plat_dog(void) { BS->SetWatchdogTimer(120, 0x10000, 0, 0); }
static void plat_reboot(void) { RS->ResetSystem(EfiResetCold, EFI_SUCCESS, 0, 0); }
static void plat_idle(void) { BS->Stall(200); }
static int plat_key(void) { EFI_INPUT_KEY k; return ST->ConIn && ST->ConIn->ReadKeyStroke(ST->ConIn, &k) == EFI_SUCCESS ? k.UnicodeChar ? k.UnicodeChar : k.ScanCode == 0x17 ? 27 : 1 : 0; }   /* 27: Esc, 1: a key without a character */
static void kernel_log(void) { }
#endif
static int guard;                                                       /* 1: remove the marker once we have been up for a while; 2: keep it */
static void run(void) {
    uint64_t dog = 0, tick = 0, info_until = 0, ask_until = 0, look = 0, start = now_ms(); int confirmed = 0, first = 1, force = 1, was = -1;
    for (;;) {
        uint64_t n = now_ms();
        if (n >= dog) { if (video_healthy()) plat_dog(); else { logf_("A video core stopped; restarting"); reboot_in(0); } dog = n + 5000; }
        if (reboot_at && n >= reboot_at) plat_reboot();
        if (!confirmed && n - start > 180000) { confirmed = 1; update_confirm(); }
        if (guard && n - start > 10000) { if (guard == 1) file_delete(boot_root, GUARD); guard = 0; gpu_ok(); kernel_log(); }
#define STEP(s, f) if (first) stage("Starting: " s); f();
        STEP("network", net_poll) STEP("Protect", protect_poll) STEP("settings page", web_poll) STEP("cameras", video_poll)
        if (first) { first = 0; starting = 0; logf_("Started"); log_save(1); }
        if (n >= look) { look = n + 2000; if (gfx_check()) force = 1; }
        int key = plat_key();
        if (ask_until && (key || n > ask_until)) {
            ask_until = 0; force = 1;
            if ((key == '\r' || key == '\n') && ask == 2) web_password_reset();
            else if (key == '\r' || key == '\n') {                          /* a restart somebody asked for is not a failed start */
                logf_("Restart asked for on the keyboard");
                if (guard == 1) file_delete(boot_root, GUARD);
                if (!confirmed) update_restart_ok();
                log_save(1); plat_reboot();
            }
        } else if (key == 27) { ask = 1; ask_until = n + 15000; info_until = 0; force = 1; }
        else if ((key == 'r' || key == 'R') && info_until && S.web_pass[0]) { ask = 2; ask_until = n + 15000; info_until = 0; force = 1; }
        else if (key == 'i' || key == 'I') { info_until = info_until ? 0 : n + 60000; force = 1; }
        if (info_until && n > info_until) { info_until = 0; force = 1; }
        static int coded; const char *what, *code = web_code(&what); if (coded != !!code) { coded = !!code; force = 1; }
        int show = code || ask_until || info_until, mode = video_slots() ? 1 : 0;
        if (mode != was) { was = mode; force = 1; }
        if (show && force) { if (mode) { gfx_rect(0, 0, SW, SH, 0); gfx_flush(0, 0, SW, SH); video_draw(1); } else draw_status(); }      /* what was on top before must not stay */
        if (show) { if (force || n > tick) { tick = n + 1000; if (code) draw_box(code, what); else if (ask_until) draw_box(ask == 2 ? "Reset the settings password?" : "Restart this PC?", ask == 2 ? "Enter: reset      Any other key: cancel" : "Enter: restart      Any other key: cancel"); else draw_info(); } }
        else if (mode) { if (force) { gfx_rect(0, 0, SW, SH, 0); gfx_flush(0, 0, SW, SH); } video_draw(force); }
        else if (force || n > tick) { tick = n + 1000; draw_status(); }
        force = 0; log_save(0);
        gfx_present(); plat_idle();
    }
}
#ifndef UV_LINUX
EFI_STATUS EFIAPI efi_main(EFI_HANDLE img, EFI_SYSTEM_TABLE *st) {
    IMG = img; ST = st; BS = st->BootServices; RS = st->RuntimeServices;
    BS->SetWatchdogTimer(120, 0x10000, 0, 0);
#ifdef TEST_CRASH                                                       /* builds for the rollback tests */
    RS->ResetSystem(EfiResetCold, EFI_SUCCESS, 0, 0);
#elif defined TEST_HANG
    for (;;) __asm__("pause");
#endif
    uint64_t a = tsc(); BS->Stall(100000); tsc_ms = MAX(1, (tsc() - a) / 100); tsc0 = tsc();
    /* our heap: half of the free memory, up to 1.5 GB */
    UINTN ms = 0, mk, ds; UINT32 dv; uint64_t freep = 0; BS->GetMemoryMap(&ms, 0, &mk, &ds, &dv); ms += 8 * ds; char *mm = 0; BS->AllocatePool(EfiLoaderData, ms, (void **)&mm);
    if (BS->GetMemoryMap(&ms, (void *)mm, &mk, &ds, &dv) == EFI_SUCCESS) for (UINTN o = 0; o < ms; o += ds) { EFI_MEMORY_DESCRIPTOR *d = (void *)(mm + o); if (d->Type == EfiConventionalMemory) freep += d->NumberOfPages; }
    BS->FreePool(mm);
    EFI_PHYSICAL_ADDRESS hp = 0; UINTN pg = MIN(freep / 2, 393216);
    while (pg > 16384 && BS->AllocatePages(AllocateAnyPages, EfiLoaderData, pg, &hp) != EFI_SUCCESS) { pg = pg * 3 / 4; hp = 0; }
    if (!hp) { ST->ConOut->OutputString(ST->ConOut, (CHAR16 *)L"Not enough memory\r\n"); BS->Stall(10000000); return EFI_OUT_OF_RESOURCES; }
    heap_init((void *)(uintptr_t)hp, pg << 12);
    logf_("UniFi Viewer " APP_VERSION ", %d MB for the app", (int)(pg >> 8));

    static EFI_GUID gl = EFI_LOADED_IMAGE_PROTOCOL_GUID; EFI_LOADED_IMAGE *li = 0;
    if (BS->HandleProtocol(img, &gl, (void **)&li) == EFI_SUCCESS) { boot_dev = li->DeviceHandle; via_loader = li->LoadOptions && li->LoadOptionsSize >= 14 && !memcmp(li->LoadOptions, L"uvload", 14); }
    if (via_loader && BS->HandleProtocol(li->ParentHandle, &gl, (void **)&li) == EFI_SUCCESS && li->FilePath) {      /* the loader's own file; it can have any name on a drive shared with other programs */
        size_t k = 0; for (const uint8_t *p = (const uint8_t *)li->FilePath; p[0] != 0x7F; p += p[2] | p[3] << 8) {
            int l = p[2] | p[3] << 8; if (l < 4) break; if (p[0] != 4 || p[1] != 4) continue;
            for (int i = 4; i + 1 < l; i += 2) { CHAR16 c = p[i] | p[i + 1] << 8; if (!c) break; if (i == 4 && c != '\\' && k < 198) loader_path[k++] = '\\'; if (k < 199 && !(c == '\\' && k && loader_path[k - 1] == '\\')) loader_path[k++] = c; }
        }
        loader_path[k] = 0;
    }
    boot_root = open_root(boot_dev);
    file_mkdir(boot_root, L"\\UVIEW");
    char *rb; size_t rn; if (file_read(boot_root, UVDIR L"app\\rolledback.txt", &rb, &rn)) { free(rb); file_delete(boot_root, UVDIR L"app\\rolledback.txt"); logf_("The last update did not start; went back to the previous version"); }
    EFI_TIME t; if (RS->GetTime(&t, 0) == EFI_SUCCESS) { int y = t.Year, m = t.Month, d = t.Day; y -= m <= 2; long era = y / 400, yoe = y - era * 400, doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy; epoch0 = ((int64_t)(era * 146097LL + doe - 719468) * 86400 + t.Hour * 3600 + t.Minute * 60 + t.Second) * 1000; }

    logf_("Starting: screen"); log_save(1);
    gfx_init(); gfx_rect(0, 0, SW, SH, 0x14171c); { int y = SH / 2; line(&y, SH / 12, 0xffffff, "UniFi Viewer"); } gfx_flush(0, 0, SW, SH);
    logf_("Starting: firmware drivers"); log_save(1);
    /* fast-boot firmware may not have started the network drivers */
    EFI_HANDLE *hs = 0; UINTN hn = 0; if (BS->LocateHandleBuffer(AllHandles, 0, 0, &hn, &hs) == EFI_SUCCESS) { for (UINTN i = 0; i < hn; i++) BS->ConnectController(hs[i], 0, 0, TRUE); BS->FreePool(hs); }
    gfx_check(); draw_status();                                         /* that may have replaced the display driver too */
    if (gpu_drivers()) gfx_reset();
    gpu_report();
    stage("Starting: random numbers"); rnd_init();
    stage("Starting: network"); net_init(); net_poll();
    stage("Starting: settings"); store_load();
    stage("Starting: security key"); tls_identity();
    /* if starting the other CPUs hangs, the watchdog restarts the PC, and the marker makes the next start do without them */
    stage("Starting: video"); int cores = 1; char *gt; size_t gn;
    /* once can be somebody pulling the plug, so it takes two in a row; then every eighth start tries again */
    int bad = 0; if (file_read(boot_root, GUARD, &gt, &gn)) { size_t l = strlen(APP_VERSION); if (!strncmp(gt, APP_VERSION " ", l + 1)) bad = atoi(gt + l + 1); free(gt); }
    char gs[32]; if (bad >= 9) bad = 1;
    cores = bad < 2; snprintf(gs, sizeof gs, APP_VERSION " %d", bad + 1); file_write(boot_root, GUARD, gs, strlen(gs)); guard = cores ? 1 : 2;
    BS->SetWatchdogTimer(120, 0x10000, 0, 0);
    video_init(cores);
    stage("Starting: saved cameras");
    if (S.adopted) { char *c; size_t n; if (store_load_configure(&c, &n)) { Json *j = json_parse(c, n); if (j) { video_configure(j); json_free(j); } free(c); } }
    run();
    return EFI_SUCCESS;
}
#endif
