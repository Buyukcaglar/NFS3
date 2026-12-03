/* TLS client (tls.h) on mbedTLS 3.6 with the configuration in tls_config.h and the roots in ca_roots.h. */
#include <stdlib.h>
#include <string.h>

#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"

#include "mbedtls/platform_time.h"

#include "ca_roots.h"
#include "net.h"
#include "plat.h"
#include "rt.h"
#include "tls.h"

#if defined(_WIN32)
#include <windows.h>
#include <bcrypt.h>
#elif defined(__PPU__)
#include <lv2/system.h>
#else
#include <psp2/kernel/rng.h>
#endif

/* the platform's random source, which mbedTLS's entropy pool draws on */
int mbedtls_hardware_poll(void *data, unsigned char *out, size_t len, size_t *olen) {
    (void)data;
#if defined(_WIN32)
    if (BCryptGenRandom(NULL, out, (ULONG)len, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) return -1;
#elif defined(__PPU__)
    {
        size_t k = 0;
        while (k < len) {                   /* at most 0x1000 bytes per call */
            size_t n = len - k > 0x1000 ? 0x1000 : len - k;
            if (sysGetRandomNumber(out + k, n) != 0) return -1;
            k += n;
        }
    }
#else
    {
        size_t k = 0;
        while (k < len) {                   /* at most 64 bytes per call */
            size_t n = len - k > 64 ? 64 : len - k;
            if (sceKernelGetRandomNumber(out + k, n) < 0) return -1;
            k += n;
        }
    }
#endif
    *olen = len;
    return 0;
}

mbedtls_ms_time_t mbedtls_ms_time(void) { return (mbedtls_ms_time_t)plat_ticks_ms(); }

static struct {
    int ready;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_x509_crt roots;
} g_tls;

struct Tls {
    int sock;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
};

static int setup(void) {
    int r;
    if (g_tls.ready) return g_tls.ready > 0;
    g_tls.ready = -1;
    mbedtls_entropy_init(&g_tls.entropy);
    mbedtls_ctr_drbg_init(&g_tls.drbg);
    mbedtls_x509_crt_init(&g_tls.roots);
    r = mbedtls_ctr_drbg_seed(&g_tls.drbg, mbedtls_entropy_func, &g_tls.entropy, (const unsigned char *)"nfs3-online", 11);
    if (r) { rt_log("tls: random generator failed (-%x)", (unsigned)-r); return 0; }
    r = mbedtls_x509_crt_parse(&g_tls.roots, (const unsigned char *)ca_roots_pem, sizeof ca_roots_pem);
    if (r < 0) { rt_log("tls: root certificates rejected (-%x)", (unsigned)-r); return 0; }
    g_tls.ready = 1;
    return 1;
}

void tls_random(void *p, int n) {
    if (setup()) mbedtls_ctr_drbg_random(&g_tls.drbg, (unsigned char *)p, (size_t)n);
}

static int bio_send(void *ctx, const unsigned char *p, size_t n) {
    int r = pn_send(((Tls *)ctx)->sock, p, (int)n);
    return r == PN_AGAIN ? MBEDTLS_ERR_SSL_WANT_WRITE : r < 0 ? MBEDTLS_ERR_SSL_INTERNAL_ERROR : r;
}
static int bio_recv(void *ctx, unsigned char *p, size_t n) {
    int r = pn_recv(((Tls *)ctx)->sock, p, (int)n);
    return r == PN_AGAIN ? MBEDTLS_ERR_SSL_WANT_READ : r < 0 ? MBEDTLS_ERR_SSL_INTERNAL_ERROR : r;   /* 0: closed */
}

Tls *tls_open(int sock, const char *host) {
    Tls *t;
    if (!setup() || !(t = (Tls *)calloc(1, sizeof *t))) return NULL;
    t->sock = sock;
    mbedtls_ssl_init(&t->ssl);
    mbedtls_ssl_config_init(&t->conf);
    if (mbedtls_ssl_config_defaults(&t->conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT) ||
        (mbedtls_ssl_conf_authmode(&t->conf, MBEDTLS_SSL_VERIFY_REQUIRED), 0) ||
        (mbedtls_ssl_conf_ca_chain(&t->conf, &g_tls.roots, NULL), 0) ||
        (mbedtls_ssl_conf_rng(&t->conf, mbedtls_ctr_drbg_random, &g_tls.drbg), 0) ||
        mbedtls_ssl_setup(&t->ssl, &t->conf) || mbedtls_ssl_set_hostname(&t->ssl, host)) {
        rt_log("tls: setup failed");
        mbedtls_ssl_free(&t->ssl);
        mbedtls_ssl_config_free(&t->conf);
        free(t);
        return NULL;
    }
    mbedtls_ssl_set_bio(&t->ssl, t, bio_send, bio_recv, NULL);
    return t;
}

int tls_handshake(Tls *t) {
    int r = mbedtls_ssl_handshake(&t->ssl);
    if (r == 0) return 1;
    if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) return 0;
    {
        uint32_t v = mbedtls_ssl_get_verify_result(&t->ssl);
        rt_log("tls: handshake failed (-%x%s)", (unsigned)-r, v && v != 0xFFFFFFFFu ? ", certificate not trusted" : "");
    }
    return -1;
}

int tls_send(Tls *t, const void *p, int n) {
    int r = mbedtls_ssl_write(&t->ssl, (const unsigned char *)p, (size_t)n);
    if (r >= 0) return r;
    return r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE ? 0 : -1;
}

int tls_recv(Tls *t, void *p, int n) {
    int r = mbedtls_ssl_read(&t->ssl, (unsigned char *)p, (size_t)n);
    if (r > 0) return r;
    if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) return 0;
    return -1;                              /* 0 (closed), close-notify or an error */
}

void tls_close(Tls *t) {
    if (!t) return;
    mbedtls_ssl_close_notify(&t->ssl);
    mbedtls_ssl_free(&t->ssl);
    mbedtls_ssl_config_free(&t->conf);
    pn_close(t->sock);
    free(t);
}
