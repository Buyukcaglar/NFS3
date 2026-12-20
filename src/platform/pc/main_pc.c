/* PC reference build entry point.
 * Usage: nfs3 [--trace-api] [--prof] [--user DIR] <game directory>
 *   --user DIR   keep the game's saves, settings and log in DIR (default: USER beside this program)
 * The game directory may be left out once one has worked: it is remembered in gamefolder.txt in USER.
 * Without one, the program's own folder or the one above it is used when it holds the game (#21).
 * The game directory holds the game with the Modern Patch v1.6.1 (nfs3.exe, fedata, gamedata).
 * Exit codes: 1 no usable game directory, 3 a fatal error in the game (see the log). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SDL_MAIN_HANDLED
#include <SDL2/SDL.h>

#include "thrash_vjob.h"
#include "plat.h"
#include "rt.h"

extern const X86Module nfs3_module;
void thrash_register(void);
void eacsnd_register(void);

/* NFS3_STALL_DUMP=s (debug aid): from a host thread, log the recent guest functions every s seconds,
 * which shows where the game sits when its own threads are stuck in a loop */
static int stall_dump(void *arg) {
    int s = atoi((const char *)arg);
    for (;;) { SDL_Delay((uint32_t)s * 1000u); rt_log("stall dump:"); rt_dump(NULL); rt_sched_dump(); }
    return 0;
}

/* the game folder: nfs3.exe (the Modern Patch's, read as data), fedata and gamedata */
static int game_dir_ok(const char *root) {
    static const char *const need[] = {"nfs3.exe", "fedata", "gamedata"};
    char p[1200];
    size_t i;
    for (i = 0; i < sizeof need / sizeof need[0]; i++) {
        snprintf(p, sizeof p, "%s/%s", root, need[i]);
        if (plat_is_dir(p) < 0) return 0;
    }
    return 1;
}

/* the last game folder that worked, so that the program can be started with a double-click (#11) */
static void folder_file(char *out, size_t size) {
    char *base = g_user_root[0] ? NULL : SDL_GetBasePath();
    if (g_user_root[0]) snprintf(out, size, "%s/gamefolder.txt", g_user_root);
    else snprintf(out, size, "%sUSER/gamefolder.txt", base ? base : "./");
    SDL_free(base);
}
static const char *folder_recall(void) {
    static char dir[1024];
    char name[1200];
    FILE *f;
    folder_file(name, sizeof name);
    if (!(f = fopen(name, "r"))) return NULL;
    if (!fgets(dir, sizeof dir, f)) dir[0] = 0;
    fclose(f);
    dir[strcspn(dir, "\r\n")] = 0;
    return dir[0] ? dir : NULL;
}
static void folder_remember(const char *root) {
    char name[1200], full[1024];
    const char *was = folder_recall();
    FILE *f;
    if (!_fullpath(full, root, sizeof full) || (was && !strcmp(was, full))) return;
    folder_file(name, sizeof name);
    if (!(f = fopen(name, "w"))) return;
    fprintf(f, "%s\n", full);
    fclose(f);
}

/* With no folder given or remembered: the folder this program is in, or the one above it, when it
 * holds the game with the Modern Patch's nfs3.exe (#21): the release's NFS3 folder unpacked into the
 * game folder starts with a double-click. */
static const char *folder_near(void) {
    static char dir[1100];
    static const char *const up[] = {"", ".."};
    char *base = SDL_GetBasePath(), exe[1200];
    size_t i;
    if (!base) return NULL;
    for (i = 0; i < 2; i++) {
        snprintf(dir, sizeof dir, "%s%s", base, up[i]);
        if (!i && dir[0] && (dir[strlen(dir) - 1] == '/' || dir[strlen(dir) - 1] == '\\')) dir[strlen(dir) - 1] = 0;
        snprintf(exe, sizeof exe, "%s/nfs3.exe", dir);
        if (game_dir_ok(dir) && rt_guest_exe_check(exe) == 0) { SDL_free(base); return dir; }
    }
    SDL_free(base);
    return NULL;
}

