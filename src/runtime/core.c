/* Runtime core: guest arena, PE loader, call dispatch, traps. Host-neutral C. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "plat.h"
#include "x86_trace.h"                 /* before x86.h (rt.h), which has an empty fallback X86_ENTER */
#include "rt.h"
#include "autopilot.h"

uint8_t *x86_mem;
X86Fn *x86_imports;
uint32_t g_arena_size = GUEST_ARENA_DEFAULT;
const X86Module *g_module;
char g_host_root[1024];
char g_user_root[1024];
char g_guest_cwd[260] = GUEST_ROOT;
int g_log_api;
const char *volatile rt_waiting;
char rt_last_file[96];

static uint16_t *g_fn_map;              /* code address -> function index + 1 */
static uint32_t g_last_error;

/* host functions reachable from guest code (driver exports, callbacks) */
#define HOST_FN_BASE 0x00100000u
#define HOST_FN_MAX 1024
static X86Fn g_host_fns[HOST_FN_MAX];
static const char *g_host_fn_names[HOST_FN_MAX];
static uint32_t g_host_fn_count;

/* ---- deterministic mode (PC, NFS3_DET=1) -----------------------------------------------
 * Every guest call site ticks a virtual clock by 1 us (x86.h X86_TICK) and every 1000 ticks the
 * running thread yields, so time and thread switches depend only on what the game does. When no
 * thread can run, the scheduler's sleep moves the clock to the next deadline (plat_pc.c). At each
 * presented frame the guest memory, without the thread stacks, is hashed and logged: two lifter
 * builds that translate correctly give the same hashes. NFS3_DET_FRAMES=n ends the run after n. */
int x86_det;
uint64_t rt_det_us;
uint64_t (*rt_det_cmd_hook)(uint32_t *n);
uint64_t (*rt_det_nat_hook)(uint32_t *n);
/* deterministic mode: the mixed sound the game hands over (eacsnd.c), hashed in order; each frame
 * line carries the hash and the number of sample frames since the last one */
static uint64_t det_aud_h = 0xcbf29ce484222325ull;
static uint32_t det_aud_n;
void rt_det_audio(const int16_t *stereo, uint32_t frames) {
    uint32_t i;
    if (!x86_det) return;
    for (i = 0; i < frames * 2u; i++) det_aud_h = (det_aud_h ^ (uint16_t)stereo[i]) * 0x100000001B3ull;
    det_aud_n += frames;
}
static uint32_t g_det_slice, g_det_frames, g_det_end;
uint32_t rt_det_hash_every = 1;         /* hash guest memory every n frames (the PS3 sets 60: 112 MB a hash) */
void x86_det_tick(Cpu *c) {
    rt_det_us++;
    if (++g_det_slice >= 1000u) { g_det_slice = 0; rt_yield(c); }
}
#define MAX_STACKS 64
static uint32_t g_stack_lo[MAX_STACKS], g_stack_hi[MAX_STACKS], g_nstacks;
void rt_det_start(void) {
    const char *e = getenv("NFS3_DET_FRAMES");
#if !defined(X86_DET_TICKS) && (defined(__PPU__) || defined(__powerpc64__) || defined(__vita__))
    /* the virtual clock moves at guest call sites (X86_TICK), which console builds leave out unless
     * built with -DX86_DET_TICKS: without them it would stand still and the game wait forever */
    rt_log("det: deterministic mode refused: this build has no call-site ticks (build with -DX86_DET_TICKS)");
    (void)e;
    return;
#endif
    x86_det = 1;
    g_det_end = e ? (uint32_t)atoi(e) : 0;
    rt_log("det: deterministic mode%s", g_det_end ? "" : " (no frame limit)");
}
static uint64_t det_hash(uint32_t lo, uint32_t hi, uint64_t h) {
    uint32_t a;
    for (a = lo; a + 8 <= hi; a += 8) { uint64_t v; memcpy(&v, x86_mem + a, 8); h = (h ^ v) * 0x100000001B3ull; h ^= h >> 29; }
    return h;
}
void rt_det_frame(void) {
    uint64_t h = 0xcbf29ce484222325ull;
    uint32_t at = 0, i;
    autopilot_carlog();                 /* debug aid, off unless switched on (autopilot.h) */
    if (!x86_det) return;
    g_det_frames++;
    if (rt_det_hash_every > 1 && g_det_frames % rt_det_hash_every) { det_aud_h = 0xcbf29ce484222325ull; det_aud_n = 0; goto det_end; }
    for (;;) {                          /* the arena in address order, skipping every guest stack */
        uint32_t next = g_arena_size, skip_to = 0;
        for (i = 0; i < g_nstacks; i++)
            if (g_stack_hi[i] > at && g_stack_lo[i] < next) { next = g_stack_lo[i] > at ? g_stack_lo[i] : at; skip_to = g_stack_hi[i]; }
        h = det_hash(at, next, h);
        if (next >= g_arena_size) break;
        at = skip_to;
    }
    {   /* the frame's line: guest memory, then (when captured) the ordered renderer commands and the
         * natives' register/x87/stack effects; tools/det_check.py compares each with its reference */
        char extra[192];
        int k = 0;
        extra[0] = 0;
        if (rt_det_cmd_hook) { uint32_t n = 0; uint64_t ch = rt_det_cmd_hook(&n); k += snprintf(extra + k, sizeof extra - (size_t)k, " cmd %016llx n %u", (unsigned long long)ch, n); }
        if (rt_det_nat_hook) { uint32_t n = 0; uint64_t nh = rt_det_nat_hook(&n); k += snprintf(extra + k, sizeof extra - (size_t)k, " nat %016llx n %u", (unsigned long long)nh, n); }
        k += snprintf(extra + k, sizeof extra - (size_t)k, " aud %016llx n %u", (unsigned long long)det_aud_h, det_aud_n);
        det_aud_h = 0xcbf29ce484222325ull; det_aud_n = 0;
        rt_log("det: frame %u t %.3f s hash %016llx%s", g_det_frames, rt_det_us / 1e6, (unsigned long long)h, extra);
    }
    {   /* NFS3_DET_DUMP=frame,...: the whole arena to mem_<frame>.bin (in NFS3_DET_DUMP_DIR, default the
         * working folder); two runs that differ in one input, dumped at the same frame, show where the
         * game keeps what that input changed */
        const char *e = getenv("NFS3_DET_DUMP");
        while (e && *e) {
            char *end;
            if ((uint32_t)strtoul(e, &end, 10) == g_det_frames) {
                char path[512];
                FILE *f;
                const char *d = getenv("NFS3_DET_DUMP_DIR");
                snprintf(path, sizeof path, "%s/mem_%u.bin", d ? d : ".", g_det_frames);
                if ((f = fopen(path, "wb")) != NULL) { fwrite(x86_mem, 1, g_arena_size, f); fclose(f); }
                rt_log("det: arena written to %s", path);
            }
            e = *end ? end + 1 : end;
        }
    }
det_end:
    if (g_det_end && g_det_frames >= g_det_end) { rt_log("det: %u frames, done", g_det_frames); fflush(NULL); _Exit(0); }
}

/* ---- call trace (debug aid) ------------------------------------------------------- */
#define TRACE_N X86_TRACE_N
#define g_trace x86_trace_ring
#define g_trace_pos x86_trace_pos
unsigned int x86_trace_ring[X86_TRACE_N];
unsigned int x86_trace_pos;
volatile int x86_enter_all = 1;         /* every entry to x86_enter_slow: until the watch list is read, and while profiling */
/* NFS3_WATCH=addr[,addr...] (hex): log the registers and stack on entry to those functions */
static uint32_t g_watch[16];
static int g_nwatch = -1;
static void watch_init(void) {
    const char *e = getenv("NFS3_WATCH");
    g_nwatch = 0;
    while (e && *e && g_nwatch < 16) {
        char *end;
        g_watch[g_nwatch++] = (uint32_t)strtoul(e, &end, 16);
        e = *end ? end + 1 : end;
    }
}
static void watch_hit(Cpu *c, uint32_t addr);

