/* WSOCK32 on the host's network (src/platform/net.h).
 *
 * TCP/IP (the game's "Network TCP/IP" mode, port 9803 or 1030) uses real host sockets one to one.
 *
 * IPX (the game's "Network IPX" mode) is a virtual network carried in UDP datagrams, so PS3s, Vitas
 * and PCs running this port find each other's games on a LAN with nothing typed in: each machine's
 * IPX node is its IPv4 address and the UDP port of its link (IPX_PORT0 + 0..15, the first free
 * one), so a unicast goes straight to the node and a broadcast goes to every port of the range on
 * 255.255.255.255. Datagram layout (all big-endian):
 *     "N3IX", version 1, packet type, destination node 6, destination socket 2,
 *     source node 6, source socket 2, payload (at most 576 bytes)
 * Online (src/online/online.h: an nfs3.xyz room) the node is instead the id the room gives us;
 * members on the same LAN still talk over UDP (learnt from the packets heard there), the others
 * through the room's relay as [dst socket 2][src socket 2][payload].
 *
 * Sockets are non-blocking on the host; a guest socket in blocking mode waits by sleeping its guest
 * thread between tries, so the other guest threads keep running. Also the two KERNEL32 calls the
 * game imports but has no use for here. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "net.h"
#include "online.h"
#include "plat.h"
#include "rt.h"

#define API(name) static void n_##name(Cpu *c)

#define SOCKET_ERROR 0xFFFFFFFFu
#define INVALID_SOCKET 0xFFFFFFFFu
#define AF_INET_ 2
#define AF_IPX_ 6
#define SOCK_STREAM_ 1
#define SOCK_DGRAM_ 2
#define FIONBIO_ 0x8004667Eu
#define FIONREAD_ 0x4004667Fu
#define SOL_SOCKET_ 0xFFFFu
#define SO_REUSEADDR_ 0x0004u
#define SO_BROADCAST_ 0x0020u
#define IPPROTO_TCP_ 6u
#define TCP_NODELAY_ 1u

enum {
    WSAEINTR = 10004, WSAEBADF = 10009, WSAEFAULT = 10014, WSAEINVAL = 10022, WSAEMFILE = 10024,
    WSAEWOULDBLOCK = 10035, WSAEINPROGRESS = 10036, WSAEALREADY = 10037, WSAENOTSOCK = 10038,
    WSAEMSGSIZE = 10040, WSAEPROTONOSUPPORT = 10043, WSAEOPNOTSUPP = 10045, WSAEAFNOSUPPORT = 10047,
    WSAEADDRINUSE = 10048, WSAENETDOWN = 10050, WSAECONNRESET = 10054, WSAEISCONN = 10056,
    WSAENOTCONN = 10057, WSAETIMEDOUT = 10060, WSAECONNREFUSED = 10061, WSASYSNOTREADY = 10091,
    WSAHOST_NOT_FOUND = 11001
};

#define MAXSOCK 64
#define SOCK_BASE 0x200u                 /* guest SOCKET values: SOCK_BASE + slot */
#define IPX_PORT0 21800
#define IPX_PORTS 16
#define IPX_MAX 576
#define IPX_HDR 22
#define QLEN 64

enum { K_FREE, K_TCP, K_UDP, K_IPX };

typedef struct { uint16_t len, sock; uint8_t node[6]; uint8_t data[IPX_MAX]; } IpxPkt;

typedef struct {
    int kind, host, nb, connecting, listening;
    uint16_t ipx_sock;                   /* IPX: our socket number, 0 = not bound */
    IpxPkt *q;                           /* IPX: received packets */
    int qhead, qlen;
} GSock;

static GSock g_s[MAXSOCK];
static uint32_t g_last_error;
static int g_up;                         /* WSAStartup found a network */

static void seterr(uint32_t e) { g_last_error = e; }

/* a free slot, searched from after the last one handed out, so a closed handle is not reused at once
 * (a thread waiting on it must see it closed, not someone else's new socket) */
static uint32_t alloc_slot(void) {
    static uint32_t last = MAXSOCK - 1;
    uint32_t k, i;
    for (k = 1; k <= MAXSOCK; k++) {
        i = (last + k) % MAXSOCK;
        if (g_s[i].kind == K_FREE) { last = i; return i; }
    }
    return MAXSOCK;
}

static uint32_t pn_to_wsa(void) {
    switch (pn_error()) {
    case PN_EINUSE: return WSAEADDRINUSE;
    case PN_EREFUSED: return WSAECONNREFUSED;
    case PN_ERESET: return WSAECONNRESET;
    case PN_ENOTCONN: return WSAENOTCONN;
    default: return WSAENETDOWN;
    }
}

static GSock *gs(uint32_t s) {
    uint32_t i = s - SOCK_BASE;
    if (i >= MAXSOCK || g_s[i].kind == K_FREE) { seterr(WSAENOTSOCK); return NULL; }
    return &g_s[i];
}

