/* Guest threads, synchronisation objects, waits, multimedia timers and thread message queues.
 *
 * Every guest thread runs on its own host thread (lifted code keeps its call chain on the host
 * stack), but only the thread holding the run token executes. The token moves at blocking calls
 * (waits, Sleep, GetMessage, critical sections) and, so that busy-waiting guest code cannot starve
 * the others, when a thread has held it for a time slice (SLICE_US). The slice is time, not a count
 * of guest function entries: the race loop spins on a tick that the timer thread advances, and a
 * fixed count took ten times longer on the PS3's PPU than on a PC, which cost the race half its
 * frame rate.
 *
 * Only the token holder touches guest state or this file's tables, so nothing here needs a lock:
 * the holder decides which thread runs next, completes that thread's wait on its behalf, and posts
 * its semaphore. */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>

#include "plat.h"
#include "rt.h"

#define INFINITE 0xFFFFFFFFu
#define WAIT_TIMEOUT 0x102u
#define MAX_THREADS 64
#define MAX_WAIT 64
#define QUEUE_LEN 256
#define SLICE_US 1000u                  /* forced switch after this long holding the run token */
#define HOST_STACK (2u * 1024u * 1024u)
#define GUEST_STACK (256u * 1024u)

enum { W_NONE, W_SLEEP, W_OBJECTS, W_CS, W_MSG };

typedef struct Msg { uint32_t hwnd, msg, wp, lp, time; } Msg;

typedef struct GThread {
    Cpu *c;
    PlatSem *sem;
    jmp_buf exit_jb;
    void (*body)(struct GThread *);
    uint32_t handle, entry, param, exit_code;
    int done, killed, suspend, priority;
    volatile int par;                   /* in a parallel region: runs without the run token */
    int par_core;                       /* rt_par_core_hook has placed it */
    uint64_t par_t0;
    /* current wait */
    int wait;
    uint32_t deadline;                  /* plat_ticks_ms value; only if timed */
    int timed;
    uint32_t nobj, objs[MAX_WAIT];
    int wait_all;
    uint64_t busy_us;                   /* profiling: time holding the run token */
    uint32_t cs;                        /* guest CRITICAL_SECTION address */
    uint32_t result;                    /* filled in when the wait completes */
    /* message queue */
    Msg q[QUEUE_LEN];
    uint32_t qhead, qlen;
} GThread;

typedef struct Event { int manual, signaled; } Event;
typedef struct Mutex { GThread *owner; uint32_t count; } Mutex;

static GThread *g_threads[MAX_THREADS];
static int g_nthreads;
static GThread *g_cur;
static uint64_t g_tok_t0, g_idle_us;    /* the run token was taken at g_tok_t0; idle time for sched_stats */
static uint32_t g_switches, g_forced;
static uint64_t g_post_us, g_lat_us;    /* handoff delay: from posting a thread's semaphore until it runs */
static uint32_t g_nlat;
uint32_t rt_slice_us = SLICE_US;
int rt_sched_test;
int rt_ab, rt_ab_old;                      /* cycle slice and thread placement every two stats lines (Vita: USER/schedtest) */
void (*rt_pin_hook)(int one_core);      /* platform: run all guest threads on one core, or let them spread */
void (*rt_idle_hook)(void);
void (*rt_input_hook)(void);
int rt_race_display;

static GThread *self_of(Cpu *c) { return (GThread *)c->host; }
Cpu *rt_running_cpu(void) { GThread *t = g_cur; return t ? t->c : NULL; }

static int time_reached(uint32_t deadline) { return (int32_t)(plat_ticks_ms() - deadline) >= 0; }

/* ---- object state ----------------------------------------------------------------- */
static int signaled(uint32_t h, GThread *t) {
    Handle *x = handle_get(h, 0);
    if (!x) return 0;
    switch (x->kind) {
    case H_EVENT: return ((Event *)x->p)->signaled;
    case H_MUTEX: { Mutex *m = (Mutex *)x->p; return !m->owner || m->owner == t; }
    case H_THREAD: return ((GThread *)x->p)->done;
    default: return 0;
    }
}