/* Profiler (debug aid). Two parts, either or both on:
 *  - sampling (USER/prof, --prof): a host thread samples the running guest thread's call stack about
 *    every millisecond; function entries are counted exactly. rt_prof_dump logs the top functions by
 *    self time (top of the stack) and by inclusive time (anywhere on it), with calls since the last dump.
 *  - timers (USER/time or NFS3_TIME=addr,addr..): exact inclusive time and calls of a few functions,
 *    and a histogram of how often each runs per frame (k ticks of the race loop, for example).
 * Each guest thread has its own shadow stack: entries push, X86_RET pops, and an entry also drops
 * frames whose stack pointer shows they have returned (left without a return). */
#define PROF_N 16384u
#define SMP_N 65536u
#define PSTACK 128
#define PST_N 16
#define TIMER_N 8
static int g_prof, g_timers;
volatile int x86_prof_on;
int rt_prof_on(void) { return g_prof; }
static uint32_t prof_key[PROF_N], prof_smp[PROF_N], prof_incl[PROF_N], prof_call[PROF_N];
static volatile uint32_t smp[SMP_N], smp_w;     /* per sample: depth n, then n addresses, top first */
static uint32_t smp_r;
typedef struct PStack {
    Cpu *c;
    volatile uint32_t addr[PSTACK], esp[PSTACK];
    uint64_t t0[PSTACK];
    uint8_t tim[PSTACK];                /* timer index + 1, or 0 */
    volatile int n;
} PStack;
static PStack g_pst[PST_N];
static PStack *g_pst_last;
static uint32_t tim_addr[TIMER_N], tim_calls[TIMER_N], tim_frame[TIMER_N], tim_hist[TIMER_N][6], g_ntim;
static uint64_t tim_us[TIMER_N];
static uint32_t g_calls_total;          /* guest function entries since the last dump */

static PStack *pst_of(Cpu *c) {
    int i;
    if (g_pst_last && g_pst_last->c == c) return g_pst_last;
    for (i = 0; i < PST_N; i++) {
        if (g_pst[i].c == c) return g_pst_last = &g_pst[i];
        if (!g_pst[i].c) { g_pst[i].c = c; return g_pst_last = &g_pst[i]; }
    }
    return NULL;
}

static void pst_leave(PStack *p, int k) {   /* frame k returns */
    if (p->tim[k]) { uint32_t t = p->tim[k] - 1u; tim_us[t] += plat_ticks_us() - p->t0[k]; }
}

static uint32_t prof_slot(uint32_t a);
static void prof_enter(Cpu *c, uint32_t addr) {
    uint32_t esp = c->r[4], t;
    PStack *p = pst_of(c);
    int n;
    g_calls_total++;
    if (g_prof) prof_call[prof_slot(addr)]++;
    if (!p) return;
    n = p->n;
    while (n > 0 && p->esp[n - 1] <= esp) { n--; if (n < PSTACK) pst_leave(p, n); }   /* returned frames (the stack grows down) */
    if (n < PSTACK) {
        p->addr[n] = addr; p->esp[n] = esp; p->tim[n] = 0;
        for (t = 0; t < g_ntim; t++)
            if (tim_addr[t] == addr) { p->tim[n] = (uint8_t)(t + 1); p->t0[n] = plat_ticks_us(); tim_calls[t]++; tim_frame[t]++; break; }
    }
    p->n = n + 1;
}
/* check build: a lifted function returned with a register changed that the lifter proved it keeps
 * (tools/lifter/preserve.py); the trace names the functions entered last */
void x86_preserve_fail(Cpu *c, uint32_t mask) {
    rt_fatal(c, "preserved-register proof failed: registers %02x changed (most recent function entry %08x)",
             mask, x86_trace_ring[x86_trace_pos & (X86_TRACE_N - 1u)]);
}

void x86_prof_ret(Cpu *c) {
    PStack *p = pst_of(c);
    if (p && p->n > 0) { p->n--; if (p->n < PSTACK) pst_leave(p, p->n); }
}

static uint32_t prof_slot(uint32_t a) {
    uint32_t h = (a * 2654435761u) >> 18;
    while (prof_key[h] && prof_key[h] != a) h = (h + 1) & (PROF_N - 1);
    prof_key[h] = a;
    return h;
}

static void prof_sampler(void *arg) {
    (void)arg;
    for (;;) {
        int n, i, k;
        Cpu *c;
        PStack *p = NULL;
        plat_sleep_ms(1);
        c = rt_running_cpu();
        for (i = 0; c && i < PST_N; i++) if (g_pst[i].c == c) p = &g_pst[i];
        if (!p) continue;
        n = p->n; if (n > PSTACK) n = PSTACK;
        k = n > 48 ? 48 : n;
        smp[smp_w++ & (SMP_N - 1)] = (uint32_t)k;
        for (i = 0; i < k; i++) smp[smp_w++ & (SMP_N - 1)] = p->addr[n - 1 - i];
    }
}

void rt_prof_start(void) {
    if (g_prof) return;
    g_prof = 1;
    x86_prof_on = 1; x86_enter_all = 1;
    plat_thread_start(prof_sampler, NULL, 64 * 1024);
    rt_log("profiler on");
}

void rt_prof_timers(const char *list) {
    while (list && *list && g_ntim < TIMER_N) {
        char *end;
        uint32_t a = (uint32_t)strtoul(list, &end, 16);
        if (end == list) break;
        if (a) tim_addr[g_ntim++] = a;
        list = *end ? end + 1 : end;
    }
    if (!g_ntim) return;
    g_timers = 1;
    x86_prof_on = 1; x86_enter_all = 1;
    rt_log("profiler: %u timed functions", g_ntim);
}
int rt_prof_timers_on(void) { return g_timers; }

/* end of a frame (rt_frame_stat): per timed function, how often it ran in this frame */
static void prof_frame_end(void) {
    uint32_t t;
    for (t = 0; t < g_ntim; t++) { tim_hist[t][tim_frame[t] > 5 ? 5 : tim_frame[t]]++; tim_frame[t] = 0; }
}

void rt_prof_dump(void) {
    uint32_t i, k, w = smp_w, total = 0, top[24];
    if (g_timers) {
        char buf[1400]; int n = 0;
        for (i = 0; i < g_ntim && n < 1200; i++) {
            n += snprintf(buf + n, sizeof buf - (size_t)n, " %x:%.1fms/%u(%u %u %u %u %u %u)", tim_addr[i],
                          tim_us[i] / 1000.0, tim_calls[i], tim_hist[i][0], tim_hist[i][1], tim_hist[i][2], tim_hist[i][3],
                          tim_hist[i][4], tim_hist[i][5]);
            tim_us[i] = 0; tim_calls[i] = 0; memset(tim_hist[i], 0, sizeof tim_hist[i]);
        }
        rt_log("time: (ms/calls since last; frames with 0..5+ calls)%s; FDIV flag %u", buf, LD32(0x567858u));
    }
    if (!g_prof) { rt_log("prof: %u guest calls", g_calls_total); g_calls_total = 0; return; }
    while (smp_r != w) {
        uint32_t n = smp[smp_r++ & (SMP_N - 1)], i, j, seen[48];
        if (n > 48 || (uint32_t)(w - smp_r) < n) { smp_r = w; break; }
        for (i = 0; i < n; i++) {
            uint32_t a = smp[(smp_r + i) & (SMP_N - 1)];
            if (!i) { prof_smp[prof_slot(a)]++; total++; }
            for (j = 0; j < i && seen[j] != a; j++) {}
            seen[i] = a;
            if (j == i) prof_incl[prof_slot(a)]++;
        }
        smp_r += n;
    }
    for (k = 0; k < 24; k++) {
        uint32_t best = PROF_N;
        for (i = 0; i < PROF_N; i++)
            if (prof_key[i] && prof_smp[i] && (best == PROF_N || prof_smp[i] > prof_smp[best])) {
                uint32_t j; for (j = 0; j < k && top[j] != i; j++) {}
                if (j == k) best = i;
            }
        if (best == PROF_N) break;
        top[k] = best;
    }
    {   /* self: percent of samples (tenths) and exact calls since the last dump */
        char buf[1400]; int n = 0;
        uint32_t j;
        for (j = 0; j < k && n < 1300; j++) {
            uint32_t pm = total ? prof_smp[top[j]] * 1000u / total : 0;
            n += snprintf(buf + n, sizeof buf - (size_t)n, " %x:%u.%u%%/%u", prof_key[top[j]], pm / 10, pm % 10, prof_call[top[j]]);
        }
        rt_log("prof: %u samples, %u guest calls;%s", total, g_calls_total, buf);
        g_calls_total = 0;
    }
    {   /* inclusive */
        char buf[1400]; int n = 0;
        uint32_t used[24], m;
        for (m = 0; m < 24; m++) {
            uint32_t best = PROF_N, j;
            for (i = 0; i < PROF_N; i++)
                if (prof_key[i] && prof_incl[i] && (best == PROF_N || prof_incl[i] > prof_incl[best])) {
                    for (j = 0; j < m && used[j] != i; j++) {}
                    if (j == m) best = i;
                }
            if (best == PROF_N) break;
            used[m] = best;
            if (n < 1300) {
                uint32_t pm = total ? prof_incl[best] * 1000u / total : 0;
                n += snprintf(buf + n, sizeof buf - (size_t)n, " %x:%u.%u%%", prof_key[best], pm / 10, pm % 10);
            }
        }
        rt_log("prof incl:%s", buf);
    }
    memset(prof_incl, 0, sizeof prof_incl);
    memset(prof_smp, 0, sizeof prof_smp);
    memset(prof_call, 0, sizeof prof_call);
}

