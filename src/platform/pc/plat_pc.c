/* PC (reference build) host services, POSIX-style API as provided by MinGW and Linux. */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <sched.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "plat.h"

void *plat_alloc_arena(uint32_t size) { return calloc(1, size); }

/* deterministic mode (core.c): the clocks are virtual, and a sleep moves the clock instead */
extern int x86_det;
extern uint64_t rt_det_us;

uint64_t plat_ticks_us(void) {
    struct timespec ts;
    if (x86_det) return rt_det_us;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

uint32_t plat_ticks_ms(void) {
    struct timespec ts;
    if (x86_det) return (uint32_t)(rt_det_us / 1000u);
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u);
}

void plat_sleep_ms(uint32_t ms) {
    struct timespec ts;
    if (x86_det) { rt_det_us += (uint64_t)ms * 1000u; return; }
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

int plat_mkdir(const char *path) {
#ifdef _WIN32
    return mkdir(path);
#else
    return mkdir(path, 0755);
#endif
}

int plat_rmdir(const char *path) { return rmdir(path); }

int plat_is_dir(const char *path) {
    struct stat st;
    if (stat(path, &st)) return -1;
    return S_ISDIR(st.st_mode) ? 1 : 0;
}

struct PlatDir {
    DIR *d;
    char path[1024];
};

PlatDir *plat_opendir(const char *path) {
    DIR *d = opendir(path);
    PlatDir *p;
    if (!d) return NULL;
    p = (PlatDir *)calloc(1, sizeof *p);
    p->d = d;
    snprintf(p->path, sizeof p->path, "%s", path);
    return p;
}

int plat_readdir(PlatDir *p, char *name, uint32_t namesz, uint32_t *size, int *is_dir) {
    struct dirent *e = readdir(p->d);
    char full[1400];
    struct stat st;
    if (!e) return 0;
    snprintf(name, namesz, "%s", e->d_name);
    snprintf(full, sizeof full, "%s/%s", p->path, e->d_name);
    *size = 0; *is_dir = 0;
    if (!stat(full, &st)) { *size = (uint32_t)st.st_size; *is_dir = S_ISDIR(st.st_mode) ? 1 : 0; }
    return 1;
}

void plat_closedir(PlatDir *p) {
    closedir(p->d);
    free(p);
}

/* ---- threads: pthreads (MinGW winpthreads on Windows) ------------------------------- */
#include <pthread.h>

struct PlatSem {
    pthread_mutex_t m;
    pthread_cond_t cv;
    int count;
};

PlatSem *plat_sem_new(void) {
    PlatSem *s = (PlatSem *)calloc(1, sizeof *s);
    pthread_mutex_init(&s->m, NULL);
    pthread_cond_init(&s->cv, NULL);
    return s;
}

void plat_sem_wait(PlatSem *s) {
    pthread_mutex_lock(&s->m);
    while (!s->count) pthread_cond_wait(&s->cv, &s->m);
    s->count--;
    pthread_mutex_unlock(&s->m);
}

void plat_sem_post(PlatSem *s) {
    pthread_mutex_lock(&s->m);
    s->count++;
    pthread_cond_signal(&s->cv);
    pthread_mutex_unlock(&s->m);
}

typedef struct { void (*fn)(void *); void *arg; } Start;

static void *start_tramp(void *p) {
    Start st = *(Start *)p;
    free(p);
    st.fn(st.arg);
    return NULL;
}

int plat_thread_start(void (*fn)(void *), void *arg, uint32_t stack_size);
int plat_worker_start(void (*fn)(void *), void *arg, uint32_t stack_size) { return plat_thread_start(fn, arg, stack_size); }
int plat_cpu_id(void) { return -1; }
void plat_relax(void) { sched_yield(); }
/* off on the PC (the helper spins while it waits); NFS3_SPLIT=1 turns it on to check split loops (native.c) */
int plat_helper_start(void (*fn)(void *), void *arg, uint32_t stack_size) {
    const char *e = getenv("NFS3_SPLIT");
    if (!e || e[0] != '1') return -1;
    return plat_thread_start(fn, arg, stack_size);
}
int plat_thread_start(void (*fn)(void *), void *arg, uint32_t stack_size) {
    pthread_t t;
    pthread_attr_t a;
    Start *st = (Start *)malloc(sizeof *st);
    int r;
    st->fn = fn; st->arg = arg;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, stack_size);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    r = pthread_create(&t, &a, start_tramp, st);
    pthread_attr_destroy(&a);
    if (r) free(st);
    return r;
}

void plat_thread_exit(void) { pthread_exit(NULL); }
