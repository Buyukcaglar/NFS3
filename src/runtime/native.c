/* Native versions of hot game routines, listed in NATIVE in tools/lifter/emit.py. The lifted body of
 * each stays in the build as the fallback: a native version returns 0 when it declines a call (for
 * example when its output would overlap its input), and the lifted code then runs instead.
 *
 * Why: on the PS3 every guest float the lifted code reads goes lwbrx (integer register) -> stack ->
 * lfs, and every float it writes the other way round. The Cell stalls about 40 cycles on each of these
 * load-hit-stores. Here the guest words are copied in bulk into host buffers first, the float maths
 * reads them from there well after they were stored, and the results go back the same way. */
#include <string.h>
#include "x86.h"
#include "plat.h"
void x86_trace_enter(struct Cpu *c, unsigned int addr);   /* a scheduling point too: keep */

#define CHUNK 32

static inline int overlaps(uint32_t a, uint32_t alen, uint32_t b, uint32_t blen) {
    return a < b + blen && b < a + alen;
}

static inline void native_ret(Cpu *c, uint32_t pop) {
    c->r[4] += 4u + pop;
    if (x86_prof_on) x86_prof_ret(c);
}

/* 0x4bf4c0: transform n points (12-byte stride) by a 3x3 matrix and a translation into 32-byte
 * vertices, then project them and set their clip bits.
 *   in: eax n, edx points, ebx matrix (9 floats), ecx translation (3 floats), [esp+4] output.
 *   out vertex: x' = K0*rhw*x + K2, y' = K1*rhw*y + K3, z, rhw = 1/z (K at 0x56009c);
 *   a z of exactly 1.0 becomes 0x37800080; byte +0x14: 0x10 when rhw is negative or not below the
 *   limit at 0x7d34f8, else 8/4 for y below/above 0x7d3504/0x7d3500 and 1/2 for x below/above
 *   0x7d34fc/0x7d350c (signed integer compares of the float bits, as the game does). Returns with
 *   ret 4. eax, ebx, ecx, edx end as the original leaves them; esi, edi, ebp are kept. */
/* One range of points (both halves of a split call run this; each point depends only on itself). */
typedef struct {
    uint32_t src, dst, lim[5];
    int32_t n;
    double M[9], T[3], K[4];
    uint32_t last_rhw, last_x, last_z, last_code;
} ProjJob;

static void proj_run(ProjJob *j) {
    uint8_t *const m = x86_mem;
    uint32_t src = j->src, dst = j->dst;
    int32_t n = j->n;
    uint32_t in[CHUNK * 3];
    float pin[CHUNK * 3];
    float out[CHUNK * 4];
    uint32_t ob[CHUNK * 4];
    const double *M = j->M, *T = j->T, *K = j->K;
    const uint32_t *lim = j->lim;
    while (n > 0) {
        uint32_t k, cnt = n > CHUNK ? CHUNK : (uint32_t)n;
        for (k = 0; k < cnt * 3; k++) in[k] = x86_ld32_(m, src + 4u * k);
        for (k = 0; k < CHUNK * 12u; k += 128u) __builtin_prefetch(m + src + CHUNK * 12u + k);   /* the next chunk (hints) */
        memcpy(pin, in, cnt * 12u);
        {
            const float *p = pin;
            for (k = 0; k < cnt; k++, p += 3) {
                double x = p[0], y = p[1], z = p[2];
                float X = (float)(x * M[0] + y * M[3] + z * M[6] + T[0]);
                float Y = (float)(x * M[1] + y * M[4] + z * M[7] + T[1]);
                float Z = (float)(x * M[2] + y * M[5] + z * M[8] + T[2]);
                float rhw;
                if (Z == 1.0f) Z = 1.5259022e-05f;          /* 0x37800080 */
                rhw = (float)(1.0 / (double)Z);
                out[4 * k + 0] = (float)(K[0] * (double)rhw * (double)X + K[2]);
                out[4 * k + 1] = (float)(K[1] * (double)rhw * (double)Y + K[3]);
                out[4 * k + 2] = Z;
                out[4 * k + 3] = rhw;
            }
        }
        memcpy(ob, out, cnt * 16u);
        for (k = 0; k < cnt; k++) {
            uint32_t X = ob[4 * k], Y = ob[4 * k + 1], R = ob[4 * k + 3], code, a = dst + 32u * k;
            if ((int32_t)R < 0 || (int32_t)R >= (int32_t)lim[0]) code = 0x10;
            else {
                code = 0;
                if ((int32_t)Y < 0 || (int32_t)Y < (int32_t)lim[1]) code |= 8;
                else if ((int32_t)Y > (int32_t)lim[2]) code |= 4;
                if ((int32_t)X < 0 || (int32_t)X < (int32_t)lim[3]) code |= 1;
                else if ((int32_t)X > (int32_t)lim[4]) code |= 2;
            }
            x86_st32_(m, a, X);
            x86_st32_(m, a + 4u, Y);
            x86_st32_(m, a + 8u, ob[4 * k + 2]);
            x86_st32_(m, a + 12u, R);
            x86_st8_(m, a + 0x14u, (uint8_t)code);
            j->last_rhw = R; j->last_x = X; j->last_z = ob[4 * k + 2]; j->last_code = code;
        }
        src += 12u * cnt;
        dst += 32u * cnt;
        n -= (int32_t)cnt;
    }
}

/* Split native loops (Vita: plat_helper_start, core 2). A helper thread spins for a job, runs it and
 * marks it done; the game thread runs the first part meanwhile and waits for the helper's before it
 * returns, so guest memory and registers end as with one thread. Only the points' own maths and
 * stores run on the helper: no guest calls, no scheduler, no profiler. Off where there is no helper,
 * in deterministic mode only for the parts' order, which does not change any result. */
#define SPLIT_MIN 96                    /* points: below this the hand-over costs more than it saves */
/* h_state: 0 idle, 4 a caller is posting, 1 job posted, 2 the helper runs it, 3 done. Every change
 * that two threads race for is a compare-and-swap, so the game thread never waits on a helper that has
 * not started its part (it takes the part back), and a second caller while the helper is busy runs its
 * whole call itself (no shared job is overwritten). */
static volatile int h_state;
static ProjJob *volatile h_job;
static int h_up = -1;                   /* -1 not tried, 0 none, 1 running */
uint64_t native_split_calls, native_split_points, native_whole_points, native_split_back, native_split_busy;
/* The helper never holds a core it is not working on: it spins a little after a part (the calls come in
 * runs), then sleeps on h_sem. It runs below the game threads' priority, so a game thread placed on its
 * core always runs; and a caller that waits on it gives its own core up now and then (plat_relax), so
 * the helper, once it has a part, always gets to finish it. (2026-12-04: a helper that spun for ever at
 * the game threads' priority hung the race start, when new game threads can land on its core.) */
static volatile int h_cpu = -9, h_runs, h_asleep;
static PlatSem *h_sem;
int plat_cpu_id(void);                  /* the current core, -1 where unknown */
void plat_relax(void);                  /* give the core up for a moment (no guest-clock effect) */
void rt_log(const char *fmt, ...);
uint64_t plat_ticks_us(void);
#define IDLE_SPINS 20000u               /* roughly 50-100 us on the Vita before the helper sleeps */
static void helper_main(void *arg) {
    (void)arg;
    for (;;) {
        uint32_t k = 0;
        while (h_state != 1) {
            __asm__ volatile("" ::: "memory");
            if (++k >= IDLE_SPINS) {
                h_asleep = 1;
                __sync_synchronize();
                if (h_state != 1) plat_sem_wait(h_sem);   /* a poster that saw h_asleep posts h_sem */
                h_asleep = 0;
                k = 0;
            }
        }
        if (!__sync_bool_compare_and_swap(&h_state, 1, 2)) continue;   /* the caller took it back */
        h_cpu = plat_cpu_id();
        proj_run(h_job);
        h_runs++;
        __sync_synchronize();
        h_state = 3;
    }
}
static int helper_ok(void) {
    if (h_up < 0) {
        extern int plat_helper_start(void (*fn)(void *), void *arg, uint32_t stack_size);
        extern int native_split_on;
        h_up = 0;
        if (native_split_on && (h_sem = plat_sem_new()) != NULL)
            h_up = plat_helper_start(helper_main, NULL, 64u * 1024u) == 0;
    }
    return h_up;
}
int native_split_on = 0;                /* off: no gain once the helper sleeps between calls (2026-12-05, docs/perf);
                                         * the platform may turn it on (Vita: USER/split) */

static int native_4bf4c0_(Cpu *c) {
    uint8_t *const m = x86_mem;
    int32_t n = (int32_t)c->r[0];
    uint32_t src = c->r[2], mat = c->r[3], tr = c->r[1], dst, i;
    uint32_t w[12 + 4];
    float f[16];
    ProjJob a, b;
    int posted;
    if (n <= 0) return 0;
    dst = x86_ld32_(m, c->r[4] + 4u);
    if ((uint32_t)n > 0x01000000u || overlaps(dst, 32u * (uint32_t)n, src, 12u * (uint32_t)n) ||
        overlaps(dst, 32u * (uint32_t)n, mat, 36) || overlaps(dst, 32u * (uint32_t)n, tr, 12) ||
        overlaps(dst, 32u * (uint32_t)n, 0x56009cu, 16) || overlaps(dst, 32u * (uint32_t)n, 0x7d34f8u, 24))
        return 0;
    x86_trace_enter(c, 0x4bf4c0u);
    for (i = 0; i < 9; i++) w[i] = x86_ld32_(m, mat + 4u * i);
    for (i = 0; i < 3; i++) w[9 + i] = x86_ld32_(m, tr + 4u * i);
    for (i = 0; i < 4; i++) w[12 + i] = x86_ld32_(m, 0x56009cu + 4u * i);
    a.lim[0] = x86_ld32_(m, 0x7d34f8u);     /* rhw limit */
    a.lim[1] = x86_ld32_(m, 0x7d3504u);     /* y min */
    a.lim[2] = x86_ld32_(m, 0x7d3500u);     /* y max */
    a.lim[3] = x86_ld32_(m, 0x7d34fcu);     /* x min */
    a.lim[4] = x86_ld32_(m, 0x7d350cu);     /* x max */
    memcpy(f, w, sizeof f);
    for (i = 0; i < 9; i++) a.M[i] = f[i];
    for (i = 0; i < 3; i++) a.T[i] = f[9 + i];
    for (i = 0; i < 4; i++) a.K[i] = f[12 + i];
    a.src = src; a.dst = dst; a.n = n;
    a.last_rhw = a.last_x = a.last_z = a.last_code = 0;
    posted = n >= SPLIT_MIN && helper_ok() && __sync_bool_compare_and_swap(&h_state, 0, 4);
    if (n >= SPLIT_MIN && h_up > 0 && !posted) native_split_busy++;     /* another caller has the helper */
    if (posted) {                           /* the second half on the helper, from a chunk boundary */
        int32_t n1 = (n / 2 + CHUNK - 1) / CHUNK * CHUNK;
        b = a;
        b.src = src + 12u * (uint32_t)n1; b.dst = dst + 32u * (uint32_t)n1; b.n = n - n1;
        a.n = n1;
        h_job = &b;
        __sync_synchronize();
        h_state = 1;
        __sync_synchronize();
        if (h_asleep) plat_sem_post(h_sem);
        proj_run(&a);
        if (__sync_bool_compare_and_swap(&h_state, 1, 0)) {    /* the helper has not started: run it here */
            proj_run(&b);
            native_split_back++;
        } else {
            uint32_t spins = 0;
            uint64_t t0 = 0;
            int told = 0;
            while (h_state != 3) {
                __asm__ volatile("" ::: "memory");
                if (spins > 20000u && (spins & 0xFFu) == 0) plat_relax();   /* let a helper on this core run */
                if (++spins == 1000000u) t0 = plat_ticks_us();
                else if (!told && spins > 1000000u && (spins & 0xFFFFu) == 0 && plat_ticks_us() - t0 > 250000u) {
                    told = 1;           /* a stall: say where the two threads are (once per call) */
                    rt_log("native split STALL: state %d, game thread on core %d, helper last on core %d, helper parts %d, n %d",
                           h_state, plat_cpu_id(), h_cpu, h_runs, (int)n);
                }
            }
            __sync_synchronize();
            h_state = 0;
        }
        a.last_rhw = b.last_rhw; a.last_x = b.last_x; a.last_z = b.last_z; a.last_code = b.last_code;
        native_split_calls++; native_split_points += (uint64_t)n;
    } else {
        proj_run(&a);
        native_whole_points += (uint64_t)n;
    }
    /* registers as the original leaves them after the last point */
    c->r[3] = a.last_code;
    if (a.last_code == 0x10) { c->r[0] = a.last_rhw; c->r[1] = a.lim[0]; c->r[2] = a.last_z; }
    else { c->r[0] = a.last_x; c->r[1] = a.lim[3]; c->r[2] = a.lim[4]; }
    native_ret(c, 4);
    return 1;
}

