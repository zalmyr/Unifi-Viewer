/* The TCP, UDP and network card half of net.c, on Linux sockets. Included by net.c. */
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <sys/epoll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

uint8_t my_ip[4], my_mac[6];
int net_up;
typedef struct { char name[16]; uint8_t mac[6]; pid_t dhcp; int carrier; } Nic;
static Nic nics[8]; static int nnic, nic = -1;

static int sysint(const char *n, const char *f, int def) { char p[96], b[16]; snprintf(p, sizeof p, "/sys/class/net/%s/%s", n, f); int fd = open(p, O_RDONLY | O_CLOEXEC); if (fd < 0) return def; int k = (int)read(fd, b, 15); close(fd); if (k <= 0) return def; b[k] = 0; return atoi(b); }
static int nic_ioctl(const char *n, unsigned long req, struct ifreq *r) { int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0); scpy(r->ifr_name, n, IFNAMSIZ); int k = ioctl(s, req, r); close(s); return k; }
static void nic_updown(const char *n, int up) { struct ifreq r; memset(&r, 0, sizeof r); if (nic_ioctl(n, SIOCGIFFLAGS, &r)) return; if (up) r.ifr_flags |= IFF_UP; else r.ifr_flags &= ~IFF_UP; nic_ioctl(n, SIOCSIFFLAGS, &r); }
static void nic_find(void) {
    DIR *d = opendir("/sys/class/net"); struct dirent *e; if (!d) return;
    while ((e = readdir(d)) && nnic < 8) {
        char p[300]; int have = 0; snprintf(p, sizeof p, "/sys/class/net/%s/device", e->d_name);
        if (e->d_name[0] == '.' || strlen(e->d_name) > 15 || access(p, F_OK)) continue;             /* real cards only */
        snprintf(p, sizeof p, "/sys/class/net/%s/wireless", e->d_name); if (!access(p, F_OK)) continue;
        for (int i = 0; i < nnic; i++) have |= !strcmp(nics[i].name, e->d_name);
        if (have) continue;
        Nic *n = &nics[nnic]; memset(n, 0, sizeof *n); scpy(n->name, e->d_name, 16);
        struct ifreq r; memset(&r, 0, sizeof r); if (nic_ioctl(n->name, SIOCGIFHWADDR, &r)) continue;
        memcpy(n->mac, r.ifr_hwaddr.sa_data, 6);
        /* its own address, from before we changed it, if this program was restarted */
        snprintf(p, sizeof p, "/run/mac.%s", n->name); int f = open(p, O_RDONLY | O_CLOEXEC); if (f >= 0) { if (read(f, n->mac, 6) != 6) memcpy(n->mac, r.ifr_hwaddr.sa_data, 6); close(f); }
        else if ((f = open(p, O_WRONLY | O_CREAT | O_CLOEXEC, 0600)) >= 0) { if (write(f, n->mac, 6) != 6) unlink(p); close(f); }
        nic_updown(n->name, 1); nnic++;
        logf_("Network card %s, %02x:%02x:%02x:%02x:%02x:%02x", n->name, n->mac[0], n->mac[1], n->mac[2], n->mac[3], n->mac[4], n->mac[5]);
    }
    closedir(d);
}
int net_cable(void) { int r = 0; for (int i = 0; i < nnic; i++) r |= sysint(nics[i].name, "carrier", 0) == 1; return r || !nnic; }
void net_init(void) {
    for (int i = 0; i < 100 && !nnic; i++) { nic_find(); if (!nnic) usleep(100000); }
    if (!nnic) { logf_("No network card found"); return; }
    int best = 0; for (int i = 1; i < nnic; i++) if (memcmp(nics[i].name, "eth", 3) == 0 && strcmp(nics[i].name, nics[best].name) < 0) best = i;
    for (int i = 0; i < 40 && !net_cable(); i++) usleep(100000);        /* the card that has the cable is the one that counts */
    for (int i = 0; i < nnic; i++) if (sysint(nics[i].name, "carrier", 0) == 1) { best = i; break; }
    memcpy(my_mac, nics[best].mac, 6);
}
/* The network sees the same Ubiquiti address that Protect is told, as with the real thing. */
static void nic_mac(Nic *n, int which) {
    char p[96], l[256]; snprintf(p, sizeof p, "/sys/class/net/%s/device/driver", n->name); ssize_t k = readlink(p, l, sizeof l - 1);
    if (k > 0 && (l[k] = 0, strstr(l, "hv_netvsc") || strstr(l, "vmxnet3"))) return;    /* Hyper-V and VMware drop traffic from an address they did not hand out */
    uint8_t m[6]; struct ifreq r; memset(&r, 0, sizeof r); if (hex_dec(S.mac, m, 6) != 6) return;
    if (which) m[3] ^= (uint8_t)(which << 4);                           /* a second card must not have the same one */
    nic_updown(n->name, 0); r.ifr_hwaddr.sa_family = 1; memcpy(r.ifr_hwaddr.sa_data, m, 6);
    if (nic_ioctl(n->name, SIOCSIFHWADDR, &r)) logf_("%s keeps its own MAC address (%d)", n->name, errno);
    nic_updown(n->name, 1);
}
static void dhcp_start(Nic *n) {
    n->dhcp = fork(); if (n->dhcp) return;
    sigset_t s; sigemptyset(&s); sigprocmask(SIG_SETMASK, &s, 0); setpgid(0, 0);
    int z = open("/dev/null", O_RDWR); dup2(z, 0); dup2(z, 1); dup2(z, 2);
    execl("/bin/busybox", "udhcpc", "-f", "-i", n->name, "-s", "/etc/udhcpc.sh", "-t", "4", "-T", "2", "-A", "4", "-x", "hostname:UP-Viewport", (char *)0); _exit(127);
}
static void nic_check(void) {
    static uint64_t next, scan; static int started;
    if (now_ms() < next) return;
    next = now_ms() + 250;
    if (now_ms() > scan) { int k = nnic; scan = now_ms() + 5000; nic_find(); if (started && nnic > k) started = 0; }
    if (!S.mac[0]) return;                                              /* not before we know who we are */
    int first = -1; for (int i = 0; i < nnic; i++) if (!memcmp(nics[i].mac, my_mac, 6)) first = i;
    if (!started) { started = 1; for (int i = 0, k = 1; i < nnic; i++) if (!nics[i].dhcp) { nic_mac(&nics[i], i == first ? 0 : k++); nics[i].carrier = -1; dhcp_start(&nics[i]); } }
    int st; pid_t p; while ((p = waitpid(-1, &st, WNOHANG)) > 0) for (int i = 0; i < nnic; i++) if (nics[i].dhcp == p) { logf_("The address client for %s stopped (%x)", nics[i].name, st); nics[i].dhcp = 0; started = 0; }
    for (int i = 0; i < nnic; i++) {                                    /* plugged in again, maybe somewhere else: ask afresh */
        int c = sysint(nics[i].name, "carrier", 0) == 1;
        if (c != nics[i].carrier) { if (nics[i].carrier >= 0) logf_("%s: cable %s", nics[i].name, c ? "plugged in" : "unplugged"); if (c && !nics[i].carrier && nics[i].dhcp > 0) { kill(nics[i].dhcp, SIGUSR2); usleep(20000); kill(nics[i].dhcp, SIGUSR1); } nics[i].carrier = c; }
    }
    int found = -1; struct ifaddrs *l = 0; uint8_t ip[4] = {0};
    if (!getifaddrs(&l)) for (struct ifaddrs *a = l; a; a = a->ifa_next) if (a->ifa_addr && a->ifa_addr->sa_family == AF_INET)
        for (int i = 0; i < nnic; i++) if (!strcmp(nics[i].name, a->ifa_name) && nics[i].carrier == 1 && (found < 0 || i == nic)) { found = i; memcpy(ip, &((struct sockaddr_in *)a->ifa_addr)->sin_addr, 4); }
    if (l) freeifaddrs(l);
    if (found >= 0) { nic = found; if (memcmp(ip, my_ip, 4)) { memcpy(my_ip, ip, 4); logf_("Network address %d.%d.%d.%d on %s", ip[0], ip[1], ip[2], ip[3], nics[nic].name); } }
    net_up = found >= 0;
}

