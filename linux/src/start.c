/* The parts of main.c that differ on Linux: clock, files, watchdog, keyboard, and starting up. Included by main.c.
 * The init script has already loaded the drivers; the EFI stub left /uvboot/info (which drive we came from) in memory. */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <linux/kd.h>
#include <linux/watchdog.h>
#include <signal.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/klog.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#define MNT "/drive"
char boot_disk[32], boot_part[32]; int graphics_ok = 1;
static int wake = -1, dogfd = -1, keyfd = -1;
void gfx_open(void);

int plat_epoll(void) { static int e = -1; if (e < 0) { e = epoll_create1(EPOLL_CLOEXEC); wake = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC); struct epoll_event v = {.events = EPOLLIN, .data.fd = wake}; epoll_ctl(e, EPOLL_CTL_ADD, wake, &v); } return e; }
void plat_wake(void) { uint64_t one = 1; if (wake >= 0 && write(wake, &one, 8)) { } }
static void plat_idle(void) { struct epoll_event v[8]; uint64_t x; epoll_wait(plat_epoll(), v, 8, 5); if (read(wake, &x, 8)) { } }
void plat_run(const char *const argv[], int wait) {
    pid_t p = fork(); int st;
    if (!p) { sigset_t s; sigemptyset(&s); sigprocmask(SIG_SETMASK, &s, 0); execv(argv[0], (char *const *)argv); _exit(127); }
    if (wait && p > 0) while (waitpid(p, &st, 0) < 0 && errno == EINTR) { }
}
size_t heap_used(void) { char b[64] = ""; int fd = open("/proc/self/statm", O_RDONLY | O_CLOEXEC); if (fd >= 0) { ssize_t n = read(fd, b, 63); b[n > 0 ? n : 0] = 0; close(fd); } char *s = strchr(b, ' '); return s ? (size_t)atoll(s) * 4096 : 0; }
static void plat_dog(void) { if (dogfd >= 0 && write(dogfd, "\n", 1)) { } }
static void plat_reboot(void);
void plat_basic_video(void) {                                           /* a graphics driver took the screen and failed: start again without any (stub.c reads the file) */
    char c[1024]; int fd = open("/proc/cmdline", O_RDONLY | O_CLOEXEC); ssize_t n = fd < 0 ? -1 : read(fd, c, sizeof c - 1); if (fd >= 0) close(fd);
    if (n <= 0 || (c[n] = 0, strstr(c, "nomodeset")) || !file_write(boot_root, UVDIR L"basic-video.txt", "1", 1)) return;
    logf_("The graphics driver does not work on this PC; starting again with the firmware's basic picture"); plat_reboot();
}
static void plat_reboot(void) { logf_("Restarting the PC"); log_save(1); sync(); mount(0, MNT, 0, MS_REMOUNT | MS_RDONLY, 0); reboot(RB_AUTOBOOT); for (;;) sleep(1); }
void plat_restart(void) { log_save(1); sync(); _exit(42); }
static int plat_key(void) {                                             /* 27: Esc, 1: a key without a character (arrows and such also begin with 27) */
    char c = 0, x[16]; if (keyfd < 0 || read(keyfd, &c, 1) != 1) return 0;
    return c == 27 && read(keyfd, x, sizeof x) > 0 ? 1 : c;
}