/* 0x4c12e0: draw a quad of four projected vertices (eax, edx, ebx, ecx) through the driver.
 * Their clip bytes (+0x14) decide: all four outside one edge (AND not 0): nothing is drawn; all
 * inside (OR 0): each z (+8) becomes K1 + K0 * (1 - rhw), with 0 for 1 - rhw when rhw is negative or
 * above 1 (K0, K1 at 0x560094), and the quad goes to the driver ([0x9ef94c], cdecl, the four vertex
 * pointers). The original clips the rest on the CPU (0x4c2cd0, about 13 us a triangle on the PS3).
 * A quad that only crosses the edges of the clip window (bits 1, 2, 4, 8) is drawn whole here too:
 * the game sets the same window as the driver's clip rectangle, which is the GPU's scissor, and the
 * GPU clips exactly and perspective-correct. Near the eye (bit 0x10) the game's clipper still runs.
 * On the Vita only where the viewport lies on 32-pixel tile edges (gfx_clip_exact): its backend clips
 * with sceGxmSetRegionClip, exact there; the rear-view mirror is not, and keeps the game's clipper. */
int gfx_clip_exact(void);                               /* gfx_vita.c */
typedef struct { uint32_t v[4], z[4], t3, ecx; float zf[4]; } Quad;

static int plan_4c12e0(Cpu *c, Quad *q) {             /* 0: decline, 1: reject, 2: draw */
    uint8_t *const m = x86_mem;
    uint32_t r[4], k;
    uint8_t cd[4];
    float rf[4], t[4], z[4];
    double k0, k1;
    q->v[0] = c->r[0]; q->v[1] = c->r[2]; q->v[2] = c->r[3]; q->v[3] = c->r[1];
    for (k = 0; k < 4; k++) cd[k] = x86_ld8_(m, q->v[k] + 0x14u);
    if (cd[0] & cd[1] & cd[2] & cd[3]) return 1;
#if defined(__vita__)
    if ((cd[0] | cd[1] | cd[2] | cd[3]) & 0x10) return 0;
    if ((cd[0] | cd[1] | cd[2] | cd[3]) && !gfx_clip_exact()) return 0;   /* the mirror: not on tile edges */
#else
    if ((cd[0] | cd[1] | cd[2] | cd[3]) & 0x10) return 0;
#endif
    for (k = 0; k < 4; k++) r[k] = x86_ld32_(m, q->v[k] + 0xcu);
    {
        uint32_t kw[2] = {x86_ld32_(m, 0x560094u), x86_ld32_(m, 0x560098u)};
        float kf[2];
        memcpy(rf, r, sizeof rf);
        memcpy(kf, kw, sizeof kf);
        k0 = kf[0]; k1 = kf[1];
    }
    for (k = 0; k < 4; k++) {
        int ok = !(r[k] & 0x80000000u) && (int32_t)r[k] <= 0x3f800000;
        t[k] = ok ? (float)(1.0 - (double)rf[k]) : 0.0f;
        z[k] = (float)(k1 + (double)(float)(k0 * (double)t[k]));
    }
    memcpy(q->z, z, sizeof z);
    memcpy(q->zf, z, sizeof z);
    memcpy(&q->t3, &t[3], 4);
    q->ecx = (!(r[1] & 0x80000000u) && (int32_t)r[1] <= 0x3f800000) ? c->r[1] : 0;
    return 2;
}

static void reject_4c12e0(Cpu *c, const Quad *q) {    /* registers as the original returns them */
    uint8_t *const m = x86_mem;
    uint8_t c0 = x86_ld8_(m, q->v[0] + 0x14u), c1 = x86_ld8_(m, q->v[1] + 0x14u), c2 = x86_ld8_(m, q->v[2] + 0x14u),
            c3 = x86_ld8_(m, q->v[3] + 0x14u);
    uint32_t ah = (uint32_t)(c0 & c1 & c2), al = ah & c3;
    c->r[0] = (c->r[0] & 0xFFFF0000u) | ah << 8 | al;
}

/* the guest call sites of the original tick the deterministic clock (x86.h X86_TICK) */
extern int x86_det;
void x86_det_tick(Cpu *c);
#define NATIVE_TICK() do { if (x86_det) x86_det_tick(c); } while (0)

uint32_t thrash_drawquad_addr(void);                    /* thrash.c */
void thrash_drawquad(uint32_t a, uint32_t b, uint32_t c, uint32_t d);

void thrash_drawquad_wf(const uint32_t *w, const float *f);
uint32_t *thrash_quad_room(void);
void thrash_quad_done(uint32_t mx);

/* Two vertices either the same or apart: then the depth stores cannot change a word read for another
 * vertex, and the words can all be loaded first (no load hits one of those stores, a stall each on
 * the PPU) and passed to the driver as they are (thrash_drawquad_wf). */
static int quad_apart(const Quad *q) {
    int a, b;
    for (a = 0; a < 4; a++)
        for (b = a + 1; b < 4; b++)
            if (q->v[a] != q->v[b] && overlaps(q->v[a], 32, q->v[b], 32)) return 0;
    return 1;
}

static void draw_4c12e0(Cpu *c, const Quad *q) {
    uint8_t *const m = x86_mem;
    uint32_t esp0 = c->r[4], ebp = esp0 - 12u, sp, k;
    uint32_t keep_esi = c->r[6], keep_edi = c->r[7], keep_ebp = c->r[5];
    int fast = x86_ld32_(m, 0x9ef94cu) == thrash_drawquad_addr() && quad_apart(q);
    uint32_t w[32], in[8], *room = fast && !x86_det ? thrash_quad_room() : NULL, mx = 0;
    float f[32], fin[8];
    if (room) {   /* vertex jobs: the words straight into the driver's room (thrash_quad_room) */
        for (k = 0; k < 4; k++) {
            uint32_t a = q->v[k], r = x86_ld32_(m, a + 0xcu);
            room[8 * k] = x86_ld32_(m, a);
            room[8 * k + 1] = x86_ld32_(m, a + 4u);
            room[8 * k + 2] = q->z[k];
            room[8 * k + 3] = r;
            room[8 * k + 4] = x86_ld32_(m, a + 0x10u);
            room[8 * k + 5] = x86_ld32_(m, a + 0x14u);
            room[8 * k + 6] = x86_ld32_(m, a + 0x18u);
            room[8 * k + 7] = x86_ld32_(m, a + 0x1cu);
            if ((int32_t)r > (int32_t)mx && r < 0x7f800000u) mx = r;
        }
        thrash_quad_done(mx);
    } else if (fast) {   /* only x and y go to floats (the driver's tests and scaling); rhw, u and v it stores
                   * as they are, z it has as a float already: each word made a float here passes
                   * through the stack, a load-hit-store stall on the PPU */
        for (k = 0; k < 4; k++) {
            uint32_t a = q->v[k];
            w[8 * k] = in[2 * k] = x86_ld32_(m, a);
            w[8 * k + 1] = in[2 * k + 1] = x86_ld32_(m, a + 4u);
            w[8 * k + 2] = q->z[k];
            w[8 * k + 3] = x86_ld32_(m, a + 0xcu);
            w[8 * k + 4] = x86_ld32_(m, a + 0x10u);
            w[8 * k + 5] = x86_ld32_(m, a + 0x14u);
            w[8 * k + 6] = x86_ld32_(m, a + 0x18u);
            w[8 * k + 7] = x86_ld32_(m, a + 0x1cu);
        }
        memcpy(fin, in, sizeof fin);
        for (k = 0; k < 4; k++) { f[8 * k] = fin[2 * k]; f[8 * k + 1] = fin[2 * k + 1]; f[8 * k + 2] = q->zf[k]; }
    }
    for (k = 0; k < 4; k++) x86_st32_(m, q->v[k] + 8u, q->z[k]);
    x86_st32_(m, esp0 - 4u, c->r[6]);                 /* push esi, edi, ebp */
    x86_st32_(m, esp0 - 8u, c->r[7]);
    x86_st32_(m, esp0 - 12u, c->r[5]);
    sp = ebp - 0x3cu - 16u;
    for (k = 0; k < 4; k++) x86_st32_(m, sp + 4u * k, q->v[k]);
    sp -= 4u;
    x86_st32_(m, sp, 0x4c1439u);
    c->r[0] = q->t3; c->r[1] = q->ecx; c->r[2] = q->v[1]; c->r[3] = q->v[3];
    c->r[4] = sp; c->r[5] = ebp; c->r[6] = q->v[2]; c->r[7] = q->v[0];
    NATIVE_TICK();                                     /* the call at 0x4c1433 */
    if (fast || x86_ld32_(m, 0x9ef94cu) == thrash_drawquad_addr()) {
        if (room) ;                                     /* drawn above */
        else if (fast) thrash_drawquad_wf(w, f);        /* as the entry would: eax 0, ret 16 */
        else thrash_drawquad(q->v[0], q->v[1], q->v[2], q->v[3]);
        c->r[0] = 0;
        c->r[5] = keep_ebp; c->r[7] = keep_edi; c->r[6] = keep_esi;
        c->r[4] = esp0 + 4u;
        if (x86_prof_on) x86_prof_ret(c);
        return;
    }
    x86_icall(c, x86_ld32_(m, 0x9ef94cu));
    c->r[5] = x86_ld32_(m, ebp);                       /* mov esp, ebp; pop ebp, edi, esi; ret */
    c->r[7] = x86_ld32_(m, ebp + 4u);
    c->r[6] = x86_ld32_(m, ebp + 8u);
    c->r[4] = esp0 + 4u;
    if (x86_prof_on) x86_prof_ret(c);
}

static int native_4c12e0_(Cpu *c) {
    Quad q;
    int p = plan_4c12e0(c, &q);
    if (!p) return 0;
    x86_trace_enter(c, 0x4c12e0u);
    if (p == 1) { reject_4c12e0(c, &q); native_ret(c, 0); }
    else draw_4c12e0(c, &q);
    return 1;
}

/* 0x4c79a0: join the depth buckets into one polygon list. Bucket 0..255 at 0x7d575c and, when eax is
 * not 0, 2000 more from 0x7d9dd4 downwards, 8 bytes each (head, tail): the list starts as the first
 * bucket; each later non-empty one is linked on (*tail = its head, tail = its tail), and an empty
 * list takes the next bucket whole. The result (head, tail) goes to [esi]; eax returns esi.
 * Declines when [0x7a3a60] is 0 (the original then calls 0x4bbe70) or DF is set (movsd).
 * Registers as the original leaves them: esi = its local at esp - 28, the rest kept. */
static int native_4c79a0_(Cpu *c) {
    uint8_t *const m = x86_mem;
    uint32_t s = c->r[4], out = c->r[6], head, tail, a, k, v;
    if (!x86_ld32_(m, 0x7a3a60u) || c->df) return 0;
    x86_trace_enter(c, 0x4c79a0u);
    head = x86_ld32_(m, 0x7d575cu);
    tail = x86_ld32_(m, 0x7d5760u);
    for (a = 0x7d575cu + 8u; a < 0x7d575cu + 0x800u; a += 8u) {
        if (!head) { head = x86_ld32_(m, a); tail = x86_ld32_(m, a + 4u); }
        else if ((v = x86_ld32_(m, a)) != 0) { x86_st32_(m, tail, v); tail = x86_ld32_(m, a + 4u); }
    }
    if (c->r[0])
        for (k = 0, a = 0x7d9dd4u; k < 2000u; k++, a -= 8u) {
            if (!head) { head = x86_ld32_(m, a); tail = x86_ld32_(m, a + 4u); }
            else if ((v = x86_ld32_(m, a)) != 0) { x86_st32_(m, tail, v); tail = x86_ld32_(m, a + 4u); }
        }
    x86_st32_(m, s - 4u, c->r[3]);                     /* push ebx, ecx, edx, edi, ebp */
    x86_st32_(m, s - 8u, c->r[1]);
    x86_st32_(m, s - 12u, c->r[2]);
    x86_st32_(m, s - 16u, c->r[7]);
    x86_st32_(m, s - 20u, c->r[5]);
    x86_st32_(m, s - 36u, head); x86_st32_(m, s - 32u, tail);   /* its two locals */
    x86_st32_(m, s - 28u, head); x86_st32_(m, s - 24u, tail);
    x86_st32_(m, out, head); x86_st32_(m, out + 4u, tail);
    c->r[0] = out;
    c->r[6] = s - 28u;
    native_ret(c, 0);
    return 1;
}

