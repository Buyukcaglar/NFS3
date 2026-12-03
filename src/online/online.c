/* nfs3.xyz lobby client (online.h): WebSocket (RFC 6455) over TLS over our own sockets, JSON text
 * messages for the lobby, binary messages for the relay: [peer id 6][packet] each way.
 *
 * Everything runs on the guest thread that calls in (no host threads): online_start waits for the
 * room by sleeping that guest thread between polls, online_pump is called from the socket calls. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "net.h"
#include "online.h"
#include "plat.h"
#include "tls.h"

/* the build tag rooms are matched on: this port's protocol version and the game it runs (the first
 * bytes of nfs3.exe's SHA-256, Modern Patch 1.6.1) */
#define BUILD "nfs3-console-port-1:240a083a"
#define AUTO_ROOM "NFS3 PS3/Vita/PC port"
#define MAX_PEERS 16
#define PING_MS 2000
#define RESUME_MS 18000                 /* the lobby keeps our place for 20 s */

void (*online_on_packet)(const uint8_t *src, const uint8_t *p, int n);

enum { S_OFF, S_CONNECTING, S_TLS, S_UPGRADE, S_OPEN, S_DEAD };
enum { R_NONE, R_LISTING, R_JOINING, R_CREATING, R_IN };

static struct {
    int enabled;
    char name[40], room[40], password[64], server[64];
} g_cfg;

static struct {
    int state, room_state, tried_create;
    int sock;
    Tls *tls;
    uint32_t ip, t_state, t_ping, t_lost;
    char key[32];
    uint8_t in[1 << 16];
    int nin;
    uint8_t out[1 << 16];
    int nout;
    uint8_t id[6];
    char token[64];
    uint8_t peers[MAX_PEERS][6];
    int npeers;
    uint32_t rx, tx;
} g;

/* ---- settings ------------------------------------------------------------------------- */
static const char *platform_name(void) {
#if defined(__PPU__)
    return "PS3";
#elif defined(__vita__)
    return "Vita";
#else
    return "PC";
#endif
}

static void load_config(void) {
    char path[1200], line[256];
    FILE *f;
    g_cfg.enabled = 1;
    snprintf(g_cfg.name, sizeof g_cfg.name, "%s player", platform_name());
    snprintf(g_cfg.room, sizeof g_cfg.room, "auto");
    snprintf(g_cfg.server, sizeof g_cfg.server, "nfs3.xyz");
    snprintf(path, sizeof path, "%s/online.txt", g_user_root[0] ? g_user_root : g_host_root);
    if (!(f = fopen(path, "r"))) return;
    while (fgets(line, sizeof line, f)) {
        char *v = strchr(line, '='), *e;
        if (!v || line[0] == '#' || line[0] == ';') continue;
        *v++ = 0;
        for (e = v + strlen(v); e > v && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' '); ) *--e = 0;
        while (*v == ' ') v++;
        for (e = line + strlen(line); e > line && e[-1] == ' '; ) *--e = 0;
        if (!strcmp(line, "online")) g_cfg.enabled = atoi(v) != 0;
        else if (!strcmp(line, "name") && *v) snprintf(g_cfg.name, sizeof g_cfg.name, "%s", v);
        else if (!strcmp(line, "room") && *v) snprintf(g_cfg.room, sizeof g_cfg.room, "%s", v);
        else if (!strcmp(line, "password")) snprintf(g_cfg.password, sizeof g_cfg.password, "%s", v);
        else if (!strcmp(line, "server") && *v) snprintf(g_cfg.server, sizeof g_cfg.server, "%s", v);
    }
    fclose(f);
}