/* Frame statistics. Three times per frame are kept apart, because they overlap and cannot be added up:
 *   work      the game thread from the end of one present to the start of the next (CPU work: game,
 *             driver, submission calls);
 *   present   inside the renderer's present: submission of the frame's end, plus every wait there
 *             (the GPU finishing an earlier frame, a fence, the vertical blank);
 *   interval  from one present's end to the next: what the player gets as frame time (work + present).
 * The renderer adds what it knows through rt_frame_record: the part of present spent blocked, GPU
 * completion times, and the display's own events through rt_flip_event (how many vertical blanks each
 * frame really stayed on screen).
 * Histograms have 0.1 ms bins up to 200 ms and an explicit overflow count, with the exact maximum beside
 * them, so a percentile is never clamped (the first version stopped at 49.9 ms). Every frame also goes
 * into a ring of raw records, written to USER/frames.csv after the measurement (rt_frame_dump: when the
 * benchmark autopilot ends), so tails can be examined frame by frame; records lost to a full ring are
 * counted, never silently dropped. */
#define FS_BINS 2000u                   /* 0..199.9 ms in 0.1 ms bins; longer frames are counted in fs_over200 */
#define FS_N 300u
typedef struct { uint32_t hist[FS_BINS], n, over; uint64_t max, sum; } FsHist;
static FsHist fs_work, fs_ivl, fs_pres;
static uint32_t fs_n, fs_over, fs_over33, fs_vb[4];
static uint64_t fs_wait_sum, fs_gpu_sum, fs_draw_sum;
static uint32_t fs_gpu_n;

static void fs_add(FsHist *h, uint64_t us) {
    uint32_t b = (uint32_t)(us / 100u);
    if (b >= FS_BINS) h->over++; else h->hist[b]++;
    h->n++; h->sum += us;
    if (us > h->max) h->max = us;
}
/* the pct-th percentile in 0.1 ms units; FS_BINS when it lies beyond the histogram (then see the maximum) */
static uint32_t fs_pct(const FsHist *h, uint32_t pct) {
    uint32_t want = (h->n * pct + 99u) / 100u, acc = 0, i;
    for (i = 0; i < FS_BINS; i++) { acc += h->hist[i]; if (acc >= want) return i; }
    return FS_BINS;
}
static int fs_fmt(char *o, size_t n, const FsHist *h) {
    uint32_t p[3], i;
    int k;
    p[0] = fs_pct(h, 50); p[1] = fs_pct(h, 95); p[2] = fs_pct(h, 99);
    k = snprintf(o, n, "avg %.1f", h->n ? h->sum / 1000.0 / h->n : 0.0);
    for (i = 0; i < 3; i++)
        k += p[i] >= FS_BINS ? snprintf(o + k, n - (size_t)k, " p%s >200", i == 0 ? "50" : i == 1 ? "95" : "99")
                             : snprintf(o + k, n - (size_t)k, " p%s %u.%u", i == 0 ? "50" : i == 1 ? "95" : "99", p[i] / 10, p[i] % 10);
    k += snprintf(o + k, n - (size_t)k, " max %.1f", h->max / 1000.0);
    return k;
}

/* raw per-frame records */
#define FR_N 16384u
typedef struct { uint32_t id, work, present, wait, gpu, draw, vblanks, flags; } FrameRec;   /* times in us */
static FrameRec *fr_ring;
static uint32_t fr_next, fr_base_id, fr_dropped, fr_id;
static uint64_t fr_prev_end;

/* display events: the flip callback's thread writes, the game thread reads (one writer, one reader).
 * An entry is written whole before the count that publishes it moves. */
#define FLIP_N 64u
static volatile uint32_t flip_w;
static uint32_t flip_r, flip_lost, flip_seq;
static struct { uint32_t vcount; uint64_t us; } flip_q[FLIP_N];
static uint32_t flip_prev_vc; static uint64_t flip_prev_us; static int flip_have;
static uint32_t dsp_vb[5];              /* frames shown for 1, 2, 3, 4, 5+ vertical blanks */
static FsHist fs_disp;                  /* the same as times between flips */
static uint32_t dsp_tot[5], dsp_frames; /* since the windows restarted */

void rt_flip_event(uint32_t vcount, uint64_t us) {
    uint32_t w = flip_w;
    flip_q[w % FLIP_N].vcount = vcount; flip_q[w % FLIP_N].us = us;
#if defined(__GNUC__)
    __sync_synchronize();
#endif
    flip_w = w + 1u;
}

/* the flips since last time: flip k shows frame k, and ends frame k-1's time on screen */
static void flip_collect(void) {
    uint32_t w = flip_w;
    if (w - flip_r > FLIP_N) { flip_lost += w - flip_r - FLIP_N; flip_r = w - FLIP_N; flip_have = 0; }
    while (flip_r != w) {
        uint32_t vc = flip_q[flip_r % FLIP_N].vcount; uint64_t us = flip_q[flip_r % FLIP_N].us;
        flip_r++;
        if (flip_have) {
            uint32_t d = vc - flip_prev_vc;
            dsp_vb[d < 1 ? 0 : d > 5 ? 4 : d - 1]++; dsp_tot[d < 1 ? 0 : d > 5 ? 4 : d - 1]++; dsp_frames++;
            fs_add(&fs_disp, us - flip_prev_us);
            if (fr_ring && flip_seq) {  /* the frame that left the screen: id flip_seq - 1 */
                uint32_t id = flip_seq - 1u;
                if (id >= fr_base_id && id - fr_base_id < fr_next && fr_next - (id - fr_base_id) <= FR_N)
                    fr_ring[(id - fr_base_id) % FR_N].vblanks = d;
            }
        }
        flip_have = 1; flip_prev_vc = vc; flip_prev_us = us; flip_seq++;
    }
}

/* Native A/B (PS3: USER/ab lists native addresses, one-shot): every other 30 frames the listed natives
 * decline (native.c), and each statistics line adds the mean work time of both halves, so one run
 * compares them on the same stretch of road. */
uint32_t rt_nat_ab[16];
int rt_nat_ab_old;
static uint64_t ab_sum[2], ab_all[2];
static uint32_t ab_n[2], ab_alln[2];

/* ---- frame-locked guest clock (benchmarks) -------------------------------------------------
 * USER/fixclock (consoles) or NFS3_FIXCLOCK=1 (PC): the game's clock (timeGetTime, GetTickCount)
 * advances 1/60 s per presented frame (or 1/rt_fixclock_fps s: the file's or variable's number, 10-60,
 * to play the game as a slower console would run it), so a race plays the same simulation whatever a frame costs
 * and two builds can be compared run against run. While no frame is presented for over 100 ms
 * (loading) it follows the host clock, so the game's waits still end. */