/* 0x433840: send a run of polygon records to the renderer. A record (esi): +0 next, +4 flags in the
 * high word, +8/+c/+10/+14 four vertex pointers, +18 a texture record or 0. For each: the driver's
 * states 0x68 (flag 1), 1 (the texture's +4 handle, 0 without one) and 0x15 (0 with flag 4, else
 * [0x7a3a64]) are set through setstate ([0x9ef96c], stdcall) only when they differ from the values
 * cached at 0x554e58 / 0x554e54 / 0x554e5c; unless flag 2, the texture's eight UV words go to +18/+1c
 * of the four vertices (the float ones through the FPU, so a signalling NaN comes out quiet); then the
 * quad goes to 0x4c20e0 (flag 0x10) or 0x4c12e0. The run ends at a null next or at a record whose flag
 * word is not 0; eax returns where it stopped. Every register but eax is kept, as by the original. */
void nfs3_004c12e0(Cpu *c);
void nfs3_004c20e0(Cpu *c);

static inline uint32_t fpu_copy(uint32_t v) {          /* fld dword; fstp dword */
    if ((v & 0x7f800000u) == 0x7f800000u && (v & 0x7fffffu) && !(v & 0x400000u)) v |= 0x400000u;
    return v;
}

static void setstate_433840(Cpu *c, uint32_t frame_sp, uint32_t ret, uint32_t state, uint32_t value) {
    uint8_t *const m = x86_mem;
    x86_st32_(m, frame_sp - 4u, value);
    x86_st32_(m, frame_sp - 8u, state);
    x86_st32_(m, frame_sp - 12u, ret);
    c->r[4] = frame_sp - 12u;
    NATIVE_TICK();
    x86_icall(c, x86_ld32_(m, 0x9ef96cu));
    c->r[4] = frame_sp;                                /* stdcall: the driver popped its two arguments */
}

static int native_433840_(Cpu *c) {
    uint8_t *const m = x86_mem;
    uint32_t s = c->r[4], ebp = s - 24u, sp = s - 36u, node = c->r[0];
    uint32_t keep[8];
    memcpy(keep, c->r, sizeof keep);
    x86_trace_enter(c, 0x433840u);
    x86_st32_(m, s - 4u, keep[3]);                     /* push ebx, ecx, edx, esi, edi, ebp */
    x86_st32_(m, s - 8u, keep[1]);
    x86_st32_(m, s - 12u, keep[2]);
    x86_st32_(m, s - 16u, keep[6]);
    x86_st32_(m, s - 20u, keep[7]);
    x86_st32_(m, s - 24u, keep[5]);
    c->r[5] = ebp;
    c->r[4] = sp;
    for (;;) {
        uint32_t v0 = x86_ld32_(m, node + 8u), v2 = x86_ld32_(m, node + 0x10u);
        uint32_t fl = (uint32_t)((int32_t)x86_ld32_(m, node + 4u) >> 16);
        uint32_t v1 = x86_ld32_(m, node + 0xcu), v3 = x86_ld32_(m, node + 0x14u), t;
        {   /* the next record's lines are scattered (record, texture record, four vertices) and
             * the PPU stalls on each miss: ask for them a record ahead (hints, they never fault) */
            uint32_t nx = x86_ld32_(m, node);
            if (nx) {
                uint32_t tx = x86_ld32_(m, nx + 0x18u);
                __builtin_prefetch(m + x86_ld32_(m, nx));
                __builtin_prefetch(m + x86_ld32_(m, nx + 8u) + 0x18u);
                __builtin_prefetch(m + x86_ld32_(m, nx + 0xcu) + 0x18u);
                __builtin_prefetch(m + x86_ld32_(m, nx + 0x10u) + 0x18u);
                __builtin_prefetch(m + x86_ld32_(m, nx + 0x14u) + 0x18u);
                if (tx) { __builtin_prefetch(m + tx); __builtin_prefetch(m + tx + 0x24u); }
            }
        }
        x86_st32_(m, ebp - 8u, v0);
        x86_st32_(m, ebp - 0xcu, v2);
        x86_st32_(m, ebp - 4u, fl);
        if (fl & 1) {
            if (x86_ld32_(m, 0x554e58u) != 1u) { x86_st32_(m, 0x554e58u, 1); setstate_433840(c, sp, 0x43388du, 0x68, 1); }
        } else if (x86_ld32_(m, 0x554e58u) != 0) { x86_st32_(m, 0x554e58u, 0); setstate_433840(c, sp, 0x4338a9u, 0x68, 0); }
        t = x86_ld32_(m, node + 0x18u);
        if (t) {
            uint32_t h;
            if (!(fl & 2)) {
                x86_st32_(m, v0 + 0x18u, fpu_copy(x86_ld32_(m, x86_ld32_(m, node + 0x18u) + 8u)));
                x86_st32_(m, v0 + 0x1cu, fpu_copy(x86_ld32_(m, x86_ld32_(m, node + 0x18u) + 0xcu)));
                x86_st32_(m, v1 + 0x18u, x86_ld32_(m, x86_ld32_(m, node + 0x18u) + 0x10u));
                x86_st32_(m, v1 + 0x1cu, x86_ld32_(m, x86_ld32_(m, node + 0x18u) + 0x14u));
                x86_st32_(m, v2 + 0x18u, fpu_copy(x86_ld32_(m, x86_ld32_(m, node + 0x18u) + 0x18u)));
                x86_st32_(m, v2 + 0x1cu, fpu_copy(x86_ld32_(m, x86_ld32_(m, node + 0x18u) + 0x1cu)));
                x86_st32_(m, v3 + 0x18u, x86_ld32_(m, x86_ld32_(m, node + 0x18u) + 0x20u));
                x86_st32_(m, v3 + 0x1cu, x86_ld32_(m, x86_ld32_(m, node + 0x18u) + 0x24u));
            }
            h = x86_ld32_(m, x86_ld32_(m, node + 0x18u) + 4u);
            if (x86_ld32_(m, 0x554e54u) != h) { x86_st32_(m, 0x554e54u, h); setstate_433840(c, sp, 0x43392cu, 1, h); }
        } else if (x86_ld32_(m, 0x554e54u) != 0) { x86_st32_(m, 0x554e54u, 0); setstate_433840(c, sp, 0x433947u, 1, 0); }
        if (fl & 4) {
            if (x86_ld32_(m, 0x554e5cu) != 0) { x86_st32_(m, 0x554e5cu, 0); setstate_433840(c, sp, 0x433967u, 0x15, 0); }
        } else {
            uint32_t f = x86_ld32_(m, 0x7a3a64u);
            if (f != x86_ld32_(m, 0x554e5cu)) { x86_st32_(m, 0x554e5cu, f); setstate_433840(c, sp, 0x433986u, 0x15, f); }
        }
        c->r[0] = v0; c->r[1] = v3; c->r[2] = v1; c->r[3] = v2;
        c->r[5] = ebp; c->r[6] = node; c->r[7] = v1;
        c->r[4] = sp - 4u;
        NATIVE_TICK();
        if (fl & 0x10) { x86_st32_(m, sp - 4u, 0x43399bu); nfs3_004c20e0(c); }
        else { x86_st32_(m, sp - 4u, 0x4339acu); nfs3_004c12e0(c); }
        c->r[4] = sp;
        node = x86_ld32_(m, node);
        if (!node || x86_ld16_(m, node + 4u)) break;
    }
    memcpy(c->r, keep, sizeof keep);
    c->r[0] = node;
    native_ret(c, 0);
    return 1;
}

/* 0x41b300: turn one chunk's track polygons into render records. ecx: the chunk's vertices (32
 * bytes each), edx, ebx: the chunk and the list in the table at 0x571370 (0x5c0 bytes a chunk; count
 * at +ebx*4, 14-byte polygon records at [+ebx*4 + 0x2c]); [esp+4], [esp+8]: list head pointers
 * (ret 8). A record gives four vertex indices (words), a texture index (word at +8), an animation
 * entry (+0xa, +0xd) and flags (+0xc). Each polygon: skipped when its first vertex lies beyond the
 * depth limit ([[0x5dd830] + 0x30]); rejected when its clip bytes share an edge, or (unless near the
 * eye, 0x10) when both its triangles face away (the cross products as the lifted code computes them,
 * in double, the sense flipped by [0x554e4c]); else a 32-byte record goes out (next, vertices,
 * texture record [0x552df4] + 47 * index, flags at +6, an average depth at +0x1c for fogged
 * textures). The output space comes from 0x4bbe40 / 0x4bbde0, called as the original does. Returns
 * the number of records in eax; esi, edi, ebp kept (the callers read nothing else). */
void nfs3_004bbe40(Cpu *c);
void nfs3_004bbde0(Cpu *c);

static inline double ldf(const uint8_t *m, uint32_t a) {
    uint32_t w = x86_ld32_(m, a);
    float f;
    memcpy(&f, &w, 4);
    return (double)f;
}