/* ---- tiny JSON helpers: the lobby's messages are small, flat objects ------------------------ */
/* the string value of "key" at or after p (within end), copied to out; returns the position after it */
static const char *json_str(const char *p, const char *end, const char *key, char *out, size_t outsz) {
    char pat[40];
    size_t n = 0;
    const char *q;
    snprintf(pat, sizeof pat, "\"%s\":\"", key);
    for (q = p; q && q < end; q++) {
        q = strstr(q, pat);
        if (!q || q >= end) return NULL;
        q += strlen(pat);
        while (q < end && *q != '"') {
            if (*q == '\\' && q + 1 < end) q++;
            if (n + 1 < outsz) out[n++] = *q;
            q++;
        }
        out[n] = 0;
        return q;
    }
    return NULL;
}
static int json_int(const char *p, const char *end, const char *key, int *v) {
    char pat[40];
    const char *q;
    snprintf(pat, sizeof pat, "\"%s\":", key);
    q = strstr(p, pat);
    if (!q || q >= end) return 0;
    *v = atoi(q + strlen(pat));
    return 1;
}
static int json_flag(const char *p, const char *end, const char *key) {
    char pat[40];
    const char *q;
    snprintf(pat, sizeof pat, "\"%s\":true", key);
    q = strstr(p, pat);
    return q && q < end;
}
static void json_quote(char *out, size_t sz, const char *s) {
    size_t n = 0;
    if (sz < 3) return;
    out[n++] = '"';
    for (; *s && n + 8 < sz; s++) {
        unsigned char ch = (unsigned char)*s;
        if (ch == '"' || ch == '\\') { out[n++] = '\\'; out[n++] = (char)ch; }
        else if (ch < 32) n += (size_t)snprintf(out + n, sz - n, "\\u%04x", ch);
        else out[n++] = (char)ch;
    }
    out[n++] = '"';
    out[n] = 0;
}
static int unhex6(const char *s, uint8_t *id) {
    int i;
    for (i = 0; i < 12; i++) {
        int c = s[i], v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (v < 0) return 0;
        if (i & 1) id[i >> 1] |= (uint8_t)v; else id[i >> 1] = (uint8_t)(v << 4);
    }
    return s[12] == 0;
}

/* ---- the WebSocket ---------------------------------------------------------------------- */
static void queue_out(const void *p, int n) {
    if (g.nout + n > (int)sizeof g.out) { rt_log("online: send buffer full, dropping"); return; }
    memcpy(g.out + g.nout, p, (size_t)n);
    g.nout += n;
}
static void flush_out(void) {
    while (g.nout > 0 && g.tls) {
        int r = tls_send(g.tls, g.out, g.nout);
        if (r <= 0) { if (r < 0) g.state = S_DEAD; return; }
        memmove(g.out, g.out + r, (size_t)(g.nout - r));
        g.nout -= r;
    }
}

static void ws_frame(int op, const void *p1, int n1, const void *p2, int n2) {
    uint8_t h[14], m[4];
    int n = n1 + n2, k = 0, i;
    const uint8_t *a = (const uint8_t *)p1, *b = (const uint8_t *)p2;
    uint8_t buf[2048];
    if (g.state != S_OPEN) return;
    h[k++] = (uint8_t)(0x80 | op);
    if (n < 126) h[k++] = (uint8_t)(0x80 | n);
    else { h[k++] = 0x80 | 126; h[k++] = (uint8_t)(n >> 8); h[k++] = (uint8_t)n; }
    tls_random(m, 4);
    memcpy(h + k, m, 4); k += 4;
    if (n > (int)sizeof buf) return;
    for (i = 0; i < n1; i++) buf[i] = (uint8_t)(a[i] ^ m[i & 3]);
    for (i = 0; i < n2; i++) buf[n1 + i] = (uint8_t)(b[i] ^ m[(n1 + i) & 3]);
    queue_out(h, k);
    queue_out(buf, n);
    flush_out();
}
static void ws_text(const char *s) { ws_frame(1, s, (int)strlen(s), NULL, 0); }

/* ---- lobby messages ------------------------------------------------------------------------ */
static void add_peer(const uint8_t *id) {
    int i;
    if (!memcmp(id, g.id, 6)) return;
    for (i = 0; i < g.npeers; i++) if (!memcmp(g.peers[i], id, 6)) return;
    if (g.npeers < MAX_PEERS) memcpy(g.peers[g.npeers++], id, 6);
}
static void drop_peer(const uint8_t *id) {
    int i;
    for (i = 0; i < g.npeers; i++)
        if (!memcmp(g.peers[i], id, 6)) { memmove(g.peers[i], g.peers[i + 1], (size_t)(g.npeers - i - 1) * 6); g.npeers--; return; }
}

