/* UniFi Viewer: shared declarations. The same sources also build for a small Linux (UV_LINUX, see ../../linux).
 * For UEFI there is no OS underneath; everything on the
 * main CPU is polled from one loop, and only video decoding runs on the other CPUs. */
#pragma once
#ifndef UV_LINUX
#include <efi.h>
#endif
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <stdio.h>
#ifdef UV_LINUX
#include "../../linux/src/plat.h"
#define IS_LINUX 1
#else
#define IS_LINUX 0
#include "../libc/libc_port.h"
#define gfx_present() ((void)0)
#endif

#ifndef APP_VERSION
#define APP_VERSION "0.1.0"
#endif
#define UVDIR L"\\UVIEW\\"
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))

/* ---- main.c ---- */
#ifndef UV_LINUX
extern EFI_SYSTEM_TABLE *ST;
extern EFI_BOOT_SERVICES *BS;
extern EFI_RUNTIME_SERVICES *RS;
extern EFI_HANDLE IMG, boot_dev;
EFI_FILE_HANDLE open_root(EFI_HANDLE dev);
#endif
extern EFI_FILE_HANDLE boot_root;
extern int via_loader; extern CHAR16 loader_path[200];                 /* the file that started us, "" if not known */
uint64_t now_ms(void);            /* since start */
uint64_t epoch_ms(void);          /* wall clock */
void epoch_set(uint64_t ms);
void logf_(const char *f, ...);
const char *log_line(int back);   /* 0 = newest */
void reboot_in(int ms);
void log_save(int now);                                                 /* \UVIEW\log.txt on the boot drive */
void stage(const char *what);                                          /* shown on screen while starting */
void factory_reset(void);
int file_read(EFI_FILE_HANDLE root, const CHAR16 *path, char **out, size_t *len);   /* NUL-terminated, free() */
int file_write(EFI_FILE_HANDLE root, const CHAR16 *path, const void *data, size_t len);
void file_delete(EFI_FILE_HANDLE root, const CHAR16 *path);
void file_mkdir(EFI_FILE_HANDLE root, const CHAR16 *path);

/* ---- util.c ---- */
typedef struct { char *p; size_t n, cap; int oom; } Buf;
int buf_add(Buf *b, const void *d, size_t n);
void buf_str(Buf *b, const char *s);
void buf_fmt(Buf *b, const char *f, ...);
void buf_json(Buf *b, const char *s);                                   /* quoted + escaped */
void buf_free(Buf *b);
typedef struct Json Json;
struct Json { char type; /* o a s n t f z */ char *key, *str; double num; Json *child, *next; const char *raw; size_t rawlen; };
Json *json_parse(const char *s, size_t n);
void json_free(Json *j);
Json *json_get(const Json *o, const char *key);
const char *json_str(const Json *o, const char *key, const char *def);
double json_num(const Json *o, const char *key, double def);
int json_bool(const Json *o, const char *key, int def);
void hex_enc(const void *d, size_t n, char *out);
size_t hex_dec(const char *s, void *out, size_t cap);
void b64_enc(const void *d, size_t n, char *out);
size_t b64_dec(const char *s, size_t n, char *out, size_t cap);
int inflate_zlib(const uint8_t *in, size_t n, Buf *out, size_t max);
void rnd(void *out, size_t n);
void rnd_init(void);
void uuid_new(char out[37]);
void scpy(char *d, const char *s, size_t cap);
int parse_ip(const char *s, uint8_t ip[4], int *port);                 /* "1.2.3.4[:port]" */

/* ---- net.c ---- */
extern uint8_t my_ip[4], my_mac[6];
extern int net_up;
void net_init(void);
void net_poll(void);
int net_cable(void);
enum { C_CONNECTING, C_OPEN, C_CLOSED };
enum { DIAL_TLS = 1, DIAL_TLS13 = 2 };                  /* the tls argument when dialling */
typedef struct Conn Conn;
Conn *conn_dial(const uint8_t ip[4], int port, int tls, const char *pin, char *seen_pin);
int conn_state(Conn *c);
const char *conn_err(Conn *c);
void conn_poll(Conn *c);
char *conn_in(Conn *c, size_t *n);
void conn_consume(Conn *c, size_t n);
void conn_send(Conn *c, const void *d, size_t n);
int conn_drained(Conn *c);
void conn_close(Conn *c);                                               /* graceful, frees */
void conn_abort(Conn *c);
const uint8_t *conn_peer(Conn *c);
typedef struct Listener Listener;
Listener *net_listen(int port, int tls);
Conn *net_accept(Listener *l);
void listener_close(Listener *l);
void tls_identity(void);                                                /* key + certificate from the store */
int udp_open(int port, const uint8_t group[4]);
void udp_close(void);
int udp_recv(uint8_t *buf, size_t cap, uint8_t src[4], int *sport);     /* bytes, or -1 */
void udp_send(const void *d, size_t n, const uint8_t dst[4], int dport);