static int native_41b300_(Cpu *c) {
    uint8_t *const m = x86_mem;
    uint32_t S = c->r[4], base = c->r[1], tbl = 0x571370u + c->r[2] * 0x5c0u + c->r[3] * 4u;
    uint32_t keep_esi = c->r[6], keep_edi = c->r[7], keep_ebp = c->r[5];
    uint32_t ebp = S - 12u, frame = ebp - 0x3cu, r, cnt, out, i, nout = 0, last_esi = keep_esi, last_edi = keep_edi, last_ebx;
    uint32_t a1;
    x86_trace_enter(c, 0x41b300u);
    r = x86_ld32_(m, tbl + 0x2cu);
    cnt = x86_ld32_(m, tbl);
    x86_st32_(m, S - 4u, keep_esi);                    /* push esi, edi, ebp */
    x86_st32_(m, S - 8u, keep_edi);
    x86_st32_(m, S - 12u, keep_ebp);
    x86_st32_(m, ebp - 0x1cu, base);
    x86_st32_(m, ebp - 0x18u, 0);
    x86_st32_(m, ebp - 0x34u, cnt);
    c->r[0] = ebp - 0x3cu; c->r[1] = r; c->r[2] = 0x20; c->r[3] = 0;
    c->r[5] = ebp; c->r[4] = frame - 4u;
    x86_st32_(m, frame - 4u, 0x41b33fu);
    NATIVE_TICK();
    nfs3_004bbe40(c);
    c->r[4] = frame;
    out = x86_ld32_(m, ebp - 0x3cu);
    i = 0; last_ebx = 0;
    while ((int32_t)i < (int32_t)cnt) {
        if ((int32_t)(i + 1u) < (int32_t)cnt) {   /* the next polygon's vertices, a record ahead (hints) */
            uint32_t rn = r + 0xeu;
            __builtin_prefetch(m + r + 0x100u);
            __builtin_prefetch(m + base + ((uint32_t)(int32_t)(int16_t)x86_ld16_(m, rn) << 5));
            __builtin_prefetch(m + base + ((uint32_t)((int32_t)x86_ld32_(m, rn) >> 16) << 5));
            __builtin_prefetch(m + base + ((uint32_t)((int32_t)x86_ld32_(m, rn + 2u) >> 16) << 5));
            __builtin_prefetch(m + base + ((uint32_t)((int32_t)x86_ld32_(m, rn + 4u) >> 16) << 5));
        }
        {
        uint32_t v0 = base + ((uint32_t)(int32_t)(int16_t)x86_ld16_(m, r) << 5);
        uint32_t v1 = base + ((uint32_t)((int32_t)x86_ld32_(m, r) >> 16) << 5);
        uint32_t v2 = base + ((uint32_t)((int32_t)x86_ld32_(m, r + 2u) >> 16) << 5);
        uint32_t v3o = (uint32_t)((int32_t)x86_ld32_(m, r + 4u) >> 16) << 5, v3 = base + v3o;
        uint32_t fl, c0, c1, c2, c3, k;
        x86_st32_(m, out + 8u, v0);
        x86_st32_(m, out + 0xcu, v1);
        x86_st32_(m, out + 0x10u, v2);
        x86_st32_(m, ebp - 0x38u, v3o);
        x86_st32_(m, out + 0x14u, v3);
        x86_st32_(m, ebp - 0x14u, v3);
        fl = x86_ld8_(m, r + 0xcu);
        x86_st8_(m, ebp - 8u, (uint8_t)fl);
        last_esi = v0; last_edi = v1; last_ebx = v2;
        if (ldf(m, v0 + 8u) > ldf(m, x86_ld32_(m, 0x5dd830u) + 0x30u)) { r += 0xeu; i++; continue; }
        c0 = x86_ld8_(m, v0 + 0x14u); c1 = x86_ld8_(m, v1 + 0x14u); c2 = x86_ld8_(m, v2 + 0x14u); c3 = x86_ld8_(m, v3 + 0x14u);
        x86_st32_(m, ebp - 0x28u, c0); x86_st32_(m, ebp - 0x2cu, c1); x86_st32_(m, ebp - 0x24u, c2);
        x86_st32_(m, ebp - 0xcu, c0 & c1 & c2); x86_st32_(m, ebp - 0x30u, c3);
        if (c3 & c0 & c1 & c2) { r += 0xeu; i++; continue; }
        if (!(fl & 0x10) && !((c0 | c1 | c2 | c3) & 0x10)) {
            double A = (ldf(m, v2 + 4u) - ldf(m, v1 + 4u)) * (ldf(m, v0) - ldf(m, v1));
            double B = (ldf(m, v0 + 4u) - ldf(m, v1 + 4u)) * (ldf(m, v2) - ldf(m, v1));
            if (((B >= A) ? 0u : 1u) ^ x86_ld32_(m, 0x554e4cu)) {
                double A2 = (ldf(m, v3 + 4u) - ldf(m, v2 + 4u)) * (ldf(m, v0) - ldf(m, v2));
                double B2 = (ldf(m, v0 + 4u) - ldf(m, v2 + 4u)) * (ldf(m, v3) - ldf(m, v2));
                if (((B2 >= A2) ? 0u : 1u) ^ x86_ld32_(m, 0x554e4cu)) { r += 0xeu; i++; continue; }
            }
        }
        x86_st32_(m, out, out + 0x20u);
        k = (uint32_t)((int32_t)x86_ld32_(m, r + 6u) >> 16) * 47u;
        x86_st32_(m, ebp - 0xcu, k);
        x86_st32_(m, ebp - 0x38u, x86_ld32_(m, 0x552df4u));
        x86_st32_(m, out + 0x18u, x86_ld32_(m, 0x552df4u) + k);
        x86_st16_(m, out + 6u, 0);
        x86_st16_(m, out + 4u, 0);
        if (fl & 1) x86_st8_(m, out + 6u, (uint8_t)(x86_ld8_(m, out + 6u) | 4));
        if ((x86_ld8_(m, 0x7a3a58u) & 6) && x86_ld32_(m, 0x6fbc48u)) {
            double z = (((ldf(m, v0 + 8u) + ldf(m, v1 + 8u)) + ldf(m, v2 + 8u)) + ldf(m, v3 + 8u)) * x86_ldf64_(m, 0x536c8cu);
            if (!(z >= x86_ldf64_(m, 0x536c94u))) x86_st8_(m, out + 6u, (uint8_t)(x86_ld8_(m, out + 6u) | 8));
        }
        if (fl & 4) {
            uint32_t x = x86_ld8_(m, r + 0xdu);
            int32_t d1 = (int32_t)(x >> 3), d2 = (int32_t)(x & 7), q, rem, idx;
            x86_st32_(m, ebp - 0x38u, (uint32_t)d1);
            if (!d1) { x86_trap(c, 0, "divide by zero"); return 1; }
            q = (int32_t)((int64_t)(int32_t)x86_ld32_(m, 0x7d3684u) / d1);
            x86_st8_(m, ebp - 4u, (uint8_t)d2);
            x86_st32_(m, ebp - 0x38u, (uint32_t)d2);
            if (!d2) { x86_trap(c, 0, "divide by zero"); return 1; }
            rem = q % d2;
            idx = rem + ((int32_t)x86_ld32_(m, r + 8u) >> 16);
            x86_st32_(m, ebp - 0x38u, (uint32_t)idx * 47u);
            x86_st32_(m, ebp - 0xcu, x86_ld32_(m, 0x552df4u));
            x86_st32_(m, out + 0x18u, x86_ld32_(m, 0x552df4u) + (uint32_t)idx * 47u);
        }
        if (x86_ld8_(m, x86_ld32_(m, out + 0x18u) + 0x28u) & 2) {
            uint32_t col = x86_ld32_(m, 0x552e1cu);
            double z;
            float zf;
            uint32_t zw;
            x86_st32_(m, v0 + 0x10u, col); x86_st32_(m, v1 + 0x10u, col);
            x86_st32_(m, v2 + 0x10u, col); x86_st32_(m, v3 + 0x10u, col);
            x86_st8_(m, out + 6u, (uint8_t)(x86_ld8_(m, out + 6u) | 1));
            z = (((ldf(m, v0 + 8u) + ldf(m, v1 + 8u)) + ldf(m, v2 + 8u)) + ldf(m, v3 + 8u)) * x86_ldf64_(m, 0x536c8cu);
            zf = (float)z;
            memcpy(&zw, &zf, 4);
            x86_st32_(m, out + 0x1cu, zw);
        }
        out += 0x20u;
        nout++;
        last_esi = out; last_ebx = nout;
        x86_st32_(m, ebp - 0x10u, out);
        x86_st32_(m, ebp - 0x18u, nout);
        r += 0xeu; i++;
        }
    }
    x86_st32_(m, ebp - 0x20u, i);
    a1 = x86_ld32_(m, S + 4u);
    x86_st32_(m, ebp - 0x10u, x86_ld32_(m, a1));
    c->r[1] = r; c->r[3] = last_ebx; c->r[6] = last_esi; c->r[7] = last_edi; c->r[5] = ebp;
    if (nout) {
        uint32_t d;
        c->r[0] = ebp - 0x3cu; c->r[2] = nout << 5;
        c->r[4] = frame - 4u;
        x86_st32_(m, frame - 4u, 0x41b609u);
        NATIVE_TICK();
        nfs3_004bbde0(c);
        c->r[4] = frame;
        d = x86_ld32_(m, ebp - 0x10u);
        if (!d) d = x86_ld32_(m, S + 8u);
        x86_st32_(m, d, x86_ld32_(m, ebp - 0x3cu));
        c->r[0] = ebp - 0x10u; c->r[2] = 0x20;
        c->r[4] = frame - 4u;
        x86_st32_(m, frame - 4u, 0x41b625u);
        NATIVE_TICK();
        nfs3_004bbe40(c);
        c->r[4] = frame;
        x86_st32_(m, ebp - 0x10u, x86_ld32_(m, ebp - 0x10u) - 0x20u);
    }
    x86_st32_(m, a1, x86_ld32_(m, ebp - 0x10u));
    c->r[0] = nout; c->r[2] = a1;
    c->r[5] = keep_ebp; c->r[6] = keep_esi; c->r[7] = keep_edi;
    c->r[4] = S;
    native_ret(c, 8);
    return 1;
}

/* 0x4e03b0: n points (12 bytes) through a 3x3 matrix, no translation: eax n, edx points, ebx matrix,
 * ecx output (may be the input itself). Each sum as the x87 code forms it: (x*M0 + y*M3) + z*M6 and
 * so on, in double like the lifted code, rounded to float on the store. Registers as the original
 * leaves them. Declines when the output overlaps the input other than exactly, or the matrix. */
static int native_4e03b0_(Cpu *c) {
    uint8_t *const m = x86_mem;
    int32_t n = (int32_t)c->r[0];
    uint32_t src = c->r[2], mat = c->r[3], dst = c->r[1], i, k;
    uint32_t w[9], in[CHUNK * 3], ob[CHUNK * 3];
    float f[9], pin[CHUNK * 3], out[CHUNK * 3];
    double M[9];
    if (n <= 0) {                                      /* eax = edx, nothing else changes */
        x86_trace_enter(c, 0x4e03b0u);
        c->r[0] = src;
        native_ret(c, 0);
        return 1;
    }
    if ((uint32_t)n > 0x01000000u || (dst != src && overlaps(dst, 12u * (uint32_t)n, src, 12u * (uint32_t)n)) ||
        overlaps(dst, 12u * (uint32_t)n, mat, 36))
        return 0;
    x86_trace_enter(c, 0x4e03b0u);
    for (i = 0; i < 9; i++) w[i] = x86_ld32_(m, mat + 4u * i);
    memcpy(f, w, sizeof f);
    for (i = 0; i < 9; i++) M[i] = f[i];
    for (i = 0; i < (uint32_t)n;) {
        uint32_t cnt = (uint32_t)n - i > CHUNK ? CHUNK : (uint32_t)n - i;
        for (k = 0; k < cnt * 3; k++) in[k] = x86_ld32_(m, src + 12u * i + 4u * k);
        memcpy(pin, in, cnt * 12u);
        for (k = 0; k < cnt; k++) {
            double x = pin[3 * k], y = pin[3 * k + 1], z = pin[3 * k + 2];
            out[3 * k] = (float)((x * M[0] + y * M[3]) + z * M[6]);
            out[3 * k + 1] = (float)((x * M[1] + y * M[4]) + z * M[7]);
            out[3 * k + 2] = (float)((x * M[2] + y * M[5]) + z * M[8]);
        }
        memcpy(ob, out, cnt * 12u);
        for (k = 0; k < cnt * 3; k++) x86_st32_(m, dst + 12u * i + 4u * k, ob[k]);
        i += cnt;
    }
    c->r[0] = src + 12u * (uint32_t)n;
    c->r[3] = dst + 12u * ((uint32_t)n - 1u);
    c->r[1] = dst + 12u * (uint32_t)n;
    c->r[2] = mat;
    native_ret(c, 0);
    return 1;
}

/* 0x4e0210: n dot products of 12-byte vectors with one vector: eax n, edx vectors, ebx the vector,
 * ecx output floats. (x*v0 + y*v1) + z*v2 in double, rounded to float. Registers as the original
 * leaves them. Declines when the output overlaps the inputs. */
static int native_4e0210_(Cpu *c) {
    uint8_t *const m = x86_mem;
    int32_t n = (int32_t)c->r[0];
    uint32_t src = c->r[2], vec = c->r[3], dst = c->r[1], i, k;
    uint32_t w[3], in[CHUNK * 3], ob[CHUNK];
    float f[3], pin[CHUNK * 3], out[CHUNK];
    double V[3];
    if (n <= 0) {
        x86_trace_enter(c, 0x4e0210u);
        native_ret(c, 0);
        return 1;
    }
    if ((uint32_t)n > 0x01000000u || overlaps(dst, 4u * (uint32_t)n, src, 12u * (uint32_t)n) || overlaps(dst, 4u * (uint32_t)n, vec, 12))
        return 0;
    x86_trace_enter(c, 0x4e0210u);
    for (i = 0; i < 3; i++) w[i] = x86_ld32_(m, vec + 4u * i);
    memcpy(f, w, sizeof f);
    for (i = 0; i < 3; i++) V[i] = f[i];
    for (i = 0; i < (uint32_t)n;) {
        uint32_t cnt = (uint32_t)n - i > CHUNK ? CHUNK : (uint32_t)n - i;
        for (k = 0; k < cnt * 3; k++) in[k] = x86_ld32_(m, src + 12u * i + 4u * k);
        memcpy(pin, in, cnt * 12u);
        for (k = 0; k < cnt; k++) {
            double x = pin[3 * k], y = pin[3 * k + 1], z = pin[3 * k + 2];
            out[k] = (float)((x * V[0] + y * V[1]) + z * V[2]);
        }
        memcpy(ob, out, cnt * 4u);
        for (k = 0; k < cnt; k++) x86_st32_(m, dst + 4u * (i + k), ob[k]);
        i += cnt;
    }
    c->r[0] = src + 12u * ((uint32_t)n - 1u);
    c->r[2] = vec;
    c->r[1] = dst + 4u * (uint32_t)n;
    native_ret(c, 0);
    return 1;
}