static void acquire(uint32_t h, GThread *t) {
    Handle *x = handle_get(h, 0);
    if (!x) return;
    if (x->kind == H_EVENT) { Event *e = (Event *)x->p; if (!e->manual) e->signaled = 0; }
    else if (x->kind == H_MUTEX) { Mutex *m = (Mutex *)x->p; m->owner = t; m->count++; }
}

/* Can t run now? If so, complete its wait (taking the objects it waited for). */
static int try_complete(GThread *t) {
    uint32_t i;
    if (t->done || t->suspend || t->par) return 0;
    switch (t->wait) {
    case W_NONE: return 1;
    case W_SLEEP:
        if (!time_reached(t->deadline)) return 0;
        break;
    case W_CS:
        if (LD32(t->cs + 12) && LD32(t->cs + 12) != t->c->thread_id) return 0;
        ST32(t->cs + 12, t->c->thread_id);
        ST32(t->cs + 8, LD32(t->cs + 8) + 1);
        break;
    case W_MSG:
        if (!t->qlen && !(t->timed && time_reached(t->deadline))) return 0;
        t->result = t->qlen ? 1 : 0;
        break;
    case W_OBJECTS:
        if (t->wait_all) {
            for (i = 0; i < t->nobj && signaled(t->objs[i], t); i++) {}
            if (i == t->nobj) { for (i = 0; i < t->nobj; i++) acquire(t->objs[i], t); t->result = 0; break; }
        } else {
            for (i = 0; i < t->nobj; i++)
                if (signaled(t->objs[i], t)) { acquire(t->objs[i], t); t->result = i; break; }
            if (i < t->nobj) break;
        }
        if (t->timed && time_reached(t->deadline)) { t->result = WAIT_TIMEOUT; break; }
        return 0;
    }
    t->wait = W_NONE;
    return 1;
}

/* ---- switching -------------------------------------------------------------------- */
static void finish_thread(GThread *self);

/* self has recorded what it waits for (W_NONE = just yield, done = it is exiting).
 * Returns when self may continue; its wait is then complete. */
static void reschedule(GThread *self) {
    int me = 0, i;
    { uint64_t n = plat_ticks_us(); if (g_tok_t0) self->busy_us += n - g_tok_t0; g_tok_t0 = 0; }
    for (i = 0; i < g_nthreads; i++) if (g_threads[i] == self) me = i;
    for (;;) {
        uint32_t now = plat_ticks_ms(), wake = now + 10;
        static uint32_t input_t;
        if (rt_input_hook && now - input_t >= 5) { input_t = now; rt_input_hook(); }
        for (i = 1; i <= g_nthreads; i++) {
            GThread *t = g_threads[(me + i) % g_nthreads];
            if (!try_complete(t)) {
                if (!t->done && !t->suspend && t->timed && (int32_t)(t->deadline - wake) < 0) wake = t->deadline;
                continue;
            }
            if (t == self) { g_tok_t0 = plat_ticks_us(); return; }
            g_cur = t;
            g_switches++;
            g_tok_t0 = plat_ticks_us();     /* t's turn starts (approximately) now */
            g_post_us = plat_ticks_us();
            plat_sem_post(t->sem);
            if (self->done) return;
            plat_sem_wait(self->sem);
            g_lat_us += plat_ticks_us() - g_post_us; g_nlat++;
            if (self->killed) longjmp(self->exit_jb, 1);
            return;
        }
        /* nothing can run: wait for the earliest timeout */
        if (rt_idle_hook) rt_idle_hook();
        if (rt_npar && (int32_t)(wake - now) > 1) wake = now + 1;   /* a parallel thread may want the token back soon */
        if ((int32_t)(wake - now) > 0) {
            uint64_t s0 = plat_ticks_us();
            plat_sleep_ms(wake - now);
            g_idle_us += plat_ticks_us() - s0;
        }
    }
}

