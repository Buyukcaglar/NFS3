/* Host networking (net.h) over BSD sockets: Winsock on the PC build, libnet on the PS3, SceNet
 * through newlib on the Vita. Every socket is non-blocking; the Winsock layer waits by polling. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "net.h"
#include "rt.h"

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
typedef int socklen_t_;
#define LAST_ERR() WSAGetLastError()
#define E_AGAIN(e) ((e) == WSAEWOULDBLOCK || (e) == WSAEINPROGRESS || (e) == WSAEALREADY)
#define E_INUSE WSAEADDRINUSE
#define E_REFUSED WSAECONNREFUSED
#define E_RESET WSAECONNRESET
#define E_NOTCONN WSAENOTCONN
#define CLOSE closesocket
#else
#include <errno.h>
#include <netinet/in.h>
#include <sys/socket.h>
#if defined(__PPU__)
#include <net/net.h>
#include <net/netctl.h>
#include <net/netdb.h>
#include <sysmodule/sysmodule.h>
#include <net/poll.h>
#include <arpa/inet.h>
#define CLOSE closesocket
#else                                   /* Vita */
#include <arpa/inet.h>
#include <netdb.h>
#include <poll.h>
#include <unistd.h>
#include <psp2/net/net.h>
#include <psp2/net/netctl.h>
#include <psp2/pspnet_adhoc.h>
#include <psp2/pspnet_adhocctl.h>
#include <psp2/sysmodule.h>
#define CLOSE close
#endif
typedef socklen_t socklen_t_;
#define LAST_ERR() errno
#define E_AGAIN(e) ((e) == EAGAIN || (e) == EWOULDBLOCK || (e) == EINPROGRESS || (e) == EALREADY)
#define E_INUSE EADDRINUSE
#define E_REFUSED ECONNREFUSED
#define E_RESET ECONNRESET
#define E_NOTCONN ENOTCONN
#define SO_NBIO_ 0x1100                 /* SOL_SOCKET option on both consoles */
#endif

#ifndef TCP_NODELAY
#define TCP_NODELAY 1
#endif

static int g_err;

static int fail(void) {
    int e = LAST_ERR();
    if (E_AGAIN(e)) return PN_AGAIN;
    g_err = e == E_INUSE ? PN_EINUSE : e == E_REFUSED ? PN_EREFUSED : e == E_RESET ? PN_ERESET : e == E_NOTCONN ? PN_ENOTCONN : PN_EOTHER;
    return PN_ERR;
}

int pn_error(void) { return g_err; }

static void addr(struct sockaddr_in *a, uint32_t ip, uint16_t port) {
    memset(a, 0, sizeof *a);
    a->sin_family = AF_INET;
    a->sin_port = htons(port);
    a->sin_addr.s_addr = htonl(ip);
}

/* NFS_LOOPBACK set (test aid, Windows): sockets stay on 127.0.0.1, so the Windows firewall does not ask about
 * test builds. Copies on the same PC still find each other: broadcasts and our own address go there too. */
#if defined(_WIN32)
#define LOOPBACK 0x7F000001u
static int loopback(void) {
    static int on = -1;
    if (on < 0) on = getenv("NFS_LOOPBACK") != NULL;
    return on;
}
#endif

int pn_init(void) {
    static int state;                   /* 0 not tried, 1 up, -1 failed */
    if (state) return state > 0;
    state = -1;
#if defined(_WIN32)
    {
        WSADATA w;
        if (WSAStartup(MAKEWORD(2, 2), &w) != 0) { rt_log("net: WSAStartup failed"); return 0; }
    }
#elif defined(__PPU__)
    if (netInitialize() < 0) { rt_log("net: netInitialize failed"); return 0; }
    sysModuleLoad(SYSMODULE_NETCTL);    /* for the local address (netCtlGetInfo) */
    if (netCtlInit() < 0) rt_log("net: netCtlInit failed");
#else
    {
        static char mem[1024 * 1024];
        SceNetInitParam p;
        int r;
        sceSysmoduleLoadModule(SCE_SYSMODULE_NET);
        p.memory = mem; p.size = sizeof mem; p.flags = 0;
        r = sceNetInit(&p);
        if (r < 0 && r != (int)SCE_NET_ERROR_EBUSY) { rt_log("net: sceNetInit failed (%08x)", (unsigned)r); return 0; }
        sceNetCtlInit();
    }
#endif
    state = 1;
    {
        uint32_t ip = pn_local_ip();
        rt_log("net: up, local address %u.%u.%u.%u", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255);
    }
    return 1;
}