void nfs3_004e03b0(Cpu *c);
void nfs3_004e0210(Cpu *c);

/* 0x49da30: light a car part's vertices. eax: the part (+0 base, +4 index: dot buffer at base + 132 *
 * index), edx n, ebx normals, ecx their rotated copies; [esp+4] the vertices (32 bytes), [esp+8] the
 * rotation (ret 8). Rotates the normals (0x4e03b0), dots them with the light (0x4e0210, vector at
 * 0x55e6a0), then each vertex colour (+0x10): lit when the dot d is not <= 0, from fistp(d * K) times
 * three channel scales (16.16) plus bases, each clamped; else the bases alone. Registers as the
 * original leaves them where its callers read them (ecx; esi, edi, ebp kept). */
static int native_49da30_(Cpu *c) {
    uint8_t *const m = x86_mem;
    uint32_t S = c->r[4], P = c->r[0], n = c->r[2], vtx = x86_ld32_(m, S + 4u), mat = x86_ld32_(m, S + 8u);
    uint32_t keep_esi = c->r[6], keep_edi = c->r[7], keep_ebp = c->r[5], o_ecx = c->r[1], o_ebx = c->r[3];
    uint32_t ebp = S - 12u, X, i, k, last = 0;
    uint32_t k_r, k_g, k_b, b_r, b_g, b_b, l_r, l_g, l_b, a_bits, amb;
    double K;
    if ((int32_t)n < 0 || n > 0x100000u) return 0;
    X = x86_ld32_(m, P) + 132u * x86_ld32_(m, P + 4u);
    if (overlaps(vtx, 32u * n, X, 4u * n)) return 0;
    x86_trace_enter(c, 0x49da30u);
    x86_st32_(m, S - 4u, keep_esi);
    x86_st32_(m, S - 8u, keep_edi);
    x86_st32_(m, S - 12u, keep_ebp);
    x86_st32_(m, ebp - 8u, X);
    c->r[0] = n; c->r[1] = o_ecx; c->r[2] = o_ebx; c->r[3] = mat;
    c->r[5] = ebp; c->r[6] = n; c->r[7] = o_ecx;
    c->r[4] = ebp - 0x18u;
    x86_st32_(m, ebp - 0x18u, 0x49da5eu);
    NATIVE_TICK();
    nfs3_004e03b0(c);
    c->r[0] = n; c->r[1] = X; c->r[2] = o_ecx; c->r[3] = 0x55e6a0u;
    c->r[4] = ebp - 0x18u;
    x86_st32_(m, ebp - 0x18u, 0x49da6fu);
    NATIVE_TICK();
    nfs3_004e0210(c);
    c->r[4] = ebp - 0x14u;
    last = c->r[1];                                    /* ecx as 0x4e0210 left it, when there are no vertices */
    K = x86_ldf64_(m, 0x53c6a0u);
    k_r = x86_ld32_(m, 0x55e6d0u); k_g = x86_ld32_(m, 0x55e6d4u); k_b = x86_ld32_(m, 0x55e6d8u);
    b_r = x86_ld32_(m, 0x55e6b8u); b_g = x86_ld32_(m, 0x55e6bcu); b_b = x86_ld32_(m, 0x55e6c0u);
    l_r = x86_ld32_(m, 0x55e6c4u); l_g = x86_ld32_(m, 0x55e6c8u); l_b = x86_ld32_(m, 0x55e6ccu);
    a_bits = x86_ld32_(m, 0x55e6e4u);
    amb = (b_r << 16 | a_bits) | (b_g << 8) | b_b;
    for (i = 0; i < n;) {
        uint32_t cnt = n - i > CHUNK ? CHUNK : n - i, in[CHUNK];
        float d[CHUNK];
        for (k = 0; k < cnt; k++) in[k] = x86_ld32_(m, X + 4u * (i + k));
        memcpy(d, in, cnt * 4u);
        for (k = 0; k < cnt; k++) {
            double dd = d[k];
            uint32_t col;
            if (!(0.0 >= dd)) {
                uint32_t iv = (uint32_t)x87_toint_i(c, dd * K, 32), r, g, b;
                r = ((iv * k_r) >> 16) + b_r; if (r > l_r) r = l_r;
                g = ((iv * k_g) >> 16) + b_g; if (g > l_g) g = l_g;
                b = ((iv * k_b) >> 16) + b_b; if (b > l_b) b = l_b;
                col = (r << 16 | a_bits) | (g << 8) | b;
                last = col;                             /* the lit path builds the colour in ecx */
            } else { col = amb; last = b_b; }           /* the unlit one in eax, ecx ends as [0x55e6c0] */
            x86_st32_(m, vtx + 32u * (i + k) + 0x10u, col);
        }
        i += cnt;
    }
    c->r[1] = last;
    c->r[5] = keep_ebp; c->r[6] = keep_esi; c->r[7] = keep_edi;
    c->r[4] = S;
    native_ret(c, 8);
    return 1;
}

/* 0x49db70: environment-map coordinates for a car part. eax n, edx normals, ebx their rotated copies,
 * ecx the vertices (32 bytes); [esp+4] the rotation (ret 4). Rotates the normals (0x4e03b0), then per
 * vertex s = K2 / sqrt((1 + |z|) * K1): u = x * s + K3, v = y * s + K3 at +0x18 / +0x1c, in double
 * as the lifted code forms them. ecx ends past the last vertex; esi, edi, ebp kept. */
static int native_49db70_(Cpu *c) {
    uint8_t *const m = x86_mem;
    uint32_t S = c->r[4], n = c->r[0], nb = c->r[3], vtx = c->r[1], mat = x86_ld32_(m, S + 4u);
    uint32_t keep_esi = c->r[6], keep_edi = c->r[7], keep_ebp = c->r[5], src = c->r[2];
    uint32_t ebp = S - 12u, i, k;
    double K1, K2, K3;
    if ((int32_t)n < 0 || n > 0x100000u || overlaps(vtx, 32u * n, nb, 12u * n)) return 0;
    x86_trace_enter(c, 0x49db70u);
    x86_st32_(m, S - 4u, keep_esi);
    x86_st32_(m, S - 8u, keep_edi);
    x86_st32_(m, S - 12u, keep_ebp);
    x86_st32_(m, ebp - 8u, vtx);
    c->r[0] = n; c->r[1] = nb; c->r[2] = src; c->r[3] = mat;
    c->r[5] = ebp; c->r[6] = n; c->r[7] = nb;
    c->r[4] = ebp - 0x10u;
    x86_st32_(m, ebp - 0x10u, 0x49db89u);
    NATIVE_TICK();
    nfs3_004e03b0(c);
    c->r[4] = ebp - 0xcu;
    K1 = ldf(m, 0x53c6a8u); K2 = x86_ldf64_(m, 0x53c6b0u); K3 = ldf(m, 0x53c6b8u);
    for (i = 0; i < n;) {
        uint32_t cnt = n - i > CHUNK ? CHUNK : n - i, in[CHUNK * 3], ob[CHUNK * 2];
        float p[CHUNK * 3], o[CHUNK * 2];
        for (k = 0; k < cnt * 3; k++) in[k] = x86_ld32_(m, nb + 12u * i + 4u * k);
        memcpy(p, in, cnt * 12u);
        for (k = 0; k < cnt; k++) {
            double z = p[3 * k + 2], t, sc;
            float tf;
            if (0.0 <= z || z != z) tf = p[3 * k + 2];      /* jbe: 0 <= z or unordered: the bits as they are */
            else tf = (float)(-z);
            t = tf;
            sc = (1.0 / x87_sqrt((1.0 + t) * K1)) * K2;
            o[2 * k] = (float)((double)p[3 * k] * sc + K3);
            o[2 * k + 1] = (float)((double)p[3 * k + 1] * sc + K3);
        }
        memcpy(ob, o, cnt * 8u);
        for (k = 0; k < cnt; k++) {
            x86_st32_(m, vtx + 32u * (i + k) + 0x18u, ob[2 * k]);
            x86_st32_(m, vtx + 32u * (i + k) + 0x1cu, ob[2 * k + 1]);
        }
        i += cnt;
    }
    c->r[1] = vtx + 32u * n;
    c->r[2] = nb + 12u * n;
    c->r[5] = keep_ebp; c->r[6] = keep_esi; c->r[7] = keep_edi;
    c->r[4] = S;
    native_ret(c, 4);
    return 1;
}

/* 0x49dbf0: queue a car part's visible triangles. eax: the car (+0 triangle records, 132 bytes;
 * per part at +0x5fc + 4 * edx the first index, at +0x6fc + 4 * edx the count; textures at +0x1e04),
 * ebx: the environment-map flag. Each record (+8/+c/+10 vertices, +7 flags) faces away when its cross
 * product says so (as the lifted code computes it, the sense flipped by [0x554e4c]; flag 1: never),
 * the test made one record ahead as the original does; a visible one whose clip bytes share no edge is
 * linked on the list at [0x7a3d0c] / [0x7a3d08], gets its texture (+0x18), the three vertex colours
 * (+0x40.., or [0x55e6e8] for flag 2) and, with the environment flag and without flag 4, its UVs
 * (+0x54.., through the FPU), the flag (+0x50) and the shine ([0x55e6e0] or [0x55e6dc] by flag 8).
 * Registers as the original leaves them; ecx, esi, edi, ebp kept. */
static uint32_t face_49dbf0(const uint8_t *m, uint32_t rec) {
    uint32_t v2 = x86_ld32_(m, rec + 0x10u), v1 = x86_ld32_(m, rec + 0xcu), v0 = x86_ld32_(m, rec + 8u);
    double A = (ldf(m, v2 + 4u) - ldf(m, v1 + 4u)) * (ldf(m, v0) - ldf(m, v1));
    double B = (ldf(m, v0 + 4u) - ldf(m, v1 + 4u)) * (ldf(m, v2) - ldf(m, v1));
    return x86_ld32_(m, 0x554e4cu) ^ (B > A ? 1u : 0u);
}

