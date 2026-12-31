/* PS3 entry point. Game files live in USRDIR/GAME, the log and saves in USRDIR/USER. */
#include <stdio.h>
#include <stdlib.h>
#include <sys/file.h>
#include <sys/process.h>
#include <sys/stat.h>
#include <sysutil/sysutil.h>
#include <unistd.h>

#include "audio.h"
#include "gfx.h"
#include "input.h"
#include "plat.h"

#include "rt.h"
#include "thrash_vjob.h"

#define APP_DIR "/dev_hdd0/game/NFS300001/USRDIR"

SYS_PROCESS_PARAM(1001, 0x10000)        /* the primary thread only polls the system (main) */

extern const X86Module nfs3_module;
void thrash_register(void);
void eacsnd_register(void);

/* The system's "Quit Game" (PS button menu) arrives as a sysutil event, delivered only through
 * sysUtilCheckCallback. The game's threads block in guest waits for long stretches (the main
 * thread too), so the primary thread stays a host loop that polls it, as in the NFSSE port, and
 * the game runs on a host thread of its own. */
static volatile int exit_requested;
void input_osk_event(u64 status);       /* input_ps3.c */
void wheel_stop(void);                  /* wheel_ps3.c */

static void on_sysutil(u64 status, u64 param, void *user) {
    (void)param; (void)user;
    if (status == SYSUTIL_EXIT_GAME) exit_requested = 1;
    else if (status == SYSUTIL_MENU_OPEN) rt_log("system menu open");
    else if (status == SYSUTIL_MENU_CLOSE) rt_log("system menu closed");
    else if (status >= SYSUTIL_OSK_LOADED && status <= SYSUTIL_OSK_INPUT_CANCELED) input_osk_event(status);
}

void gfx_park(void);                    /* gfx_ps3.c */

/* The game's own exit (Quit to System): the main loop below shuts down as for the system's Quit
 * Game; this thread leaves the RSX idle and parks. Calling exit here skipped all that. */
static void game_exit(int code) {
    (void)code;
    exit_requested = 1;
    gfx_park();
}

static void game_thread(void *arg) {
    (void)arg;
    rt_exit_hook = game_exit;
    thrash_register();
    eacsnd_register();
    rt_start(&nfs3_module, APP_DIR "/GAME");
    exit(0);
}

/* A freeze used to leave nothing in the log (#20: the race's loading stopped, and only the sound's
 * starved blocks showed it). This thread runs beside the game's: when no frame has come for 10 s it
 * writes where the game is, and again after 30 s, so a real freeze can be told from a slow load. */
static void stall_check(void) {
    extern uint32_t gfx_frames(void);
    extern void gfx_stall_log(void);
    static uint32_t last, t0, told;
    uint32_t n = gfx_frames(), now = plat_ticks_ms(), s;
    const char *w;
    if (!t0 || n != last) {
        if (told) rt_log("STALL over: a frame after %u ms", now - t0);
        last = n; t0 = now ? now : 1; told = 0;
        return;
    }
    s = (now - t0) / 1000u;
    if (!n || (told == 0 && s < 10) || (told == 1 && s < 30) || told >= 2) return;
    told++;
    w = rt_waiting;
    rt_log("STALL: no frame for %u s after frame %u; waiting for: %s; last file opened: %s", s, n, w ? w : "nothing outside the game", rt_last_file[0] ? rt_last_file : "none");
    gfx_stall_log();
    rt_sched_dump();
    rt_dump(NULL);
}