int rt_fixclock, rt_fixclock_fps = 60;
static uint64_t fix_us, fix_host;
uint32_t rt_guest_ms(void) {
    uint64_t h;
    if (!rt_fixclock) return plat_ticks_ms();
    h = plat_ticks_us();
    if (!fix_host) fix_us = fix_host = h;
    if (h - fix_host > 100000u) { fix_us += h - fix_host; fix_host = h; }
    return (uint32_t)(fix_us / 1000u);
}
static void fixclock_frame(void) {
    if (!rt_fixclock || !fix_host) return;
    fix_us += 1000000u / (uint32_t)(rt_fixclock_fps >= 10 && rt_fixclock_fps <= 60 ? rt_fixclock_fps : 60);
    fix_host = plat_ticks_us();
}

/* the frame statistics' windows start again here (the autopilot's first race frame), so with the
 * frame-locked clock every run's windows cover the same stretch of the race */
static void fs_clear(void) {
    memset(&fs_work, 0, sizeof fs_work); memset(&fs_ivl, 0, sizeof fs_ivl); memset(&fs_pres, 0, sizeof fs_pres);
    memset(&fs_disp, 0, sizeof fs_disp);
    memset(fs_vb, 0, sizeof fs_vb); memset(dsp_vb, 0, sizeof dsp_vb);
    fs_n = fs_over = fs_over33 = 0; fs_wait_sum = fs_gpu_sum = fs_draw_sum = 0; fs_gpu_n = 0;
}
void rt_frame_stat_restart(const char *why) {
    rt_log("frames: windows restart (%s) at frame id %u", why, fr_id);
    fs_clear();
    memset(dsp_tot, 0, sizeof dsp_tot); dsp_frames = 0;
    fr_next = 0; fr_base_id = fr_id; fr_dropped = 0;      /* the records start with the race too */
}

/* After the measurement: the raw records to USER/frames.csv (PC: the user or game folder), one line a
 * frame, times in microseconds. vblanks is 0 where the display event was not seen (the last frames,
 * or a platform without display events). */
void rt_frame_dump(const char *why) {
    char path[1200];
    FILE *f;
    uint32_t i, n = fr_next < FR_N ? fr_next : FR_N, first = fr_next - n;
    if (!fr_ring || !fr_next) return;
    flip_collect();
    snprintf(path, sizeof path, "%s/frames.csv", g_user_root[0] ? g_user_root : g_host_root);
    if (!(f = fopen(path, "w"))) { rt_log("frames: cannot write %s", path); return; }
    fprintf(f, "# %s; records %u, lost to the ring %u, display events lost %u; display 1/2/3/4/5+ vblanks %u/%u/%u/%u/%u\n",
            why, n, fr_dropped, flip_lost, dsp_tot[0], dsp_tot[1], dsp_tot[2], dsp_tot[3], dsp_tot[4]);
    fprintf(f, "id,work_us,present_us,wait_us,gpu_us,draw_us,vblanks,flags\n");
    for (i = 0; i < n; i++) {
        const FrameRec *r = &fr_ring[(first + i) % FR_N];
        fprintf(f, "%u,%u,%u,%u,%u,%u,%u,%u\n", r->id, r->work, r->present, r->wait, r->gpu, r->draw, r->vblanks, r->flags);
    }
    fclose(f);
    rt_log("frames: %u records written to %s (%s); %u lost to the ring, %u display events lost", n, path, why, fr_dropped, flip_lost);
}

/* Called at the start of each present with the game thread's work time since the previous present
 * returned (vblanks: how long the previous frame stayed on screen where the caller knows; 0 otherwise).
 * Opens the frame's record; rt_frame_record closes it at the end of the present. */
uint32_t rt_bench_frames;
static FrameRec fr_cur;
/* Race frames presented since the autopilot's first race frame (0 before it): the frame records' count. */
uint32_t rt_race_frame(void) { return fr_base_id ? fr_next : 0; }
void rt_frame_stat(uint64_t work_us, uint32_t vblanks) {
    fixclock_frame();
    fs_add(&fs_work, work_us); fs_n++;
    if (work_us > 16683u) fs_over++;
    if (vblanks) fs_vb[vblanks > 3 ? 3 : vblanks - 1]++;
    if (g_timers) prof_frame_end();
    if (rt_nat_ab[0]) {
        ab_sum[rt_nat_ab_old] += work_us; ab_n[rt_nat_ab_old]++;
        if (fs_n % 30u == 0) rt_nat_ab_old ^= 1;
    }
    memset(&fr_cur, 0, sizeof fr_cur);
    fr_cur.id = fr_id; fr_cur.work = work_us > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)work_us;
    fr_cur.flags = (uint32_t)rt_nat_ab_old;
}

void rt_resource(const char *what, uint32_t a, uint32_t b) {
    static uint32_t n;
    n++;
    if ((n & (n - 1u)) == 0) rt_log("resource: %s (%u, %u); %u such events so far", what, a, b, n);
}

void rt_frame_gpu(uint32_t back, uint64_t gpu_us) {
    fs_gpu_sum += gpu_us; fs_gpu_n++;
    if (fr_ring && back >= 1 && back <= fr_next && back < FR_N) fr_ring[(fr_next - back) % FR_N].gpu = (uint32_t)gpu_us;
}

/* The end of a present: what the renderer measured for this frame (microseconds; gpu_us 0 = unknown,
 * and it may describe an earlier frame, whose GPU work has finished by now: gpu_frames_back says which). */
void rt_frame_record(uint64_t present_us, uint64_t wait_us, uint64_t gpu_us, uint32_t gpu_frames_back, uint64_t draw_us) {
    uint64_t now = plat_ticks_us(), ivl = fr_prev_end ? now - fr_prev_end : 0;
    fr_prev_end = now;
    flip_collect();
    fs_add(&fs_pres, present_us);
    if (ivl) { fs_add(&fs_ivl, ivl); if (ivl > 33366u) fs_over33++; }
    fs_wait_sum += wait_us; fs_draw_sum += draw_us;
    if (gpu_us) { fs_gpu_sum += gpu_us; fs_gpu_n++; }
    if (!fr_ring) fr_ring = (FrameRec *)calloc(FR_N, sizeof(FrameRec));
    if (fr_ring) {
        FrameRec *r = &fr_ring[fr_next % FR_N];
        if (fr_next >= FR_N) fr_dropped++;
        fr_cur.present = (uint32_t)present_us; fr_cur.wait = (uint32_t)wait_us; fr_cur.draw = (uint32_t)draw_us;
        *r = fr_cur;
        fr_next++;
        if (gpu_us && gpu_frames_back < fr_next && gpu_frames_back < FR_N) fr_ring[(fr_next - 1u - gpu_frames_back) % FR_N].gpu = (uint32_t)gpu_us;
    }
    fr_id++;
    /* a benchmark of a fixed number of race frames: the records are written when that many are in */
    if (rt_bench_frames && fr_base_id && fr_next == rt_bench_frames) rt_frame_dump("benchmark frame count reached");
    if (fs_n < FS_N) return;
    if (rt_nat_ab[0] && ab_n[0] && ab_n[1]) {
        ab_all[0] += ab_sum[0]; ab_all[1] += ab_sum[1]; ab_alln[0] += ab_n[0]; ab_alln[1] += ab_n[1];
        rt_log("native A/B: natives on %.2f ms, off %.2f ms (this line); all lines on %.2f off %.2f ms",
               ab_sum[0] / 1000.0 / ab_n[0], ab_sum[1] / 1000.0 / ab_n[1],
               ab_all[0] / 1000.0 / ab_alln[0], ab_all[1] / 1000.0 / ab_alln[1]);
        ab_sum[0] = ab_sum[1] = 0; ab_n[0] = ab_n[1] = 0;
    }
    {
        char w[96], iv[96], pr[96], ds[96];
        fs_fmt(w, sizeof w, &fs_work); fs_fmt(iv, sizeof iv, &fs_ivl); fs_fmt(pr, sizeof pr, &fs_pres); fs_fmt(ds, sizeof ds, &fs_disp);
        rt_log("frames: %u, work %s ms, %u over 16.7; on screen 1/2/3+ vblanks %u/%u/%u", fs_n, w, fs_over, fs_vb[0], fs_vb[1], fs_vb[2] + fs_vb[3]);
        rt_log("frame times: to id %u; interval %s ms, %u over 33.4, %u beyond 200; present %s ms (blocked avg %.2f); submission avg %.2f ms; "
               "GPU avg %.2f ms (%u frames); display %u flips: 1/2/3/4/5+ vblanks %u/%u/%u/%u/%u, between flips %s ms; lost: %u display events, %u records",
               fr_id, iv, fs_over33, fs_ivl.over, pr, fs_wait_sum / 1000.0 / fs_n, fs_draw_sum / 1000.0 / fs_n,
               fs_gpu_n ? fs_gpu_sum / 1000.0 / fs_gpu_n : 0.0, fs_gpu_n, fs_disp.n, dsp_vb[0], dsp_vb[1], dsp_vb[2], dsp_vb[3], dsp_vb[4], ds,
               flip_lost, fr_dropped);
    }
    fs_clear();
}