void rt_yield(Cpu *c) {
    GThread *t = self_of(c);
    if (!t || g_nthreads < 2) return;
    t->wait = W_NONE;
    reschedule(t);
}

/* called at every lifted function entry (x86_trace.h) */
/* called every 64th guest function entry (x86_trace.h) */
void rt_preempt_point(Cpu *c) {
    uint64_t now;
    if (x86_det) return;                /* det mode switches at call sites (x86_det_tick) */
    if (rt_npar && self_of(c) && self_of(c)->par) return;   /* no token to hand on */
    now = plat_ticks_us();
    if (!g_tok_t0) g_tok_t0 = now;      /* the first thread got the token without a switch */
    else if (now - g_tok_t0 >= rt_slice_us) { g_forced++; rt_yield(c); }
}

/* ---- parallel regions (rt.h) ------------------------------------------------------------------
 * The thread in a region holds no token: try_complete never picks it, its preemption points do
 * nothing, and it touches none of this file's tables. It leaves by marking itself runnable and
 * waiting on its semaphore like any thread handed the token; the token holder sees it at its next
 * switch (forced after rt_slice_us, or a blocking call; the idle loop polls every 1 ms meanwhile).
 * Only the region's own fields (par, wait) are written by the thread outside, each before a barrier,
 * in the order the token holder reads them. */
int rt_par_sound;
volatile int rt_npar;
void (*rt_par_core_hook)(void);
static uint64_t g_par_us;
static uint32_t g_par_n, g_par_none;

static int par_handoff(GThread *self) {         /* the token to another runnable thread: 1 if done */
    int me = 0, i;
    for (i = 0; i < g_nthreads; i++) if (g_threads[i] == self) me = i;
    for (i = 1; i < g_nthreads; i++) {
        GThread *t = g_threads[(me + i) % g_nthreads];
        if (!try_complete(t)) continue;
        { uint64_t n = plat_ticks_us(); if (g_tok_t0) self->busy_us += n - g_tok_t0; self->par_t0 = n; g_tok_t0 = n; }
        self->wait = W_NONE;
        self->par = 1;
        __sync_fetch_and_add(&rt_npar, 1);
        __sync_synchronize();
        g_cur = t;
        g_switches++;
        g_post_us = plat_ticks_us();
        plat_sem_post(t->sem);
        return 1;
    }
    return 0;
}

static void par_rejoin(GThread *self) {         /* back under the token (waits for it) */
    uint64_t d = plat_ticks_us() - self->par_t0;
    self->busy_us += d;                         /* sched_stats counts it as the thread's own */
    g_par_us += d; g_par_n++;                   /* written only here, by the one thread in a region */
    self->wait = W_NONE;
    __sync_synchronize();
    self->par = 0;
    __sync_fetch_and_sub(&rt_npar, 1);
    __sync_synchronize();
    plat_sem_wait(self->sem);                   /* the holder's reschedule hands it over */
    __sync_synchronize();
    if (self->killed) longjmp(self->exit_jb, 1);
}

void rt_par_begin(Cpu *c) {
    GThread *t = self_of(c);
    if (!rt_par_sound || x86_det || !t || g_cur != t || g_nthreads < 2) return;
    /* 2026-12-06, Vita: unplaced, the region shared core 0 with the game thread and gained nothing */
    if (!t->par_core) { t->par_core = 1; if (rt_par_core_hook) rt_par_core_hook(); }
    if (!par_handoff(t)) g_par_none++;          /* nobody else can run: stay under the token */
}

void rt_par_end(Cpu *c) {
    GThread *t = self_of(c);
    if (t && t->par) par_rejoin(t);
}

int rt_par_pause(Cpu *c) {
    GThread *t = self_of(c);
    if (!t || !t->par) return 0;
    par_rejoin(t);
    return 1;
}