/* ---- the IPX link: UDP on the LAN, plus the online relay ------------------------------ */
static int g_link = -1;
static int g_online;                     /* our node is our id in an nfs3.xyz room */
static int g_no_lan;                     /* NFS3_NO_LAN (test aid): online peers through the relay only */
static int g_adhoc;                      /* Vita: the link runs over wireless ad-hoc (PDP), node = MAC */
static uint8_t g_node[6];
static uint16_t g_next_sock = 0x4000;
static uint32_t g_ipx_tx, g_ipx_rx;

/* nodes heard on the LAN and the UDP address they spoke from (online nodes are not addresses) */
#define LAN_PEERS 32
static struct { uint8_t node[6]; uint32_t ip; uint16_t port; } g_lan[LAN_PEERS];
static int g_nlan;

static void lan_learn(const uint8_t *node, uint32_t ip, uint16_t port) {
    int i;
    for (i = 0; i < g_nlan; i++)
        if (!memcmp(g_lan[i].node, node, 6)) { g_lan[i].ip = ip; g_lan[i].port = port; return; }
    if (g_nlan == LAN_PEERS) { memmove(&g_lan[0], &g_lan[1], sizeof g_lan[0] * (LAN_PEERS - 1)); g_nlan--; }
    memcpy(g_lan[g_nlan].node, node, 6); g_lan[g_nlan].ip = ip; g_lan[g_nlan].port = port; g_nlan++;
}
static int lan_find(const uint8_t *node) {
    int i;
    for (i = 0; i < g_nlan; i++) if (!memcmp(g_lan[i].node, node, 6)) return i;
    return -1;
}

static void ipx_deliver(const uint8_t *snode, uint16_t ssock, uint16_t dsock, const uint8_t *data, int n);

static void ipx_from_relay(const uint8_t *src, const uint8_t *p, int n) {   /* [dsock 2][ssock 2][payload] */
    if (n < 4 || n - 4 > IPX_MAX) return;
    ipx_deliver(src, (uint16_t)(p[2] << 8 | p[3]), (uint16_t)(p[0] << 8 | p[1]), p + 4, n - 4);
}

static int ipx_link_open(Cpu *c) {
    int p;
    uint32_t ip;
    if (g_link >= 0) return 1;
#if defined(__vita__)
    {   /* USER/port.txt adhoc = auto | on | off: auto uses ad-hoc when no access point is connected */
        const char *m = rt_cfg_str("adhoc", "auto");
        int want = !strcmp(m, "on") || !strcmp(m, "1") ? 1 : !strcmp(m, "off") || !strcmp(m, "0") ? 0 : pn_local_ip() == 0;
        if (want && pn_adhoc_open(g_node)) {
            g_adhoc = 1;
            g_link = 0x7FFF;             /* no socket: marks the link open */
            rt_log("ipx: ad-hoc link, node %02x%02x%02x%02x%02x%02x", g_node[0], g_node[1], g_node[2], g_node[3], g_node[4], g_node[5]);
            return 1;
        }
        if (want) rt_log("ipx: ad-hoc not available, using the LAN");
    }
#endif
    for (p = 0; p < IPX_PORTS; p++) {
        int s = pn_socket(0);
        if (s < 0) return 0;
        if (pn_bind(s, 0, (uint16_t)(IPX_PORT0 + p), 0) == 0) { g_link = s; break; }
        pn_close(s);
    }
    if (g_link < 0) { rt_log("ipx: no free UDP port in %d..%d", IPX_PORT0, IPX_PORT0 + IPX_PORTS - 1); return 0; }
    pn_broadcast(g_link);
    g_no_lan = getenv("NFS3_NO_LAN") != NULL;
    if (online_start(c)) {               /* in a room: the node is the room id, the LAN still carries LAN peers */
        g_online = 1;
        memcpy(g_node, online_id(), 6);
        online_on_packet = ipx_from_relay;
    } else {
        ip = pn_local_ip();
        if (!ip) ip = 0x7F000001u;
        g_node[0] = (uint8_t)(ip >> 24); g_node[1] = (uint8_t)(ip >> 16); g_node[2] = (uint8_t)(ip >> 8); g_node[3] = (uint8_t)ip;
        g_node[4] = (uint8_t)((IPX_PORT0 + p) >> 8); g_node[5] = (uint8_t)(IPX_PORT0 + p);
    }
    rt_log("ipx: LAN link on UDP port %d%s, node %02x%02x%02x%02x%02x%02x", IPX_PORT0 + p, g_online ? " and online" : "",
           g_node[0], g_node[1], g_node[2], g_node[3], g_node[4], g_node[5]);
    return 1;
}

static int is_bcast(const uint8_t *n) { return (n[0] & n[1] & n[2] & n[3] & n[4] & n[5]) == 0xFF; }