static void send_hello(const char *code) {
    char msg[512], name[96], pw[160], room[64];
    json_quote(name, sizeof name, g_cfg.name);
    json_quote(pw, sizeof pw, g_cfg.password);
    json_quote(room, sizeof room, code);
    snprintf(msg, sizeof msg, "{\"t\":\"hello\",\"room\":%s,\"name\":%s,\"password\":%s,\"mustExist\":true,\"build\":\"%s\"}", room, name, pw, BUILD);
    ws_text(msg);
    g.room_state = R_JOINING;
    rt_log("online: joining room %s", code);
}
static void send_create(void) {
    char msg[512], name[96];
    json_quote(name, sizeof name, g_cfg.name);
    snprintf(msg, sizeof msg, "{\"t\":\"create\",\"room\":{\"name\":\"%s\",\"password\":\"\",\"max\":8,\"listed\":true},\"name\":%s,\"build\":\"%s\"}",
             AUTO_ROOM, name, BUILD);
    ws_text(msg);
    g.room_state = R_CREATING;
    g.tried_create = 1;
    rt_log("online: opening the room \"%s\"", AUTO_ROOM);
}

/* rooms list: join the port's shared room when one is open with space, else open it */
static void on_rooms(const char *p, const char *end) {
    const char *q = p;
    char code[16], name[96];
    while ((q = json_str(q, end, "code", code, sizeof code)) != NULL) {
        const char *next = strstr(q, "\"code\":\"");
        const char *stop = next && next < end ? next : end;
        int max = 8, players = 0;
        const char *r;
        if (!json_str(q, stop, "name", name, sizeof name)) continue;
        json_int(q, stop, "max", &max);
        for (r = strstr(q, "\"state\":"); r && r < stop; r = strstr(r + 1, "\"state\":")) players++;
        if (!strcmp(name, AUTO_ROOM) && !json_flag(q, stop, "locked") && players < max) { send_hello(code); return; }
    }
    send_create();
}

static void on_text(char *p, int n) {
    char t[16], s[64];
    const char *end = p + n;
    uint8_t id[6];
    p[n] = 0;
    if (!json_str(p, end, "t", t, sizeof t)) return;
    if (!strcmp(t, "rooms")) { if (g.room_state == R_LISTING) on_rooms(p, end); }
    else if (!strcmp(t, "welcome")) {
        const char *q;
        if (json_str(p, end, "id", s, sizeof s) && unhex6(s, id)) memcpy(g.id, id, 6);
        if (json_str(p, end, "token", s, sizeof s)) snprintf(g.token, sizeof g.token, "%s", s);
        q = strstr(p, "\"peers\":[");
        g.npeers = 0;
        while (q && (q = json_str(q, end, "id", s, sizeof s)) != NULL) if (unhex6(s, id)) add_peer(id);
        json_str(p, end, "room", s, sizeof s);
        rt_log("online: in room %s as %02x%02x%02x%02x%02x%02x, %d other player(s)", s, g.id[0], g.id[1], g.id[2], g.id[3], g.id[4], g.id[5], g.npeers);
        g.room_state = R_IN;
    } else if (!strcmp(t, "join")) {
        if (json_str(p, end, "id", s, sizeof s) && unhex6(s, id)) { add_peer(id); rt_log("online: %s joined", s); }
    } else if (!strcmp(t, "leave")) {
        if (json_str(p, end, "id", s, sizeof s) && unhex6(s, id)) { drop_peer(id); rt_log("online: %s left", s); }
    } else if (!strcmp(t, "ping")) {
        char msg[96];
        int ts = 0;
        json_int(p, end, "ts", &ts);
        snprintf(msg, sizeof msg, "{\"t\":\"pong\",\"ts\":%d}", ts);
        ws_text(msg);
    } else if (!strcmp(t, "error")) {
        json_str(p, end, "error", s, sizeof s);
        rt_log("online: lobby refused (%s)", s);
        if (g.room_state == R_JOINING && !g.tried_create && !strcmp(g_cfg.room, "auto")) send_create();
        else if (g.room_state != R_IN) g.room_state = R_NONE;
    }
}

static void on_binary(const uint8_t *p, int n) {
    if (n <= 6) return;
    g.rx++;
    if (online_on_packet) online_on_packet(p, p + 6, n - 6);
}

