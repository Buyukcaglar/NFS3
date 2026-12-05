/* PS3 host services: newlib + PSL1GHT librt for files, lv2 for time and memory. */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <sys/memory.h>
#include <sys/systime.h>

#include "plat.h"

void *plat_alloc_arena(uint32_t size) {
    sys_mem_addr_t addr = 0;
    size = (size + 0xFFFFFu) & ~0xFFFFFu;               /* lv2 hands out 1 MB pages */
    if (sysMemoryAllocate(size, SYS_MEMORY_PAGE_SIZE_1M, &addr)) return NULL;
    memset((void *)(uintptr_t)addr, 0, size);
    return (void *)(uintptr_t)addr;
}

/* deterministic mode (core.c; USER/det): the clocks are virtual, and a sleep moves the clock instead */
extern int x86_det;
extern uint64_t rt_det_us;

uint32_t plat_ticks_ms(void) { return x86_det ? (uint32_t)(rt_det_us / 1000u) : (uint32_t)(sysGetSystemTime() / 1000); }
/* the PPU time base: a register read, cheap enough for the scheduler's time slices (sched.c) */
uint64_t plat_ticks_us(void) {
    static u64 freq;
    u64 tb;
    if (x86_det) return rt_det_us;
    if (!freq) freq = sysGetTimebaseFrequency();
    asm volatile("1: mftb %0; cmpwi 7,%0,0; beq- 7,1b" : "=r"(tb) : : "cr7");   /* low word 0: read again (Cell erratum) */
    return tb / (freq / 1000000u);
}

void plat_sleep_ms(uint32_t ms) {
    if (x86_det) { rt_det_us += (uint64_t)ms * 1000u; return; }
    usleep(ms * 1000u);
}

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

/* ---- threads: lv2 PPU threads and semaphores ---------------------------------------- */
#include <lv2/thread.h>
#include <sys/sem.h>
#include <sys/thread.h>

struct PlatSem { sys_sem_t s; };

PlatSem *plat_sem_new(void) {
    PlatSem *p = (PlatSem *)calloc(1, sizeof *p);
    sys_sem_attr_t a;
    memset(&a, 0, sizeof a);
    a.attr_protocol = SYS_SEM_ATTR_PROTOCOL;
    a.attr_pshared = SYS_SEM_ATTR_PSHARED;
    memcpy(a.name, "nfs3sem", 8);
    if (sysSemCreate(&p->s, &a, 0, 0x7FFFFFFF)) { free(p); return NULL; }
    return p;
}

void plat_sem_wait(PlatSem *p) { sysSemWait(p->s, 0); }

void plat_sem_post(PlatSem *p) { sysSemPost(p->s, 1); }

int plat_thread_start(void (*fn)(void *), void *arg, uint32_t stack_size) {
    sys_ppu_thread_t t;
    return sysThreadCreate(&t, fn, arg, 1500, stack_size, 0, (char *)"guest");
}

void plat_thread_exit(void) { sysThreadExit(0); }

int plat_worker_start(void (*fn)(void *), void *arg, uint32_t stack_size) {
    sys_ppu_thread_t t;
    return sysThreadCreate(&t, fn, arg, 1500, stack_size, 0, (char *)"worker");
}

int plat_helper_start(void (*fn)(void *), void *arg, uint32_t stack_size) { (void)fn; (void)arg; (void)stack_size; return -1; }
int plat_cpu_id(void) { return -1; }
void plat_relax(void) { }
