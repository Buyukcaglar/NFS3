/* Runtime shared declarations: guest process model and Win32 replacement helpers. */
#ifndef RT_H
#define RT_H

#include <stddef.h>
#include <stdio.h>

#include "x86.h"
#include "x86_module.h"

/* ---- stdcall argument access for API replacements --------------------------------
 * On entry ESP points at the return address; arguments follow. */
#define ARG(n) LD32(ESP + 4u + 4u * (n))
#define RET(nargs, value) do { uint32_t rv_ = (uint32_t)(value); ESP += 4u + 4u * (nargs); EAX = rv_; return; } while (0)
#define RET_CDECL(value) do { uint32_t rv_ = (uint32_t)(value); ESP += 4u; EAX = rv_; return; } while (0)

typedef struct HleEntry {
    const char *dll;
    const char *name;
    X86Fn fn;
} HleEntry;

extern const HleEntry hle_kernel32[];
extern const HleEntry hle_user32[];
extern const HleEntry hle_misc[];
extern const HleEntry hle_sched[];
extern const HleEntry hle_user[];
extern const HleEntry hle_module[];
extern const HleEntry hle_dinput[];
extern const HleEntry hle_sock[];
void rt_native_export(int thrash, const char *name, X86Fn fn);   /* export of the native renderer (1) or sound (0) module */

/* ---- scheduler (sched.c) ---------------------------------------------------------- */
uint32_t rt_main_thread(Cpu *c);               /* registers the first guest thread; returns its handle */
extern int rt_sched_test;
/* A/B test (Vita: USER/ab, kept until removed): every other 200 frames rt_ab_old is 1 and the change
 * under test steps aside, so one run compares both on the same stretch of road */
extern int rt_ab, rt_ab_old;
extern uint32_t rt_slice_us;            /* forced switch after holding the run token this long */               /* sched.c: A/B test of slice and thread placement */
extern void (*rt_pin_hook)(int one_core);
void sched_stats(void);                         /* log run-token time per thread since the last call */
void rt_yield(Cpu *c);                          /* let other ready guest threads run */
void rt_sleep(Cpu *c, uint32_t ms);             /* block this guest thread for ms (others run meanwhile) */
void rt_preempt_point(Cpu *c);                  /* called every 64th guest function entry */
extern void (*rt_idle_hook)(void);              /* polled while every guest thread is blocked */
extern void (*rt_input_hook)(void);             /* polled at thread switches, at most every 5 ms */
extern void (*rt_exit_hook)(int code);          /* the game's ExitProcess; none: exit(code) */
extern int rt_race_display;                     /* thrash: the race's display mode is set (not the 640x480 menus) */
void win_post_key(uint8_t dik, int down);       /* WM_KEYDOWN / WM_KEYUP to the game window (win_user.c) */

/* ---- guest address space ---------------------------------------------------------- */
#define GUEST_ARENA_DEFAULT (192u * 1024u * 1024u)
extern uint32_t g_arena_size;

uint32_t galloc(uint32_t size);                 /* zero-filled, 16-byte aligned; 0 on failure */
uint32_t galloc_aligned(uint32_t size, uint32_t align);
void gfree(uint32_t addr);
uint32_t gsize(uint32_t addr);                  /* 0 if not an allocation */
uint32_t grealloc(uint32_t addr, uint32_t size);
void galloc_init(uint32_t lo, uint32_t hi);
uint32_t galloc_used(void);

uint32_t gstrdup(const char *s);
static inline char *gstr(uint32_t a) { return a ? (char *)X86_PTR(a) : NULL; }

/* ---- process ---------------------------------------------------------------------- */
extern const X86Module *g_module;
extern char g_host_root[1024];                  /* host directory holding the game */
extern char g_user_root[1024];                  /* consoles: where the game's own saves go (rt_host_path); empty on PC */
#define GUEST_ROOT "C:\\NFS3"
extern char g_guest_cwd[260];

void rt_dump(Cpu *c);
/* What the thread that has the run token is waiting for outside the game's code (a file, the graphics
 * chip), NULL when it is not. The PS3's stall report (main_ps3.c, #20) names it. */
extern const char *volatile rt_waiting;
extern char rt_last_file[96];                  /* the file the game opened last */
void rt_sched_dump(void);    /* every guest thread and its wait state, to the log */   /* registers, stack and recent functions to the log */
void rt_log(const char *fmt, ...);
void rt_cfg_save(const char *key, const char *val);   /* port.txt: sets the key's line (or adds one) and saves the file */
int rt_log_open(const char *path);              /* 0 when the file cannot be written */
extern void (*rt_message_hook)(const char *text);   /* shows the player why the game stops (PC, main_pc.c); none on the consoles */
/* The port's own options (core.c): USER/port.txt, "key = value" lines, written with the defaults and
 * their explanations when missing. rt_cfg_str returns def when the key is absent. */
const char *rt_cfg_str(const char *key, const char *def);
int rt_cfg_int(const char *key, int def);
void rt_start(const X86Module *m, const char *host_root);
void rt_fatal(Cpu *c, const char *fmt, ...);
extern int g_log_api;                           /* trace API calls */
void rt_prof_start(void);                       /* sampling profiler (debug aid), reported by sched_stats */
void rt_prof_dump(void);
int rt_prof_on(void);                           /* the sampling profiler runs */
void rt_prof_timers(const char *list);          /* exact timers for these functions (hex, comma-separated) */
int rt_prof_timers_on(void);
struct Cpu *rt_running_cpu(void);               /* the guest thread holding the run token (sched.c) */
/* Parallel regions (sched.c): the calling thread gives the run token to another runnable thread and
 * goes on without it, beside it, until rt_par_end takes the token back. For code the game itself
 * guards with its own lock (the sound service, eacsnd.c). Off unless rt_par_sound; never in
 * deterministic mode; begin does nothing when no other thread can run. Imports called meanwhile
 * take the token back for the call (rt_par_pause / rt_par_resume, core.c x86_icall). */