/* a packet to one node or to all: LAN peers over UDP, room members through the relay */
static void ipx_link_send(const uint8_t *dnode, uint16_t dsock, uint16_t ssock, const uint8_t *data, int n) {
    uint8_t b[IPX_HDR + IPX_MAX], rh[4];
    int k;
    if (g_link < 0 || n > IPX_MAX) return;
    memcpy(b, "N3IX", 4); b[4] = 1; b[5] = 4;
    memcpy(b + 6, dnode, 6); b[12] = (uint8_t)(dsock >> 8); b[13] = (uint8_t)dsock;
    memcpy(b + 14, g_node, 6); b[20] = (uint8_t)(ssock >> 8); b[21] = (uint8_t)ssock;
    memcpy(b + IPX_HDR, data, (size_t)n);
    rh[0] = b[12]; rh[1] = b[13]; rh[2] = b[20]; rh[3] = b[21];
    if (g_adhoc) {                       /* the node is the MAC: one datagram, same framing */
        pn_adhoc_send(dnode, b, IPX_HDR + n);
    } else if (is_bcast(dnode)) {
        int p;
        if (!g_no_lan)
            for (p = 0; p < IPX_PORTS; p++) pn_sendto(g_link, b, IPX_HDR + n, 0xFFFFFFFFu, (uint16_t)(IPX_PORT0 + p));
        if (g_online) {                  /* the relay fans out to each member not on our LAN */
            uint8_t ids[16][6];
            int i, m = online_peer_list(ids, 16);
            for (i = 0; i < m; i++) if (lan_find(ids[i]) < 0) online_send(ids[i], rh, 4, data, n);
        }
    } else if ((k = lan_find(dnode)) >= 0) {
        pn_sendto(g_link, b, IPX_HDR + n, g_lan[k].ip, g_lan[k].port);
    } else if (g_online && online_is_peer(dnode)) {
        online_send(dnode, rh, 4, data, n);
    } else if (!g_online) {              /* offline nodes are addresses */
        uint32_t ip = (uint32_t)dnode[0] << 24 | (uint32_t)dnode[1] << 16 | (uint32_t)dnode[2] << 8 | dnode[3];
        pn_sendto(g_link, b, IPX_HDR + n, ip, (uint16_t)(dnode[4] << 8 | dnode[5]));
    } else {                             /* not heard of yet: ask the whole LAN (only the node takes it) */
        int p;
        for (p = 0; p < IPX_PORTS; p++) pn_sendto(g_link, b, IPX_HDR + n, 0xFFFFFFFFu, (uint16_t)(IPX_PORT0 + p));
    }
    g_ipx_tx++;
}

static void ipx_deliver(const uint8_t *snode, uint16_t ssock, uint16_t dsock, const uint8_t *data, int n) {
    int i;
    for (i = 0; i < MAXSOCK; i++) {
        GSock *g = &g_s[i];
        IpxPkt *p;
        if (g->kind != K_IPX || g->ipx_sock != dsock || !g->q) continue;
        if (g->qlen == QLEN) return;     /* full: dropped, as a real network would */
        p = &g->q[(g->qhead + g->qlen) % QLEN];
        p->len = (uint16_t)n; p->sock = ssock;
        memcpy(p->node, snode, 6);
        memcpy(p->data, data, (size_t)n);
        g->qlen++;
        g_ipx_rx++;
        return;
    }
}

static void ipx_pump(void) {
    uint8_t b[IPX_HDR + IPX_MAX + 64];
    int n, k;
    uint32_t ip;
    uint16_t port;
    if (g_link < 0) return;
    if (g_adhoc) {
        uint8_t mac[6];
        for (k = 0; k < 256 && (n = pn_adhoc_recv(mac, b, sizeof b)) > 0; k++) {
            if (n < IPX_HDR || memcmp(b, "N3IX", 4) || b[4] != 1 || n - IPX_HDR > IPX_MAX) continue;
            if (!memcmp(b + 14, g_node, 6)) continue;
            if (!is_bcast(b + 6) && memcmp(b + 6, g_node, 6)) continue;
            ipx_deliver(b + 14, (uint16_t)(b[20] << 8 | b[21]), (uint16_t)(b[12] << 8 | b[13]), b + IPX_HDR, n - IPX_HDR);
        }
        return;
    }
    if (g_online) online_pump();
    for (k = 0; k < 256 && (n = pn_recvfrom(g_link, b, sizeof b, &ip, &port)) > 0; k++) {
        if (g_no_lan) continue;
        if (n < IPX_HDR || memcmp(b, "N3IX", 4) || b[4] != 1 || n - IPX_HDR > IPX_MAX) continue;
        if (!memcmp(b + 14, g_node, 6)) continue;            /* our own broadcast */
        lan_learn(b + 14, ip, port);
        if (!is_bcast(b + 6) && memcmp(b + 6, g_node, 6)) continue;
        ipx_deliver(b + 14, (uint16_t)(b[20] << 8 | b[21]), (uint16_t)(b[12] << 8 | b[13]), b + IPX_HDR, n - IPX_HDR);
    }
}