void rt_par_resume(Cpu *c) {
    GThread *t = self_of(c);
    if (t && g_cur == t && !t->par && !par_handoff(t)) g_par_none++;
}

static uint32_t block(Cpu *c, int kind, uint32_t ms) {
    GThread *t = self_of(c);
    t->wait = kind;
    t->timed = ms != INFINITE;
    t->deadline = plat_ticks_ms() + (ms == INFINITE ? 0 : ms);
    reschedule(t);
    return t->result;
}

/* ---- threads ---------------------------------------------------------------------- */
static GThread *thread_new(Cpu *c) {
    GThread *t = (GThread *)calloc(1, sizeof *t);
    int i;
    t->c = c;
    t->sem = plat_sem_new();
    c->host = t;
    for (i = 0; i < g_nthreads; i++)
        if (g_threads[i]->done && !handle_get(g_threads[i]->handle, H_THREAD)) break;   /* reuse a dead slot */
    if (i == MAX_THREADS) rt_fatal(c, "too many guest threads");
    if (i == g_nthreads) g_nthreads++;
    g_threads[i] = t;                   /* a replaced dead thread is not freed: its host thread may still be leaving */
    t->handle = handle_new(H_THREAD, t);
    return t;
}

/* Profiling line for the log: per thread (entry address) the time it held the run token, then idle
 * time and switches, all since the previous call. */
void sched_stats(void) {
    char buf[512];
    int i, n = 0;
    for (i = 0; i < g_nthreads && n < 400; i++) {
        GThread *t = g_threads[i];
        if (t->done || t->busy_us < 1000) { t->busy_us = 0; continue; }
        /* the C library's thread start (0x4df730) calls its parameter: name the thread by that */
        n += snprintf(buf + n, sizeof buf - (size_t)n, " %x:%ums", t->entry == 0x4df730u ? t->param : t->entry,
                      (unsigned)(t->busy_us / 1000));
        t->busy_us = 0;
    }
    buf[n] = 0;
    rt_log("sched: busy%s; idle %u ms; %u switches (%u forced), handoff avg %u us", buf, (unsigned)(g_idle_us / 1000), g_switches,
           g_forced, g_nlat ? (unsigned)(g_lat_us / g_nlat) : 0u);
    g_idle_us = 0; g_switches = g_forced = 0; g_lat_us = 0; g_nlat = 0;
    if (rt_par_sound) {
        rt_log("sched: parallel %u regions, %u ms beside the token holder; %u times nobody else could run",
               g_par_n, (unsigned)(g_par_us / 1000), g_par_none);
        g_par_us = 0; g_par_n = g_par_none = 0;
    }
    if (rt_sched_test) {                /* A/B test: modes 0..3 = (spread, 1 ms) (one core, 1 ms) (spread, 4 ms) (one core, 4 ms) */
        static uint32_t n;
        int mode = (int)((++n / 2) % 4);
        rt_slice_us = mode & 2 ? 4000u : 1000u;
        if (rt_pin_hook) rt_pin_hook(mode & 1);
        rt_log("sched: test mode %d from here: %s, slice %u us", mode, mode & 1 ? "one core" : "spread", rt_slice_us);
    }
    rt_prof_dump();
}

static void finish_thread(GThread *self) {
    self->done = 1;
    API_TRACE("thread %x ended, code %u", self->c->thread_id, self->exit_code);
    reschedule(self);                   /* hands the token on and returns at once */
    plat_thread_exit();
}

static void host_thread(void *p) {
    GThread *t = (GThread *)p;
    plat_sem_wait(t->sem);              /* first time scheduled */
    if (!t->killed && !setjmp(t->exit_jb)) t->body(t);
    finish_thread(t);
}

static void guest_body(GThread *t) {
    Cpu *c = t->c;
    rt_call(c, t->entry, 1, t->param);
    t->exit_code = EAX;
}

