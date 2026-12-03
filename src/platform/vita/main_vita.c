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
    scePowerSetArmClockFrequency(444);
    scePowerSetBusClockFrequency(222);
    scePowerSetGpuClockFrequency(222);
    scePowerSetGpuXbarClockFrequency(166);
    mkdir(DATA_DIR, 0777);
    mkdir(DATA_DIR "/USER", 0777);
    rt_log_open(DATA_DIR "/USER/nfs3.log");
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
        { extern int thrash_worker_on; if (stat(DATA_DIR "/USER/worker", &st) == 0) thrash_worker_on = 1; }   /* driver worker (thrash.c); kept until removed */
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
            if (!i) rt_ab = 1;
        }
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
