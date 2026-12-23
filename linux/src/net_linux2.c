/* Listening and UDP for net.c, on Linux sockets. Included by net.c. */
struct Listener { int fd, tls; };
Listener *net_listen(int port, int tls) {
    if (!net_up) return 0;
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0), one = 1; struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port)};
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one); Listener *l = calloc(1, sizeof *l);
    if (!l || bind(fd, (struct sockaddr *)&a, sizeof a) || listen(fd, 16)) { logf_("Port %d could not be opened (%d)", port, errno); close(fd); free(l); return 0; }
    l->fd = fd; l->tls = tls; watch(fd); return l;
}
void listener_close(Listener *l) { close(l->fd); free(l); }
Conn *net_accept(Listener *l) {
    struct sockaddr_in a; socklen_t n = sizeof a; int fd = accept4(l->fd, (struct sockaddr *)&a, &n, SOCK_NONBLOCK | SOCK_CLOEXEC); if (fd < 0) return 0;
    Conn *c = calloc(1, sizeof *c); if (!c || !(c->t = tcp_wrap(fd))) { free(c); close(fd); return 0; }
    c->t->open = 1; memcpy(c->peer, &a.sin_addr, 4); if (l->tls) { c->tls = 2; conn_tls(c, 0); }
    return c;
}
static int ufd = -1;
int udp_open(int port, const uint8_t group[4]) {
    if (!net_up) return 0;
    ufd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0); int one = 1; struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port)};
    setsockopt(ufd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one); setsockopt(ufd, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
    if (bind(ufd, (struct sockaddr *)&a, sizeof a)) { close(ufd); ufd = -1; return 0; }
    struct ip_mreq m; memcpy(&m.imr_multiaddr, group, 4); memcpy(&m.imr_interface, my_ip, 4);
    if (setsockopt(ufd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &m, sizeof m)) logf_("Could not join the discovery multicast group");
    setsockopt(ufd, IPPROTO_IP, IP_MULTICAST_IF, &m.imr_interface, 4); watch(ufd); return 1;
}
void udp_close(void) { if (ufd >= 0) close(ufd); ufd = -1; }
int udp_recv(uint8_t *buf, size_t cap, uint8_t src[4], int *sport) {
    struct sockaddr_in a; socklen_t l = sizeof a; if (ufd < 0) return -1;
    ssize_t n = recvfrom(ufd, buf, cap, 0, (struct sockaddr *)&a, &l); if (n < 0) return -1;
    memcpy(src, &a.sin_addr, 4); *sport = ntohs(a.sin_port); return (int)n;
}
void udp_send(const void *d, size_t n, const uint8_t dst[4], int dport) {
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((uint16_t)dport)}; memcpy(&a.sin_addr, dst, 4);
    if (ufd >= 0) sendto(ufd, d, n, 0, (struct sockaddr *)&a, sizeof a);
}
void net_poll(void) { nic_check(); reap(); }
