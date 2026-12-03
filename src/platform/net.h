/* Host networking for the Winsock layer (src/runtime/win_sock.c): plain IPv4 TCP and UDP sockets,
 * always non-blocking. One implementation (net_bsd.c) serves Windows, the PS3 (libnet) and the
 * Vita (SceNet through newlib). Addresses and ports are in host byte order. */
#ifndef PLAT_NET_H
#define PLAT_NET_H

#include <stdint.h>

#define PN_ERR (-1)                     /* failed (pn_error has the reason) */
#define PN_AGAIN (-2)                   /* would block: try again later */

enum { PN_OK, PN_EINUSE, PN_EREFUSED, PN_ERESET, PN_ENOTCONN, PN_EOTHER };

int pn_init(void);                      /* 1 when the network can be used */
int pn_socket(int tcp);                 /* a non-blocking socket, or PN_ERR */
void pn_close(int s);
int pn_bind(int s, uint32_t ip, uint16_t port, int reuse);
int pn_broadcast(int s);                /* allow sending to 255.255.255.255 */
int pn_nodelay(int s);
int pn_listen(int s, int backlog);
int pn_accept(int s, uint32_t *ip, uint16_t *port);      /* new socket, PN_AGAIN or PN_ERR */
int pn_connect(int s, uint32_t ip, uint16_t port);       /* 0 done, PN_AGAIN in progress, PN_ERR */
int pn_connected(int s);                /* after PN_AGAIN: 1 done, 0 still going, PN_ERR failed */
int pn_send(int s, const void *p, int n);                /* bytes, PN_AGAIN or PN_ERR */
int pn_recv(int s, void *p, int n);                      /* bytes, 0 closed, PN_AGAIN or PN_ERR */
int pn_sendto(int s, const void *p, int n, uint32_t ip, uint16_t port);
int pn_recvfrom(int s, void *p, int n, uint32_t *ip, uint16_t *port);
int pn_readable(int s);                 /* 1 data (or a connection, or closed), 0 none */
int pn_sockname(int s, uint32_t *ip, uint16_t *port);
int pn_error(void);                     /* PN_E* of the last failure */
uint32_t pn_local_ip(void);             /* this machine's address on the local network, 0 if none */
int pn_resolve(const char *name, uint32_t *ip);          /* 1 on success */

/* Wireless ad-hoc (the Vita's PSP-compatible stack; nothing on the other hosts): datagrams between
 * nearby consoles, addressed by MAC, with no access point. pn_adhoc_open joins the game's ad-hoc
 * group and gives our MAC: 1 when up. Sends to ff:ff:ff:ff:ff:ff reach every member. */
int pn_adhoc_open(uint8_t mac[6]);
int pn_adhoc_send(const uint8_t mac[6], const void *p, int n);   /* bytes, PN_AGAIN or PN_ERR */
int pn_adhoc_recv(uint8_t mac[6], void *p, int n);             /* bytes, PN_AGAIN when none, PN_ERR */

#endif
