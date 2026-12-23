/* The drive half of install.c, on Linux. Included by install.c. */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>
typedef struct { char dev[32], id[40], esp[32]; uint64_t bytes, room; uint32_t bs; int boot, removable, fd; } Drv;
static Drv dv[16]; static int ndv;
#define BSZ(d) (d)->bs
#define LASTB(d) ((d)->bytes / (d)->bs - 1)
static void CRC(const void *v, size_t n, UINT32 *o) { const uint8_t *p = v; uint32_t c = ~0u; while (n--) { c ^= *p++; for (int i = 0; i < 8; i++) c = c >> 1 ^ (0xEDB88320u & -(c & 1)); } *o = ~c; }
static int wr(Drv *d, uint64_t lba, const void *p, size_t n) { return pwrite(d->fd, p, n, (off_t)(lba * d->bs)) == (ssize_t)n; }

static long long num(const char *dev, const char *f) { char p[128], b[32]; snprintf(p, sizeof p, "/sys/class/block/%s/%s", dev, f); int fd = open(p, O_RDONLY | O_CLOEXEC); if (fd < 0) return -1; ssize_t n = read(fd, b, 31); close(fd); if (n <= 0) return -1; b[n] = 0; return atoll(b); }
static EFI_FILE_HANDLE open_root(const char *part) {                    /* one at a time */
    char p[48]; if (!strcmp(part, boot_part)) return boot_root;
    mkdir("/other", 0755); snprintf(p, sizeof p, "/dev/%s", part); return mount(p, "/other", "vfat", MS_NOATIME | MS_NODEV | MS_NOEXEC | MS_NOSUID, "utf8,shortname=mixed") ? 0 : "/other";
}
static void root_close(EFI_FILE_HANDLE r) { if (r && r != boot_root) { sync(); umount(r); } }
static int has(EFI_FILE_HANDLE r, const CHAR16 *p) { char s[300]; size_t n = strlen(r); memcpy(s, r, n); for (; *p && n < 298; p++) s[n++] = *p == '\\' ? '/' : (char)*p; s[n] = 0; return !access(s, F_OK); }
static int part_of(const char *part, const char *disk) { size_t n = strlen(disk); return !strncmp(part, disk, n) && part[n] && num(part, "partition") > 0; }
static uint64_t file_size(EFI_FILE_HANDLE r, const char *p) { char s[300]; struct stat st; snprintf(s, sizeof s, "%s%s", r, p); return stat(s, &st) ? 0 : (uint64_t)st.st_size; }
/* what an install could use there: the free space and what an earlier install of ours takes up now */
static uint64_t room_in(EFI_FILE_HANDLE r) { return drive_room(r) + file_size(r, "/UVIEW/app/current.efi") + file_size(r, "/UVIEW/app/previous.efi"); }
static uint64_t install_need(void) { return 2 * file_size(boot_root, "/UVIEW/app/current.efi") + (3u << 20); }      /* the next update has to fit beside this version */
static void scan(void) {
    DIR *d = opendir("/sys/block"); struct dirent *e; ndv = 0; if (!d) return;
    while ((e = readdir(d)) && ndv < 16) {
        const char *n = e->d_name; Drv *v = &dv[ndv]; memset(v, 0, sizeof *v); v->fd = -1;
        if (n[0] == '.' || strlen(n) > 30 || strstr(n, "boot") || strstr(n, "rpmb") || (strncmp(n, "sd", 2) && strncmp(n, "nvme", 4) && strncmp(n, "mmcblk", 6) && strncmp(n, "vd", 2))) continue;
        long long s = num(n, "size"), b = num(n, "queue/logical_block_size"); if (s <= 0 || b < 512 || num(n, "ro") == 1) continue;
        scpy(v->dev, n, 32); v->bytes = (uint64_t)s * 512; v->bs = (uint32_t)b; v->boot = !strcmp(n, boot_disk); v->removable = num(n, "removable") == 1;
        if (v->bytes < 64u << 20) continue;
        snprintf(v->id, 40, "%s-%lluGB", n, (unsigned long long)((v->bytes + 500000000) / 1000000000)); ndv++;
    }
    closedir(d);
    for (int i = 0; i < ndv; i++) {                                     /* a boot partition that is already there */
        char p[64]; snprintf(p, sizeof p, "/sys/block/%s", dv[i].dev); if (!(d = opendir(p))) continue;
        while ((e = readdir(d))) if (strlen(e->d_name) < 31 && part_of(e->d_name, dv[i].dev)) { EFI_FILE_HANDLE r = open_root(e->d_name); if (r) { uint64_t m = has(r, L"\\EFI") ? room_in(r) : 0; if (m && m > dv[i].room) { scpy(dv[i].esp, e->d_name, 32); dv[i].room = m; } root_close(r); } }
        closedir(d);
    }
}
int install_is_internal(void) { return boot_disk[0] && num(boot_disk, "removable") == 0; }
void install_list(Buf *b) {
    scan(); buf_str(b, "{\"drives\":[");
    for (int i = 0; i < ndv; i++) { if (i) buf_str(b, ","); buf_fmt(b, "{\"id\":\"%s\",\"gb\":%.1f,\"running\":%s,\"alongside\":%s,\"removable\":%s,\"room\":%d,\"need\":%d}", dv[i].id, (double)dv[i].bytes / 1e9, dv[i].boot ? "true" : "false", dv[i].esp[0] && dv[i].room >= install_need() ? "true" : "false", dv[i].removable ? "true" : "false", (int)(dv[i].room >> 20), (int)(install_need() >> 20)); }
    buf_str(b, "]}");
}
static int drive_open(Drv *d) { char p[48]; snprintf(p, sizeof p, "/dev/%s", d->dev); d->fd = open(p, O_RDWR | O_EXCL | O_CLOEXEC); if (d->fd < 0) logf_("%s could not be opened for writing (%d)", d->dev, errno); return d->fd >= 0; }
static int drive_done(Drv *d, char part[32]) {
    int ok = !fsync(d->fd), r = -1; for (int i = 0; i < 20 && (r = ioctl(d->fd, BLKRRPART)); i++) usleep(100000);
    if (close(d->fd)) ok = 0; d->fd = -1; if (r) { logf_("The new partition was not picked up (%d)", errno); return 0; }
    snprintf(part, 32, "%.26s%s1", d->dev, d->dev[strlen(d->dev) - 1] >= '0' && d->dev[strlen(d->dev) - 1] <= '9' ? "p" : "");
    char p[48]; snprintf(p, sizeof p, "/dev/%s", part); for (int i = 0; i < 50 && access(p, F_OK); i++) usleep(100000);
    return ok;
}
/* the firmware's name for a partition */
static int hd_node(Drv *d, const char *part, uint8_t o[42]) {
    long long n = num(part, "partition"), st = num(part, "start"), sz = num(part, "size"); uint8_t h[512], e[128]; char p[48]; uint32_t m = d->bs / 512;
    if (n < 1 || st < 0 || sz < 0) return 0;
    snprintf(p, sizeof p, "/dev/%s", d->dev); int fd = open(p, O_RDONLY | O_CLOEXEC); if (fd < 0) return 0;
    uint32_t v = (uint32_t)n; uint64_t a = (uint64_t)st / m, l = (uint64_t)sz / m, t; uint32_t es; memset(o, 0, 42); o[0] = 4; o[1] = 1; o[2] = 42; memcpy(o + 4, &v, 4); memcpy(o + 8, &a, 8); memcpy(o + 16, &l, 8);
    int ok = pread(fd, h, 512, d->bs) == 512;
    if (ok && !memcmp(h, "EFI PART", 8)) { memcpy(&t, h + 72, 8); memcpy(&es, h + 84, 4); ok = es >= 128 && pread(fd, e, 128, (off_t)(t * d->bs + (uint64_t)(v - 1) * es)) == 128; memcpy(o + 24, e + 16, 16); o[40] = 2; o[41] = 2; }
    else { ok = pread(fd, h, 512, 0) == 512; memcpy(o + 24, h + 440, 4); o[40] = 1; o[41] = 1; }
    close(fd); return ok;
}
static int var_path(char *o, const CHAR16 *n) { int k = snprintf(o, 128, "/sys/firmware/efi/efivars/"); while (*n && k < 80) o[k++] = (char)*n++; snprintf(o + k, (size_t)(128 - k), "-8be4df61-93ca-11d2-aa0d-00e098032b8c"); return 1; }
static int var_get(const CHAR16 *n, void *v, size_t *l) {
    char p[128]; static uint8_t t[4096]; var_path(p, n); int fd = open(p, O_RDONLY | O_CLOEXEC); if (fd < 0) return errno == ENOENT ? 0 : -1;
    ssize_t k = read(fd, t, sizeof t); close(fd); if (k < 4 || (size_t)k - 4 > *l) return -1; *l = (size_t)k - 4; memcpy(v, t + 4, *l); return 1;
}
static int var_set(const CHAR16 *n, const void *v, size_t l) {
    char p[128]; static uint8_t t[4096]; if (l > sizeof t - 4) return 0; if (access("/sys/firmware/efi/efivars", F_OK)) return 0; var_path(p, n); t[0] = 7; t[1] = t[2] = t[3] = 0; memcpy(t + 4, v, l);
    int fd = open(p, O_WRONLY | O_CREAT | O_CLOEXEC, 0644), ok; if (fd < 0) { logf_("Boot entry: %d", errno); return 0; } ok = write(fd, t, l + 4) == (ssize_t)l + 4; close(fd); return ok;
}