int pn_socket(int tcp) {
    int s = (int)socket(AF_INET, tcp ? SOCK_STREAM : SOCK_DGRAM, 0);
    if (s < 0) return fail();
#if defined(_WIN32)
    { u_long one = 1; ioctlsocket((SOCKET)s, FIONBIO, &one); }
#else
    { int one = 1; setsockopt(s, SOL_SOCKET, SO_NBIO_, &one, sizeof one); }
#endif
    return s;
}

void pn_close(int s) { if (s >= 0) CLOSE(s); }

int pn_bind(int s, uint32_t ip, uint16_t port, int reuse) {
    struct sockaddr_in a;
#if defined(_WIN32)
    if (!ip && loopback()) ip = LOOPBACK;
#endif
    if (reuse) { int one = 1; setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof one); }
    addr(&a, ip, port);
    return bind(s, (struct sockaddr *)&a, sizeof a) == 0 ? 0 : fail();
}

int pn_broadcast(int s) { int one = 1; return setsockopt(s, SOL_SOCKET, SO_BROADCAST, (const char *)&one, sizeof one) == 0 ? 0 : fail(); }

int pn_nodelay(int s) { int one = 1; return setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof one) == 0 ? 0 : fail(); }

int pn_listen(int s, int backlog) { return listen(s, backlog) == 0 ? 0 : fail(); }

int pn_accept(int s, uint32_t *ip, uint16_t *port) {
    struct sockaddr_in a;
    socklen_t_ n = sizeof a;
    int r = (int)accept(s, (struct sockaddr *)&a, &n);
    if (r < 0) return fail();
#if defined(_WIN32)
    { u_long one = 1; ioctlsocket((SOCKET)r, FIONBIO, &one); }
#else
    { int one = 1; setsockopt(r, SOL_SOCKET, SO_NBIO_, &one, sizeof one); }
#endif
    if (ip) *ip = ntohl(a.sin_addr.s_addr);
    if (port) *port = ntohs(a.sin_port);
    return r;
}

int pn_connect(int s, uint32_t ip, uint16_t port) {
    struct sockaddr_in a;
    addr(&a, ip, port);
    return connect(s, (struct sockaddr *)&a, sizeof a) == 0 ? 0 : fail();
}

static int wait1(int s, int write) {   /* immediate readiness: 1 ready, 0 not, PN_ERR */
#if defined(_WIN32)
    fd_set f, e;
    struct timeval tv = {0, 0};
    int r;
    FD_ZERO(&f); FD_ZERO(&e);
    FD_SET((SOCKET)s, &f); FD_SET((SOCKET)s, &e);
    r = select(0, write ? NULL : &f, write ? &f : NULL, &e, &tv);
    if (r < 0) return fail();
    if (FD_ISSET((SOCKET)s, &e)) return write ? PN_ERR : 1;
    return FD_ISSET((SOCKET)s, &f) ? 1 : 0;
#else
    struct pollfd p;
    int r;
    p.fd = s; p.events = write ? POLLOUT : POLLIN; p.revents = 0;
    r = poll(&p, 1, 0);
    if (r < 0) return fail();
    if (!r) return 0;
    if (write && (p.revents & (POLLERR | POLLHUP)) && !(p.revents & POLLOUT)) return PN_ERR;
    return 1;
#endif
}

int pn_connected(int s) {
    int r = wait1(s, 1), e = 0;
    socklen_t_ n = sizeof e;
    if (r != 1) { if (r == PN_ERR) g_err = PN_EREFUSED; return r; }
    if (getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&e, &n) == 0 && e) { g_err = e == E_REFUSED ? PN_EREFUSED : PN_EOTHER; return PN_ERR; }
    return 1;
}