void x86_trace_enter(Cpu *c, uint32_t addr) { X86_ENTER(addr); }

void x86_enter_slow(Cpu *c, uint32_t addr) {
    int i;
    if (g_nwatch < 0) watch_init();
    x86_enter_all = x86_prof_on || g_nwatch > 0;
    if (x86_prof_on) prof_enter(c, addr);
    if (g_nwatch > 0)
        for (i = 0; i < g_nwatch; i++) if (g_watch[i] == addr) watch_hit(c, addr);
    if (g_trace_pos & 63) return;       /* the rest every 64th entry */
    if (!(g_trace_pos & 0xFFFF)) {      /* NFS3_DUMP_AFTER=s: one dump of where the game is, s seconds in */
        static uint32_t at = 1;
        if (at == 1) { const char *e = getenv("NFS3_DUMP_AFTER"); at = e ? plat_ticks_ms() + 1000u * (uint32_t)atoi(e) : 0; }
        if (at && (int32_t)(plat_ticks_ms() - at) >= 0) { at = 0; rt_log("dump (NFS3_DUMP_AFTER), thread %x:", c->thread_id); rt_dump(c); rt_sched_dump(); }
    }
    rt_preempt_point(c);
}

static FILE *g_log;                     /* consoles have no stderr: log to a file */
#define LOG (g_log ? g_log : stderr)

int rt_log_open(const char *path) { return (g_log = fopen(path, "w")) != NULL; }

/* ---- port options: USER/port.txt ----------------------------------------------------------- */
static const char g_cfg_default[] =
    "# Need for Speed III: Hot Pursuit - options of this port (the game keeps its own in its menus).\n"
    "# Delete this file to get the defaults back.\n"
    "\n"
#if defined(__PPU__)
    "# Edge smoothing (multisample anti-aliasing): 0 = off, 2 or 4 samples. On the PS3 it costs\n"
    "# frame rate in busy race scenes (about 40 down to 30 fps with 2), so it starts off.\n"
    "antialias = 0\n"
    "\n"
    "# The TV's shape: 16:9 or 4:3. The game's menu has it too: Options > Graphics > Screen Size.\n"
    "aspect = 16:9\n"
#elif defined(__vita__)
    "# Edge smoothing (multisample anti-aliasing): 0 = off, 4 samples (costs about 0.5 ms of GPU time).\n"
    "antialias = 4\n"
#else
    "# Race resolution: auto (the monitor's own, e.g. 3840x2160 on a 4K screen) or WIDTHxHEIGHT\n"
    "# (e.g. 1920x1080, lighter for older graphics cards). The menus and movies stay 640x480, scaled.\n"
    "resolution = auto\n"
    "\n"
    "# Full screen at the start: 0 = a window, 1 = full screen. Alt+Enter switches at any time.\n"
    "fullscreen = 0\n"
    "\n"
    "# Edge smoothing (multisample anti-aliasing): 0 = off, 2, 4 or 8 samples.\n"
    "antialias = 4\n"
#endif
    "\n"
    "# Texture filtering: mipmaps = 1 smooths far road and scenery (0 = as the original, sharp but\n"
    "# shimmering); anisotropy 1..16 keeps the road sharp at low angles (the PS Vita has none).\n"
    "mipmaps = 1\n"
#if defined(__PPU__)
    "anisotropy = 4\n"
#else
    "anisotropy = 16\n"
#endif
    "\n"
    "# Controller vibration: off, low or high.\n"
    "rumble = high\n"
#if defined(__PPU__)
    "\n"
    "# Logitech steering wheels on USB (Driving Force EX, Pro and GT, G25, G27, G29 in PS3 mode), with\n"
    "# force feedback: wheel = off leaves them alone. wheel_lock: how far the wheel turns lock to lock,\n"
    "# in degrees (40-900). wheel_force: 0 (no forces) to 200 percent of what the game asks for;\n"
    "# wheel_invert = 1 if the forces push the wrong way.\n"
    "wheel = on\n"
    "wheel_lock = 270\n"
    "wheel_force = 100\n"
    "wheel_invert = 0\n"
#elif !defined(__vita__)
    "\n"
    "# Steering wheels (and other joysticks), with force feedback; install the wheel's own driver.\n"
    "# wheel_rotation = 0 steers as the original game: the wheel's whole turn, as far as its driver\n"
    "# (Logitech G HUB, Thrustmaster, Fanatec) lets it turn, is the game's full lock. To keep a wide\n"
    "# setting such as 900 degrees, give it here: the game's full lock is then at wheel_lock degrees.\n"
    "# wheel_force: 0 (no forces) to 200 percent of what the game asks for; wheel_invert = 1 if the\n"
    "# forces push the wrong way. Steering, pedals and buttons are found by themselves; to choose\n"
    "# them, add wheel_steer, wheel_gas, wheel_brake (axis numbers from 0) or wheel_buttons (the pad\n"
    "# button for each wheel button in order: cross, circle, square, triangle, l1, r1, l2, r2,\n"
    "# select, start, l3, r3, up, down, left, right or none).\n"
    "# wheel_gears: an H-shifter, with Transmission on Manual in the game. auto knows Logitech's on a\n"
    "# G29 or G923 (PlayStation version); for others give the shifter's wheel button numbers (from 0) for\n"
    "# 1st, 2nd, ... and reverse last, such as 12, 13, 14, 15, 16, 17, 18; off = none.\n"
    "# wheel_lights = 0 leaves the rev lights of a Logitech G27, G29 or G923 (PlayStation version) off.\n"
    "# Between gears for a second is neutral.\n"
    "# wheel_animation: how far the steering wheel on the dashboard turns lock to lock: game = as in the\n"
    "# original (180 degrees, less at speed), lock = as far as yours at the game's full lock (wheel_lock),\n"
    "# or degrees.\n"
    "# wheel_effects: auto = the wheel plays the springs and vibrations itself; constant = the port works\n"
    "# them out as one force, for a wheel that pulls to one side or feels wrong with auto.\n"
    "wheel_rotation = 0\n"
    "wheel_lock = 270\n"
    "wheel_force = 100\n"
    "wheel_invert = 0\n"
    "wheel_effects = auto\n"
    "wheel_gears = auto\n"
    "wheel_animation = game\n"
    "wheel_lights = 1\n"
    "\n"
    "# 3D sound: the game's D3D/EAX sound mode plays the sounds it places in 3D around you, on every\n"
    "# speaker Windows is set up for (stereo, quad, 5.1, 7.1).\n"
    "# sound_3d = 0 hides that mode. sound_channels = 0 uses as many speakers as Windows is set up\n"
    "# for; 2, 4, 6 or 8 chooses.\n"
    "sound_3d = 1\n"
    "sound_channels = 0\n"