/* ---- guest structures ----------------------------------------------------------------- */
static uint16_t be16_at(uint32_t a) { return (uint16_t)(LD8(a) << 8 | LD8(a + 1)); }
static void put_be16(uint32_t a, uint16_t v) { ST8(a, (uint8_t)(v >> 8)); ST8(a + 1, (uint8_t)v); }
static uint32_t ip_at(uint32_t a) { return (uint32_t)LD8(a) << 24 | (uint32_t)LD8(a + 1) << 16 | (uint32_t)LD8(a + 2) << 8 | LD8(a + 3); }
static void put_ip(uint32_t a, uint32_t ip) { ST8(a, (uint8_t)(ip >> 24)); ST8(a + 1, (uint8_t)(ip >> 16)); ST8(a + 2, (uint8_t)(ip >> 8)); ST8(a + 3, (uint8_t)ip); }

static void put_sin(uint32_t sa, uint32_t lenp, uint32_t ip, uint16_t port) {
    if (!sa) return;
    if (lenp && LD32(lenp) < 16) return;
    ST16(sa, AF_INET_); put_be16(sa + 2, port); put_ip(sa + 4, ip);
    memset(X86_PTR(sa + 8), 0, 8);
    if (lenp) ST32(lenp, 16);
}
static void put_sipx(uint32_t sa, uint32_t lenp, const uint8_t *node, uint16_t sock) {
    if (!sa) return;
    if (lenp && LD32(lenp) < 14) return;
    ST16(sa, AF_IPX_); ST32(sa + 2, 0);
    memcpy(X86_PTR(sa + 6), node, 6);
    put_be16(sa + 12, sock);
    if (lenp) ST32(lenp, 14);
}

/* a guest socket in blocking mode waits here between tries */
#define WAIT_STEP_MS 4

/* ---- API ---------------------------------------------------------------------------------- */
API(WSAStartup) {
    uint32_t ver = ARG(0) & 0xFFFF, d = ARG(1);
    g_up = pn_init();
    if (d) {
        memset(X86_PTR(d), 0, 400);
        ST16(d, ver < 0x0101 ? ver : 0x0101); ST16(d + 2, 0x0101);
        strcpy((char *)X86_PTR(d + 4), "NFS3 port sockets (TCP/IP, IPX over UDP)");
        strcpy((char *)X86_PTR(d + 261), g_up ? "Running" : "No network");
        ST16(d + 390, MAXSOCK); ST16(d + 392, IPX_MAX);
    }
    {
        static int logged;
        if (!logged++) rt_log("winsock: WSAStartup(%04x) -> %s", ver, g_up ? "ready" : "no network");
    }
    RET(2, g_up ? 0 : WSASYSNOTREADY);
}
API(WSACleanup) { RET(0, 0); }
API(WSAGetLastError) { RET(0, g_last_error); }

API(socket) {
    uint32_t af = ARG(0), type = ARG(1), i;
    GSock *g;
    i = alloc_slot();
    if (i == MAXSOCK) { seterr(WSAEMFILE); RET(3, INVALID_SOCKET); }
    g = &g_s[i];
    memset(g, 0, sizeof *g);
    g->host = -1;
    if (af == AF_INET_ && (type == SOCK_STREAM_ || type == SOCK_DGRAM_)) {
        if (!g_up) { seterr(WSAENETDOWN); RET(3, INVALID_SOCKET); }
        g->host = pn_socket(type == SOCK_STREAM_);
        if (g->host < 0) { seterr(pn_to_wsa()); RET(3, INVALID_SOCKET); }
        g->kind = type == SOCK_STREAM_ ? K_TCP : K_UDP;
    } else if (af == AF_IPX_ && type == SOCK_DGRAM_) {
        if (!g_up || !ipx_link_open(c)) { seterr(WSAENETDOWN); RET(3, INVALID_SOCKET); }
        g->q = (IpxPkt *)calloc(QLEN, sizeof(IpxPkt));
        g->kind = K_IPX;
    } else {
        rt_log("winsock: socket(%u, %u, %u) not supported (SPX?)", af, type, ARG(2));
        seterr(af == AF_IPX_ ? WSAEPROTONOSUPPORT : WSAEAFNOSUPPORT);
        RET(3, INVALID_SOCKET);
    }
    API_TRACE("socket(%u, %u, %u) -> %x", af, type, ARG(2), SOCK_BASE + i);
    RET(3, SOCK_BASE + i);
}

API(closesocket) {
    GSock *g = gs(ARG(0));
    if (!g) RET(1, SOCKET_ERROR);
    if (g->host >= 0) pn_close(g->host);
    free(g->q);
    memset(g, 0, sizeof *g);
    RET(1, 0);
}