extern int rt_par_sound;
extern void (*rt_par_core_hook)(void);          /* platform: put the calling thread on a free core (once, at its first region) */
extern volatile int rt_npar;                    /* threads in a parallel region now */
void rt_par_begin(struct Cpu *c);
void rt_par_end(struct Cpu *c);
int rt_par_pause(struct Cpu *c);                /* 1: c was parallel and now holds the token */
void rt_par_resume(struct Cpu *c);
/* Frame statistics (always on): call at the start of each present with the game thread's work time
 * since the previous present returned; vblanks = how many vblanks the previous frame stayed on screen
 * (0 = unknown). Every 300 frames logs a `frames:` line with percentiles and the over-budget count. */
void rt_frame_stat(uint64_t work_us, uint32_t vblanks);
void rt_frame_stat_restart(const char *why);
/* The end of each present (after rt_frame_stat at its start): the time inside the present, the part of
 * it blocked on the GPU or the display, a GPU completion time when one became known (0: none; it
 * belongs to the frame gpu_frames_back presents ago) and the frame's submission time. Logs the
 * `frame times:` line beside `frames:` and keeps the raw per-frame records. */
void rt_frame_record(uint64_t present_us, uint64_t wait_us, uint64_t gpu_us, uint32_t gpu_frames_back, uint64_t draw_us);
/* From the display's flip callback (any one thread): a frame went on screen at vertical blank vcount. */
void rt_flip_event(uint32_t vcount, uint64_t us);
/* A GPU completion time for the frame `back` presents before the one now being presented (back >= 1),
 * where the renderer learns several at once or late (Vita). */
void rt_frame_gpu(uint32_t back, uint64_t gpu_us);
void rt_frame_dump(const char *why);
/* Something was dropped, leaked or not allocated for lack of room (a draw, a texture block, a buffer).
 * Logged as "resource: ..." at the first, second, fourth, ... event, never silently: a benchmark run
 * with such a line is not a valid measurement (tools/bench_manifest.py), since work was left out. */
void rt_resource(const char *what, uint32_t a, uint32_t b);
/* USER/benchframes (a number; PC: NFS3_BENCH_FRAMES): write the records when that many frames have been
 * presented since the autopilot's first race frame. With the frame-locked clock two builds then
 * measure exactly the same frames. At most 16384 (the ring). */
extern uint32_t rt_bench_frames;   /* the raw records to USER/frames.csv (after a measurement) */
uint32_t rt_race_frame(void);      /* race frames presented since the autopilot started (0 before) */
extern int rt_fixclock;                 /* frame-locked guest clock (core.c) */
extern int rt_fixclock_fps;             /* its frames a game second (core.c; 60 unless set) */
uint32_t rt_guest_ms(void);             /* the game's clock: host ms, or frame-locked */
/* deterministic mode (core.c): x86_det is set by rt_det_start; rt_det_us is the virtual clock */
extern int x86_det;
extern uint64_t rt_det_us;
void rt_det_start(void);
extern uint32_t rt_det_hash_every;              /* hash guest memory every n frames (1: every frame) */
void rt_det_frame(void);                        /* at each presented frame: hash and log guest memory */
/* set by the driver-command capture (thrash/gfxcap.c, PC): returns the hash of the renderer commands
 * since the last call and their count; the frame line then carries both */
extern uint64_t (*rt_det_cmd_hook)(uint32_t *n);
/* native differential log (native.c, PC, NFS3_NATLOG=1): the hash and count of every native routine's
 * register, x87 and stack-pointer effects since the last frame */
extern uint64_t (*rt_det_nat_hook)(uint32_t *n);
void rt_det_audio(const int16_t *stereo, uint32_t frames);     /* the mixed sound, as handed to the device */
#define API_TRACE(...) do { if (g_log_api) rt_log(__VA_ARGS__); } while (0)

Cpu *rt_cpu_new(uint32_t stack_size);
void rt_call(Cpu *c, uint32_t target, int nargs, ...);   /* call guest code (stdcall), result in EAX */
uint32_t rt_host_fn(X86Fn fn, const char *name);         /* guest address that dispatches to a host function */
void rt_last_error(uint32_t e);
uint32_t rt_get_last_error(void);

/* guest path -> host path; returns 0 if the path is outside the game tree */
int rt_host_path(const char *guest, char *out, size_t outsz);
/* 0: path is the Modern Patch v1.6.1 nfs3.exe this port was translated from; 1: another file; -1: none */
int rt_guest_exe_check(const char *path);

/* ---- handles ---------------------------------------------------------------------- */
enum { H_FREE = 0, H_FILE, H_FIND, H_EVENT, H_MUTEX, H_THREAD, H_MODULE, H_STD, H_MAPPING, H_HEAP };
typedef struct Handle {
    int kind;
    void *p;
    uint32_t a, b;
} Handle;
uint32_t handle_new(int kind, void *p);
Handle *handle_get(uint32_t h, int kind);       /* kind 0 = any */
void handle_free(uint32_t h);

#endif