/* ---- files: the same \UVIEW\... names as before, on the mounted drive ---- */
static int upath(char *o, const char *root, const CHAR16 *p) { size_t n = strlen(root); if (n > 200) return 0; memcpy(o, root, n); for (; *p && n < 398; p++) o[n++] = *p == '\\' ? '/' : (char)*p; o[n] = 0; return 1; }
static void dirsync(const char *p) { char d[400]; scpy(d, p, sizeof d); char *s = strrchr(d, '/'); if (s) *s = 0; int fd = open(d, O_RDONLY | O_DIRECTORY | O_CLOEXEC); if (fd >= 0) { fsync(fd); close(fd); } }
int file_read(EFI_FILE_HANDLE root, const CHAR16 *path, char **out, size_t *len) {
    char p[400]; struct stat st; if (!root || !upath(p, root, path)) return 0;
    int fd = open(p, O_RDONLY | O_CLOEXEC); if (fd < 0) return 0;
    char *b = !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size < 256 << 20 ? malloc((size_t)st.st_size + 1) : 0; size_t n = 0; ssize_t k;
    while (b && n < (size_t)st.st_size && (k = read(fd, b + n, (size_t)st.st_size - n)) > 0) n += (size_t)k;
    close(fd); if (!b || n != (size_t)st.st_size) { free(b); return 0; }
    b[n] = 0; *out = b; *len = n; return 1;
}
void file_delete(EFI_FILE_HANDLE root, const CHAR16 *path) { char p[400]; if (root && upath(p, root, path) && !unlink(p)) dirsync(p); }
void file_mkdir(EFI_FILE_HANDLE root, const CHAR16 *path) { char p[400]; if (root && upath(p, root, path) && !mkdir(p, 0755)) dirsync(p); }
int file_write(EFI_FILE_HANDLE root, const CHAR16 *path, const void *d, size_t n) {      /* whole or not at all, also when the power goes */
    char p[400], t[410]; if (!root || !upath(p, root, path)) return 0; snprintf(t, sizeof t, "%s.tmp", p);
    int fd = open(t, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644), e = 0; if (fd < 0) { logf_("%s: could not write (%s)", p, strerror(errno)); return 0; }
    size_t o = 0; ssize_t k; while (o < n && (k = write(fd, (const char *)d + o, MIN(n - o, 1u << 20))) > 0) { o += (size_t)k; plat_dog(); }
    if (o < n) e = k < 0 ? errno : ENOSPC; int ok = o == n && !fsync(fd); if (ok) ok = !rename(t, p);
    if (ok) ok = !fsync(fd);                                            /* FAT gives the new name a size of 0 until the file is flushed once more */
    if (!ok && !e) e = errno; if (close(fd)) ok = 0; if (!ok) { unlink(t); logf_("%s: could not write (%s)", p, strerror(e ? e : EIO)); } dirsync(p); return ok;
}
int file_move(EFI_FILE_HANDLE root, const CHAR16 *from, const CHAR16 *to) { char a[400], b[400]; if (!root || !upath(a, root, from) || !upath(b, root, to) || rename(a, b)) return 0; dirsync(b); return 1; }
uint64_t drive_room(EFI_FILE_HANDLE root) { struct statvfs v; return root && !statvfs(root, &v) ? (uint64_t)v.f_bavail * v.f_frsize : 0; }

/* ---- the drive we started from ---- */
static uint32_t crc(const uint8_t *p, size_t n) { uint32_t c = ~0u; while (n--) { c ^= *p++; for (int i = 0; i < 8; i++) c = c >> 1 ^ (0xEDB88320u & -(c & 1)); } return ~c; }
static long long sysnum(const char *f) { char b[32]; int fd = open(f, O_RDONLY | O_CLOEXEC); if (fd < 0) return -1; ssize_t n = read(fd, b, 31); close(fd); if (n <= 0) return -1; b[n] = 0; return atoll(b); }
static int find_boot(uint32_t want, long long start) {
    DIR *d = opendir("/sys/class/block"); struct dirent *e; int hit = 0; uint8_t s[512]; if (!d) return 0;
    while (!hit && (e = readdir(d))) {
        char p[400], l[400]; if (e->d_name[0] == '.' || !strncmp(e->d_name, "loop", 4) || !strncmp(e->d_name, "ram", 3) || strlen(e->d_name) > 30) continue;
        snprintf(p, sizeof p, "/sys/class/block/%s/start", e->d_name); long long at = sysnum(p); if (at >= 0 && start >= 0 && at != start) continue;
        snprintf(p, sizeof p, "/dev/%s", e->d_name); int fd = open(p, O_RDONLY | O_CLOEXEC); if (fd < 0) continue;
        int ok = pread(fd, s, 512, 0) == 512 && crc(s, 512) == want; close(fd); if (!ok) continue;
        scpy(boot_part, e->d_name, 32); scpy(boot_disk, e->d_name, 32); hit = 1;
        snprintf(p, sizeof p, "/sys/class/block/%s", e->d_name); ssize_t n = readlink(p, l, sizeof l - 1);
        if (at >= 0 && n > 0) { l[n] = 0; char *a = strrchr(l, '/'); if (a) { *a = 0; a = strrchr(l, '/'); if (a) scpy(boot_disk, a + 1, 32); } }
    }
    closedir(d); return hit;
}
static void drive(void) {
    char i[1024] = "", p[64]; int fd = open("/uvboot/info", O_RDONLY | O_CLOEXEC); if (fd >= 0) { ssize_t n = read(fd, i, 1023); i[n > 0 ? n : 0] = 0; close(fd); }
    const char *c = strstr(i, "vbr="), *s = strstr(i, "start="), *l = strstr(i, "loader=1"); via_loader = l != 0;
    const char *f = strstr(i, "path="); if (f) { size_t k = 0; for (f += 5; *f && *f != '\n' && k < 199; f++) loader_path[k++] = (CHAR16)*f; loader_path[k] = 0; }
    if (!c) { logf_("Not started from a UniFi Viewer drive"); return; }
    uint32_t want = (uint32_t)strtoul(c + 4, 0, 16); long long st = s ? atoll(s + 6) : -1; uint64_t t0 = now_ms();
    while (!find_boot(want, st) && now_ms() - t0 < 25000) usleep(100000);
    if (!boot_part[0]) { logf_("The drive it started from did not show up; nothing can be saved"); return; }
    mkdir(MNT, 0755); snprintf(p, sizeof p, "/dev/%s", boot_part);
    if (mount(p, MNT, "vfat", MS_NOATIME | MS_NODEV | MS_NOEXEC | MS_NOSUID, "flush,utf8,shortname=mixed") && mount(p, MNT, "vfat", MS_NOATIME, 0)) { logf_("The drive could not be opened (%d)", errno); return; }
    boot_root = MNT; logf_("Running from %s", boot_part);
}
static void crash(int s) { static const char *const m = "crash\n"; if (write(2, m, 6)) { } signal(s, SIG_DFL); raise(s); }
static void kernel_log(void) {                                          /* what the hardware said, for finding out what is wrong from afar */
    int n = klogctl(10, 0, 0); char *b = n > 0 ? malloc((size_t)n) : 0; if (!b) return; n = klogctl(3, b, n); if (n > 0) file_write(boot_root, UVDIR L"kernel.txt", b, (size_t)n); free(b);
}

