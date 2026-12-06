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

/* deterministic mode (core.c; USER/det): the clocks are virtual, and a sleep moves the clock instead */
extern int x86_det;
extern uint64_t rt_det_us;
uint32_t plat_ticks_ms(void) { return x86_det ? (uint32_t)(rt_det_us / 1000u) : (uint32_t)(sceKernelGetProcessTimeWide() / 1000); }
uint64_t plat_ticks_us(void) { return x86_det ? rt_det_us : (uint64_t)sceKernelGetProcessTimeWide(); }

void plat_sleep_ms(uint32_t ms) {
    if (x86_det) { rt_det_us += (uint64_t)ms * 1000u; return; }
    sceKernelDelayThread(ms * 1000u);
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

/* The x87 keeps subnormal numbers and NaN payloads. The Vita starts threads with the VFP's
 * flush-to-zero (FPSCR bit 24) and default-NaN (bit 25) modes on, which turn subnormals into zero
 * and every NaN into one value: the x87 self-test failed 20 of 1,112 cases that way (2026-12-04, all
 * on subnormal inputs). Every thread that runs game code clears both; USER/fpsys (one-shot, for
 * measuring the cost) keeps the system's mode. */
int plat_fp_system;
uint32_t plat_fpscr(void) { uint32_t f; __asm__ volatile("vmrs %0, fpscr" : "=r"(f)); return f; }
void plat_fp_setup(void) {
    uint32_t f = plat_fpscr();
    if (plat_fp_system) return;
    f &= ~((1u << 24) | (1u << 25));
    __asm__ volatile("vmsr fpscr, %0" : : "r"(f) : "memory");
}

static int start_tramp(SceSize args, void *argp) {
    Start st = *(Start *)argp;            /* the kernel passes a copy of the Start block */
    (void)args;
    plat_fp_setup();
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

/* a guest thread entering parallel regions (sched.c, the sound mixer) goes to core 2, free unless
 * split native loops are on: the game threads stay where they are and the worker keeps core 1 */
static void par_core(void) {
    int r = sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), SCE_KERNEL_CPU_MASK_USER_2);
    rt_log("sched: parallel thread moved to core 2 (%s)", r < 0 ? "refused" : "ok");
}

void plat_note_main_thread(void) {
    if (g_nguest < 64) g_guest[g_nguest++] = sceKernelGetThreadId();
    rt_pin_hook = pin;
    rt_par_core_hook = par_core;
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

int plat_cpu_id(void) { return sceKernelGetCpuId(); }
void plat_relax(void) { sceKernelDelayThread(50); }

/* on core 2, below the game threads' priority (and so the audio thread's): split native loops (native.c) */
int plat_helper_start(void (*fn)(void *), void *arg, uint32_t stack_size) {
    Start st;
    SceUID t = sceKernelCreateThread("helper", start_tramp, 0x10000100 + 8, stack_size, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL);
    if (t < 0) return -1;
    st.fn = fn; st.arg = arg;
    return sceKernelStartThread(t, sizeof st, &st) < 0 ? -1 : 0;
}

/* ---- profile-guided optimisation (tools/vita/build_vita.py --pgo gen) ---------------------------
 * The instrumented build lists its profile records in the section gcov_info (-fprofile-info-section);
 * vita_pgo_dump writes each one to ux0:data/NFS3/pgo/<object name>.gcda, as GCC's freestanding way
 * does (the process never exits normally here, and the names GCC embeds carry the build host's path
 * separators). The build fetches them and compiles again with -fprofile-use. Not in normal builds. */
#if defined(NFS3_PGO_GEN)
struct gcov_info;
void __gcov_info_to_gcda(const struct gcov_info *, void (*)(const char *, void *), void (*)(const void *, unsigned, void *),
                         void *(*)(unsigned, void *), void *);
extern const struct gcov_info *const __start_gcov_info[], *const __stop_gcov_info[];
/* this libgcov lacks the time-profile merge; the records here are written whole, never merged */
void __gcov_merge_time_profile(long long *counters, unsigned n) { (void)counters; (void)n; }
/* nor the time profiler and indirect-call hooks (thread-local in libgcov): stand-ins, so the profile
 * has block and branch counts but no indirect-call targets */
long long __gcov_time_profiler_counter;
struct { void *callee; long long *counters; } __gcov_indirect_call;
void __gcov_indirect_call_profiler_v4(long long value, void *cur_func) { (void)value; (void)cur_func; }
static FILE *pgo_f;
static void pgo_name(const char *name, void *arg) {
    const char *b = name, *p;
    char path[512];
    (void)arg;
    for (p = name; *p; p++) if (*p == '/' || *p == '\\' || *p == '#') b = p + 1;
    snprintf(path, sizeof path, "ux0:data/NFS3/pgo/%s", b);
    pgo_f = fopen(path, "wb");
    if (!pgo_f) rt_log("pgo: cannot write %s", path);
}
static void pgo_write(const void *d, unsigned n, void *arg) { (void)arg; if (pgo_f) fwrite(d, 1, n, pgo_f); }
static void *pgo_alloc(unsigned n, void *arg) { (void)arg; return malloc(n); }
void vita_pgo_dump(void) {
    const struct gcov_info *const *p;
    unsigned n = 0;
    mkdir("ux0:data/NFS3/pgo", 0777);
    for (p = __start_gcov_info; p < __stop_gcov_info; p++) {
        __gcov_info_to_gcda(*p, pgo_name, pgo_write, pgo_alloc, NULL);
        if (pgo_f) { fclose(pgo_f); pgo_f = NULL; n++; }
    }
    rt_log("pgo: %u profiles written to ux0:data/NFS3/pgo", n);
}
#endif