static GThread *spawn(Cpu *parent, void (*body)(GThread *), int suspended) {
    GThread *t = thread_new(rt_cpu_new(GUEST_STACK));
    t->body = body;
    t->suspend = suspended;
    if (plat_thread_start(host_thread, t, HOST_STACK)) rt_fatal(parent, "cannot start a host thread");
    return t;
}

uint32_t rt_main_thread(Cpu *c) {
    GThread *t = thread_new(c);
    g_cur = t;
    return t->handle;
}

#define API(name) static void s_##name(Cpu *c)

API(CreateThread) {
    uint32_t start = ARG(2), param = ARG(3), flags = ARG(4), ptid = ARG(5);
    GThread *t = spawn(c, guest_body, (flags & 4) ? 1 : 0);
    t->entry = start;
    t->param = param;
    if (ptid) ST32(ptid, t->c->thread_id);
    API_TRACE("CreateThread(%08x, %08x, flags %x) -> thread %x", start, param, flags, t->c->thread_id);
    RET(6, t->handle);
}
API(ExitThread) {
    GThread *t = self_of(c);
    t->exit_code = ARG(0);
    longjmp(t->exit_jb, 1);
}
API(TerminateThread) {
    Handle *x = handle_get(ARG(0), H_THREAD);
    GThread *t = x ? (GThread *)x->p : NULL;
    API_TRACE("TerminateThread(%x)", ARG(0));
    if (!t) RET(2, 0);
    t->exit_code = ARG(1);
    if (t == self_of(c)) longjmp(t->exit_jb, 1);
    t->done = t->killed = 1;            /* its host thread stays parked; it is never scheduled again */
    RET(2, 1);
}
API(ResumeThread) {
    Handle *x = handle_get(ARG(0), H_THREAD);
    GThread *t = x ? (GThread *)x->p : NULL;
    uint32_t prev;
    if (!t) RET(1, INFINITE);
    prev = (uint32_t)t->suspend;
    if (t->suspend) t->suspend--;
    RET(1, prev);
}
static GThread *thread_of(Cpu *c, uint32_t h) {
    Handle *x;
    if (h == 0xFFFFFFFEu) return self_of(c);
    x = handle_get(h, H_THREAD);
    return x ? (GThread *)x->p : NULL;
}
API(GetThreadPriority) { GThread *t = thread_of(c, ARG(0)); RET(1, t ? (uint32_t)t->priority : 0x7FFFFFFFu); }
API(SetThreadPriority) {
    GThread *t = thread_of(c, ARG(0));
    API_TRACE("SetThreadPriority(%x, %d)", ARG(0), (int32_t)ARG(1));
    if (t) t->priority = (int32_t)ARG(1);
    RET(2, t ? 1 : 0);
}
API(DuplicateHandle) {
    uint32_t src = ARG(1), dst = ARG(3);
    if (src == 0xFFFFFFFEu) src = self_of(c)->handle;
    if (dst) ST32(dst, src);
    RET(7, 1);
}

