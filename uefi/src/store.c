/* What has to survive power cuts, updates, rebuilds and reinstalls: device identity and adoption.
 * Three copies: \UVIEW\state\state.json, its .bak, and a variable in the PC's own firmware memory.
 * Release files never contain \UVIEW\state, so copying a new build over the stick keeps it; if the
 * stick is wiped or replaced, the firmware copy brings the same adopted device back. The copy with the
 * highest generation wins, so a deliberate "forget" is not undone by an older copy. */
#include "uv.h"
#define SDIR UVDIR L"state\\"
Store S; const char *store_from = "new";
#ifdef UV_LINUX
/* That variable can only be reached before Linux starts, so linux/src/stub.c hands it over in memory, and copies newer settings into it at the next start. */
static int nv_get(char **o, size_t *n) { return file_read("/uvboot", L"\\nv.json", o, n); }
static void nv_set(const char *d, size_t n) { }
#else
static EFI_GUID G_UV = {0x7c1f3f0a, 0x5d3e, 0x4b53, {0x9a, 0x61, 0x5e, 0x0d, 0x27, 0xb4, 0x88, 0x11}};
static CHAR16 VAR[] = L"UnifiViewerState";
static int nv_get(char **o, size_t *n) {
    UINTN sz = 0; if (RS->GetVariable(VAR, &G_UV, 0, &sz, 0) != EFI_BUFFER_TOO_SMALL || !(*o = malloc(sz + 1))) return 0;
    if (RS->GetVariable(VAR, &G_UV, 0, &sz, *o) != EFI_SUCCESS) return 0;
    *n = sz; (*o)[sz] = 0; return 1;
}
static char *last_nv;                                                  /* don't wear the flash with identical writes */
static void nv_set(const char *d, size_t n) {
    if (last_nv && !strcmp(last_nv, d)) return;
    EFI_STATUS st = RS->SetVariable(VAR, &G_UV, EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS, n, (void *)d);
    if (st != EFI_SUCCESS) logf_("The firmware refused the backup copy of the settings (%x)", (unsigned)st);
    free(last_nv); if ((last_nv = malloc(n + 1))) memcpy(last_nv, d, n + 1);
}
#endif

static void defaults(void) {
    char *k = S.preferences; free(k);
    memset(&S, 0, sizeof S);
    scpy(S.username, "ubnt", 64); scpy(S.password, "ubnt", 128); scpy(S.protocol, "wss", 8); scpy(S.nvr, "UNKNOWN", 64);
    scpy(S.stream_protocol, "wss", 8); S.stream_port = 7446; S.volume = 50; scpy(S.name, "UP Viewport", 96);
    scpy(S.quality, "auto", 8); scpy(S.decode, "auto", 8); S.show_names = 1; scpy(S.protect_version, "1.4.34", 16);
}
static void mac_from_hw(void) {                                        /* same PC -> same device, even with nothing saved */
    uint8_t m[6] = {0x74, 0x83, 0xC2};
    if (my_mac[0] | my_mac[1] | my_mac[2] | my_mac[3] | my_mac[4] | my_mac[5]) memcpy(m + 3, my_mac + 3, 3); else rnd(m + 3, 3);
    hex_enc(m, 6, S.mac); for (char *p = S.mac; *p; p++) if (*p >= 'a') *p -= 32;
}
void store_new_pin(void) { uint32_t r; rnd(&r, 4); snprintf(S.pin, 8, "%06u", r % 1000000); }
static void fresh_identity(void) { uuid_new(S.anonymous_id); uuid_new(S.player_id); store_new_pin(); }

#define STRS(X) X(mac) X(anonymous_id) X(player_id) X(username) X(password) X(token) X(protocol) X(nvr) X(console_id) X(fingerprint) X(stream_protocol) X(name) X(last_update_id) X(adopted_from) X(pin) X(web_pass) X(quality) X(decode) X(protect_version) X(key_hex) X(hw)
#define NUMS(X) X(rotated) X(adopted) X(stream_port) X(volume) X(show_names) X(gen)
static int load(const char *t, size_t n) {
    Json *j = json_parse(t, n);
    if (!j || strlen(json_str(j, "mac", "")) != 12) { json_free(j); return 0; }
    defaults();
#define X(f) scpy(S.f, json_str(j, #f, S.f), sizeof S.f);
    STRS(X)
#undef X
#define X(f) S.f = (__typeof__(S.f))json_num(j, #f, S.f);
    NUMS(X)
#undef X
    Json *h = json_get(j, "hosts");
    if (h && h->type == 'a') for (Json *e = h->child; e && S.nhosts < 8; e = e->next) if (e->type == 's') scpy(S.hosts[S.nhosts++], e->str, 80);
    Json *p = json_get(j, "preferences");
    if (p && p->type == 'o' && (S.preferences = malloc(p->rawlen + 1))) { memcpy(S.preferences, p->raw, p->rawlen); S.preferences[p->rawlen] = 0; }
    json_free(j);
    return 1;
}
static void dump(Buf *b, int prefs) {
    buf_str(b, "{");
#define X(f) buf_str(b, "\"" #f "\":"); buf_json(b, S.f); buf_str(b, ",\n");
    STRS(X)
#undef X
#define X(f) buf_fmt(b, "\"" #f "\":%d,\n", (int)S.f);
    NUMS(X)
#undef X
    buf_str(b, "\"hosts\":[");
    for (int i = 0; i < S.nhosts; i++) { if (i) buf_str(b, ","); buf_json(b, S.hosts[i]); }
    buf_str(b, "]");
    if (prefs && S.preferences) { buf_str(b, ",\n\"preferences\":"); buf_str(b, S.preferences); }
    buf_str(b, "}\n");
}
static int gen_of(const char *t, size_t n, char hw[13]) { Json *j = json_parse(t, n); int g = j && strlen(json_str(j, "mac", "")) == 12 ? (int)json_num(j, "gen", 0) : -1; scpy(hw, json_str(j, "hw", ""), 13); json_free(j); return g; }