int main(int argc, char **argv) {
    const char *root = NULL;
    int i;
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--trace-api")) g_log_api = 1;
        else if (!strcmp(argv[i], "--prof")) rt_prof_start();
        else if (!strcmp(argv[i], "--user") && i + 1 < argc) snprintf(g_user_root, sizeof g_user_root, "%s", argv[++i]);
        else root = argv[i];
    }
    if (!root) root = folder_recall();
    if (!root || !game_dir_ok(root)) { const char *n = folder_near(); if (n) root = n; }
    if (getenv("NFS3_TIME")) rt_prof_timers(getenv("NFS3_TIME"));
    {                                                  /* natives decline (native.c) */
        extern int native_off; extern uint32_t native_off_list[16];
        const char *e = getenv("NFS3_NATIVE_OFF");
        if (getenv("NFS3_BENCH_FRAMES")) rt_bench_frames = (uint32_t)atoi(getenv("NFS3_BENCH_FRAMES"));   /* core.c: records after N race frames */
        if (getenv("NFS3_FIXCLOCK")) { rt_fixclock = 1; if (atoi(getenv("NFS3_FIXCLOCK")) >= 10) rt_fixclock_fps = atoi(getenv("NFS3_FIXCLOCK")); }   /* frame-locked game clock (core.c); a number: its frame rate */
        { extern int thrash_worker_on; if (getenv("NFS3_WORKER")) thrash_worker_on = atoi(getenv("NFS3_WORKER")) != 0; }   /* driver worker (thrash.c) */
        if (getenv("NFS3_PAR_SOUND")) rt_par_sound = atoi(getenv("NFS3_PAR_SOUND")) != 0;   /* sound mixer beside the game thread (sched.c) */
        if (getenv("NFS3_VJOB") && atoi(getenv("NFS3_VJOB"))) thrash_vjob = &thrash_vjob_cpu;   /* vertex jobs, run at once (testing the PS3's SPU path) */
        int i = 0;
        if (e && !strcmp(e, "1")) native_off = 1;
        else while (e && *e && i < 16) { char *end; native_off_list[i++] = (uint32_t)strtoul(e, &end, 16); e = *end ? end + 1 : end; }
    }
    { void native_natlog_start(void); native_natlog_start(); }    /* NFS3_NATLOG (native.c) */
    { extern int autopilot_carlog_on; extern uint32_t autopilot_hitch_ms; const char *e = getenv("NFS3_CARLOG"); if (e) { autopilot_carlog_on = 1; if (atoi(e) >= 100) autopilot_hitch_ms = (uint32_t)atoi(e); } }   /* autopilot.h, debug aid; a number: the long frame */
    if (getenv("NFS3_DET")) rt_det_start();        /* deterministic mode (core.c) */   /* exact timers (hex addresses) */
    if (root && game_dir_ok(root)) {                 /* the right nfs3.exe: another one crashes at once */
        char exe[1200];
        snprintf(exe, sizeof exe, "%s/nfs3.exe", root);
        if (rt_guest_exe_check(exe) > 0) {
            const char *msg = "The nfs3.exe in this folder is not the one of the Modern Patch v1.6.1: this port runs "
                              "only that one. It is probably the original game's or another patch's.\n\n"
                              "Apply the Modern Patch v1.6.1 to this folder (or pick a folder that has it) and start "
                              "again. See README.txt.";
            fprintf(stderr, "%s\n", msg);
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Need for Speed III: Hot Pursuit", msg, NULL);
            return 1;
        }
    }
    if (!root || !game_dir_ok(root)) {
        const char *msg = !root
            ? "Start this program once with your game folder as its argument:\n\n  nfs3.exe \"C:\\Games\\Need for Speed III\"\n\n"
              "or drag the folder onto nfs3.exe. It is remembered: after that a double-click is enough.\n\n"
              "The folder holds Need for Speed III: Hot Pursuit with the Modern Patch v1.6.1 "
              "(nfs3.exe, fedata, gamedata). See README.txt."
            : "The game folder does not hold Need for Speed III: Hot Pursuit with the Modern Patch v1.6.1 "
              "(nfs3.exe, fedata and gamedata were not all found). See README.txt.";
        fprintf(stderr, "%s\n", msg);
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Need for Speed III: Hot Pursuit", msg, NULL);
        return 1;
    }
    if (!g_user_root[0]) {                             /* USER beside the program, with the log in it */
        char *base = SDL_GetBasePath();
        char log[1100];
        snprintf(g_user_root, sizeof g_user_root, "%sUSER", base ? base : "./");
        SDL_free(base);
        plat_mkdir(g_user_root);
        snprintf(log, sizeof log, "%s/nfs3.log", g_user_root);
        rt_log_open(log);
    }
    plat_mkdir(g_user_root);
    folder_remember(root);
    /* the window takes the exe's icon (resource 1, CMakeLists.txt) when the build has one */
    SDL_SetHint(SDL_HINT_WINDOWS_INTRESOURCE_ICON, "1");
    SDL_SetHint(SDL_HINT_WINDOWS_INTRESOURCE_ICON_SMALL, "1");
    if (getenv("NFS3_STALL_DUMP")) SDL_CreateThread(stall_dump, "stall", (void *)getenv("NFS3_STALL_DUMP"));
    thrash_register();
    eacsnd_register();
    rt_start(&nfs3_module, root);
    return 0;
}