/* ---- events, mutexes, waits ------------------------------------------------------- */
API(CreateEventA) {
    Event *e = (Event *)calloc(1, sizeof *e);
    e->manual = ARG(1) != 0;
    e->signaled = ARG(2) != 0;
    if (ARG(3)) API_TRACE("CreateEventA(%s)", gstr(ARG(3)));
    RET(4, handle_new(H_EVENT, e));
}
static Event *event_of(uint32_t h) { Handle *x = handle_get(h, H_EVENT); return x ? (Event *)x->p : NULL; }
API(SetEvent) { Event *e = event_of(ARG(0)); API_TRACE("SetEvent(%x) by thread %x", ARG(0), c->thread_id); if (e) e->signaled = 1; RET(1, e ? 1 : 0); }
API(ResetEvent) { Event *e = event_of(ARG(0)); if (e) e->signaled = 0; RET(1, e ? 1 : 0); }
API(PulseEvent) {
    /* release the threads waiting right now (one for an auto-reset event), then reset */
    uint32_t h = ARG(0);
    Event *e = event_of(h);
    int i;
    uint32_t k;
    if (!e) RET(1, 0);
    for (i = 0; i < g_nthreads; i++) {
        GThread *t = g_threads[i];
        if (t->wait != W_OBJECTS || t->wait_all || t->done) continue;
        for (k = 0; k < t->nobj && t->objs[k] != h; k++) {}
        if (k == t->nobj) continue;
        t->wait = W_NONE;
        t->result = k;
        if (!e->manual) break;
    }
    e->signaled = 0;
    RET(1, 1);
}
API(CreateMutexA) {
    Mutex *m = (Mutex *)calloc(1, sizeof *m);
    if (ARG(1)) { m->owner = self_of(c); m->count = 1; }
    API_TRACE("CreateMutexA(%s, owned %u)", ARG(2) ? gstr(ARG(2)) : "", ARG(1));
    rt_last_error(0);
    RET(3, handle_new(H_MUTEX, m));
}

static uint32_t wait_objects(Cpu *c, uint32_t n, const uint32_t *objs, int all, uint32_t ms) {
    GThread *t = self_of(c);
    if (n > MAX_WAIT) n = MAX_WAIT;
    t->nobj = n;
    t->wait_all = all;
    memcpy(t->objs, objs, n * 4);
    t->wait = W_OBJECTS;
    t->timed = 0;
    if (try_complete(t)) return t->result;          /* already signaled */
    t->wait = W_NONE;
    if (!ms) return WAIT_TIMEOUT;
    return block(c, W_OBJECTS, ms);
}
API(WaitForSingleObject) {
    uint32_t h = ARG(0), r = wait_objects(c, 1, &h, 0, ARG(1));
    RET(2, r);
}
API(WaitForMultipleObjectsEx) {
    uint32_t objs[MAX_WAIT], n = ARG(0) > MAX_WAIT ? MAX_WAIT : ARG(0), i, r;
    for (i = 0; i < n; i++) objs[i] = LD32(ARG(1) + 4 * i);
    r = wait_objects(c, n, objs, ARG(2) != 0, ARG(3));
    RET(5, r);
}
void rt_sleep(Cpu *c, uint32_t ms) { if (!ms) rt_yield(c); else block(c, W_SLEEP, ms); }

API(SleepEx) {
    uint32_t ms = ARG(0);
    if (!ms) rt_yield(c);
    else block(c, W_SLEEP, ms);
    RET(2, 0);
}

/* critical sections: LockCount +4, RecursionCount +8, OwningThread +12 */
API(InitializeCriticalSection) { memset(X86_PTR(ARG(0)), 0, 24); ST32(ARG(0) + 4, INFINITE); RET(1, 0); }
API(DeleteCriticalSection) { RET(1, 0); }
API(EnterCriticalSection) {
    uint32_t cs = ARG(0), owner = LD32(cs + 12);
    if (!owner || owner == c->thread_id) {
        ST32(cs + 12, c->thread_id);
        ST32(cs + 8, LD32(cs + 8) + 1);
    } else {
        self_of(c)->cs = cs;
        block(c, W_CS, INFINITE);
    }
    RET(1, 0);
}
API(LeaveCriticalSection) {
    uint32_t cs = ARG(0), n = LD32(cs + 8);
    if (LD32(cs + 12) == c->thread_id && n) {
        ST32(cs + 8, n - 1);
        if (n == 1) ST32(cs + 12, 0);
    }
    RET(1, 0);
}

/* ---- multimedia timers -------------------------------------------------------------
 * As in Windows, one timer thread runs every timer callback. It sleeps until the earliest due
 * timer; timeSetEvent pulls its wake-up time forward when a new timer is due sooner. */