API(bind) {
    GSock *g = gs(ARG(0));
    uint32_t sa = ARG(1);
    if (!g || !sa) RET(3, SOCKET_ERROR);
    if (g->kind == K_IPX) {
        uint16_t s = be16_at(sa + 12);
        int i;
        if (!s) s = g_next_sock++;
        for (i = 0; i < MAXSOCK; i++)
            if (&g_s[i] != g && g_s[i].kind == K_IPX && g_s[i].ipx_sock == s) { seterr(WSAEADDRINUSE); RET(3, SOCKET_ERROR); }
        g->ipx_sock = s;
        API_TRACE("bind(%x, IPX socket %04x)", ARG(0), s);
        RET(3, 0);
    }
    if (pn_bind(g->host, ip_at(sa + 4), be16_at(sa + 2), 0) < 0) {
        seterr(pn_to_wsa());
        rt_log("winsock: bind to port %u failed", be16_at(sa + 2));
        RET(3, SOCKET_ERROR);
    }
    API_TRACE("bind(%x, port %u)", ARG(0), be16_at(sa + 2));
    RET(3, 0);
}

API(getsockname) {
    GSock *g = gs(ARG(0));
    uint32_t ip; uint16_t port;
    if (!g) RET(3, SOCKET_ERROR);
    if (g->kind == K_IPX) { put_sipx(ARG(1), ARG(2), g_node, g->ipx_sock); RET(3, 0); }
    if (pn_sockname(g->host, &ip, &port) < 0) { seterr(pn_to_wsa()); RET(3, SOCKET_ERROR); }
    if (!ip) ip = pn_local_ip();
    put_sin(ARG(1), ARG(2), ip, port);
    RET(3, 0);
}

API(setsockopt) {
    GSock *g = gs(ARG(0));
    uint32_t level = ARG(1), opt = ARG(2), v = ARG(3) ? LD32(ARG(3)) : 0;
    if (!g) RET(5, SOCKET_ERROR);
    API_TRACE("setsockopt(%x, %x, %x, %u)", ARG(0), level, opt, v);
    if (g->host >= 0 && v) {
        if (level == SOL_SOCKET_ && opt == SO_BROADCAST_) pn_broadcast(g->host);
        else if (level == SOL_SOCKET_ && opt == SO_REUSEADDR_) { /* applied at bind on the host when needed */ }
        else if (level == IPPROTO_TCP_ && opt == TCP_NODELAY_) pn_nodelay(g->host);
    }
    RET(5, 0);                           /* buffer sizes, linger, IPX packet type: accepted as is */
}

API(ioctlsocket) {
    GSock *g = gs(ARG(0));
    uint32_t cmd = ARG(1), argp = ARG(2);
    if (!g) RET(3, SOCKET_ERROR);
    if (cmd == FIONBIO_) { g->nb = argp && LD32(argp) != 0; RET(3, 0); }
    if (cmd == FIONREAD_) {
        uint32_t n = 0;
        if (g->kind == K_IPX) { ipx_pump(); n = g->qlen ? g->q[g->qhead].len : 0; }
        else if (pn_readable(g->host)) n = 1;   /* "some": the game reads what is there */
        if (argp) ST32(argp, n);
        RET(3, 0);
    }
    RET(3, 0);
}

API(listen) {
    GSock *g = gs(ARG(0));
    if (!g || g->kind != K_TCP) { seterr(WSAEOPNOTSUPP); RET(2, SOCKET_ERROR); }
    if (pn_listen(g->host, ARG(1) ? (int)ARG(1) : 8) < 0) { seterr(pn_to_wsa()); RET(2, SOCKET_ERROR); }
    g->listening = 1;
    RET(2, 0);
}

API(accept) {
    uint32_t s = ARG(0), sa = ARG(1), lenp = ARG(2), i;
    GSock *g = gs(s);
    uint32_t ip; uint16_t port;
    int h;
    if (!g || !g->listening) { seterr(WSAEINVAL); RET(3, INVALID_SOCKET); }
    while ((h = pn_accept(g->host, &ip, &port)) == PN_AGAIN) {
        if (g->nb) { seterr(WSAEWOULDBLOCK); RET(3, INVALID_SOCKET); }
        rt_sleep(c, WAIT_STEP_MS);
        if (!(g = gs(s))) RET(3, INVALID_SOCKET);
    }
    if (h < 0) { seterr(pn_to_wsa()); RET(3, INVALID_SOCKET); }
    i = alloc_slot();
    if (i == MAXSOCK) { pn_close(h); seterr(WSAEMFILE); RET(3, INVALID_SOCKET); }
    memset(&g_s[i], 0, sizeof g_s[i]);
    g_s[i].kind = K_TCP; g_s[i].host = h; g_s[i].nb = g->nb;
    put_sin(sa, lenp, ip, port);
    rt_log("winsock: connection from %u.%u.%u.%u:%u", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255, port);
    RET(3, SOCK_BASE + i);
}

