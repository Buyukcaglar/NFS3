/* A TLS client over a connected, non-blocking socket from src/platform/net.h (mbedTLS underneath).
 * Every call returns at once; the caller polls. */
#ifndef ONLINE_TLS_H
#define ONLINE_TLS_H

typedef struct Tls Tls;

Tls *tls_open(int sock, const char *host);   /* starts the handshake; NULL if out of memory */
int tls_handshake(Tls *t);                    /* 1 done, 0 still going, -1 failed (logged) */
int tls_send(Tls *t, const void *p, int n);   /* bytes taken, 0 would block, -1 failed */
int tls_recv(Tls *t, void *p, int n);         /* bytes, 0 nothing yet, -1 closed or failed */
void tls_close(Tls *t);                       /* also closes the socket */
void tls_random(void *p, int n);              /* random bytes from the TLS generator (WebSocket masks) */

#endif
