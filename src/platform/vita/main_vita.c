/* PS Vita entry point. Game files live in ux0:data/NFS3/GAME, the log and saves in ux0:data/NFS3/USER.
 * The game runs on the main thread (its stack is set below); the system ends the process itself
 * when the player closes the application, so there is nothing to tear down. */
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>

#include <psp2/kernel/processmgr.h>
#include <psp2/power.h>

#include "rt.h"

#define DATA_DIR "ux0:data/NFS3"

unsigned int _newlib_heap_size_user = 160u * 1024u * 1024u;   /* guest arena + runtime */
unsigned int sceUserMainThreadStackSize = 2u * 1024u * 1024u; /* lifted calls nest on the host stack */

extern const X86Module nfs3_module;
void thrash_register(void);
void eacsnd_register(void);

int main(void) {
    struct stat st;
    int ck[4];
    ck[0] = scePowerSetArmClockFrequency(444);
    ck[1] = scePowerSetBusClockFrequency(222);
    ck[2] = scePowerSetGpuClockFrequency(222);
    ck[3] = scePowerSetGpuXbarClockFrequency(166);
    mkdir(DATA_DIR, 0777);
    mkdir(DATA_DIR "/USER", 0777);
    rt_log_open(DATA_DIR "/USER/nfs3.log");
    /* the clocks as the system reports them back, not as asked for: a refused request must show */
    rt_log("quality: clocks requested 444/222/222/166 MHz (results %x %x %x %x), effective %d/%d/%d/%d MHz (ARM/bus/GPU/GPU crossbar)",
           (unsigned)ck[0], (unsigned)ck[1], (unsigned)ck[2], (unsigned)ck[3], scePowerGetArmClockFrequency(), scePowerGetBusClockFrequency(),
           scePowerGetGpuClockFrequency(), scePowerGetGpuXbarClockFrequency());
    {   /* the VFP mode (plat_vita.c): exact as the x87 unless USER/fpsys (one-shot) */
        extern int plat_fp_system;
        extern uint32_t plat_fpscr(void);
        extern void plat_fp_setup(void);
        uint32_t f0 = plat_fpscr();
        if (stat(DATA_DIR "/USER/fpsys", &st) == 0) { remove(DATA_DIR "/USER/fpsys"); plat_fp_system = 1; }
        plat_fp_setup();
        rt_log("quality: VFP FPSCR %08x at start, %08x now: flush-to-zero %s, default NaN %s%s", (unsigned)f0, (unsigned)plat_fpscr(),
               plat_fpscr() & (1u << 24) ? "on" : "off", plat_fpscr() & (1u << 25) ? "on" : "off",
               plat_fp_system ? " (USER/fpsys: the system's mode kept)" : "");
    }
    g_log_api = stat(DATA_DIR "/USER/trace", &st) == 0;   /* API tracing only when asked for */
    if (stat(DATA_DIR "/USER/prof", &st) == 0) { remove(DATA_DIR "/USER/prof"); rt_prof_start(); }
    {   /* USER/time: exact timers for the functions listed in it (one-shot, like USER/prof) */
        FILE *f = fopen(DATA_DIR "/USER/time", "r");
        if (f) { char b[256] = ""; size_t n = fread(b, 1, sizeof b - 1, f); b[n] = 0; fclose(f); remove(DATA_DIR "/USER/time"); rt_prof_timers(b); }
    }
    {   /* USER/schedtest: cycle the scheduler's slice and thread placement (one-shot) */
        void plat_note_main_thread(void);
        plat_note_main_thread();
        rt_slice_us = 4000;             /* measured: fewer forced switches, no slower than 1 ms */
        if (stat(DATA_DIR "/USER/schedtest", &st) == 0) { remove(DATA_DIR "/USER/schedtest"); rt_sched_test = 1; }
        if (stat(DATA_DIR "/USER/fixclock", &st) == 0) rt_fixclock = 1;   /* frame-locked game clock (core.c); kept until removed */
        if (stat(DATA_DIR "/USER/det", &st) == 0) {   /* deterministic mode (core.c), one-shot: every run the same frames;
                                                       * the file may give how often guest memory is hashed (frames) */
            FILE *f = fopen(DATA_DIR "/USER/det", "r");
            int every = 0;
            if (f) { if (fscanf(f, "%d", &every) != 1) every = 0; fclose(f); }
            remove(DATA_DIR "/USER/det");
            rt_det_hash_every = every > 0 ? (uint32_t)every : 60u;
            rt_det_start();
        }
        {   /* driver worker (thrash.c): on by default (2026-12-04: about 6 ms a frame faster, identical
             * pictures); USER/worker starting with 0 turns it off for comparisons; kept until removed */
            extern int thrash_worker_on;
            FILE *f = fopen(DATA_DIR "/USER/worker", "r");
            thrash_worker_on = 1;
            if (f) { if (fgetc(f) == '0') thrash_worker_on = 0; fclose(f); }
        }
        {   /* USER/split: split native loops over the game core and core 2 (native.c), for experiments */
            extern int native_split_on;
            if (stat(DATA_DIR "/USER/split", &st) == 0) native_split_on = 1;
        /* USER/parsound: the game's sound mixer beside the game thread (sched.c rt_par_begin), for experiments */
        if (stat(DATA_DIR "/USER/parsound", &st) == 0) rt_par_sound = 1;
        }
        {   /* USER/wake: the worker's wake threshold in queue words (thrash.c), for comparisons; kept until removed */
            extern uint32_t thrash_wake_words;
        extern int native_split_on;
            FILE *f = fopen(DATA_DIR "/USER/wake", "r");
            unsigned v = 0;
            if (f) { if (fscanf(f, "%u", &v) == 1 && v >= 64u && v <= 65536u) thrash_wake_words = v; fclose(f); }
        }
        if (stat(DATA_DIR "/USER/ab", &st) == 0) {   /* kept until removed over FTP */
            /* native addresses in it (hex): the native A/B (core.c); otherwise the graphics A/B */
            extern uint32_t rt_nat_ab[16];
            FILE *f = fopen(DATA_DIR "/USER/ab", "r");
            char b[256] = "", *e = b;
            int i = 0;
            if (f) { size_t n = fread(b, 1, sizeof b - 1, f); b[n] = 0; fclose(f); }
            while (*e && i < 16) {
                char *end; uint32_t v = (uint32_t)strtoul(e, &end, 16);
                if (end == e) break;
                if (v >= 0x400000u) rt_nat_ab[i++] = v;
                e = *end ? end + 1 : end;
            }
            if (!i) rt_ab = strncmp(b, "new", 3) ? 1 : 2;   /* "new": the NEW half for the whole run (captures) */
        }
    }
    {   /* USER/benchframes: kept until removed */
        FILE *bf = fopen(DATA_DIR "/USER/benchframes", "r");
        if (bf) { unsigned v = 0; if (fscanf(bf, "%u", &v) == 1 && v <= 16384u) rt_bench_frames = v; fclose(bf); }
    }
    {
        extern uint32_t rt_nat_ab[16];
        extern int thrash_worker_on;
        extern uint32_t thrash_wake_words;
        extern int native_split_on;
        rt_log("switches: fixclock %d, det %d, prof %d, timers %d, worker %d (wake %u words), split %d, parsound %d, graphics A/B %d, native A/B %d, schedtest %d, API trace %d",
               rt_fixclock, x86_det, rt_prof_on(), rt_prof_timers_on(), thrash_worker_on, (unsigned)thrash_wake_words, native_split_on, rt_par_sound, rt_ab, rt_nat_ab[0] != 0, rt_sched_test, g_log_api);
    }
    g_arena_size = 112u * 1024u * 1024u;
    snprintf(g_user_root, sizeof g_user_root, "%s", DATA_DIR "/USER");   /* saves apart from the game files */
    thrash_register();
    eacsnd_register();
    /* the full VPK carries the game files in the app (app0:GAME); otherwise they are uploaded to ux0:data */
    {
        const char *game = stat("app0:GAME/nfs3.exe", &st) == 0 || stat("app0:GAME/NFS3.EXE", &st) == 0 ? "app0:GAME" : DATA_DIR "/GAME";
        rt_log("vita: game files in %s", game);
        rt_start(&nfs3_module, game);
    }
    sceKernelExitProcess(0);
    return 0;
}