/* ---- tls13.c ---- */
typedef struct { Buf in, out; int up, closed, suite; char err[80]; } T13pub;     /* in: decrypted, out: to put on the wire */
T13pub *t13_new(void);
int t13_feed(T13pub *t, const void *d, size_t n);
int t13_send(T13pub *t, const void *d, size_t n);                       /* once up */
void t13_free(T13pub *t);

/* WebSocket client on a Conn */
typedef struct { Conn *c; int up; Buf msg; uint64_t last_rx, last_ping, t0; char err[96]; } Ws;
int ws_dial(Ws *w, const uint8_t ip[4], int port, int tls, const char *path, const char *hosthdr, const char *headers, const char *pin, char *seen);
int ws_poll(Ws *w, uint8_t **msg, size_t *n);                           /* 1 message, 0 nothing, -1 closed */
void ws_send(Ws *w, const void *d, size_t n);
void ws_close(Ws *w);

/* ---- store.c ---- */
typedef struct {
    char mac[13], anonymous_id[37], player_id[37], username[64], password[128], token[512], protocol[8], nvr[64],
        console_id[64], fingerprint[65], stream_protocol[8], name[96], last_update_id[64], hosts[8][80], adopted_from[16];
    int nhosts, rotated, adopted, stream_port, volume;
    char *preferences;                                                  /* raw JSON */
    char pin[8], web_pass[112], quality[8], decode[8]; int show_names;                            /* our own settings */
    char protect_version[16];                                           /* the Viewport firmware we tell Protect we run; never our own version */
    char key_hex[1400];                                                 /* p q dp dq iq, 128 bytes each */
    char hw[13]; uint32_t gen;
} Store;
extern Store S;
extern const char *store_from;                                          /* where the state came from at boot */
void store_load(void);
void store_new_pin(void);
void store_save(void);
void store_reset(void);
int store_creds_ok(const char *u, const char *p);
void store_rotate(const char *u, const char *p);
void store_save_configure(const char *raw, size_t n);
int store_load_configure(char **out, size_t *n);
void store_info(Buf *b);
void store_copy_to(EFI_FILE_HANDLE root);

/* ---- protect.c ---- */
void protect_poll(void);
void protect_kick(void);
void protect_fw_push(const char *uri);                                  /* Protect wants us to install this firmware */
int protect_connected(void);
const char *protect_err(void);
const char *protect_host(void);                                         /* the console address in use */
int protect_request(const char *action, const char *body, void (*cb)(void *arg, int ok, Json *body, const char *err), void *arg);
void protect_cancel(void *arg);

/* ---- video.c ---- */
#define MAXSLOT 16
#define MAXSLOTCAM 32
typedef struct { char id[64], name[96]; int h265, nch; struct { int id, w, h; } ch[4]; int off; } Cam;
typedef struct { int cams[MAXSLOTCAM], ncam; int cycle_s; } Slot;
void video_init(int cores);                                              /* 0: decode on the main CPU only */
void video_configure(Json *configure);                                  /* cameras + liveview */
void video_stop(void);
void video_poll(void);                                                  /* network side */
int video_draw(int force);                                              /* tiles; 0 when there are no cameras */
void video_status(Buf *b);
int video_slots(void);
int video_healthy(void);
extern int ncpu_video;

/* ---- gfx.c ---- */
extern int SW, SH;
extern uint32_t *fb;                                                    /* back buffer, 0x00RRGGBB */
void gfx_init(void);
int gfx_check(void);
int gfx_displays(void);
void gfx_reset(void);

/* ---- gpu.c ---- */
void gpu_report(void);
int gpu_drivers(void);
void gpu_ok(void);
void gpu_copy_to(EFI_FILE_HANDLE root);

/* ---- gfx.c ---- */
void gfx_rect(int x, int y, int w, int h, uint32_t c);
int gfx_text(int x, int y, int px, uint32_t c, const char *s);          /* y = baseline; returns width */
int gfx_text_w(int px, const char *s);
void gfx_flush(int x, int y, int w, int h);

/* ---- web.c, install.c ---- */
void web_poll(void);
const char *web_code(const char **what);                                /* a code to show on the screen now, or 0 */
void web_password_reset(void);                                          /* from the PC's own keyboard */
void install_list(Buf *b);
int install_run(const char *id, int erase, const char *confirm, char *msg, size_t cap);
int update_back(char *msg, size_t cap);                                  /* the version before this one */
int update_apply(const char *data, size_t n, char *msg, size_t cap);
void update_confirm(void);
void update_restart_ok(void);                                              /* a deliberate restart: don't count it against a new version */
int install_is_internal(void);