#define MAX_TIMERS 64
typedef struct MmTimer { uint32_t id, delay, cb, user, periodic, due; int used; } MmTimer;
static MmTimer g_timers[MAX_TIMERS];
static GThread *g_timer_thread;
static uint32_t g_next_timer = 1;

static int timer_earliest(uint32_t *due) {
    int i, any = 0;
    for (i = 0; i < MAX_TIMERS; i++)
        if (g_timers[i].used && (!any || (int32_t)(g_timers[i].due - *due) < 0)) { *due = g_timers[i].due; any = 1; }
    return any;
}

static void timer_body(GThread *t) {
    Cpu *c = t->c;
    for (;;) {
        uint32_t due = 0, now = plat_ticks_ms();
        int i;
        if (!timer_earliest(&due)) due = now + 1000;
        if ((int32_t)(due - now) > 0) block(c, W_SLEEP, due - now);
        now = plat_ticks_ms();
        for (i = 0; i < MAX_TIMERS; i++) {
            MmTimer *m = &g_timers[i];
            uint32_t id, cb, user;
            if (!m->used || (int32_t)(now - m->due) < 0) continue;
            id = m->id; cb = m->cb; user = m->user;
            if (m->periodic) {
                m->due += m->delay ? m->delay : 1;
                if ((int32_t)(now - m->due) > 0) m->due = now + (m->delay ? m->delay : 1);   /* fell behind: don't burst */
            } else m->used = 0;
            rt_call(c, cb, 5, id, 0, user, 0, 0);
        }
    }
}

API(timeSetEvent) {
    uint32_t delay = ARG(0), cb = ARG(2), user = ARG(3), flags = ARG(4);
    MmTimer *m = NULL;
    int i;
    if (flags & 0x10) rt_fatal(c, "timeSetEvent with an event handle is not supported");
    for (i = 0; i < MAX_TIMERS && !m; i++) if (!g_timers[i].used) m = &g_timers[i];
    if (!m) { rt_log("timeSetEvent: no free timer"); RET(5, 0); }
    m->id = g_next_timer++;
    if (!g_next_timer) g_next_timer = 1;
    m->delay = delay;
    m->cb = cb;
    m->user = user;
    m->periodic = flags & 1;
    m->due = plat_ticks_ms() + (delay ? delay : 1);
    m->used = 1;
    if (!g_timer_thread) {
        g_timer_thread = spawn(c, timer_body, 0);
        g_timer_thread->priority = 15;
    } else if (g_timer_thread->wait == W_SLEEP && (int32_t)(m->due - g_timer_thread->deadline) < 0)
        g_timer_thread->deadline = m->due;
    API_TRACE("timeSetEvent(%u ms, %08x, %s) -> %u", delay, cb, (flags & 1) ? "periodic" : "once", m->id);
    {                                   /* the race's tick rate comes from these: log each new timer once */
        static uint32_t seen[8], nseen;
        uint32_t k;
        for (k = 0; k < nseen && seen[k] != (delay << 8 ^ cb); k++) {}
        if (k == nseen && nseen < 8) { seen[nseen++] = delay << 8 ^ cb; rt_log("timer: %s %u ms, callback %08x", (flags & 1) ? "periodic" : "one-shot", delay, cb); }
    }
    RET(5, m->id);
}
API(timeKillEvent) {
    int i;
    for (i = 0; i < MAX_TIMERS; i++)
        if (g_timers[i].used && g_timers[i].id == ARG(0)) {
            g_timers[i].used = 0;
            API_TRACE("timeKillEvent(%u)", ARG(0));
            RET(1, 0);
        }
    RET(1, 97);                         /* MMSYSERR_INVALPARAM */
}