#endif
    "\n"
    "# Language of the game's text: game (what the game folder's nfs3.ini says), english, german,\n"
    "# french, spanish, italian or swedish. Speech follows when the game folder has that language's\n"
    "# speech (most editions: english, some also another one); otherwise it is English.\n"
    "language = game\n"
#if defined(__vita__)
    "\n"
    "# Network play without an access point: adhoc = auto (wireless ad-hoc with nearby PS Vitas\n"
    "# when not connected to Wi-Fi), on (always ad-hoc) or off (Wi-Fi only).\n"
    "adhoc = auto\n"
#endif
    ;

static struct { char key[32], val[64]; } g_cfg[32];
static int g_ncfg = -1;

static void cfg_parse(const char *text) {
    while (*text && g_ncfg < 32) {
        const char *e = strchr(text, '\n'), *eq;
        size_t len = e ? (size_t)(e - text) : strlen(text);
        char line[128], *k, *v, *t;
        if (len >= sizeof line) len = sizeof line - 1;
        memcpy(line, text, len); line[len] = 0;
        text += e ? len + 1 : len;
        if (line[0] == '#' || line[0] == ';' || !(eq = strchr(line, '='))) continue;
        line[eq - line] = 0;
        for (k = line; *k == ' ' || *k == '\t'; k++) ;
        for (t = k + strlen(k); t > k && (t[-1] == ' ' || t[-1] == '\t'); ) *--t = 0;
        for (v = line + (eq - line) + 1; *v == ' ' || *v == '\t'; v++) ;
        for (t = v + strlen(v); t > v && (t[-1] == ' ' || t[-1] == '\t' || t[-1] == '\r'); ) *--t = 0;
        snprintf(g_cfg[g_ncfg].key, sizeof g_cfg[0].key, "%s", k);
        snprintf(g_cfg[g_ncfg].val, sizeof g_cfg[0].val, "%s", v);
        g_ncfg++;
    }
}

#if !defined(__PPU__) && !defined(__vita__)
/* port.txt as v1.3 to v1.3.5 wrote it said wheel_rotation = 900: the steering scaled for a 900
 * degree wheel, full lock at 270 degrees, too quick on wheels set to less or that turn less (#17).
 * A file whose wheel lines are still those defaults gets the new ones, which steer as the original. */
static void cfg_upgrade(const char *path, char **pbuf) {
    static const char old_text[] =
        "# wheel_rotation: how far the wheel's driver lets it turn lock to lock (Logitech G HUB,\n"
        "# Thrustmaster, Fanatec: often 900 degrees); the game's full lock is at wheel_lock degrees.\n";
    static const char new_text[] =
        "# wheel_rotation = 0 steers as the original game: the wheel's whole turn, as far as its driver\n"
        "# (Logitech G HUB, Thrustmaster, Fanatec) lets it turn, is the game's full lock. To keep a wide\n"
        "# setting such as 900 degrees, give it here: the game's full lock is then at wheel_lock degrees.\n";
    /* the value line's newline before it may be the comment's own last one (nothing in between) */
    static const char old_val[] = "\nwheel_rotation = 900\n", new_val[] = "wheel_rotation = 0\n";
    char *buf = *pbuf, *a = strstr(buf, old_text), *a_end, *b, *out, *o;
    size_t n = strlen(buf);
    FILE *f;
    if (!a) return;
    a_end = a + sizeof old_text - 1;
    if (!(b = strstr(a_end - 1, old_val))) return;
    out = (char *)malloc(n + sizeof new_text + 8);
    if (!out) return;
    o = out;
    memcpy(o, buf, (size_t)(a - buf)); o += a - buf;
    memcpy(o, new_text, sizeof new_text - 1); o += sizeof new_text - 1;
    if (b + 1 > a_end) { memcpy(o, a_end, (size_t)(b + 1 - a_end)); o += b + 1 - a_end; }
    memcpy(o, new_val, sizeof new_val - 1); o += sizeof new_val - 1;
    b += sizeof old_val - 1;
    memcpy(o, b, n - (size_t)(b - buf)); o += n - (size_t)(b - buf);
    *o = 0;
    if ((f = fopen(path, "wb"))) { fwrite(out, 1, (size_t)(o - out), f); fclose(f); }
    rt_log("port.txt: wheel_rotation 900 (the old default) now 0, steering as the original game");
    free(buf);
    *pbuf = out;
}
#endif

static void cfg_load(void) {
    char path[1200], *buf;
    FILE *f;
    long n;
    g_ncfg = 0;
    snprintf(path, sizeof path, "%s/port.txt", g_user_root[0] ? g_user_root : g_host_root);
    if (!(f = fopen(path, "rb"))) {
        if ((f = fopen(path, "wb"))) { fwrite(g_cfg_default, 1, sizeof g_cfg_default - 1, f); fclose(f); }
        cfg_parse(g_cfg_default);
        return;
    }
    fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
    if (n < 0 || n > 65536) n = 0;
    buf = (char *)malloc((size_t)n + 1);
    n = (long)fread(buf, 1, (size_t)n, f);
    buf[n] = 0;
    fclose(f);
#if !defined(__PPU__) && !defined(__vita__)
    cfg_upgrade(path, &buf);
#endif
    cfg_parse(buf);
    free(buf);
}

const char *rt_cfg_str(const char *key, const char *def) {
    int i;
    const char *env;
    char name[48];
    snprintf(name, sizeof name, "NFS3_CFG_%s", key);       /* tests: NFS3_CFG_antialias=0 and so on */
    if ((env = getenv(name))) return env;
    if (g_ncfg < 0) cfg_load();
    for (i = g_ncfg - 1; i >= 0; i--)
        if (!strcmp(g_cfg[i].key, key)) return g_cfg[i].val;
    return def;
}

/* For an option the game's own menu changes: the key's line gets the new value, or the file a new line
 * at its end; the rest stays as it is. */
void rt_cfg_save(const char *key, const char *val) {
    char path[1200], *buf, *p, *hit = NULL, *hit_end = NULL;
    size_t klen = strlen(key), n = 0;
    FILE *f;
    int i;
    rt_cfg_str(key, NULL);              /* the file is loaded (and written, if there was none) */
    for (i = g_ncfg - 1; i >= 0 && strcmp(g_cfg[i].key, key); i--) {}
    if (i < 0 && g_ncfg < 32) { i = g_ncfg++; snprintf(g_cfg[i].key, sizeof g_cfg[0].key, "%s", key); }
    if (i >= 0) snprintf(g_cfg[i].val, sizeof g_cfg[0].val, "%s", val);
    snprintf(path, sizeof path, "%s/port.txt", g_user_root[0] ? g_user_root : g_host_root);
    if (!(buf = (char *)malloc(65536 + 1))) return;
    if ((f = fopen(path, "rb"))) {
        n = fread(buf, 1, 65536, f);
        i = fgetc(f) != EOF;
        fclose(f);
        if (i) { free(buf); rt_log("port.txt: too long, %s = %s not saved", key, val); return; }
    }
    buf[n] = 0;
    for (p = buf; *p; ) {
        char *e = strchr(p, '\n'), *k = p;
        if (!e) e = p + strlen(p);
        while (*k == ' ' || *k == '\t') k++;
        if (!strncmp(k, key, klen)) {
            k += klen;
            while (*k == ' ' || *k == '\t') k++;
            if (*k == '=') { hit = p; hit_end = e; if (e > p && e[-1] == '\r') hit_end--; }     /* the last one counts, as in rt_cfg_str */
        }
        p = *e ? e + 1 : e;
    }
    if (!(f = fopen(path, "wb"))) { free(buf); rt_log("port.txt: cannot be written, %s = %s not saved", key, val); return; }
    if (hit) { fwrite(buf, 1, (size_t)(hit - buf), f); fprintf(f, "%s = %s", key, val); fwrite(hit_end, 1, (size_t)(buf + n - hit_end), f); }
    else { fwrite(buf, 1, n, f); fprintf(f, "%s\n%s = %s\n", n && buf[n - 1] != '\n' ? "\n" : "", key, val); }
    if (fclose(f)) rt_log("port.txt: writing %s = %s failed", key, val);
    free(buf);
}