int main(void) {
    mkdir(APP_DIR "/USER", 0777);
    rt_log_open(APP_DIR "/USER/nfs3.log");
    {   /* API tracing only when asked for: USER/trace exists */
        struct stat st;
        g_log_api = stat(APP_DIR "/USER/trace", &st) == 0;
        if (stat(APP_DIR "/USER/prof", &st) == 0) { sysLv2FsUnlink(APP_DIR "/USER/prof"); rt_prof_start(); }
        if (stat(APP_DIR "/USER/smt_burn", &st) == 0) { extern int gfx_smt_burn; sysLv2FsUnlink(APP_DIR "/USER/smt_burn"); gfx_smt_burn = 1; }   /* gfx_ps3.c */
        if (stat(APP_DIR "/USER/carlog", &st) == 0) {   /* autopilot.h, one-shot; a number in the file: the long frame's ms */
            extern int autopilot_carlog_on; extern uint32_t autopilot_hitch_ms;
            FILE *f = fopen(APP_DIR "/USER/carlog", "r");
            unsigned ms = 0;
            if (f) { if (fscanf(f, "%u", &ms) == 1 && ms >= 100u && ms <= 10000u) autopilot_hitch_ms = ms; fclose(f); }
            sysLv2FsUnlink(APP_DIR "/USER/carlog"); autopilot_carlog_on = 1;
        }
        if (stat(APP_DIR "/USER/fixclock", &st) == 0) {   /* frame-locked game clock (core.c), one-shot; a number in the file: its frame rate */
            FILE *f = fopen(APP_DIR "/USER/fixclock", "r");
            int fps = 0;
            if (f) { if (fscanf(f, "%d", &fps) == 1 && fps >= 10) rt_fixclock_fps = fps; fclose(f); }
            sysLv2FsUnlink(APP_DIR "/USER/fixclock"); rt_fixclock = 1;
        }
        if (stat(APP_DIR "/USER/det", &st) == 0) {   /* deterministic mode (core.c), one-shot: every run the same frames;
                                                      * the file may give how often guest memory is hashed (frames) */
            FILE *f = fopen(APP_DIR "/USER/det", "r");
            int every = 0;
            if (f) { if (fscanf(f, "%d", &every) != 1) every = 0; fclose(f); }
            sysLv2FsUnlink(APP_DIR "/USER/det");
            rt_det_hash_every = every > 0 ? (uint32_t)every : 60u;
            rt_det_start();
        }
        {   /* USER/worker: the driver worker thread (thrash.c), one-shot */
            extern int thrash_worker_on;
            if (stat(APP_DIR "/USER/worker", &st) == 0) { sysLv2FsUnlink(APP_DIR "/USER/worker"); thrash_worker_on = 1; }
        }
        {   /* USER/vjob: the driver's vertex jobs on the SPUs (spu_vjob.c), one-shot while measured */
            extern int ps3_vjob_start(void);
            if (stat(APP_DIR "/USER/vjob", &st) == 0) { sysLv2FsUnlink(APP_DIR "/USER/vjob"); ps3_vjob_start(); }
        }
        {   /* USER/time: exact timers for the functions listed in it (one-shot, like USER/prof) */
            FILE *f = fopen(APP_DIR "/USER/time", "r");
            if (f) { char b[256] = ""; size_t n = fread(b, 1, sizeof b - 1, f); b[n] = 0; fclose(f); sysLv2FsUnlink(APP_DIR "/USER/time"); rt_prof_timers(b); }
        }
        {   /* USER/ab: native addresses for the A/B test (core.c), one-shot */
            FILE *f = fopen(APP_DIR "/USER/ab", "r");
            if (f) {
                extern uint32_t rt_nat_ab[16];
                char b[256] = "", *e = b;
                size_t n = fread(b, 1, sizeof b - 1, f);
                int i = 0;
                b[n] = 0; fclose(f); sysLv2FsUnlink(APP_DIR "/USER/ab");
                while (*e && i < 16) { char *end; uint32_t v = (uint32_t)strtoul(e, &end, 16); if (end == e) break; if (v) rt_nat_ab[i++] = v; e = *end ? end + 1 : end; }
            }
        }
    }
    {
        extern uint32_t rt_nat_ab[16];
        extern int thrash_worker_on, gfx_smt_burn;
        {   /* USER/benchframes: kept until removed */
        FILE *bf = fopen(APP_DIR "/USER/benchframes", "r");
        if (bf) { unsigned v = 0; if (fscanf(bf, "%u", &v) == 1 && v <= 16384u) rt_bench_frames = v; fclose(bf); }
    }
    rt_log("switches: fixclock %d, det %d, prof %d, timers %d, worker %d, SPU vertex jobs %d, native A/B %d, smt_burn %d, API trace %d",
               rt_fixclock, x86_det, rt_prof_on(), rt_prof_timers_on(), thrash_worker_on, thrash_vjob != NULL, rt_nat_ab[0] != 0, gfx_smt_burn, g_log_api);
    }
    {
        extern int thrash_screen_shapes;
        thrash_screen_shapes = !x86_det;    /* Options > Graphics > Screen Size: 16:9 or 4:3 (thrash.c) */
    }
    g_arena_size = 112u * 1024u * 1024u;
    snprintf(g_user_root, sizeof g_user_root, "%s", APP_DIR "/USER");   /* saves survive a reinstall */
    sysUtilRegisterCallback(0, on_sysutil, NULL);
    if (plat_thread_start(game_thread, NULL, 0x200000)) {   /* lifted calls nest on the host stack */
        rt_log("cannot start the game thread");
        return 1;
    }
    while (!exit_requested) {
        sysUtilCheckCallback();
        stall_check();
        usleep(20 * 1000);
    }
    /* The game keeps nothing that needs saving here; stop the motors and leave. */
    rt_log("leaving");
    x86_det = 0;                        /* deterministic mode: the waits below time out on the real clock */
    input_rumble(0, 0);
    wheel_stop();                       /* no force, the wheel's own centring back */
    audio_close();
    if (!gfx_stop(1500)) rt_log("no frame within 1.5 s; leaving with the RSX possibly busy");
    exit(0);
}