/* debug aid: every guest thread and what it waits for */
void rt_sched_dump(void) {
    static const char *kinds[] = {"running", "sleep", "objects", "critsec", "message"};
    int i;
    uint32_t k;
    for (i = 0; i < g_nthreads; i++) {
        GThread *t = g_threads[i];
        char objs[200] = "";
        size_t n = 0;
        for (k = 0; k < t->nobj && k < 8 && t->wait == W_OBJECTS; k++)
            n += (size_t)snprintf(objs + n, sizeof objs - n, " %x", t->objs[k]);
        rt_log("  thread %x entry %08x: %s%s%s%s cs %08x%s, eip-ish %08x", t->c->thread_id, t->entry,
               t->done ? "done " : "", t->suspend ? "suspended " : "", kinds[t->wait],
               t->timed ? " (timed)" : "", t->wait == W_CS ? t->cs : 0, objs, t->c->r[4] ? LD32(t->c->r[4]) : 0);
        if (!t->done && t->c->r[4]) {   /* return addresses on the stack: a rough backtrace */
            char bt[200] = "";
            uint32_t sp = t->c->r[4], m = 0;
            n = 0;
            for (k = 0; k < 256 && m < 12 && sp + 4 * k + 4 < g_arena_size; k++) {
                uint32_t v = LD32(sp + 4 * k);
                if (v >= 0x401000u && v < 0x540000u) { n += (size_t)snprintf(bt + n, sizeof bt - n, " %x", v); m++; }
            }
            rt_log("    stack code addresses:%s", bt);
        }
    }
}

/* ---- thread message queues (used by win_user.c) ----------------------------------- */
GThread *rt_thread_by_id(uint32_t tid) {
    int i;
    for (i = 0; i < g_nthreads; i++)
        if (g_threads[i]->c->thread_id == tid && !g_threads[i]->done) return g_threads[i];
    return NULL;
}

int rt_post(uint32_t tid, uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp) {
    GThread *t = rt_thread_by_id(tid);
    Msg *m;
    if (!t) return 0;
    if (t->qlen == QUEUE_LEN) { rt_log("message queue of thread %x is full; dropped %04x", tid, msg); return 0; }
    m = &t->q[(t->qhead + t->qlen++) % QUEUE_LEN];
    m->hwnd = hwnd; m->msg = msg; m->wp = wp; m->lp = lp; m->time = plat_ticks_ms();
    return 1;
}

/* Take the next message of the calling thread, waiting up to ms. Returns 0 on timeout. */
int rt_get_message(Cpu *c, uint32_t ms, uint32_t *out5) {
    GThread *t = self_of(c);
    Msg *m;
    if (!t->qlen) {
        if (!ms) return 0;
        if (!block(c, W_MSG, ms)) return 0;
    }
    m = &t->q[t->qhead];
    t->qhead = (t->qhead + 1) % QUEUE_LEN;
    t->qlen--;
    out5[0] = m->hwnd; out5[1] = m->msg; out5[2] = m->wp; out5[3] = m->lp; out5[4] = m->time;
    return 1;
}

const HleEntry hle_sched[] = {
#define S(dll, n) {dll, #n, s_##n}
    S("KERNEL32", CreateThread), S("KERNEL32", ExitThread), S("KERNEL32", TerminateThread),
    S("KERNEL32", ResumeThread), S("KERNEL32", GetThreadPriority), S("KERNEL32", SetThreadPriority),
    S("KERNEL32", DuplicateHandle), S("KERNEL32", CreateEventA), S("KERNEL32", SetEvent), S("KERNEL32", ResetEvent),
    S("KERNEL32", PulseEvent), S("KERNEL32", CreateMutexA), S("KERNEL32", WaitForSingleObject),
    S("KERNEL32", WaitForMultipleObjectsEx), S("KERNEL32", SleepEx),
    S("KERNEL32", InitializeCriticalSection), S("KERNEL32", DeleteCriticalSection),
    S("KERNEL32", EnterCriticalSection), S("KERNEL32", LeaveCriticalSection),
    S("WINMM", timeSetEvent), S("WINMM", timeKillEvent),
    {NULL, NULL, NULL}
};