int rt_cfg_int(const char *key, int def) {
    const char *v = rt_cfg_str(key, NULL);
    return v && *v ? atoi(v) : def;
}

/* One write per line: the C library locks the stream for each call, so lines from different threads
 * (the render thread's, the game's det frame lines) no longer interleave mid-line. */
void rt_log(const char *fmt, ...) {
    char buf[2048];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof buf - 1, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n > (int)sizeof buf - 2) n = (int)sizeof buf - 2;   /* longer lines are cut */
    buf[n++] = '\n';
    fwrite(buf, 1, (size_t)n, LOG);
    fflush(LOG);
}

void rt_dump(Cpu *c) {
    uint32_t i;
    if (c) {
        fprintf(LOG, "eax=%08x ecx=%08x edx=%08x ebx=%08x\nesp=%08x ebp=%08x esi=%08x edi=%08x\n",
                EAX, ECX, EDX, EBX, ESP, EBP, ESI, EDI);
        if (ESP + 32 < g_arena_size) {
            fprintf(LOG, "stack:");
            for (i = 0; i < 8; i++) fprintf(LOG, " %08x", LD32(ESP + i * 4));
            fputc('\n', LOG);
        }
    }
    fprintf(LOG, "recent functions (newest first):");
    for (i = 1; i <= 64 && i <= g_trace_pos; i++) fprintf(LOG, " %08x", g_trace[(g_trace_pos - i) & (TRACE_N - 1)]);
    fputc('\n', LOG);
    fflush(LOG);
}

static void watch_hit(Cpu *c, uint32_t addr) {
    fprintf(LOG, "watch %08x: eax=%08x edx=%08x ebx=%08x ecx=%08x ret=%08x", addr, EAX, EDX, EBX, ECX, LD32(ESP));
    if (EDX > 0x400000 && EDX < g_arena_size && LD8(EDX) >= 32 && LD8(EDX) < 127)
        fprintf(LOG, " edx=\"%.40s\"", (const char *)X86_PTR(EDX));
    {   /* NFS3_WATCH_MEM=addr[,addr...]: dwords to show at every watch hit */
        const char *e = getenv("NFS3_WATCH_MEM");
        while (e && *e) {
            char *end;
            uint32_t a = (uint32_t)strtoul(e, &end, 16);
            if (a && a + 4 < g_arena_size) fprintf(LOG, " [%x]=%08x", a, LD32(a));
            e = *end ? end + 1 : end;
        }
    }
    if (getenv("NFS3_WATCH_MEM")) { fputc('\n', LOG); fflush(LOG); return; }
    if (EAX >= 0x10000 && EAX < g_arena_size - 32) {   /* not EAX + 32: wraps for EAX near 2^32 */
        int i;
        fprintf(LOG, " [eax]:");
        for (i = 0; i < 32; i++) fprintf(LOG, " %02x", LD8(EAX + (uint32_t)i));
    }
    fputc('\n', LOG);
    fflush(LOG);
}

void (*rt_message_hook)(const char *text);

void rt_fatal(Cpu *c, const char *fmt, ...) {
    va_list ap;
    char text[600];
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    va_start(ap, fmt);
    fprintf(LOG, "FATAL: ");
    vfprintf(LOG, fmt, ap);
    va_end(ap);
    fputc('\n', LOG);
    rt_dump(c);
    if (g_log) fflush(g_log);
    if (rt_message_hook) rt_message_hook(text);     /* the log keeps running: the other threads still do */
    if (g_log) fclose(g_log);
    exit(3);
}

void x86_trap(Cpu *c, uint32_t addr, const char *what) {
    rt_fatal(c, "trap at %08x: %s", addr, what);
}

void rt_last_error(uint32_t e) { g_last_error = e; }
uint32_t rt_get_last_error(void) { return g_last_error; }

/* ---- dispatch --------------------------------------------------------------------- */
void x86_icall(Cpu *c, uint32_t target) {
    const X86Module *m = g_module;
    if (target >= m->code_lo && target < m->code_hi) {
        uint16_t k = g_fn_map[target - m->code_lo];
        if (k) { m->funcs[k - 1].fn(c); return; }
        rt_fatal(c, "indirect call to %08x: not a known function entry (add it as a lifter root)", target);
    }
    if (target >= HOST_FN_BASE && target < HOST_FN_BASE + g_host_fn_count * 4u) {
        g_host_fns[(target - HOST_FN_BASE) >> 2](c);
        return;
    }
    if (m->nimports && target >= m->imports[0].slot && target <= m->imports[m->nimports - 1].slot) {
        uint32_t i;
        for (i = 0; i < m->nimports; i++)
            if (m->imports[i].slot == target) {
                /* a thread running in parallel (rt_par_begin) takes the run token back for the
                 * call: only the token holder may touch the runtime's tables */
                if (__builtin_expect(rt_npar, 0) && rt_par_pause(c)) { x86_imports[i](c); rt_par_resume(c); }
                else x86_imports[i](c);
                return;
            }
    }
    rt_fatal(c, "indirect call to %08x: outside any module", target);
}

uint32_t rt_host_fn(X86Fn fn, const char *name) {
    uint32_t i;
    for (i = 0; i < g_host_fn_count; i++)
        if (g_host_fns[i] == fn) return HOST_FN_BASE + i * 4u;
    if (g_host_fn_count == HOST_FN_MAX) rt_fatal(NULL, "host function table full");
    g_host_fns[g_host_fn_count] = fn;
    g_host_fn_names[g_host_fn_count] = name;
    return HOST_FN_BASE + 4u * g_host_fn_count++;
}

#define RETURN_SENTINEL 0x000FFFF0u

void rt_call(Cpu *c, uint32_t target, int nargs, ...) {
    uint32_t args[16];
    int i;
    va_list ap;
    va_start(ap, nargs);
    for (i = 0; i < nargs; i++) args[i] = va_arg(ap, uint32_t);
    va_end(ap);
    for (i = nargs - 1; i >= 0; i--) PUSH32(c, args[i]);
    PUSH32(c, RETURN_SENTINEL);
    x86_icall(c, target);
}

/* ---- unresolved imports ----------------------------------------------------------- */
static void unresolved(Cpu *c, uint32_t i) {
    rt_fatal(c, "unimplemented import %s.%s (called from %08x)", g_module->imports[i].dll, g_module->imports[i].name, LD32(ESP));
}
#define S1(n) static void stub_##n(Cpu *c) { unresolved(c, n); }
#define S8(n) S1(n##0) S1(n##1) S1(n##2) S1(n##3) S1(n##4) S1(n##5) S1(n##6) S1(n##7)
#define S64(n) S8(n##0) S8(n##1) S8(n##2) S8(n##3) S8(n##4) S8(n##5) S8(n##6) S8(n##7)
S64(00) S64(01) S64(02) S64(03)
#define R1(n) stub_##n,
#define R8(n) R1(n##0) R1(n##1) R1(n##2) R1(n##3) R1(n##4) R1(n##5) R1(n##6) R1(n##7)
#define R64(n) R8(n##0) R8(n##1) R8(n##2) R8(n##3) R8(n##4) R8(n##5) R8(n##6) R8(n##7)
static const X86Fn g_stubs[256] = { R64(00) R64(01) R64(02) R64(03) };

static X86Fn find_hle(const char *dll, const char *name) {
    const HleEntry *tables[] = { hle_sched, hle_user, hle_module, hle_dinput, hle_kernel32, hle_user32, hle_misc, hle_sock };
    size_t t;
    for (t = 0; t < sizeof tables / sizeof tables[0]; t++) {
        const HleEntry *e;
        for (e = tables[t]; e->name; e++)
            if (!strcmp(e->name, name) && !strcmp(e->dll, dll)) return e->fn;
    }
    return NULL;
}

/* ---- PE loader -------------------------------------------------------------------- */
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

/* The executable this port was translated from: the Modern Patch v1.6.1 nfs3.exe (1,698,304 bytes,
 * FNV-1a 64 43b4c48eea3c5843). The translated program runs only on its bytes: another nfs3.exe (the
 * original disc's, another patch) loads with the same base and entry and then crashes in its first
 * steps, so every start checks the file first. */
