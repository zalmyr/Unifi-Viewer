/* Runs src/tls13.c on this machine: tls13_test PORT [bytes per feed]. Sends a GET, prints what came back. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
typedef struct { char *p; size_t n, cap; int oom; } Buf;
static int buf_add(Buf *b, const void *d, size_t n) { if (b->n + n + 1 > b->cap) { b->cap = (b->n + n) * 2 + 64; b->p = realloc(b->p, b->cap); } memcpy(b->p + b->n, d, n); b->n += n; b->p[b->n] = 0; return 1; }
static void buf_free(Buf *b) { free(b->p); memset(b, 0, sizeof *b); }
static void scpy(char *d, const char *s, size_t c) { snprintf(d, c, "%s", s); }
static void rnd(void *p, size_t n) { if (getrandom(p, n, 0) != (ssize_t)n) abort(); }
typedef struct { Buf in, out; int up, closed, suite; char err[80]; } T13pub;
#define T13_TEST
#include "../src/tls13.c"
int main(int c, char **v) {
    int s = socket(AF_INET, SOCK_STREAM, 0), step = c > 2 ? atoi(v[2]) : 65536, sent = 0; struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(atoi(v[1])), .sin_addr.s_addr = htonl(0x7F000001)};
    struct timeval tv = {3, 0}; setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    if (connect(s, (void *)&a, sizeof a)) { puts("no server"); return 2; }
    T13pub *t = t13_new(); static uint8_t b[65536]; size_t total = 0; unsigned sum = 0;
    for (;;) {
        if (t->up && !sent) { sent = 1; t13_send(t, "GET /big HTTP/1.0\r\n\r\n", 21); }
        if (t->out.n) { if (write(s, t->out.p, t->out.n) < 0) break; t->out.n = 0; }
        for (size_t i = 0; i < t->in.n; i++) sum = sum * 31 + (uint8_t)t->in.p[i];
        total += t->in.n; t->in.n = 0;
        if (t->closed) break;
        ssize_t n = read(s, b, step); if (n <= 0) break; t13_feed(t, b, n);
    }
    printf("up %d suite %04x received %zu checksum %08x end: %s\n", t->up, t->suite, total, sum, t->err[0] ? t->err : "socket closed"); int ok = t->up && total > 0; t13_free(t); return !ok;
}