API(connect) {
    uint32_t s = ARG(0), sa = ARG(1);
    GSock *g = gs(s);
    uint32_t ip; uint16_t port;
    int r;
    if (!g || !sa || g->kind == K_IPX) { seterr(WSAEINVAL); RET(3, SOCKET_ERROR); }
    ip = ip_at(sa + 4); port = be16_at(sa + 2);
    rt_log("winsock: connecting to %u.%u.%u.%u:%u", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255, port);
    r = g->connecting ? PN_AGAIN : pn_connect(g->host, ip, port);
    if (r == PN_AGAIN) {
        g->connecting = 1;
        if (g->nb) { seterr(WSAEWOULDBLOCK); RET(3, SOCKET_ERROR); }
        for (;;) {                       /* blocking: wait for the outcome, up to 20 s */
            uint32_t t0 = plat_ticks_ms();
            while ((r = pn_connected(g->host)) == 0 && plat_ticks_ms() - t0 < 20000) {
                rt_sleep(c, WAIT_STEP_MS);
                if (!(g = gs(s))) RET(3, SOCKET_ERROR);
            }
            break;
        }
        g->connecting = 0;
        if (r == 0) { seterr(WSAETIMEDOUT); RET(3, SOCKET_ERROR); }
    }
    if (r < 0) { seterr(pn_to_wsa()); RET(3, SOCKET_ERROR); }
    RET(3, 0);
}

API(shutdown) { RET(2, gs(ARG(0)) ? 0 : SOCKET_ERROR); }

API(send) {
    uint32_t s = ARG(0), buf = ARG(1), n = ARG(2);
    GSock *g = gs(s);
    uint32_t done = 0;
    if (!g || g->kind != K_TCP) { seterr(WSAENOTCONN); RET(4, SOCKET_ERROR); }
    while (done < n) {
        int r = pn_send(g->host, X86_PTR(buf + done), (int)(n - done));
        if (r == PN_AGAIN) {
            if (g->nb) { if (done) break; seterr(WSAEWOULDBLOCK); RET(4, SOCKET_ERROR); }
            rt_sleep(c, WAIT_STEP_MS);
            if (!(g = gs(s))) RET(4, SOCKET_ERROR);
            continue;
        }
        if (r < 0) { seterr(pn_to_wsa()); RET(4, SOCKET_ERROR); }
        done += (uint32_t)r;
    }
    RET(4, done);
}

API(recv) {
    uint32_t s = ARG(0), buf = ARG(1), n = ARG(2);
    GSock *g = gs(s);
    int r;
    if (!g || g->kind != K_TCP) { seterr(WSAENOTCONN); RET(4, SOCKET_ERROR); }
    while ((r = pn_recv(g->host, X86_PTR(buf), (int)n)) == PN_AGAIN) {
        if (g->nb) { seterr(WSAEWOULDBLOCK); RET(4, SOCKET_ERROR); }
        rt_sleep(c, WAIT_STEP_MS);
        if (!(g = gs(s))) RET(4, SOCKET_ERROR);
    }
    if (r < 0) { seterr(pn_to_wsa()); RET(4, SOCKET_ERROR); }
    RET(4, (uint32_t)r);
}

API(sendto) {
    uint32_t s = ARG(0), buf = ARG(1), n = ARG(2), sa = ARG(4);
    GSock *g = gs(s);
    if (!g) RET(6, SOCKET_ERROR);
    if (g->kind == K_IPX) {
        uint8_t node[6];
        if (!sa) { seterr(WSAEINVAL); RET(6, SOCKET_ERROR); }
        if (n > IPX_MAX) { seterr(WSAEMSGSIZE); RET(6, SOCKET_ERROR); }
        if (!g->ipx_sock) g->ipx_sock = g_next_sock++;
        memcpy(node, X86_PTR(sa + 6), 6);
        if (g_log_api) {
            char hex[3 * 48 + 1];
            uint32_t i;
            for (i = 0; i < n && i < 48; i++) snprintf(hex + 3 * i, 4, " %02x", LD8(buf + i));
            hex[3 * (n < 48 ? n : 48)] = 0;
            rt_log("sendto(%x, IPX %02x%02x%02x%02x%02x%02x:%04x, %u bytes)%s", s, node[0], node[1], node[2], node[3], node[4], node[5], be16_at(sa + 12), n, hex);
        }
        ipx_link_send(node, be16_at(sa + 12), g->ipx_sock, X86_PTR(buf), (int)n);
        RET(6, n);
    }
    if (g->kind == K_UDP) {
        int r = sa ? pn_sendto(g->host, X86_PTR(buf), (int)n, ip_at(sa + 4), be16_at(sa + 2)) : pn_send(g->host, X86_PTR(buf), (int)n);
        if (r == PN_AGAIN) { seterr(WSAEWOULDBLOCK); RET(6, SOCKET_ERROR); }
        if (r < 0) { seterr(pn_to_wsa()); RET(6, SOCKET_ERROR); }
        RET(6, (uint32_t)r);
    }
    {   /* TCP: sendto is send */
        int r = pn_send(g->host, X86_PTR(buf), (int)n);
        if (r < 0) { seterr(r == PN_AGAIN ? WSAEWOULDBLOCK : pn_to_wsa()); RET(6, SOCKET_ERROR); }
        RET(6, (uint32_t)r);
    }
}