int pn_readable(int s) { return wait1(s, 0) == 1; }

int pn_send(int s, const void *p, int n) {
    int r = (int)send(s, (const char *)p, n, 0);
    return r >= 0 ? r : fail();
}

int pn_recv(int s, void *p, int n) {
    int r = (int)recv(s, (char *)p, n, 0);
    return r >= 0 ? r : fail();
}

int pn_sendto(int s, const void *p, int n, uint32_t ip, uint16_t port) {
    struct sockaddr_in a;
    int r;
#if defined(_WIN32)
    if (ip == 0xFFFFFFFFu && loopback()) ip = LOOPBACK;
#endif
    addr(&a, ip, port);
    r = (int)sendto(s, (const char *)p, n, 0, (struct sockaddr *)&a, sizeof a);
    return r >= 0 ? r : fail();
}

int pn_recvfrom(int s, void *p, int n, uint32_t *ip, uint16_t *port) {
    struct sockaddr_in a;
    socklen_t_ l = sizeof a;
    int r = (int)recvfrom(s, (char *)p, n, 0, (struct sockaddr *)&a, &l);
    if (r < 0) return fail();
    if (ip) *ip = ntohl(a.sin_addr.s_addr);
    if (port) *port = ntohs(a.sin_port);
    return r;
}

int pn_sockname(int s, uint32_t *ip, uint16_t *port) {
    struct sockaddr_in a;
    socklen_t_ l = sizeof a;
    if (getsockname(s, (struct sockaddr *)&a, &l) != 0) return fail();
    if (ip) *ip = ntohl(a.sin_addr.s_addr);
    if (port) *port = ntohs(a.sin_port);
    return 0;
}

uint32_t pn_local_ip(void) {
#if defined(__PPU__)
    union net_ctl_info i;
    struct in_addr a;
    memset(&i, 0, sizeof i);
    if (netCtlGetInfo(NET_CTL_INFO_IP_ADDRESS, &i) < 0 || !inet_aton(i.ip_address, &a)) return 0;
    return ntohl(a.s_addr);
#elif defined(_WIN32)
    /* the address the route to the outside leaves from: a UDP "connect" picks it, nothing is sent */
    int s = (int)socket(AF_INET, SOCK_DGRAM, 0);
    uint32_t ip = 0;
    struct sockaddr_in a;
    if (loopback()) { if (s >= 0) CLOSE(s); return LOOPBACK; }
    if (s < 0) return 0;
    addr(&a, 0xC0A80001u, 9);           /* 192.168.0.1: any non-local address works */
    if (connect(s, (struct sockaddr *)&a, sizeof a) == 0) {
        socklen_t_ l = sizeof a;
        if (getsockname(s, (struct sockaddr *)&a, &l) == 0) ip = ntohl(a.sin_addr.s_addr);
    }
    CLOSE(s);
    return ip;
#else
    SceNetCtlInfo i;
    struct in_addr a;
    memset(&i, 0, sizeof i);
    if (sceNetCtlInetGetInfo(SCE_NETCTL_INFO_GET_IP_ADDRESS, &i) < 0 || !inet_aton(i.ip_address, &a)) return 0;
    return ntohl(a.s_addr);
#endif
}

int pn_resolve(const char *name, uint32_t *ip) {
    struct hostent *h;
    struct in_addr a;
#if defined(_WIN32)
    a.s_addr = inet_addr(name);
    if (a.s_addr != INADDR_NONE) { *ip = ntohl(a.s_addr); return 1; }
#else
    if (inet_aton(name, &a)) { *ip = ntohl(a.s_addr); return 1; }
#endif
    h = gethostbyname(name);
    if (!h || h->h_length != 4 || !h->h_addr_list[0]) return 0;
    memcpy(&a, h->h_addr_list[0], 4);
    *ip = ntohl(a.s_addr);
    return 1;
}