int main(int argc, char **argv) {
    struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); epoch0 = (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000 - (int64_t)now_ms();
    signal(SIGPIPE, SIG_IGN); signal(SIGSEGV, crash); plat_epoll();
    if ((dogfd = open("/dev/watchdog", O_WRONLY | O_CLOEXEC)) >= 0) { int s = 60; ioctl(dogfd, WDIOC_SETTIMEOUT, &s); plat_dog(); }
    if ((keyfd = open("/dev/tty1", O_RDWR | O_NONBLOCK | O_NOCTTY | O_CLOEXEC)) >= 0) { struct termios t; if (!tcgetattr(keyfd, &t)) { cfmakeraw(&t); tcsetattr(keyfd, TCSANOW, &t); } ioctl(keyfd, KDSETMODE, KD_GRAPHICS); }
    logf_("UniFi Viewer " APP_VERSION " (Linux)%s", dogfd >= 0 ? ", watchdog on" : "");
    if (argc > 1 && strcmp(argv[1], "0")) logf_("The viewer stopped (%s) and was started again", argv[1]);
    drive(); file_mkdir(boot_root, L"\\UVIEW");
    char *rb; size_t rn; if (file_read(boot_root, UVDIR L"app\\rolledback.txt", &rb, &rn)) { free(rb); file_delete(boot_root, UVDIR L"app\\rolledback.txt"); logf_("The last update did not start; went back to the previous version"); }
    logf_("Starting: screen"); log_save(1);
    gfx_init(); draw_status();
    stage("Starting: random numbers"); rnd_init();
    stage("Starting: network"); net_init(); net_poll();
    stage("Starting: settings"); store_load();
    stage("Starting: security key"); tls_identity();
    stage("Starting: video"); char *gt; size_t gn, l = strlen(APP_VERSION); int bad = 0; char gs[32];
    if (file_read(boot_root, GUARD, &gt, &gn)) { if (!strncmp(gt, APP_VERSION " ", l + 1)) bad = atoi(gt + l + 1); free(gt); }
    if (bad >= 9) bad = 1;
    if (bad >= 2) { graphics_ok = 0; logf_("The last two starts did not finish, so this one does without the graphics chip"); }
    snprintf(gs, sizeof gs, APP_VERSION " %d", bad + 1); file_write(boot_root, GUARD, gs, strlen(gs)); guard = graphics_ok ? 1 : 2;
    plat_dog(); video_init(1);
    stage("Starting: saved cameras");
    if (S.adopted) { char *c; size_t n; if (store_load_configure(&c, &n)) { Json *j = json_parse(c, n); if (j) { video_configure(j); json_free(j); } free(c); } }
    run();
    return 0;
}