API(recvfrom) {
    uint32_t s = ARG(0), buf = ARG(1), n = ARG(2), sa = ARG(4), lenp = ARG(5);
    GSock *g = gs(s);
    if (!g) RET(6, SOCKET_ERROR);
    if (g->kind == K_IPX) {
        IpxPkt *p;
        uint32_t k;
        for (;;) {
            ipx_pump();
            if (g->qlen) break;
            if (g->nb) { seterr(WSAEWOULDBLOCK); RET(6, SOCKET_ERROR); }
            rt_sleep(c, WAIT_STEP_MS);
            if (!(g = gs(s))) RET(6, SOCKET_ERROR);
        }
        p = &g->q[g->qhead];
        k = p->len < n ? p->len : n;
        API_TRACE("recvfrom(%x) <- IPX %02x%02x%02x%02x%02x%02x:%04x, %u bytes", s, p->node[0], p->node[1], p->node[2], p->node[3], p->node[4], p->node[5], p->sock, p->len);
        memcpy(X86_PTR(buf), p->data, k);
        put_sipx(sa, lenp, p->node, p->sock);
        g->qhead = (g->qhead + 1) % QLEN; g->qlen--;
        if (k < p->len) { seterr(WSAEMSGSIZE); RET(6, SOCKET_ERROR); }
        RET(6, k);
    }
    {
        uint32_t ip = 0; uint16_t port = 0;
        int r;
        while ((r = g->kind == K_UDP ? pn_recvfrom(g->host, X86_PTR(buf), (int)n, &ip, &port) : pn_recv(g->host, X86_PTR(buf), (int)n)) == PN_AGAIN) {
            if (g->nb) { seterr(WSAEWOULDBLOCK); RET(6, SOCKET_ERROR); }
            rt_sleep(c, WAIT_STEP_MS);
            if (!(g = gs(s))) RET(6, SOCKET_ERROR);
        }
        if (r < 0) { seterr(pn_to_wsa()); RET(6, SOCKET_ERROR); }
        if (g->kind == K_UDP) put_sin(sa, lenp, ip, port);
        RET(6, (uint32_t)r);
    }
}

/* fd_set: u_int fd_count, SOCKET fd_array[64] */
static int ready(uint32_t s, int which) {   /* 0 read, 1 write, 2 except */
    GSock *g = gs(s);
    if (!g) return which == 2;
    if (which == 2) return 0;
    if (g->kind == K_IPX) { if (which == 1) return 1; ipx_pump(); return g->qlen > 0; }
    if (which == 1) {
        if (g->connecting) { int r = pn_connected(g->host); if (r != 0) g->connecting = 0; return r == 1; }
        return 1;
    }
    return pn_readable(g->host);
}
static uint32_t scan(uint32_t set, int which, int apply) {
    uint32_t n, i, k = 0;
    if (!set) return 0;
    n = LD32(set);
    if (n > 64) n = 64;
    for (i = 0; i < n; i++) {
        uint32_t s = LD32(set + 4 + 4 * i);
        if (ready(s, which)) { if (apply) ST32(set + 4 + 4 * k, s); k++; }
    }
    if (apply) ST32(set, k);
    return k;
}
static int any_closed(uint32_t set) {
    uint32_t n, i;
    if (!set) return 0;
    n = LD32(set);
    for (i = 0; i < n && i < 64; i++) {
        uint32_t k = LD32(set + 4 + 4 * i) - SOCK_BASE;
        if (k >= MAXSOCK || g_s[k].kind == K_FREE) return 1;
    }
    return 0;
}
API(select) {
    uint32_t rs = ARG(1), ws = ARG(2), es = ARG(3), tv = ARG(4);
    uint32_t limit = tv ? LD32(tv) * 1000u + LD32(tv + 4) / 1000u : 0xFFFFFFFFu, t0 = plat_ticks_ms(), n;
    for (;;) {
        /* a socket closed meanwhile (by another thread, to stop this one) ends the wait, as on Windows */
        if (any_closed(rs) || any_closed(ws) || any_closed(es)) { seterr(WSAENOTSOCK); RET(5, SOCKET_ERROR); }
        n = scan(rs, 0, 0) + scan(ws, 1, 0) + scan(es, 2, 0);
        if (n || plat_ticks_ms() - t0 >= limit) break;
        rt_sleep(c, WAIT_STEP_MS);
    }
    n = scan(rs, 0, 1) + scan(ws, 1, 1) + scan(es, 2, 1);
    RET(5, n);
}
API(__WSAFDIsSet) {
    uint32_t s = ARG(0), set = ARG(1), n, i;
    if (!set) RET(2, 0);
    n = LD32(set);
    for (i = 0; i < n && i < 64; i++) if (LD32(set + 4 + 4 * i) == s) RET(2, 1);
    RET(2, 0);
}