/* ---- TCP ---- */
#define RXSZ 262144
#define TCODE(t) ((t)->code)
typedef struct { int fd; uint8_t *rx; size_t rn, ro; int wbusy, open, dead, code; uint64_t until; } Tcp;
static void watch(int fd) { struct epoll_event e = {.events = EPOLLIN, .data.fd = fd}; epoll_ctl(plat_epoll(), EPOLL_CTL_ADD, fd, &e); }
static void tcp_dead(Tcp *t, int code) { if (t->dead) return; t->dead = 1; t->code = code; epoll_ctl(plat_epoll(), EPOLL_CTL_DEL, t->fd, 0); }
static Tcp *tcp_wrap(int fd) {
    Tcp *t = calloc(1, sizeof *t); int one = 1, idle = 30, iv = 10, n = 4;
    if (!t || !(t->rx = malloc(RXSZ))) { free(t); return 0; }
    t->fd = fd; watch(fd); setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one); setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof one);
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof idle); setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &iv, sizeof iv); setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &n, sizeof n);
    return t;
}
static void tcp_free(Tcp *t) { close(t->fd); free(t->rx); free(t); }
static void tcp_close(Tcp *t) { tcp_free(t); }                          /* the kernel finishes sending by itself */
static Tcp *tcp_dial(const uint8_t ip[4], int port) {
    if (!net_up) return 0;
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0); if (fd < 0) return 0;
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port)}; memcpy(&a.sin_addr, ip, 4);
    int r = connect(fd, (struct sockaddr *)&a, sizeof a), e = errno; Tcp *t = tcp_wrap(fd); if (!t) { close(fd); return 0; }
    t->until = now_ms() + 8000; if (r && e != EINPROGRESS) tcp_dead(t, e);
    return t;
}
static void tcp_poll(Tcp *t) {
    if (t->dead) return;
    if (!t->open) {
        int e = 0; socklen_t l = sizeof e; struct sockaddr_in p; socklen_t pl = sizeof p;
        getsockopt(t->fd, SOL_SOCKET, SO_ERROR, &e, &l); if (e) { tcp_dead(t, e); return; }
        if (getpeername(t->fd, (struct sockaddr *)&p, &pl)) { if (now_ms() > t->until) tcp_dead(t, ETIMEDOUT); return; }
        t->open = 1;
    }
    if (t->ro == t->rn) {
        t->ro = t->rn = 0; ssize_t n = recv(t->fd, t->rx, RXSZ, 0);
        if (n > 0) t->rn = (size_t)n; else if (!n) tcp_dead(t, 0); else if (errno != EAGAIN && errno != EINTR) tcp_dead(t, errno);
    }
}
static size_t tcp_write(Tcp *t, const void *d, size_t n) {
    if (t->dead || !t->open || !n) return 0;
    ssize_t k = send(t->fd, d, n, MSG_NOSIGNAL); if (k >= 0) return (size_t)k;
    if (errno != EAGAIN && errno != EINTR && t->ro == t->rn) tcp_dead(t, errno);
    return 0;
}
static void reap(void) { }