static int native_49dbf0_(Cpu *c) {
    uint8_t *const m = x86_mem;
    uint32_t S = c->r[4], P = c->r[0], a = P + c->r[2] * 4u, env = c->r[3];
    uint32_t ebp = S - 16u, cnt = x86_ld32_(m, a + 0x6fcu), rec, nxt, cur_face, l14, i;
    if ((int32_t)cnt < 0) return 0;
    x86_trace_enter(c, 0x49dbf0u);
    x86_st32_(m, S - 4u, c->r[1]);                     /* push ecx, esi, edi, ebp */
    x86_st32_(m, S - 8u, c->r[6]);
    x86_st32_(m, S - 12u, c->r[7]);
    x86_st32_(m, S - 16u, c->r[5]);
    x86_st32_(m, ebp - 0x10u, env);
    x86_st32_(m, ebp - 8u, cnt);
    if (!cnt) { c->r[0] = a; c->r[2] = 0; native_ret(c, 0); return 1; }
    rec = x86_ld32_(m, P) + x86_ld32_(m, a + 0x5fcu) * 132u;
    cur_face = (x86_ld8_(m, rec + 7u) & 1) ? 0 : face_49dbf0(m, rec);
    l14 = x86_ld32_(m, ebp - 0x14u);
    nxt = rec;
    for (i = 0; (int32_t)i < (int32_t)cnt; i++) {
        if ((int32_t)i < (int32_t)cnt - 1) {
            nxt = rec + 0x84u;
            l14 = (x86_ld8_(m, nxt + 7u) & 1) ? 0 : face_49dbf0(m, nxt);
        }
        if (!cur_face) {
            uint32_t v0 = x86_ld32_(m, rec + 8u), v1 = x86_ld32_(m, rec + 0xcu), v2 = x86_ld32_(m, rec + 0x10u);
            if (!(x86_ld8_(m, v0 + 0x14u) & x86_ld8_(m, v1 + 0x14u) & x86_ld8_(m, v2 + 0x14u))) {
                uint32_t col, f;
                if (!x86_ld32_(m, 0x7a3d0cu)) x86_st32_(m, 0x7a3d0cu, rec);
                else x86_st32_(m, x86_ld32_(m, 0x7a3d08u), rec);
                x86_st8_(m, rec + 7u, (uint8_t)(x86_ld8_(m, rec + 7u) | 0x80));
                f = x86_ld8_(m, rec + 6u) & 0x3fu;
                x86_st32_(m, 0x7a3d08u, rec);
                x86_st32_(m, rec + 0x18u, x86_ld32_(m, P + f * 4u + 0x1e04u));
                if (!(x86_ld8_(m, rec + 7u) & 2)) {
                    x86_st32_(m, rec + 0x40u, x86_ld32_(m, x86_ld32_(m, rec + 8u) + 0x10u));
                    x86_st32_(m, rec + 0x44u, x86_ld32_(m, x86_ld32_(m, rec + 0xcu) + 0x10u));
                    col = x86_ld32_(m, x86_ld32_(m, rec + 0x10u) + 0x10u);
                } else {
                    col = x86_ld32_(m, 0x55e6e8u);
                    x86_st32_(m, rec + 0x40u, col);
                    x86_st32_(m, rec + 0x44u, col);
                }
                x86_st32_(m, rec + 0x48u, col);
                if (!env) x86_st8_(m, rec + 7u, (uint8_t)(x86_ld8_(m, rec + 7u) & 0xbf));
                else if (!(x86_ld8_(m, rec + 7u) & 4)) {
                    uint32_t sh;
                    x86_st8_(m, rec + 7u, (uint8_t)(x86_ld8_(m, rec + 7u) | 0x40));
                    x86_st32_(m, rec + 0x54u, fpu_copy(x86_ld32_(m, x86_ld32_(m, rec + 8u) + 0x18u)));
                    x86_st32_(m, rec + 0x58u, fpu_copy(x86_ld32_(m, x86_ld32_(m, rec + 8u) + 0x1cu)));
                    x86_st32_(m, rec + 0x5cu, fpu_copy(x86_ld32_(m, x86_ld32_(m, rec + 0xcu) + 0x18u)));
                    x86_st32_(m, rec + 0x60u, fpu_copy(x86_ld32_(m, x86_ld32_(m, rec + 0xcu) + 0x1cu)));
                    x86_st32_(m, rec + 0x64u, fpu_copy(x86_ld32_(m, x86_ld32_(m, rec + 0x10u) + 0x18u)));
                    x86_st32_(m, rec + 0x68u, fpu_copy(x86_ld32_(m, x86_ld32_(m, rec + 0x10u) + 0x1cu)));
                    x86_st32_(m, rec + 0x50u, env);
                    sh = (x86_ld8_(m, rec + 7u) & 8) ? x86_ld32_(m, 0x55e6e0u) : x86_ld32_(m, 0x55e6dcu);
                    x86_st32_(m, rec + 0x74u, sh);
                    x86_st32_(m, rec + 0x78u, sh);
                    x86_st32_(m, rec + 0x7cu, sh);
                }
            }
        }
        cur_face = l14;
        rec = nxt;
    }
    x86_st32_(m, ebp - 0x14u, l14);
    x86_st32_(m, ebp - 0xcu, l14);
    c->r[0] = l14;
    c->r[2] = nxt;
    c->r[3] = nxt;
    native_ret(c, 0);
    return 1;
}

/* 0x434380: draw the car triangles queued by 0x49dbf0 (nodes of type 3 from eax on). First pass, each
 * node with flag 0x80: blending state 0x68 off, the vertex colours (+0x40..), with a texture (+0x18)
 * its UVs (+0x20..) and the texture state, else texture 0; then a triangle whose vertices all have
 * clip flags 0 has its depths remapped (as 0x4c12e0 does: 1 - w clamped, times [0x560094] plus
 * [0x560098], each step rounded to float) and goes to the driver's triangle entry [0x9ef974], any
 * other to 0x4c11b0. Second pass, each node with flag 0x40 (cleared): blending on, the shine colours
 * (+0x74..), the environment texture (+0x50, UVs +0x54..) and the same draw. State calls go through
 * [0x9ef96c] only when the cached value changes, as in the original. Returns eax = the first node
 * that is not of type 3 (or 0); every other register kept. The thrash triangle entry is called
 * directly. Declines unless both driver entries are the thrash ones. */
uint32_t thrash_drawtri_addr(void);                     /* thrash.c */
void thrash_drawtri(uint32_t a, uint32_t b, uint32_t c);
void nfs3_004c11b0(Cpu *c);

static void zmap_434380(uint8_t *m, uint32_t v, uint32_t local) {
    uint32_t w = x86_ld32_(m, v + 0xcu), t;
    float f;
    if ((w & 0x80000000u) || (int32_t)w > 0x3f800000) t = 0;
    else { memcpy(&f, &w, 4); f = (float)(1.0 - (double)f); memcpy(&t, &f, 4); }
    x86_st32_(m, local, t);
    x86_st32_(m, v + 8u, t);
    f = (float)(ldf(m, 0x560094u) * ldf(m, v + 8u)); memcpy(&t, &f, 4);
    x86_st32_(m, v + 8u, t);
    f = (float)(ldf(m, 0x560098u) + ldf(m, v + 8u)); memcpy(&t, &f, 4);
    x86_st32_(m, v + 8u, t);
}

static void tri_434380(Cpu *c, uint32_t sp, uint32_t node, uint32_t edi, uint32_t ret_draw, uint32_t ret_clip,
                       uint32_t l0, uint32_t l1, uint32_t l2) {
    uint8_t *const m = x86_mem;
    uint32_t v0 = x86_ld32_(m, node + 8u), v1, v2;
    if (x86_ld32_(m, v0 + 0x14u) || x86_ld32_(m, x86_ld32_(m, node + 0xcu) + 0x14u) ||
        x86_ld32_(m, x86_ld32_(m, node + 0x10u) + 0x14u)) {
        c->r[3] = x86_ld32_(m, node + 0x10u);
        c->r[2] = x86_ld32_(m, node + 0xcu);
        c->r[0] = x86_ld32_(m, node + 8u);
        c->r[6] = node; c->r[7] = edi;
        x86_st32_(m, sp - 4u, ret_clip);
        c->r[4] = sp - 4u;
        NATIVE_TICK();
        nfs3_004c11b0(c);
        c->r[4] = sp;
        return;
    }
    zmap_434380(m, x86_ld32_(m, node + 8u), l0);
    zmap_434380(m, x86_ld32_(m, node + 0xcu), l1);
    zmap_434380(m, x86_ld32_(m, node + 0x10u), l2);
    v2 = x86_ld32_(m, node + 0x10u); v1 = x86_ld32_(m, node + 0xcu); v0 = x86_ld32_(m, node + 8u);
    x86_st32_(m, sp - 4u, v2);
    x86_st32_(m, sp - 8u, v1);
    x86_st32_(m, sp - 12u, v0);
    x86_st32_(m, sp - 16u, ret_draw);
    c->r[4] = sp - 16u;
    NATIVE_TICK();
    thrash_drawtri(v0, v1, v2);                        /* stdcall: pops its three arguments */
    c->r[0] = 0;
    c->r[4] = sp;
}

static void state_434380(Cpu *c, uint32_t sp, uint32_t cache, uint32_t ret, uint32_t state, uint32_t value) {
    if (x86_ld32_(x86_mem, cache) == value) return;
    x86_st32_(x86_mem, cache, value);
    setstate_433840(c, sp, ret, state, value);
}

/* The fast way for one car triangle, when nothing it writes can be read by anything it reads (three
 * distinct vertices, none overlapping the node, the depth constants or the state cache) and no vertex
 * needs clipping: the vertices' words are loaded once, the depth remap, colours and UVs computed in
 * registers, the results stored to guest memory as the original leaves them, and the same values
 * handed to the driver (thrash_drawtri_wf) instead of being read back. Through memory, every float
 * crossed from an integer register and every word just stored was read again: about 25 load-hit-store
 * stalls a triangle on the PPU. The original's stack slots (dead after the return) are not written. */
void thrash_drawtri_wf(const uint32_t *w, const float *f);

static int fast_ok_434380(const uint8_t *m, uint32_t node) {
    uint32_t v[3], k;
    for (k = 0; k < 3; k++) {
        v[k] = x86_ld32_(m, node + 8u + 4u * k);
        if (overlaps(v[k], 32, node, 0x84) || overlaps(v[k], 32, 0x560094u, 8) || overlaps(v[k], 32, 0x554e54u, 8))
            return 0;
    }
    if (overlaps(v[0], 32, v[1], 32) || overlaps(v[0], 32, v[2], 32) || overlaps(v[1], 32, v[2], 32)) return 0;
    for (k = 0; k < 3; k++) if (x86_ld32_(m, v[k] + 0x14u)) return 0;
    return 1;
}

static void fast_434380(Cpu *c, uint32_t sp, uint32_t node, uint32_t coff, uint32_t uvoff, uint32_t ret_draw) {
    uint8_t *const m = x86_mem;
    uint32_t v[3], in[11], uv[6], zb[3], w[24], k;
    float fin[11], z[3], f[24];
    double k0, k1;
    for (k = 0; k < 3; k++) {                          /* x, y, rhw of each vertex, then K0, K1: the words */
        uint32_t a = v[k] = x86_ld32_(m, node + 8u + 4u * k);   /* needed as floats (each passes the stack) */
        in[3 * k] = x86_ld32_(m, a);
        in[3 * k + 1] = x86_ld32_(m, a + 4u);
        in[3 * k + 2] = x86_ld32_(m, a + 0xcu);
        uv[2 * k] = x86_ld32_(m, uvoff ? node + uvoff + 8u * k : a + 0x18u);
        uv[2 * k + 1] = x86_ld32_(m, uvoff ? node + uvoff + 8u * k + 4u : a + 0x1cu);
    }
    in[9] = x86_ld32_(m, 0x560094u);
    in[10] = x86_ld32_(m, 0x560098u);
    memcpy(fin, in, sizeof fin);                       /* one pass from integer to float registers */
    k0 = fin[9]; k1 = fin[10];
    for (k = 0; k < 3; k++) {                          /* as 0x434380 does it, one rounding to float a step */
        uint32_t r = in[3 * k + 2];
        float t = (!(r & 0x80000000u) && (int32_t)r <= 0x3f800000) ? (float)(1.0 - (double)fin[3 * k + 2]) : 0.0f;
        float f1 = (float)(k0 * (double)t);
        z[k] = (float)(k1 + (double)f1);
    }
    memcpy(zb, z, sizeof zb);
    for (k = 0; k < 3; k++) {
        uint32_t col = x86_ld32_(m, node + coff + 4u * k);
        x86_st32_(m, v[k] + 0x10u, col);
        if (uvoff) { x86_st32_(m, v[k] + 0x18u, uv[2 * k]); x86_st32_(m, v[k] + 0x1cu, uv[2 * k + 1]); }
        x86_st32_(m, v[k] + 8u, zb[k]);
        w[8 * k] = in[3 * k]; w[8 * k + 1] = in[3 * k + 1]; w[8 * k + 2] = zb[k]; w[8 * k + 3] = in[3 * k + 2];
        w[8 * k + 4] = col; w[8 * k + 5] = 0; w[8 * k + 6] = uv[2 * k]; w[8 * k + 7] = uv[2 * k + 1];
        f[8 * k] = fin[3 * k]; f[8 * k + 1] = fin[3 * k + 1]; f[8 * k + 2] = z[k];   /* the driver takes rhw, u, v from w */
    }
    x86_st32_(m, sp - 4u, v[2]);                       /* push v2, v1, v0; call [0x9ef974] */
    x86_st32_(m, sp - 8u, v[1]);
    x86_st32_(m, sp - 12u, v[0]);
    x86_st32_(m, sp - 16u, ret_draw);
    NATIVE_TICK();
    thrash_drawtri_wf(w, f);
    c->r[0] = 0;
    c->r[4] = sp;
}