void store_save(void) {
    S.gen++;
    Buf b = {0}; dump(&b, 1);
    if (!b.oom) {
        file_mkdir(boot_root, UVDIR L"state");
        char *old; size_t on;
        if (file_read(boot_root, SDIR L"state.json", &old, &on)) { char hw[13]; if (gen_of(old, on, hw) >= 0) file_write(boot_root, SDIR L"state.bak", old, on); free(old); }
        if (!file_write(boot_root, SDIR L"state.json", b.p, b.n)) logf_("Could not save the settings to the drive");
    }
    buf_free(&b); dump(&b, 0);
    if (!b.oom) nv_set(b.p, b.n);
    buf_free(&b);
}
void store_load(void) {
    char *t[3] = {0}; size_t n[3] = {0}; int g[3] = {-1, -1, -1}; char hw[3][13] = {{0}}, me[13]; hex_enc(my_mac, 6, me);
    static const char *nm[3] = {"drive", "drive backup", "firmware memory"};
    file_read(boot_root, SDIR L"state.json", &t[0], &n[0]);
    file_read(boot_root, SDIR L"state.bak", &t[1], &n[1]);
    nv_get(&t[2], &n[2]);
    int best = -1;
    for (int i = 0; i < 3; i++) if (t[i]) g[i] = gen_of(t[i], n[i], hw[i]);
    /* a stick that came from another PC must not replace this PC's own identity */
    int own = g[2] >= 0;
    for (int i = 0; i < 3; i++) if (g[i] >= 0 && !(own && i < 2 && hw[i][0] && strcmp(hw[i], me)) && (best < 0 || g[i] > g[best])) best = i;
    if (best >= 0 && load(t[best], n[best])) {
        store_from = nm[best];
        if (best || strcmp(S.hw, me) || g[2] != g[0]) { scpy(S.hw, me, 13); store_save(); }
    } else { defaults(); mac_from_hw(); fresh_identity(); scpy(S.hw, me, 13); store_save(); }
    for (int i = 0; i < 3; i++) free(t[i]);
    logf_("Settings loaded from: %s (%s)", store_from, S.adopted ? "adopted" : "not adopted");
}
void store_reset(void) {                                               /* keeps who we are, drops who adopted us */
    Store o = S; S.preferences = 0; defaults();
    memcpy(S.mac, o.mac, 13); memcpy(S.anonymous_id, o.anonymous_id, 37); memcpy(S.player_id, o.player_id, 37); memcpy(S.hw, o.hw, 13);
    memcpy(S.key_hex, o.key_hex, sizeof S.key_hex); memcpy(S.pin, o.pin, 8); memcpy(S.web_pass, o.web_pass, sizeof S.web_pass); memcpy(S.quality, o.quality, 8); memcpy(S.decode, o.decode, 8); memcpy(S.protect_version, o.protect_version, 16); S.show_names = o.show_names; S.gen = o.gen;
    free(o.preferences);
    file_delete(boot_root, SDIR L"configure.json");
    store_save();
}
int store_creds_ok(const char *u, const char *p) {
    if (!u || !p) return 0;
    if (!S.rotated) return (!strcmp(u, "ubnt") && !strcmp(p, "ubnt")) || (!strcmp(u, "ui") && !strcmp(p, "ui"));
    return !strcmp(p, S.password) && (!strcmp(u, S.username) || !strcmp(u, "ubnt") || !strcmp(u, "ui"));
}
void store_rotate(const char *u, const char *p) { scpy(S.username, u, 64); scpy(S.password, p, 128); S.rotated = 1; store_save(); }
void store_save_configure(const char *raw, size_t n) {
    char *o; size_t on;
    if (file_read(boot_root, SDIR L"configure.json", &o, &on)) { int same = on == n && !memcmp(o, raw, n); free(o); if (same) return; }
    file_mkdir(boot_root, UVDIR L"state"); file_write(boot_root, SDIR L"configure.json", raw, n);
}
int store_load_configure(char **o, size_t *n) { return file_read(boot_root, SDIR L"configure.json", o, n); }
void store_info(Buf *b) {
    buf_str(b, "{\"mac\":"); buf_json(b, S.mac);
    buf_fmt(b, ",\"type\":\"UP Viewport\",\"version\":\"%s\",\"sw_version\":\"up-viewport-%s\",\"uptime\":%llu,\"network\":{\"linkSpeedMbps\":1000}}", S.protect_version, S.protect_version, (unsigned long long)(now_ms() / 1000));
}
void store_copy_to(EFI_FILE_HANDLE root) {
    static const CHAR16 *f[] = {SDIR L"state.json", SDIR L"configure.json"};
    file_mkdir(root, UVDIR L"state");
    for (int i = 0; i < 2; i++) { char *t; size_t n; if (file_read(boot_root, f[i], &t, &n)) { file_write(root, f[i], t, n); free(t); } }
}