/* complete frames in g.in */
static void parse_in(void) {
    for (;;) {
        int op, masked, hl = 2;
        uint64_t len;
        uint8_t *pl;
        if (g.nin < 2) return;
        op = g.in[0] & 15;
        masked = g.in[1] & 0x80;
        len = g.in[1] & 127;
        if (len == 126) { if (g.nin < 4) return; len = (uint64_t)g.in[2] << 8 | g.in[3]; hl = 4; }
        else if (len == 127) {
            int i;
            if (g.nin < 10) return;
            for (len = 0, i = 2; i < 10; i++) len = len << 8 | g.in[i];
            hl = 10;
        }
        if (masked) hl += 4;
        if (len > sizeof g.in - 16) { rt_log("online: message too large"); g.state = S_DEAD; return; }
        if ((uint64_t)g.nin < hl + len) return;
        pl = g.in + hl;
        if (masked) { uint64_t i; for (i = 0; i < len; i++) pl[i] ^= g.in[hl - 4 + (i & 3)]; }
        if (op == 1) {
            char save = (char)pl[len];
            on_text((char *)pl, (int)len);
            pl[len] = (uint8_t)save;
        } else if (op == 2) on_binary(pl, (int)len);
        else if (op == 9) ws_frame(10, pl, (int)len, NULL, 0);   /* ping: pong */
        else if (op == 8) { g.state = S_DEAD; return; }
        memmove(g.in, g.in + hl + len, (size_t)(g.nin - hl - (int)len));
        g.nin -= hl + (int)len;
    }
}

/* ---- connection --------------------------------------------------------------------------- */
static void begin_connect(void) {
    int r;
    if (g.tls) { tls_close(g.tls); g.tls = NULL; }
    else if (g.sock >= 0) pn_close(g.sock);
    g.sock = -1; g.nin = g.nout = 0;
    g.state = S_DEAD;
    g.t_state = plat_ticks_ms();        /* also paces the retries after a drop */
    if (!g.ip && !pn_resolve(g_cfg.server, &g.ip)) { rt_log("online: cannot find %s", g_cfg.server); return; }
    if ((g.sock = pn_socket(1)) < 0) return;
    pn_nodelay(g.sock);
    r = pn_connect(g.sock, g.ip, 443);
    if (r == PN_ERR) { rt_log("online: no connection to %s", g_cfg.server); pn_close(g.sock); g.sock = -1; return; }
    g.state = S_CONNECTING;
    g.t_state = plat_ticks_ms();
}