static int native_434380_(Cpu *c) {
    uint8_t *const m = x86_mem;
    uint32_t s = c->r[4], ebp = s - 24u, sp = s - 48u, first = c->r[0], node = first;
    uint32_t keep[8];
    if (x86_ld32_(m, 0x9ef974u) != thrash_drawtri_addr()) return 0;
    memcpy(keep, c->r, sizeof keep);
    x86_trace_enter(c, 0x434380u);
    x86_st32_(m, s - 4u, keep[3]);                     /* push ebx, ecx, edx, esi, edi, ebp */
    x86_st32_(m, s - 8u, keep[1]);
    x86_st32_(m, s - 12u, keep[2]);
    x86_st32_(m, s - 16u, keep[6]);
    x86_st32_(m, s - 20u, keep[7]);
    x86_st32_(m, s - 24u, keep[5]);
    c->r[5] = ebp;
    c->r[4] = sp;
    for (;;) {                                         /* first pass */
        if ((x86_ld8_(m, node + 7u) & 0x80) && fast_ok_434380(m, node)) {
            uint32_t tex;
            if (x86_ld32_(m, 0x554e58u) != 0) { x86_st32_(m, 0x554e58u, 0); setstate_433840(c, sp, 0x4343b3u, 0x68, 0); }
            tex = x86_ld32_(m, node + 0x18u);
            state_434380(c, sp, 0x554e54u, tex ? 0x434425u : 0x434440u, 1, tex);
            fast_434380(c, sp, node, 0x40u, tex ? 0x20u : 0, 0x434551u);
        } else if (x86_ld8_(m, node + 7u) & 0x80) {
            uint32_t tex;
            if (x86_ld32_(m, 0x554e58u) != 0) { x86_st32_(m, 0x554e58u, 0); setstate_433840(c, sp, 0x4343b3u, 0x68, 0); }
            x86_st32_(m, x86_ld32_(m, node + 8u) + 0x10u, x86_ld32_(m, node + 0x40u));
            x86_st32_(m, x86_ld32_(m, node + 0xcu) + 0x10u, x86_ld32_(m, node + 0x44u));
            x86_st32_(m, x86_ld32_(m, node + 0x10u) + 0x10u, x86_ld32_(m, node + 0x48u));
            if (x86_ld32_(m, node + 0x18u)) {
                uint32_t k;
                for (k = 0; k < 6; k++)
                    x86_st32_(m, x86_ld32_(m, node + 8u + 4u * (k >> 1)) + 0x18u + 4u * (k & 1), x86_ld32_(m, node + 0x20u + 4u * k));
                tex = x86_ld32_(m, node + 0x18u);
                state_434380(c, sp, 0x554e54u, 0x434425u, 1, tex);
            } else state_434380(c, sp, 0x554e54u, 0x434440u, 1, 0);
            tri_434380(c, sp, node, first, 0x434551u, 0x43461fu, ebp - 0x14u, ebp - 8u, ebp - 0xcu);
        }
        node = x86_ld32_(m, node);
        if (!node || x86_ld16_(m, node + 4u) != 3) break;
    }
    node = first;
    for (;;) {                                         /* second pass */
        uint8_t f = x86_ld8_(m, node + 7u);
        if (f & 0x40) {
            uint32_t e;
            x86_st8_(m, node + 7u, (uint8_t)(f & 0xbf));
            if (x86_ld32_(m, 0x554e58u) != 1) { x86_st32_(m, 0x554e58u, 1); setstate_433840(c, sp, 0x434598u, 0x68, 1); }
            if (fast_ok_434380(m, node)) {
                e = x86_ld32_(m, node + 0x50u);
                state_434380(c, sp, 0x554e54u, e ? 0x43460fu : 0x43464fu, 1, e);
                fast_434380(c, sp, node, 0x74u, e ? 0x54u : 0, 0x434760u);
                goto next2;
            }
            x86_st32_(m, x86_ld32_(m, node + 8u) + 0x10u, x86_ld32_(m, node + 0x74u));
            x86_st32_(m, x86_ld32_(m, node + 0xcu) + 0x10u, x86_ld32_(m, node + 0x78u));
            x86_st32_(m, x86_ld32_(m, node + 0x10u) + 0x10u, x86_ld32_(m, node + 0x7cu));
            e = x86_ld32_(m, node + 0x50u);
            if (e) {
                uint32_t k;
                for (k = 0; k < 6; k++)
                    x86_st32_(m, x86_ld32_(m, node + 8u + 4u * (k >> 1)) + 0x18u + 4u * (k & 1), x86_ld32_(m, node + 0x54u + 4u * k));
                state_434380(c, sp, 0x554e54u, 0x43460fu, 1, x86_ld32_(m, node + 0x50u));
            } else state_434380(c, sp, 0x554e54u, 0x43464fu, 1, 0);
            tri_434380(c, sp, node, e, 0x434760u, 0x43478du, ebp - 4u, ebp - 0x10u, ebp - 0x18u);
        }
    next2:
        node = x86_ld32_(m, node);
        if (!node || x86_ld16_(m, node + 4u) != 3) break;
    }
    memcpy(c->r, keep, sizeof keep);
    c->r[0] = node;
    native_ret(c, 0);
    return 1;
}

/* 0x5033e5: the game's MMX copy (called by its memmove 0x4ea4f0 for forward copies): ebx bytes from
 * edx to eax. Aligns the destination with a byte, a word and a dword, then copies 128-byte, 32-byte
 * and 8-byte blocks through mm0-mm6 and the rest with a dword, a word and a byte. Here one copy, then
 * eax and edx past the end, ebx 0 and the MMX registers holding what the last block of each size
 * loaded, as the original leaves them; ecx kept. Declines on overlapping ranges, a negative count
 * or a wrap. */
static int native_5033e5_(Cpu *c) {
    uint8_t *const m = x86_mem;
    uint32_t d = c->r[0], s = c->r[2], n = c->r[3], k;
    if ((int32_t)n < 0 || n > 0x4000000u || d + n < d || s + n < s || overlaps(d, n, s, n)) return 0;
    x86_trace_enter(c, 0x5033e5u);
    x86_copy_(m, d, s, n);
    if (d & 7) {                                       /* the alignment steps, as far as the count allows */
        if ((d & 1) && n >= 1) { d += 1; s += 1; n -= 1; }
        if ((d & 2) && n >= 2) { d += 2; s += 2; n -= 2; }
        if ((d & 4) && n >= 4) { d += 4; s += 4; n -= 4; }
    }
    k = n / 128u;
    if (k) {
        uint32_t b = s + 128u * (k - 1u);
        c->mm[0] = x86_ld64_(m, b); c->mm[4] = x86_ld64_(m, b + 0x20u); c->mm[5] = x86_ld64_(m, b + 0x40u);
        c->mm[6] = x86_ld64_(m, b + 0x60u); c->mm[1] = x86_ld64_(m, b + 0x68u); c->mm[2] = x86_ld64_(m, b + 0x70u);
        c->mm[3] = x86_ld64_(m, b + 0x78u);
    }
    s += 128u * k; n -= 128u * k;
    k = n / 32u;
    if (k) {
        uint32_t b = s + 32u * (k - 1u);
        c->mm[0] = x86_ld64_(m, b); c->mm[1] = x86_ld64_(m, b + 8u); c->mm[2] = x86_ld64_(m, b + 0x10u); c->mm[3] = x86_ld64_(m, b + 0x18u);
    }
    s += 32u * k; n -= 32u * k;
    k = n / 8u;
    if (k) c->mm[0] = x86_ld64_(m, s + 8u * (k - 1u));
    c->r[0] = c->r[0] + c->r[3];
    c->r[2] = c->r[2] + c->r[3];
    c->r[3] = 0;
    native_ret(c, 0);
    return 1;
}

/* 0x51f7ad: mix 16-bit samples into a stereo 16-bit buffer (cdecl: volumes, count, samples, output).
 * The volumes are eight words: mm0 the left of lanes 0-3, mm1 the right. Four samples at a time:
 * left/right of sample i += (volume i * sample) >> 16 (pmulhw), with signed saturation (paddsw); the
 * last count mod 4 one at a time with lane 0. The counting is the original's own (a count of 0 would
 * mix five samples; counts <= 0 are left to it). Registers all kept (pushal/popal); mm2-mm4 and mm6
 * end as the original leaves them. Declines when the output overlaps the samples or the volumes. */