/* ---- ad-hoc (Vita) ------------------------------------------------------------------------ */
#if defined(__vita__)
#define ADHOC_PORT 21800                /* the PDP port: the LAN link's first UDP port, for symmetry */
static int g_pdp = -1;
static uint8_t g_mac[6];

int pn_adhoc_open(uint8_t mac[6]) {
    static int tried;
    SceNetAdhocctlAdhocId id;
    SceNetEtherAddr a;
    int r;
    if (g_pdp >= 0) { memcpy(mac, g_mac, 6); return 1; }
    if (tried || !pn_init()) return 0;
    tried = 1;
    if ((r = sceSysmoduleLoadModule(SCE_SYSMODULE_PSPNET_ADHOC)) < 0) { rt_log("adhoc: module not loaded (%08x)", (unsigned)r); return 0; }
    if ((r = sceNetAdhocInit()) < 0) { rt_log("adhoc: sceNetAdhocInit failed (%08x)", (unsigned)r); return 0; }
    memset(&id, 0, sizeof id);
    id.type = SCE_NET_ADHOCCTL_ADHOCTYPE_RESERVED;
    memcpy(id.data, "NFS300001", SCE_NET_ADHOCCTL_ADHOCID_LEN);   /* the title id: only this game's group */
    if ((r = sceNetAdhocctlInit(&id)) < 0 && r != (int)SCE_ERROR_NET_ADHOCCTL_ALREADY_INITIALIZED) {
        rt_log("adhoc: sceNetAdhocctlInit failed (%08x)", (unsigned)r);
        sceNetAdhocTerm();
        return 0;
    }
    memset(&a, 0, sizeof a);
    if ((r = sceNetAdhocctlGetEtherAddr(&a)) < 0) { rt_log("adhoc: no MAC address (%08x)", (unsigned)r); return 0; }
    if ((g_pdp = sceNetAdhocPdpCreate(&a, ADHOC_PORT, 16384, 0)) < 0) {
        rt_log("adhoc: PDP socket not created (%08x)", (unsigned)g_pdp);
        g_pdp = -1;
        return 0;
    }
    memcpy(g_mac, a.data, 6);
    memcpy(mac, g_mac, 6);
    {
        int st = -1;
        sceNetCtlAdhocGetState(&st);
        rt_log("adhoc: up, MAC %02x:%02x:%02x:%02x:%02x:%02x, state %d", g_mac[0], g_mac[1], g_mac[2], g_mac[3], g_mac[4], g_mac[5], st);
    }
    return 1;
}

int pn_adhoc_send(const uint8_t mac[6], const void *p, int n) {
    SceNetEtherAddr a;
    int r;
    if (g_pdp < 0) return PN_ERR;
    memcpy(a.data, mac, 6);
    r = sceNetAdhocPdpSend(g_pdp, &a, ADHOC_PORT, p, n, 0, SCE_NET_ADHOC_F_NONBLOCK);
    if (r >= 0) return n;
    {
        static int logged;
        if (logged++ < 4) rt_log("adhoc: send failed (%08x)", (unsigned)r);
    }
    return PN_AGAIN;
}

int pn_adhoc_recv(uint8_t mac[6], void *p, int n) {
    SceNetEtherAddr a;
    SceUShort16 port = 0;
    int len = n, r;
    if (g_pdp < 0) return PN_ERR;
    r = sceNetAdhocPdpRecv(g_pdp, &a, &port, p, &len, 0, SCE_NET_ADHOC_F_NONBLOCK);
    if (r < 0) return PN_AGAIN;        /* nothing waiting (or a packet too big: dropped) */
    memcpy(mac, a.data, 6);
    return len;
}
#else
int pn_adhoc_open(uint8_t mac[6]) { (void)mac; return 0; }
int pn_adhoc_send(const uint8_t mac[6], const void *p, int n) { (void)mac; (void)p; (void)n; return PN_ERR; }
int pn_adhoc_recv(uint8_t mac[6], void *p, int n) { (void)mac; (void)p; (void)n; return PN_ERR; }
#endif