static const char *host_name(void) {
#if defined(__PPU__)
    return "nfs3-ps3";
#elif defined(__vita__)
    return "nfs3-vita";
#else
    return "nfs3-pc";
#endif
}

API(gethostname) {
    uint32_t buf = ARG(0), n = ARG(1);
    const char *h = host_name();
    if (!buf || n <= strlen(h)) { seterr(WSAEFAULT); RET(2, SOCKET_ERROR); }
    strcpy((char *)X86_PTR(buf), h);
    RET(2, 0);
}

/* hostent: h_name, h_aliases, h_addrtype (16), h_length (16), h_addr_list; storage follows */
static uint32_t g_hostent;
API(gethostbyname) {
    const char *name = ARG(0) ? gstr(ARG(0)) : "";
    uint32_t ip = 0, h;
    if (!strcmp(name, host_name()) || !*name) ip = pn_local_ip();
    else if (!g_up || !pn_resolve(name, &ip)) { seterr(WSAHOST_NOT_FOUND); RET(1, 0); }
    if (!g_hostent) g_hostent = galloc(128);
    h = g_hostent;
    memset(X86_PTR(h), 0, 128);
    strncpy((char *)X86_PTR(h + 64), name, 63);
    ST32(h, h + 64);                     /* h_name */
    ST32(h + 4, h + 40);                 /* h_aliases: empty list */
    ST16(h + 8, AF_INET_); ST16(h + 10, 4);
    ST32(h + 12, h + 32);                /* h_addr_list: one address, then NULL */
    ST32(h + 32, h + 24); ST32(h + 36, 0);
    put_ip(h + 24, ip);
    RET(1, h);
}

API(htons) { uint32_t v = ARG(0) & 0xFFFF; RET(1, ((v >> 8) | (v << 8)) & 0xFFFF); }
API(ntohs) { uint32_t v = ARG(0) & 0xFFFF; RET(1, ((v >> 8) | (v << 8)) & 0xFFFF); }
API(inet_addr) {                        /* "a.b.c.d" -> network-order address, INADDR_NONE otherwise */
    const char *s = ARG(0) ? gstr(ARG(0)) : "";
    uint32_t part[4], n = 0, v = 0;
    int digits = 0;
    for (;; s++) {
        if (*s >= '0' && *s <= '9') { v = v * 10 + (uint32_t)(*s - '0'); digits++; if (v > 255) RET(1, 0xFFFFFFFFu); }
        else if ((*s == '.' || !*s) && digits && n < 4) { part[n++] = v; v = 0; digits = 0; if (!*s) break; }
        else RET(1, 0xFFFFFFFFu);
    }
    if (n != 4) RET(1, 0xFFFFFFFFu);
    RET(1, part[0] | (part[1] << 8) | (part[2] << 16) | (part[3] << 24));   /* bytes in memory order a, b, c, d */
}
static uint32_t g_ntoa;
API(inet_ntoa) {
    uint32_t a = ARG(0);
    char buf[16];
    int n;
    if (!g_ntoa) g_ntoa = galloc(16);
    n = snprintf(buf, sizeof buf, "%u.%u.%u.%u", a & 255, (a >> 8) & 255, (a >> 16) & 255, a >> 24);
    memcpy(X86_PTR(g_ntoa), buf, (size_t)n + 1);
    RET(1, g_ntoa);
}

API(GetOverlappedResult) { RET(4, 0); }  /* no overlapped I/O is ever started */
API(RtlUnwind) {                        /* structured exception unwinding: no exceptions are raised */
    rt_log("RtlUnwind called (no exception model): ignored");
    RET(4, 0);
}

#define F(dll, n) {dll, #n, n_##n}
const HleEntry hle_sock[] = {
    F("WSOCK32", WSAStartup), F("WSOCK32", WSACleanup), F("WSOCK32", WSAGetLastError), F("WSOCK32", socket),
    F("WSOCK32", bind), F("WSOCK32", listen), F("WSOCK32", accept), F("WSOCK32", connect), F("WSOCK32", shutdown),
    F("WSOCK32", closesocket), F("WSOCK32", send), F("WSOCK32", recv), F("WSOCK32", sendto), F("WSOCK32", recvfrom),
    F("WSOCK32", select), F("WSOCK32", __WSAFDIsSet), F("WSOCK32", ioctlsocket), F("WSOCK32", setsockopt),
    F("WSOCK32", getsockname), F("WSOCK32", gethostname), F("WSOCK32", gethostbyname), F("WSOCK32", htons),
    F("WSOCK32", ntohs), F("WSOCK32", inet_addr), F("WSOCK32", inet_ntoa),
    F("KERNEL32", GetOverlappedResult), F("KERNEL32", RtlUnwind),
    {NULL, NULL, NULL}
};