#define GUEST_EXE_SIZE 1698304L
#define GUEST_EXE_FNV 0x43b4c48eea3c5843ull

static uint64_t fnv1a64(const uint8_t *p, long n) {
    uint64_t h = 0xcbf29ce484222325ull;
    long k;
    for (k = 0; k < n; k++) h = (h ^ p[k]) * 0x100000001B3ull;
    return h;
}

int rt_guest_exe_check(const char *path) {
    FILE *f = fopen(path, "rb");
    uint8_t *b;
    long len;
    int r;
    if (!f) return -1;
    fseek(f, 0, SEEK_END); len = ftell(f); fseek(f, 0, SEEK_SET);
    if (len != GUEST_EXE_SIZE) { fclose(f); return 1; }
    b = (uint8_t *)malloc((size_t)len);
    r = !b || fread(b, 1, (size_t)len, f) != (size_t)len || fnv1a64(b, len) != GUEST_EXE_FNV;
    free(b);
    fclose(f);
    return r;
}

static void load_image(const X86Module *m) {
    char path[1200];
    FILE *f;
    long len;
    uint8_t *file;
    uint32_t pe, nsec, opt, i, missing = 0;
    snprintf(path, sizeof path, "%s/%s", g_host_root, m->file);
    f = fopen(path, "rb");
    if (!f) rt_fatal(NULL, "cannot open %s", path);
    fseek(f, 0, SEEK_END); len = ftell(f); fseek(f, 0, SEEK_SET);
    file = (uint8_t *)malloc((size_t)len);
    if (fread(file, 1, (size_t)len, f) != (size_t)len) rt_fatal(NULL, "short read on %s", path);
    fclose(f);
    pe = rd32(file + 0x3C);
    if (rd32(file + pe) != 0x4550) rt_fatal(NULL, "%s is not a PE file", path);
    nsec = rd16(file + pe + 6);
    opt = pe + 24;
    if (rd32(file + opt + 28) != m->base || rd32(file + opt + 16) + m->base != m->entry)
        rt_fatal(NULL, "%s does not match the executable this build was lifted from", path);
    for (i = 0; i < nsec; i++) {
        const uint8_t *s = file + opt + rd16(file + pe + 20) + i * 40;
        uint32_t va = rd32(s + 12), rawsize = rd32(s + 16), raw = rd32(s + 20), flags = rd32(s + 36);
        if (raw && rawsize && !((flags & 0x80) && !(flags & 0x40)) && raw + rawsize <= (uint32_t)len)
            memcpy(X86_PTR(m->base + va), file + raw, rawsize);
    }
    {   /* the guest executable's identity, for run manifests (FNV-1a 64 of the file) */
        uint64_t h = fnv1a64(file, len);
        rt_log("guest: %s, %ld bytes, fnv1a64 %016llx", m->file, len, (unsigned long long)h);
        if (len != GUEST_EXE_SIZE || h != GUEST_EXE_FNV)
            rt_fatal(NULL, "%s is not the Modern Patch v1.6.1 nfs3.exe (%ld bytes, fnv1a64 %016llx), which this "
                     "port runs: apply the Modern Patch v1.6.1 to the game folder", path, len, (unsigned long long)h);
    }
    free(file);

    g_fn_map = (uint16_t *)calloc(m->code_hi - m->code_lo, sizeof(uint16_t));
    if (m->nfuncs >= 0xFFFF) rt_fatal(NULL, "too many functions for the dispatch map");
    for (i = 0; i < m->nfuncs; i++) g_fn_map[m->funcs[i].addr - m->code_lo] = (uint16_t)(i + 1);

    x86_imports = (X86Fn *)calloc(m->nimports, sizeof(X86Fn));
    if (m->nimports > 256) rt_fatal(NULL, "too many imports");
    for (i = 0; i < m->nimports; i++) {
        X86Fn fn = find_hle(m->imports[i].dll, m->imports[i].name);
        if (!fn) { fn = g_stubs[i]; missing++; rt_log("import not implemented: %s!%s", m->imports[i].dll, m->imports[i].name); }
        x86_imports[i] = fn;
        ST32(m->imports[i].slot, m->imports[i].slot);   /* a slot's value dispatches to itself */
    }
    rt_log("loaded %s: %u functions, %u imports (%u not implemented yet)", m->file, m->nfuncs, m->nimports, missing);
}

/* ---- threads ---------------------------------------------------------------------- */
static uint32_t g_next_tid = 0x100;

Cpu *rt_cpu_new(uint32_t stack_size) {
    Cpu *c = (Cpu *)calloc(1, sizeof(Cpu));
    uint32_t stack = galloc_aligned(stack_size, 4096);
    uint32_t tib = galloc(0x1000);
    if (!stack || !tib) rt_fatal(NULL, "out of guest memory for a thread stack");
    c->stack_lo = stack;
    c->stack_hi = stack + stack_size;
    if (g_nstacks < MAX_STACKS) { g_stack_lo[g_nstacks] = stack; g_stack_hi[g_nstacks++] = stack + stack_size; }
    ESP = c->stack_hi - 64;
    c->fs_base = tib;
    c->thread_id = g_next_tid++;
    ST32(tib + 0x00, 0xFFFFFFFFu);      /* exception list: none */
    ST32(tib + 0x04, c->stack_hi);
    ST32(tib + 0x08, c->stack_lo);
    ST32(tib + 0x18, tib);
    ST32(tib + 0x24, c->thread_id);
    x87_fninit(c);
    return c;
}

void rt_start(const X86Module *m, const char *host_root) {
    Cpu *c;
    g_module = m;
    snprintf(g_host_root, sizeof g_host_root, "%s", host_root);
    x86_mem = (uint8_t *)plat_alloc_arena(g_arena_size);
    if (!x86_mem) rt_fatal(NULL, "cannot allocate the %u MB guest arena", g_arena_size >> 20);
    {   /* which build this is (tools/buildid.py makes build_id.c): commit, dirty state, flag and
         * generated-code hashes; the build's manifest beside its outputs has the rest */
        extern const char nfs3_build_id[];
        rt_log("build: %s", nfs3_build_id);
    }
    {   /* byte order self-test: guest memory must read little-endian on every host */
        static const uint8_t probe[8] = {0x78, 0x56, 0x34, 0x12, 0x00, 0x00, 0x80, 0x3F};
        memcpy(x86_mem + 16, probe, 8);
        if (LD32(16) != 0x12345678u || LD16(16) != 0x5678u || LDF32(20) != 1.0f)
            rt_fatal(NULL, "byte order self-test failed: x86.h does not match this host");
        ST32(16, 0); ST32(20, 0);
        rt_log("host: %s-endian, %u-bit pointers, arena %u MB", X86_HOST_BIG_ENDIAN ? "big" : "little",
               (unsigned)(sizeof(void *) * 8), g_arena_size >> 20);
    }
    {   /* x87 rounding self-test: the inline fast paths of x86.h against the slow ones on this host */
        unsigned n = 0, bad;
        uint64_t first = 0;
        bad = x87_selftest(&n, &first);
        if (bad) rt_log("x87 rounding self-test FAILED: %u of %u cases differ (first input bits %016llx); by helper: round %u, trunc %u, toint %u; first trunc difference: fast %016llx reference %016llx",
                        bad, n, (unsigned long long)first, x87_selftest_bad[0], x87_selftest_bad[1], x87_selftest_bad[2],
                        (unsigned long long)x87_selftest_got[0], (unsigned long long)x87_selftest_got[1]);
        else rt_log("x87 rounding self-test: %u cases, fast and reference paths agree", n);
    }
    load_image(m);
    galloc_init((m->base + m->size + 0xFFFFu) & ~0xFFFFu, g_arena_size);
    c = rt_cpu_new(1024 * 1024);
    rt_main_thread(c);
    PUSH32(c, RETURN_SENTINEL);
    x86_icall(c, m->entry);
    rt_log("program entry returned, eax=%08x", EAX);
}