static void step(void) {
    uint32_t now = plat_ticks_ms();
    switch (g.state) {
    case S_CONNECTING: {
        int r = pn_connected(g.sock);
        if (r < 0 || now - g.t_state > 8000) { rt_log("online: no connection to %s", g_cfg.server); g.state = S_DEAD; break; }
        if (r == 1) {
            if (!(g.tls = tls_open(g.sock, g_cfg.server))) { g.state = S_DEAD; break; }
            g.state = S_TLS;
        }
        break;
    }
    case S_TLS: {
        int r = tls_handshake(g.tls);
        if (r < 0 || now - g.t_state > 15000) { g.state = S_DEAD; break; }
        if (r == 1) {
            uint8_t k[16];
            char req[512];
            int i;
            static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            tls_random(k, 16);
            for (i = 0; i < 5; i++) {   /* 15 bytes -> 20 characters, then the last byte */
                uint32_t v = (uint32_t)k[3 * i] << 16 | (uint32_t)k[3 * i + 1] << 8 | k[3 * i + 2];
                g.key[4 * i] = b64[v >> 18]; g.key[4 * i + 1] = b64[(v >> 12) & 63];
                g.key[4 * i + 2] = b64[(v >> 6) & 63]; g.key[4 * i + 3] = b64[v & 63];
            }
            g.key[20] = b64[k[15] >> 2]; g.key[21] = b64[(k[15] & 3) << 4]; g.key[22] = '='; g.key[23] = '='; g.key[24] = 0;
            snprintf(req, sizeof req,
                     "GET /net HTTP/1.1\r\nHost: %s\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                     "Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\nOrigin: https://%s\r\n"
                     "User-Agent: nfs3-console-port\r\n\r\n", g_cfg.server, g.key, g_cfg.server);
            queue_out(req, (int)strlen(req));
            flush_out();
            g.state = S_UPGRADE;
        }
        break;
    }
    case S_UPGRADE:
    case S_OPEN: {
        int r;
        flush_out();
        while (g.state != S_DEAD && (r = tls_recv(g.tls, g.in + g.nin, (int)sizeof g.in - 1 - g.nin)) != 0) {
            if (r < 0) { rt_log("online: connection closed"); g.state = S_DEAD; break; }
            g.nin += r;
            if (g.state == S_UPGRADE) {
                char *e;
                g.in[g.nin] = 0;
                if (!(e = strstr((char *)g.in, "\r\n\r\n"))) { if (now - g.t_state > 15000) g.state = S_DEAD; continue; }
                if (strncmp((char *)g.in, "HTTP/1.1 101", 12)) { rt_log("online: lobby answered %.40s", (char *)g.in); g.state = S_DEAD; break; }
                e += 4;
                g.nin -= (int)(e - (char *)g.in);
                memmove(g.in, e, (size_t)g.nin);
                g.state = S_OPEN;
                g.t_ping = now;
                if (g.room_state == R_IN && g.token[0]) {   /* back after a drop: keep our place */
                    char msg[128];
                    snprintf(msg, sizeof msg, "{\"t\":\"resume\",\"token\":\"%s\"}", g.token);
                    ws_text(msg);
                    rt_log("online: reconnected, resuming");
                } else if (!strcmp(g_cfg.room, "auto")) { ws_text("{\"t\":\"list\"}"); g.room_state = R_LISTING; }
                else send_hello(g_cfg.room);
            }
            parse_in();
            if (g.nin >= (int)sizeof g.in - 1) { g.state = S_DEAD; break; }
        }
        if (g.state == S_OPEN && now - g.t_ping >= PING_MS) {
            char msg[64];
            g.t_ping = now;
            snprintf(msg, sizeof msg, "{\"t\":\"ping\",\"ts\":%u}", (unsigned)(now & 0x7FFFFFFF));
            ws_text(msg);
        }
        break;
    }
    case S_DEAD:
        if (g.room_state == R_IN) {     /* in a room: try to get back in while the lobby keeps our place */
            if (!g.t_lost) { g.t_lost = now; rt_log("online: link lost, reconnecting"); }
            if (now - g.t_lost > RESUME_MS) { g.room_state = R_NONE; g.npeers = 0; rt_log("online: gave up reconnecting"); break; }
            if (now - g.t_state > 2000) begin_connect();
        }
        break;
    }
    if (g.state == S_OPEN && g.room_state == R_IN) g.t_lost = 0;
}

int online_start(Cpu *c) {
    static int tried;
    uint32_t t0;
    if (g.room_state == R_IN) return 1;
    if (tried) return 0;
    tried = 1;
    g.sock = -1;
    load_config();
    if (!g_cfg.enabled) { rt_log("online: off (USER/online.txt)"); return 0; }
    rt_log("online: connecting to %s", g_cfg.server);
    begin_connect();
    t0 = plat_ticks_ms();
    while (g.state != S_DEAD && g.room_state != R_IN && plat_ticks_ms() - t0 < 12000) {
        step();
        rt_sleep(c, 10);
    }
    if (g.room_state != R_IN) {
        rt_log("online: not in a room; local network only");
        if (g.tls) { tls_close(g.tls); g.tls = NULL; }
        else if (g.sock >= 0) pn_close(g.sock);
        g.sock = -1;
        g.state = S_OFF;
        g.room_state = R_NONE;
        return 0;
    }
    return 1;
}

int online_up(void) { return g.room_state == R_IN; }
const uint8_t *online_id(void) { return g.id; }

int online_is_peer(const uint8_t *id) {
    int i;
    for (i = 0; i < g.npeers; i++) if (!memcmp(g.peers[i], id, 6)) return 1;
    return 0;
}

int online_peer_list(uint8_t (*ids)[6], int max) {
    int i;
    for (i = 0; i < g.npeers && i < max; i++) memcpy(ids[i], g.peers[i], 6);
    return i;
}

void online_send(const uint8_t *dst, const uint8_t *hdr, int nh, const void *p, int n) {
    uint8_t h[64];
    if (g.state != S_OPEN || g.room_state != R_IN || nh > 58) return;
    memcpy(h, dst, 6);
    memcpy(h + 6, hdr, (size_t)nh);
    ws_frame(2, h, 6 + nh, p, n);
    g.tx++;
}

void online_pump(void) {
    if (g.state == S_OFF || (g.state == S_DEAD && g.room_state != R_IN)) return;
    step();
}