static inline uint16_t mix_mulh(uint16_t a, uint16_t b) { return (uint16_t)(((int32_t)(int16_t)a * (int16_t)b) >> 16); }
static inline uint16_t mix_adds(uint16_t a, uint16_t b) {
    int32_t v = (int32_t)(int16_t)a + (int16_t)b;
    return (uint16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}
static inline uint64_t mix_pack(uint16_t a, uint16_t b, uint16_t c2, uint16_t d) {
    return (uint64_t)a | (uint64_t)b << 16 | (uint64_t)c2 << 32 | (uint64_t)d << 48;
}

static int native_51f7ad_(Cpu *c) {
    uint8_t *const m = x86_mem;
    uint32_t S = c->r[4], vol = x86_ld32_(m, S + 4u), n = x86_ld32_(m, S + 8u), in = x86_ld32_(m, S + 12u), out = x86_ld32_(m, S + 16u);
    uint64_t v0, v1, m2 = 0, m3 = 0, m4 = 0, m6 = 0;
    uint16_t a[4], b[4];
    int32_t ecx = (int32_t)n;
    int k;
    if (ecx <= 0 || n > 0x1000000u || overlaps(out, 4u * n, in, 2u * n) || overlaps(out, 4u * n, vol, 16)) return 0;
    x86_trace_enter(c, 0x51f7adu);
    v0 = x86_ld64_(m, vol); v1 = x86_ld64_(m, vol + 8u);
    for (k = 0; k < 4; k++) { a[k] = (uint16_t)(v0 >> 16 * k); b[k] = (uint16_t)(v1 >> 16 * k); }
    if ((n & 3u) && (ecx -= 4) < 0) goto tail;
    do {                                               /* four samples */
        uint64_t sm = x86_ld64_(m, in), o0 = x86_ld64_(m, out), o1 = x86_ld64_(m, out + 8u);
        uint16_t l[4], r[4];
        for (k = 0; k < 4; k++) { uint16_t x = (uint16_t)(sm >> 16 * k); l[k] = mix_mulh(a[k], x); r[k] = mix_mulh(b[k], x); }
        m2 = mix_pack(mix_adds((uint16_t)o0, l[0]), mix_adds((uint16_t)(o0 >> 16), r[0]),
                      mix_adds((uint16_t)(o0 >> 32), l[1]), mix_adds((uint16_t)(o0 >> 48), r[1]));
        m3 = mix_pack(mix_adds((uint16_t)o1, l[2]), mix_adds((uint16_t)(o1 >> 16), r[2]),
                      mix_adds((uint16_t)(o1 >> 32), l[3]), mix_adds((uint16_t)(o1 >> 48), r[3]));
        m4 = mix_pack(r[0], r[1], r[2], r[3]);
        m6 = sm;
        x86_st64_(m, out, m2); x86_st64_(m, out + 8u, m3);
        in += 8u; out += 16u;
        ecx -= 4;
    } while (ecx > 0);
    if (ecx == 0) goto done;
tail:
    ecx = -(ecx + 4);
    do {                                               /* one sample, lane 0 */
        uint16_t x = x86_ld16_(m, in), l = mix_mulh(a[0], x), r = mix_mulh(b[0], x);
        uint32_t o = x86_ld32_(m, out);
        m3 = mix_pack(mix_adds((uint16_t)o, l), mix_adds((uint16_t)(o >> 16), r), 0, 0);
        m2 = mix_pack(l, r, 0, 0);
        m4 = r;
        m6 = x;
        x86_st32_(m, out, (uint32_t)m3);
        in += 2u; out += 4u;
    } while (++ecx < 0);
done:
    c->mm[0] = v0; c->mm[1] = v1; c->mm[2] = m2; c->mm[3] = m3; c->mm[4] = m4; c->mm[6] = m6;
    native_ret(c, 0);
    return 1;
}


/* NFS3_NATIVE_OFF=1 (PC, main_pc.c): every native declines, so the lifted bodies run alone; a list
 * of hex addresses (4c79a0,433840) turns off just those. A
 * deterministic run (tools/det_check.py) with it gives the reference that the natives must match. */
int native_off;                     /* 1: all off */
uint32_t native_off_list[16];       /* else these addresses only */
extern uint32_t rt_nat_ab[16];      /* core.c: the A/B list and its current half */
extern int rt_nat_ab_old;
static int nat_off(uint32_t a) {
    int i;
    if (native_off) return 1;
    for (i = 0; i < 16 && native_off_list[i]; i++) if (native_off_list[i] == a) return 1;
    if (rt_nat_ab_old) for (i = 0; i < 16 && rt_nat_ab[i]; i++) if (rt_nat_ab[i] == a) return 1;
    return 0;
}

/* Native differential log (PC reference build; NFS3_NATLOG=1 in a deterministic run). Each call of a
 * native routine, whether the native version or the lifted body runs it, folds the routine's address,
 * the registers it was entered with and what it leaves behind (the eight registers, so the stack
 * pointer too, the x87 stack top and control word, the direction flag, and ST(0) when the stack depth
 * changed) into a hash; each frame's line carries it as "nat <hash> n <calls>". A run with natives and
 * a run with them off (NFS3_NATIVE_OFF) must print the same stream: then the natives match the lifted
 * code call for call in registers, x87 state and stack effects, beside the guest memory and the
 * renderer commands the other two hashes cover. NFS3_NATLOG=<file> also writes each call of the frames
 * NFS3_NATLOG_FRAMES=a-b (or n: the first n; default 2), to find where two runs part.
 * Only the registers the caller can still read are compared: by return address, the lifter's table
 * nfs3_native_retlive (emit.py native_return_live), else the routine's return mask nfs3_native_rneed
 * (its lifted body writes back to the Cpu only those; the others stay stale there and differ from the
 * native's without meaning anything), less the cases in natlog_dead. The registers a routine is
 * entered with are not mixed in: a difference that matters shows in an output or in guest memory,
 * and a dead one would only repeat an earlier caller's dead register. Each guest thread has its own
 * hash (the sound thread's calls fall between the game thread's at other points when natives change
 * the instruction count between scheduler ticks); a frame's line carries their XOR.
 * NFS3_NATLOG_MASK=<hex> (bit i = r[i], default ff) narrows the comparison further, for a case that
 * has been shown and noted. */
#ifdef NFS3_PC_CHECKS
#include <stdio.h>
#include <stdlib.h>
#include "rt.h"
static int natlog_on = -1;
#define NATLOG_SEED 0xcbf29ce484222325ull
#define NATLOG_THREADS 16
static Cpu *natlog_cpu[NATLOG_THREADS];
static uint64_t natlog_th[NATLOG_THREADS];
static uint64_t natlog_h = NATLOG_SEED;   /* the calling thread's, while one call is folded in */
static uint32_t natlog_n, natlog_frame = 1, natlog_from = 1, natlog_frames = 2, natlog_mask = 0xff;
static FILE *natlog_f;
extern const unsigned nfs3_native_rneed[][2], nfs3_native_rneed_n, nfs3_native_retlive[][2], nfs3_native_retlive_n;
/* Shown by reading the caller, beyond what the lifter's analysis can tell (it takes a 16-bit write as a
 * read of the whole register): after the quad routine returns into either polygon loop (0x433840,
 * 0x433bb0), every path writes all of EAX before reading its upper half (the loop head's
 * mov eax, [esi + 8]; the exit's mov eax, esi); mov ax / test ax only read the half they wrote.
 * So EAX is dead there; the native and the lifted body leave other values in it on clipped quads. */
static const uint32_t natlog_dead[][2] = {{0x4339acu, 1u}, {0x433d1cu, 1u}};
static uint32_t natlog_live(uint32_t a, uint32_t ret) {
    unsigned lo = 0, hi = nfs3_native_retlive_n, i;
    uint32_t m = 0;
    while (lo < hi) {                                  /* the return address's mask (sorted table) */
        unsigned mid = (lo + hi) / 2;
        if (nfs3_native_retlive[mid][0] < ret) lo = mid + 1; else hi = mid;
    }
    if (lo < nfs3_native_retlive_n && nfs3_native_retlive[lo][0] == ret) m = nfs3_native_retlive[lo][1];
    else for (i = 0; i < nfs3_native_rneed_n; i++) if (nfs3_native_rneed[i][0] == a) m = nfs3_native_rneed[i][1];
    if (!m) m = 0xff;                                  /* called indirectly from elsewhere: everything */
    for (i = 0; i < sizeof natlog_dead / sizeof natlog_dead[0]; i++) if (natlog_dead[i][0] == ret) m &= ~natlog_dead[i][1];
    return m;
}
static int natlog_thread(Cpu *c) {
    int i;
    for (i = 0; i < NATLOG_THREADS && natlog_cpu[i]; i++) if (natlog_cpu[i] == c) return i;
    if (i == NATLOG_THREADS) return NATLOG_THREADS - 1;      /* more threads than slots: they share the last */
    natlog_cpu[i] = c; natlog_th[i] = NATLOG_SEED;
    return i;
}
static uint64_t natlog_take(uint32_t *n) {
    uint64_t r = 0;
    int i;
    for (i = 0; i < NATLOG_THREADS && natlog_cpu[i]; i++) { r ^= natlog_th[i]; natlog_th[i] = NATLOG_SEED; }
    if (n) *n = natlog_n;
    natlog_n = 0; natlog_frame++;
    return r;
}
static void natlog_mix(uint64_t v) { natlog_h = (natlog_h ^ v) * 0x100000001B3ull; natlog_h ^= natlog_h >> 29; }
static int natlog_init(void) {
    const char *e = getenv("NFS3_NATLOG"), *m = getenv("NFS3_NATLOG_MASK"), *fr = getenv("NFS3_NATLOG_FRAMES");
    natlog_on = e && *e && strcmp(e, "0") != 0;
    if (!natlog_on) return 0;
    if (m) natlog_mask = (uint32_t)strtoul(m, NULL, 16);
    if (fr) { char *e2; natlog_from = (uint32_t)strtoul(fr, &e2, 10); natlog_frames = *e2 ? (uint32_t)strtoul(e2 + 1, NULL, 10) : natlog_from; if (!*e2) natlog_from = 1; }
    if (strcmp(e, "1") != 0) natlog_f = fopen(e, "w");
    rt_det_nat_hook = natlog_take;
    rt_log("native log: on, register mask %02x", natlog_mask);
    return 1;
}
static int nat_logged(Cpu *c, uint32_t a, int (*fn)(Cpu *), void (*lifted)(Cpu *)) {
    uint32_t in[8], ftop0 = c->ftop, i, mask = natlog_mask & natlog_live(a, x86_ld32_(x86_mem, c->r[4]));
    uint64_t st0 = 0;
    int native, th;
    memcpy(in, c->r, sizeof in);
    native = !nat_off(a) && fn(c);
    if (!native) lifted(c);
    th = natlog_thread(c);
    natlog_h = natlog_th[th];
    natlog_mix(a);
    for (i = 0; i < 8; i++) if (mask >> i & 1) natlog_mix(c->r[i]);
    if (c->ftop != ftop0) memcpy(&st0, &c->st[c->ftop & 7], 8);
    natlog_mix(c->ftop & 7u); natlog_mix(c->fcw); natlog_mix(c->df); natlog_mix(st0);
    natlog_th[th] = natlog_h;
    natlog_n++;
    if (natlog_f && natlog_frame >= natlog_from && natlog_frame <= natlog_frames)
        fprintf(natlog_f, "%u %u t%d mask %02x %x in %08x %08x %08x %08x %08x %08x %08x %08x out %08x %08x %08x %08x %08x %08x %08x %08x ftop %u>%u st0 %016llx\n",
                natlog_frame, natlog_n, th, mask, a, in[0], in[1], in[2], in[3], in[4], in[5], in[6], in[7],
                c->r[0], c->r[1], c->r[2], c->r[3], c->r[4], c->r[5], c->r[6], c->r[7], ftop0 & 7u, c->ftop & 7u, (unsigned long long)st0);
    return 1;                           /* the lifted body has run where the native one declined */
}
#define NATIVE(a8, ah, fn) void nfs3_##a8##_lifted(Cpu *c);     int native_##a8(Cpu *c) {         if (__builtin_expect(natlog_on, 0)) { if (natlog_on > 0 || natlog_init()) return nat_logged(c, ah, fn, nfs3_##a8##_lifted); }         return !nat_off(ah) && fn(c); }
void native_natlog_start(void) { if (natlog_on < 0) natlog_init(); }    /* at start, so every frame line has the stream */
#else
#define NATIVE(a8, ah, fn) int native_##a8(Cpu *c) { return !nat_off(ah) && fn(c); }
void native_natlog_start(void) {}
#endif

/* #define NATIVE_CHECK 1: runs the lifted body after each native call and logs any difference (PC test aid) */
#ifdef NATIVE_CHECK
#include <stdlib.h>
#include "rt.h"
void nfs3_004bf4c0_lifted(Cpu *c);
static unsigned chk_calls, chk_bad;
int native_004bf4c0(Cpu *c) {
    static uint8_t a[1 << 16], b[1 << 16];
    Cpu c0 = *c, c1;
    uint32_t n = c->r[0], dst = x86_ld32_(x86_mem, c->r[4] + 4u), len = 32u * n;
    if ((int32_t)n <= 0 || len > sizeof a) return native_4bf4c0_(c);
    memcpy(a, x86_mem + dst, len);
    if (!native_4bf4c0_(c)) return 0;
    c1 = *c; memcpy(b, x86_mem + dst, len);
    *c = c0; memcpy(x86_mem + dst, a, len);
    nfs3_004bf4c0_lifted(c);
    chk_calls++;
    if (memcmp(b, x86_mem + dst, len) || memcmp(c1.r, c->r, sizeof c->r)) {
        uint32_t i;
        if (chk_bad++ < 8) {
            for (i = 0; i < len; i += 4) if (memcmp(b + i, x86_mem + dst + i, 4)) {
                uint32_t u, v; memcpy(&u, b + i, 4); memcpy(&v, x86_mem + dst + i, 4);
                rt_log("native check: n %u off %u native %08x lifted %08x", n, i, u, v); break; }
            for (i = 0; i < 8; i++) if (c1.r[i] != c->r[i]) rt_log("native check: r%u native %08x lifted %08x", i, c1.r[i], c->r[i]);
        }
    }
    if ((chk_calls & 4095) == 0) rt_log("native check: %u calls, %u differ", chk_calls, chk_bad);
    return 1;
}
void nfs3_004c12e0_lifted(Cpu *c);
static unsigned chk2_calls, chk2_bad;
int native_004c12e0(Cpu *c) {      /* plans natively, runs the lifted body, compares */
    Quad q;
    Cpu c0 = *c;
    int p = plan_4c12e0(c, &q), k, bad = 0;
    nfs3_004c12e0_lifted(c);
    chk2_calls++;
    if (p == 2) for (k = 0; k < 4; k++) if (x86_ld32_(x86_mem, q.v[k] + 8u) != q.z[k]) bad = 1;
    if (p == 1) { Cpu c1 = c0; reject_4c12e0(&c1, &q); if (c1.r[0] != c->r[0] || c->r[4] != c0.r[4] + 4u) bad = 1; }
    if (bad && chk2_bad++ < 8) rt_log("native check 4c12e0: case %d differs (z0 %08x vs %08x)", p, q.z[0], x86_ld32_(x86_mem, q.v[0] + 8u));
    if ((chk2_calls & 65535) == 0) rt_log("native check 4c12e0: %u calls, %u differ", chk2_calls, chk2_bad);
    return 1;
}
#else
NATIVE(004bf4c0, 0x4bf4c0u, native_4bf4c0_)
NATIVE(004c12e0, 0x4c12e0u, native_4c12e0_)
#endif
NATIVE(004c79a0, 0x4c79a0u, native_4c79a0_)
NATIVE(00433840, 0x433840u, native_433840_)
NATIVE(0041b300, 0x41b300u, native_41b300_)
NATIVE(004e03b0, 0x4e03b0u, native_4e03b0_)
NATIVE(004e0210, 0x4e0210u, native_4e0210_)
NATIVE(0049da30, 0x49da30u, native_49da30_)
NATIVE(0049db70, 0x49db70u, native_49db70_)
NATIVE(0049dbf0, 0x49dbf0u, native_49dbf0_)
NATIVE(00434380, 0x434380u, native_434380_)
NATIVE(005033e5, 0x5033e5u, native_5033e5_)
NATIVE(0051f7ad, 0x51f7adu, native_51f7ad_)
