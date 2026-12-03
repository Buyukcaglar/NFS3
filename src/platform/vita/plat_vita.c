/* PS Vita host services: VitaSDK newlib for files, the kernel for time. */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/cpu.h>
#include <psp2/kernel/threadmgr.h>

#include "plat.h"
#include "rt.h"

void *plat_alloc_arena(uint32_t size) { return calloc(1, size); }

uint32_t plat_ticks_ms(void) { return (uint32_t)(sceKernelGetProcessTimeWide() / 1000); }
uint64_t plat_ticks_us(void) { return (uint64_t)sceKernelGetProcessTimeWide(); }

void plat_sleep_ms(uint32_t ms) { sceKernelDelayThread(ms * 1000u); }

int plat_mkdir(const char *path) { return mkdir(path, 0777); }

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

/* ---- threads: kernel threads and semaphores ----------------------------------------- */
struct PlatSem { SceUID s; };

PlatSem *plat_sem_new(void) {
    PlatSem *p = (PlatSem *)calloc(1, sizeof *p);
    p->s = sceKernelCreateSema("nfs3sem", 0, 0, 0x7FFFFFFF, NULL);
    if (p->s < 0) { free(p); return NULL; }
    return p;
}

void plat_sem_wait(PlatSem *p) { sceKernelWaitSema(p->s, 1, NULL); }

void plat_sem_post(PlatSem *p) { sceKernelSignalSema(p->s, 1); }

typedef struct { void (*fn)(void *); void *arg; } Start;

static int start_tramp(SceSize args, void *argp) {
    Start st = *(Start *)argp;            /* the kernel passes a copy of the Start block */
    (void)args;
    st.fn(st.arg);
    return sceKernelExitDeleteThread(0);
}

/* guest host threads (and the main one), for rt_pin_hook */
static SceUID g_guest[64];
static int g_nguest;

static void pin(int one_core) {
    int i;
    for (i = 0; i < g_nguest; i++)
        sceKernelChangeThreadCpuAffinityMask(g_guest[i], one_core ? SCE_KERNEL_CPU_MASK_USER_0 : SCE_KERNEL_CPU_MASK_USER_ALL);
}

void plat_note_main_thread(void) {
    if (g_nguest < 64) g_guest[g_nguest++] = sceKernelGetThreadId();
    rt_pin_hook = pin;
}

int plat_thread_start(void (*fn)(void *), void *arg, uint32_t stack_size) {
    Start st;
    SceUID t = sceKernelCreateThread("guest", start_tramp, 0x10000100, stack_size, 0, 0, NULL);
    if (t < 0) return -1;
    if (g_nguest < 64) g_guest[g_nguest++] = t;
    st.fn = fn; st.arg = arg;
    return sceKernelStartThread(t, sizeof st, &st) < 0 ? -1 : 0;
}

void plat_thread_exit(void) { sceKernelExitDeleteThread(0); }

/* on core 1: the game's threads run on core 0 (or all three, when the scheduler lets them spread) */
int plat_worker_start(void (*fn)(void *), void *arg, uint32_t stack_size) {
    Start st;
    SceUID t = sceKernelCreateThread("worker", start_tramp, 0x10000100, stack_size, 0, SCE_KERNEL_CPU_MASK_USER_1, NULL);
    if (t < 0) return -1;
    st.fn = fn; st.arg = arg;
    return sceKernelStartThread(t, sizeof st, &st) < 0 ? -1 : 0;
}
