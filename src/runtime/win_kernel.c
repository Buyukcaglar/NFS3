/* KERNEL32 replacements. Each function reads stdcall arguments from the guest stack. */
#include <ctype.h>
#include <stdlib.h>
#include <time.h>

#include "plat.h"
#include "rt.h"

#define API(name) static void k_##name(Cpu *c)
#define INVALID 0xFFFFFFFFu

/* ---- handles ---------------------------------------------------------------------- */
#define MAX_HANDLES 512
static Handle g_handles[MAX_HANDLES];

uint32_t handle_new(int kind, void *p) {
    int i;
    for (i = 1; i < MAX_HANDLES; i++)
        if (g_handles[i].kind == H_FREE) {
            g_handles[i].kind = kind; g_handles[i].p = p; g_handles[i].a = g_handles[i].b = 0;
            return 0x100u + (uint32_t)i * 4u;
        }
    rt_fatal(NULL, "out of handles");
    return 0;
}
Handle *handle_get(uint32_t h, int kind) {
    uint32_t i = (h - 0x100u) / 4u;
    if (h < 0x100u || (h & 3) || i >= MAX_HANDLES || g_handles[i].kind == H_FREE) return NULL;
    if (kind && g_handles[i].kind != kind) return NULL;
    return &g_handles[i];
}
void handle_free(uint32_t h) {
    Handle *x = handle_get(h, 0);
    if (x) x->kind = H_FREE;
}

/* ---- paths ------------------------------------------------------------------------ */
static int ieq(const char *a, const char *b) {
    for (; *a && *b; a++, b++)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
    return *a == *b;
}

static void guest_full(const char *in, char *out, size_t outsz) {
    /* absolute guest path with backslashes, '.' and '..' resolved */
    char tmp[600];
    char *parts[64];
    int n = 0, i;
    char *tok;
    if (in[0] && in[1] == ':') snprintf(tmp, sizeof tmp, "%s", in);
    else if (in[0] == '\\' || in[0] == '/') snprintf(tmp, sizeof tmp, "C:%s", in);
    else snprintf(tmp, sizeof tmp, "%s\\%s", g_guest_cwd, in);
    for (tok = strtok(tmp + 2, "\\/"); tok; tok = strtok(NULL, "\\/")) {
        if (!strcmp(tok, ".")) continue;
        if (!strcmp(tok, "..")) { if (n) n--; continue; }
        if (n < 64) parts[n++] = tok;
    }
    snprintf(out, outsz, "C:");
    for (i = 0; i < n; i++) {
        size_t l = strlen(out);
        snprintf(out + l, outsz - l, "\\%s", parts[i]);
    }
    if (!n) { size_t l = strlen(out); snprintf(out + l, outsz - l, "\\"); }
}

/* Windows file names ignore case; console file systems do not. Where a path component does
 * not exist as spelled, use the directory entry that matches without regard to case. */
static void fix_case(char *host, size_t root) {
    char *comp = host + root;
    if (plat_is_dir(host) >= 0) return;
    while (*comp == '/') {
        char *end, save, name[260];
        uint32_t size;
        int is_dir, found = 0;
        PlatDir *d;
        comp++;
        end = strchr(comp, '/');
        if (!end) end = comp + strlen(comp);
        if (end == comp) return;
        save = *end;
        *end = 0;
        if (plat_is_dir(host) < 0) {
            comp[-1] = 0;                               /* parent directory */
            d = plat_opendir(host);
            comp[-1] = '/';
            if (d) {
                while (!found && plat_readdir(d, name, sizeof name, &size, &is_dir))
                    if (strlen(name) == (size_t)(end - comp) && ieq(name, comp)) { memcpy(comp, name, strlen(name)); found = 1; }
                plat_closedir(d);
            }
            if (!found) { *end = save; return; }        /* new file or missing path: leave as given */
        }
        *end = save;
        comp = end;
    }
}

/* What the game writes (settings, records, player history, saved tournaments, ghosts and replays)
 * lives in the console's user folder, so reinstalling the game files keeps it. The first start
 * copies the shipped records and history there. */
static const char *const g_user_paths[] = {"\\fedata\\config\\config.dat", "\\fedata\\stats\\records.dat", "\\fedata\\stats\\prh",
                                            "\\fedata\\save"};

static void copy_file(const char *from, const char *to) {
    FILE *a, *b;
    char buf[8192];
    size_t n;
    if ((b = fopen(to, "rb")) != NULL) { fclose(b); return; }   /* already there */
    if (!(a = fopen(from, "rb"))) return;
    if ((b = fopen(to, "wb")) != NULL) {
        while ((n = fread(buf, 1, sizeof buf, a)) > 0) fwrite(buf, 1, n, b);
        fclose(b);
        rt_log("user files: %s copied", to);
    }
    fclose(a);
}

static void user_seed(void) {
    static const char *const dirs[] = {"/fedata", "/fedata/config", "/fedata/stats", "/fedata/stats/prh", "/fedata/save"};
    char a[1200], b[1200], name[260];
    unsigned i;
    uint32_t size;
    int is_dir;
    PlatDir *d;
    FILE *f;
    snprintf(a, sizeof a, "%s", g_user_root);   /* the user folder and its parents */
    for (i = 1; a[i]; i++)
        if (a[i] == '/' || a[i] == '\\') { char k = a[i]; a[i] = 0; if (a[i - 1] != ':') plat_mkdir(a); a[i] = k; }
    plat_mkdir(a);
    for (i = 0; i < sizeof dirs / sizeof dirs[0]; i++) { snprintf(a, sizeof a, "%s%s", g_user_root, dirs[i]); plat_mkdir(a); }
    /* No settings are seeded: the disc has none, and the game makes them from its defaults (best
     * graphics for the CPU class cpuid reports). Builds before this one seeded settings that PC test
     * runs had written, every graphics setting at its lowest; they are removed once (the marker).
     * defaults-3: once more, for the new default cameras (3 roof, 4 bumper). */
    snprintf(a, sizeof a, "%s/fedata/config/defaults-3", g_user_root);
    if ((f = fopen(a, "rb")) != NULL) fclose(f);
    else {
        snprintf(b, sizeof b, "%s/fedata/config/config.dat", g_user_root);
        if (remove(b) == 0) rt_log("user files: old settings removed (game defaults from now on)");
        if ((f = fopen(a, "wb")) != NULL) fclose(f);
    }
    snprintf(a, sizeof a, "%s/fedata/stats/records.dat", g_host_root);
    snprintf(b, sizeof b, "%s/fedata/stats/records.dat", g_user_root);
    copy_file(a, b);
    snprintf(a, sizeof a, "%s/fedata/stats/prh", g_host_root);
    if ((d = plat_opendir(a)) != NULL) {
        while (plat_readdir(d, name, sizeof name, &size, &is_dir)) {
            if (is_dir || name[0] == '.') continue;
            snprintf(b, sizeof b, "%s/%s", a, name);
            {
                char to[1200];
                snprintf(to, sizeof to, "%s/fedata/stats/prh/%s", g_user_root, name);
                copy_file(b, to);
            }
        }
        plat_closedir(d);
    }
}

static int user_file(const char *rel) {
    unsigned i;
    for (i = 0; i < sizeof g_user_paths / sizeof g_user_paths[0]; i++) {
        size_t n = strlen(g_user_paths[i]);
        char head[64];
        if (strlen(rel) < n) continue;
        memcpy(head, rel, n);
        head[n] = 0;
        if (ieq(head, g_user_paths[i]) && (rel[n] == 0 || rel[n] == '\\')) return 1;
    }
    return 0;
}

int rt_host_path(const char *guest, char *out, size_t outsz) {
    char full[600];
    size_t rl = strlen(GUEST_ROOT);
    char *p;
    const char *root = g_host_root;
    guest_full(guest, full, sizeof full);
    if (strlen(full) < rl) return 0;
    {
        char save = full[rl];
        full[rl] = 0;
        if (!ieq(full, GUEST_ROOT)) return 0;
        full[rl] = save;
    }
    if (full[rl] && full[rl] != '\\') return 0;
    if (g_user_root[0] && user_file(full + rl)) {
        static int seeded;
        if (!seeded) { seeded = 1; user_seed(); }
        root = g_user_root;
    }
    snprintf(out, outsz, "%s%s", root, full + rl);
    for (p = out; *p; p++) if (*p == '\\') *p = '/';
    fix_case(out, strlen(root));
    return 1;
}

/* ---- process, environment --------------------------------------------------------- */
static uint32_t g_cmdline, g_cmdline_w, g_env;

API(GetVersion) { RET(0, 0x0A280105u); }             /* Windows XP 5.1.2600 */
API(GetCommandLineA) {
    if (!g_cmdline) g_cmdline = gstrdup(GUEST_ROOT "\\nfs3.exe");
    RET(0, g_cmdline);
}
API(GetCommandLineW) {
    if (!g_cmdline_w) {
        const char *s = GUEST_ROOT "\\nfs3.exe";
        uint32_t i, n = (uint32_t)strlen(s);
        g_cmdline_w = galloc(2 * n + 2);
        for (i = 0; i < n; i++) ST16(g_cmdline_w + 2 * i, (uint8_t)s[i]);
    }
    RET(0, g_cmdline_w);
}
API(GetModuleFileNameA) {
    const char *s = GUEST_ROOT "\\nfs3.exe";
    uint32_t buf = ARG(1), size = ARG(2), n = (uint32_t)strlen(s);
    if (n >= size) n = size ? size - 1 : 0;
    memcpy(X86_PTR(buf), s, n);
    ST8(buf + n, 0);
    RET(3, n);
}
API(GetModuleFileNameW) {
    const char *s = GUEST_ROOT "\\nfs3.exe";
    uint32_t buf = ARG(1), size = ARG(2), n = (uint32_t)strlen(s), i;
    if (n >= size) n = size ? size - 1 : 0;
    for (i = 0; i < n; i++) ST16(buf + 2 * i, (uint8_t)s[i]);
    ST16(buf + 2 * n, 0);
    RET(3, n);
}
API(GetEnvironmentStrings) {
    if (!g_env) g_env = galloc(16);
    RET(0, g_env);
}
API(FreeEnvironmentStringsA) { RET(1, 1); }
API(SetEnvironmentVariableA) { API_TRACE("SetEnvironmentVariableA(%s=%s)", gstr(ARG(0)), ARG(1) ? gstr(ARG(1)) : ""); RET(2, 1); }
API(SetEnvironmentVariableW) { RET(2, 1); }
API(GetStdHandle) { RET(1, 0x10u + (ARG(0) & 3u)); }  /* -10,-11,-12 -> 0x12,0x11,0x10 */
API(SetStdHandle) { RET(2, 1); }
API(GetFileType) {
    uint32_t h = ARG(0);
    RET(1, (h >= 0x10 && h < 0x14) ? 2 : handle_get(h, H_FILE) ? 1 : 0);
}
API(GetConsoleMode) { RET(2, 0); }
API(SetConsoleMode) { RET(2, 0); }
API(SetConsoleCtrlHandler) { RET(2, 1); }
/* No console: no input events. The count must be written: the Watcom runtime's kbhit (called on the
 * way out of the game) leaves it uninitialised and, reading stack garbage as "an event waits", read
 * and peeked again for ever (the hang after Quit to System). */
API(PeekConsoleInputA) { if (ARG(3)) ST32(ARG(3), 0); RET(4, 1); }
API(ReadConsoleInputA) { if (ARG(3)) ST32(ARG(3), 0); RET(4, 1); }
API(WriteConsoleA) { RET(5, 0); }
API(GetACP) { RET(0, 1252); }
API(GetOEMCP) { RET(0, 437); }
API(GetCPInfo) {
    uint32_t p = ARG(1);
    memset(X86_PTR(p), 0, 20);
    ST32(p, 1);
    ST8(p + 4, '?');
    RET(2, 1);
}
API(MultiByteToWideChar) {
    uint32_t src = ARG(2), dst = ARG(4), dstlen = ARG(5), i;
    int32_t srclen = (int32_t)ARG(3);
    uint32_t n = srclen < 0 ? (uint32_t)strlen(gstr(src)) + 1 : (uint32_t)srclen;
    if (!dstlen) RET(6, n);
    if (n > dstlen) n = dstlen;
    for (i = 0; i < n; i++) ST16(dst + 2 * i, LD8(src + i));
    RET(6, n);
}
API(WideCharToMultiByte) {
    uint32_t src = ARG(2), dst = ARG(4), dstlen = ARG(5), i, n;
    int32_t srclen = (int32_t)ARG(3);
    if (srclen < 0) { n = 0; while (LD16(src + 2 * n)) n++; n++; } else n = (uint32_t)srclen;
    if (!dstlen) RET(8, n);
    if (n > dstlen) n = dstlen;
    for (i = 0; i < n; i++) { uint16_t w = LD16(src + 2 * i); ST8(dst + i, w < 256 ? (uint8_t)w : '?'); }
    RET(8, n);
}
API(SetUnhandledExceptionFilter) { RET(1, 0); }
API(UnhandledExceptionFilter) { RET(1, 0); }
API(SetErrorMode) { RET(1, 0); }
API(GetLastError) { RET(0, rt_get_last_error()); }
API(SetLastError) { rt_last_error(ARG(0)); RET(1, 0); }
API(GetCurrentThreadId) { RET(0, c->thread_id); }
API(GetCurrentProcessId) { RET(0, 0x42); }
API(GetCurrentProcess) { RET(0, 0xFFFFFFFFu); }
API(GetCurrentThread) { RET(0, 0xFFFFFFFEu); }
void (*rt_exit_hook)(int code);
API(ExitProcess) {
    rt_log("ExitProcess(%u)", ARG(0));
    if (rt_exit_hook) rt_exit_hook((int)ARG(0));
    exit((int)ARG(0));
}
API(OutputDebugStringA) { rt_log("[debug] %s", gstr(ARG(0))); RET(1, 0); }
API(DebugBreak) { rt_fatal(c, "DebugBreak"); }
API(GetWindowsDirectoryA) {
    const char *s = "C:\\WINDOWS";
    uint32_t n = (uint32_t)strlen(s);
    if (ARG(1) > n) memcpy(X86_PTR(ARG(0)), s, n + 1);
    RET(2, n);
}

/* ---- thread-local storage (kept in the guest TIB, like Windows) ------------------- */
#define TLS_OFF 0xE10u
static uint32_t g_tls_used = 1;
API(TlsAlloc) {
    uint32_t i;
    for (i = 0; i < 32; i++)
        if (!(g_tls_used & (1u << i))) { g_tls_used |= 1u << i; RET(0, i); }
    RET(0, INVALID);
}
API(TlsFree) { g_tls_used &= ~(1u << (ARG(0) & 31)); RET(1, 1); }
API(TlsGetValue) { uint32_t i = ARG(0); rt_last_error(0); RET(1, i < 64 ? LD32(c->fs_base + TLS_OFF + 4 * i) : 0); }
API(TlsSetValue) { uint32_t i = ARG(0); if (i < 64) ST32(c->fs_base + TLS_OFF + 4 * i, ARG(1)); RET(2, 1); }

/* ---- memory ----------------------------------------------------------------------- */
API(GetProcessHeap) { RET(0, 0x00010000u); }
API(HeapAlloc) { uint32_t p = galloc(ARG(2)); if (!p) rt_log("HeapAlloc(%u) failed", ARG(2)); RET(3, p); }
API(HeapFree) { gfree(ARG(2)); RET(3, 1); }
API(HeapReAlloc) { RET(4, grealloc(ARG(2), ARG(3))); }
API(HeapSize) { RET(3, gsize(ARG(2))); }
API(VirtualAlloc) {
    uint32_t addr = ARG(0), size = ARG(1), type = ARG(2);
    uint32_t r;
    if (addr) r = addr & ~0xFFFu;                      /* commit inside an earlier reservation */
    else r = galloc_aligned((size + 0xFFFu) & ~0xFFFu, 0x10000);
    API_TRACE("VirtualAlloc(%08x, %u, %x) -> %08x", addr, size, type, r);
    RET(4, r);
}
API(VirtualFree) {
    uint32_t addr = ARG(0), size = ARG(1), type = ARG(2);
    if (type & 0x8000) gfree(addr);
    else if (type & 0x4000) memset(X86_PTR(addr), 0, size);
    RET(3, 1);
}
API(VirtualQuery) {
    uint32_t addr = ARG(0) & ~0xFFFu, p = ARG(1);
    ST32(p, addr); ST32(p + 4, addr & ~0xFFFFu); ST32(p + 8, 4);
    ST32(p + 12, g_arena_size - addr); ST32(p + 16, 0x1000); ST32(p + 20, 4); ST32(p + 24, 0x20000);
    RET(3, 28);
}
API(GlobalMemoryStatus) {
    uint32_t p = ARG(0);
    ST32(p, 32); ST32(p + 4, 50);
    ST32(p + 8, 256u << 20); ST32(p + 12, 128u << 20);
    ST32(p + 16, 512u << 20); ST32(p + 20, 256u << 20);
    ST32(p + 24, 0x7FFE0000u); ST32(p + 28, 0x60000000u);
    RET(1, 0);
}
API(GetSystemInfo) {
    uint32_t p = ARG(0);
    memset(X86_PTR(p), 0, 36);
    ST32(p + 4, 4096); ST32(p + 8, 0x10000); ST32(p + 12, 0x7FFEFFFFu);
    ST32(p + 16, 1); ST32(p + 20, 1); ST32(p + 24, 586); ST32(p + 28, 0x10000);
    ST16(p + 32, 6);
    RET(1, 0);
}

/* ---- time ------------------------------------------------------------------------- */
API(GetTickCount) { rt_yield(c); RET(0, rt_guest_ms()); }   /* see timeGetTime */
API(GetLocalTime) {
    uint32_t p = ARG(0);
    time_t t = x86_det ? (time_t)946728000 : time(NULL);    /* det mode: a fixed date */
    struct tm *tm = x86_det ? gmtime(&t) : localtime(&t);
    ST16(p, (uint16_t)(tm->tm_year + 1900)); ST16(p + 2, (uint16_t)(tm->tm_mon + 1));
    ST16(p + 4, (uint16_t)tm->tm_wday); ST16(p + 6, (uint16_t)tm->tm_mday);
    ST16(p + 8, (uint16_t)tm->tm_hour); ST16(p + 10, (uint16_t)tm->tm_min);
    ST16(p + 12, (uint16_t)tm->tm_sec); ST16(p + 14, 0);
    RET(1, 0);
}
API(GetTimeZoneInformation) { memset(X86_PTR(ARG(0)), 0, 172); RET(1, 0); }

/* ---- files ------------------------------------------------------------------------ */
API(CreateFileA) {
    const char *name = gstr(ARG(0));
    uint32_t access = ARG(1), disp = ARG(4);
    char host[1200];
    FILE *f = NULL;
    uint32_t h;
    if (ieq(name, "nul")) { h = handle_new(H_FILE, NULL); RET(7, h); }
    if (!rt_host_path(name, host, sizeof host)) {
        API_TRACE("CreateFileA(%s): outside the game tree", name);
        rt_last_error(3); RET(7, INVALID);
    }
    snprintf(rt_last_file, sizeof rt_last_file, "%s", name);
    rt_waiting = "opening a file";
    switch (disp) {
    case 1: f = fopen(host, "rb"); if (f) { fclose(f); f = NULL; rt_last_error(80); } else f = fopen(host, "w+b"); break;
    case 2: f = fopen(host, "w+b"); break;
    case 3: f = fopen(host, (access & 0x40000000u) ? "r+b" : "rb"); break;
    case 4: f = fopen(host, "r+b"); if (!f) f = fopen(host, "w+b"); break;
    case 5: f = fopen(host, "rb"); if (f) { fclose(f); f = fopen(host, "w+b"); } break;
    }
    rt_waiting = NULL;
    API_TRACE("CreateFileA(%s, access=%x, disp=%u) -> %s", name, access, disp, f ? "ok" : "FAILED");
    if (!f) { rt_last_error(2); RET(7, INVALID); }
    h = handle_new(H_FILE, f);
    RET(7, h);
}
API(ReadFile) {
    uint32_t h = ARG(0), buf = ARG(1), n = ARG(2), pread = ARG(3);
    Handle *x = handle_get(h, H_FILE);
    size_t got = 0;
    if (!x) { if (pread) ST32(pread, 0); rt_last_error(6); RET(5, 0); }
    if (x->p) { rt_waiting = "reading a file"; got = fread(X86_PTR(buf), 1, n, (FILE *)x->p); rt_waiting = NULL; }
    if (pread) ST32(pread, (uint32_t)got);
    API_TRACE("ReadFile(%x, %u bytes at %x) -> %u", h, n, buf, (unsigned)got);
    RET(5, 1);
}
API(WriteFile) {
    uint32_t h = ARG(0), buf = ARG(1), n = ARG(2), pw = ARG(3);
    Handle *x = handle_get(h, H_FILE);
    size_t put = n;
    if (h >= 0x10 && h < 0x14) { fwrite(X86_PTR(buf), 1, n, stderr); fflush(stderr); }
    else if (!x) { if (pw) ST32(pw, 0); rt_last_error(6); RET(5, 0); }
    else if (x->p) put = fwrite(X86_PTR(buf), 1, n, (FILE *)x->p);
    if (x) API_TRACE("WriteFile(%x, %u bytes at %x) -> %u", h, n, buf, (unsigned)put);
    if (pw) ST32(pw, (uint32_t)put);
    RET(5, 1);
}
API(SetFilePointer) {
    Handle *x = handle_get(ARG(0), H_FILE);
    int32_t dist = (int32_t)ARG(1);
    uint32_t method = ARG(3);
    if (!x) { rt_last_error(6); RET(4, INVALID); }
    if (!x->p) RET(4, 0);
    fseek((FILE *)x->p, dist, method == 0 ? SEEK_SET : method == 1 ? SEEK_CUR : SEEK_END);
    API_TRACE("SetFilePointer(%x, %d, %u) -> %ld", ARG(0), dist, method, ftell((FILE *)x->p));
    RET(4, (uint32_t)ftell((FILE *)x->p));
}
API(GetFileSize) {
    Handle *x = handle_get(ARG(0), H_FILE);
    long pos, len;
    if (!x) { rt_last_error(6); RET(2, INVALID); }
    if (ARG(1)) ST32(ARG(1), 0);
    if (!x->p) RET(2, 0);
    pos = ftell((FILE *)x->p);
    fseek((FILE *)x->p, 0, SEEK_END);
    len = ftell((FILE *)x->p);
    fseek((FILE *)x->p, pos, SEEK_SET);
    RET(2, (uint32_t)len);
}
API(FlushFileBuffers) { Handle *x = handle_get(ARG(0), H_FILE); if (x && x->p) fflush((FILE *)x->p); RET(1, 1); }
API(SetEndOfFile) { RET(1, 1); }
API(CloseHandle) {
    uint32_t h = ARG(0);
    Handle *x = handle_get(h, 0);
    if (x) {
        if (x->kind == H_FILE && x->p) fclose((FILE *)x->p);
        handle_free(h);
    }
    RET(1, 1);
}
API(DeleteFileA) {
    char host[1200];
    int ok = rt_host_path(gstr(ARG(0)), host, sizeof host) && remove(host) == 0;
    RET(1, ok);
}
API(MoveFileA) {
    char a[1200], b[1200];
    int ok = rt_host_path(gstr(ARG(0)), a, sizeof a) && rt_host_path(gstr(ARG(1)), b, sizeof b) && rename(a, b) == 0;
    RET(2, ok);
}
API(CreateDirectoryA) {
    char host[1200];
    int ok = rt_host_path(gstr(ARG(0)), host, sizeof host) && plat_mkdir(host) == 0;
    API_TRACE("CreateDirectoryA(%s) -> %d", gstr(ARG(0)), ok);
    if (!ok) rt_last_error(183);
    RET(2, ok);
}
API(RemoveDirectoryA) {
    char host[1200];
    int ok = rt_host_path(gstr(ARG(0)), host, sizeof host) && plat_rmdir(host) == 0;
    RET(1, ok);
}
static int native_drv_file(const char *path);
API(GetFileAttributesA) {
    char host[1200];
    int d;
    if (!rt_host_path(gstr(ARG(0)), host, sizeof host)) { rt_last_error(3); RET(1, INVALID); }
    d = plat_is_dir(host);
    if (d < 0 && native_drv_file(gstr(ARG(0)))) d = 0;     /* the native driver entry (see ini_fixed) */
    API_TRACE("GetFileAttributesA(%s) -> %d", gstr(ARG(0)), d);
    if (d < 0) { rt_last_error(2); RET(1, INVALID); }
    RET(1, d ? 0x10 : 0x80);
}
API(SetFileAttributesA) { RET(2, 1); }
API(GetCurrentDirectoryA) {
    uint32_t n = (uint32_t)strlen(g_guest_cwd);
    if (ARG(0) > n) memcpy(X86_PTR(ARG(1)), g_guest_cwd, n + 1);
    RET(2, n);
}
API(SetCurrentDirectoryA) {
    char full[600];
    guest_full(gstr(ARG(0)), full, sizeof full);
    API_TRACE("SetCurrentDirectoryA(%s)", full);
    snprintf(g_guest_cwd, sizeof g_guest_cwd, "%s", full);
    RET(1, 1);
}
API(GetFullPathNameA) {
    char full[600];
    uint32_t size = ARG(1), buf = ARG(2), pfile = ARG(3), n;
    guest_full(gstr(ARG(0)), full, sizeof full);
    n = (uint32_t)strlen(full);
    if (n + 1 > size) RET(4, n + 1);
    memcpy(X86_PTR(buf), full, n + 1);
    if (pfile) { const char *s = strrchr(full, '\\'); ST32(pfile, s ? buf + (uint32_t)(s - full) + 1 : buf); }
    RET(4, n);
}
API(GetDiskFreeSpaceA) {
    if (ARG(1)) ST32(ARG(1), 8);
    if (ARG(2)) ST32(ARG(2), 512);
    if (ARG(3)) ST32(ARG(3), 0x40000);
    if (ARG(4)) ST32(ARG(4), 0x80000);
    RET(5, 1);
}

/* find files */
typedef struct Find {
    PlatDir *d;
    char pattern[260];
} Find;

static int wild(const char *p, const char *s) {
    for (; *p; p++, s++) {
        if (*p == '*') {
            if (!strcmp(p, "*") || !strcmp(p, "*.*")) return 1;
            for (;; s++) { if (wild(p + 1, s)) return 1; if (!*s) return 0; }
        }
        if (!*s) return 0;
        if (*p != '?' && tolower((unsigned char)*p) != tolower((unsigned char)*s)) return 0;
    }
    return !*s;
}

static int find_next(Find *f, uint32_t out) {
    char name[260];
    uint32_t size;
    int is_dir;
    while (plat_readdir(f->d, name, sizeof name, &size, &is_dir)) {
        if (!wild(f->pattern, name)) continue;
        memset(X86_PTR(out), 0, 320);
        ST32(out, is_dir ? 0x10 : 0x80);
        ST32(out + 32, size);
        snprintf((char *)X86_PTR(out + 44), 260, "%s", name);
        return 1;
    }
    return 0;
}

API(FindFirstFileA) {
    const char *spec = gstr(ARG(0));
    char dir[600], host[1200];
    const char *slash = strrchr(spec, '\\');
    Find *f;
    uint32_t h;
    if (!slash) slash = strrchr(spec, '/');
    if (slash) { snprintf(dir, sizeof dir, "%.*s", (int)(slash - spec), spec); } else snprintf(dir, sizeof dir, ".");
    f = (Find *)calloc(1, sizeof *f);
    snprintf(f->pattern, sizeof f->pattern, "%s", slash ? slash + 1 : spec);
    if (!rt_host_path(dir, host, sizeof host) || !(f->d = plat_opendir(host))) {
        API_TRACE("FindFirstFileA(%s) -> no directory", spec);
        free(f); rt_last_error(3); RET(2, INVALID);
    }
    if (!find_next(f, ARG(1))) {
        API_TRACE("FindFirstFileA(%s) -> none", spec);
        plat_closedir(f->d); free(f); rt_last_error(2); RET(2, INVALID);
    }
    API_TRACE("FindFirstFileA(%s) -> %s", spec, gstr(ARG(1) + 44));
    h = handle_new(H_FIND, f);
    RET(2, h);
}
API(FindNextFileA) {
    Handle *x = handle_get(ARG(0), H_FIND);
    if (!x || !find_next((Find *)x->p, ARG(1))) { rt_last_error(18); RET(2, 0); }
    RET(2, 1);
}
API(FindClose) {
    Handle *x = handle_get(ARG(0), H_FIND);
    if (x) { plat_closedir(((Find *)x->p)->d); free(x->p); handle_free(ARG(0)); }
    RET(1, 1);
}

/* ---- file mappings: a view is a copy of the file in guest memory ------------------- */
typedef struct Mapping { uint32_t file, size; } Mapping;
#define MAX_VIEWS 64
static uint32_t g_views[MAX_VIEWS];

API(CreateFileMappingA) {
    uint32_t hf = ARG(0), size = ARG(4);
    Mapping *m = (Mapping *)calloc(1, sizeof *m);
    Handle *f = handle_get(hf, H_FILE);
    m->file = f ? hf : 0;
    if (f && f->p && !size) {
        long pos = ftell((FILE *)f->p);
        fseek((FILE *)f->p, 0, SEEK_END);
        size = (uint32_t)ftell((FILE *)f->p);
        fseek((FILE *)f->p, pos, SEEK_SET);
    }
    m->size = size;
    API_TRACE("CreateFileMappingA(%x, %u bytes, %s)", hf, size, ARG(5) ? gstr(ARG(5)) : "");
    rt_last_error(0);
    RET(6, handle_new(H_MAPPING, m));
}
API(MapViewOfFile) {
    Handle *x = handle_get(ARG(0), H_MAPPING);
    Mapping *m = x ? (Mapping *)x->p : NULL;
    uint32_t off = ARG(3), n = ARG(4), v;
    int i;
    if (!m) { rt_last_error(6); RET(5, 0); }
    if (!n || n > m->size - off) n = m->size - off;
    v = galloc(n ? n : 1);
    if (!v) { rt_last_error(8); RET(5, 0); }
    if (m->file) {
        Handle *f = handle_get(m->file, H_FILE);
        if (f && f->p) {
            long pos = ftell((FILE *)f->p);
            fseek((FILE *)f->p, (long)off, SEEK_SET);
            if (fread(X86_PTR(v), 1, n, (FILE *)f->p) != n) API_TRACE("MapViewOfFile: short read");
            fseek((FILE *)f->p, pos, SEEK_SET);
        }
    }
    for (i = 0; i < MAX_VIEWS && g_views[i]; i++) {}
    if (i < MAX_VIEWS) g_views[i] = v;
    API_TRACE("MapViewOfFile(%x, offset %u, %u bytes) -> %08x", ARG(0), off, n, v);
    RET(5, v);
}
API(UnmapViewOfFile) {
    uint32_t v = ARG(0);
    int i;
    for (i = 0; i < MAX_VIEWS; i++)
        if (v && g_views[i] == v) { gfree(v); g_views[i] = 0; RET(1, 1); }
    RET(1, 0);
}

/* ---- ini files -------------------------------------------------------------------- */
static int ini_get(const char *file, const char *section, const char *key, char *out, size_t outsz) {
    char host[1200], line[512], cur[128] = "";
    FILE *f;
    int found = 0;
    if (!rt_host_path(file, host, sizeof host) || !(f = fopen(host, "r"))) return 0;
    while (!found && fgets(line, sizeof line, f)) {
        char *s = line, *e, *eq;
        while (*s == ' ' || *s == '\t') s++;
        e = s + strlen(s);
        while (e > s && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t')) *--e = 0;
        if (*s == '[') { char *r = strchr(s, ']'); if (r) { *r = 0; snprintf(cur, sizeof cur, "%s", s + 1); } continue; }
        if (*s == ';' || !ieq(cur, section)) continue;
        eq = strchr(s, '=');
        if (!eq) continue;
        *eq = 0;
        e = eq;
        while (e > s && (e[-1] == ' ' || e[-1] == '\t')) *--e = 0;
        if (!ieq(s, key)) continue;
        s = eq + 1;
        while (*s == ' ' || *s == '\t') s++;
        snprintf(out, outsz, "%s", s);
        found = 1;
    }
    fclose(f);
    return found;
}
/* Modern Patch settings (nfs3.ini, [NFS3]) the consoles always use, whatever the file says: the
 * 2048x2048 texture limit, no loading splash wait, and no PC screenshot tool (the systems have their
 * own). */
static const struct { const char *key, *value; } g_ini_fixed[] = {
    {"AllowHugeTextures", "3"}, {"LoadingSplashTime", "0"}, {"ScreenshoterEnabled", "0"}, {"NoErrorReporting", "1"},
};
/* The renderer is always the port's native driver, so any game folder works: a disc import or a PC
 * install with the Modern Patch, whatever renderer its nfs3.ini names. The driver entry
 * drivers\native (thrash.ini, nativea.dll) answers here when the folder does not have it. */
static const struct { const char *key, *value; } g_thrash_fixed[] = {
    {"File", "nativea.dll"}, {"Type", "d3d"}, {"FogSupport", "1"},
};
static int ends_with_i(const char *s, const char *tail) {
    size_t n = strlen(s), m = strlen(tail);
    return n >= m && ieq(s + n - m, tail) && (n == m || s[n - m - 1] == '\\' || s[n - m - 1] == '/');
}
static int native_drv_file(const char *path) {
    return path && (ends_with_i(path, "drivers\\native\\thrash.ini") || ends_with_i(path, "drivers\\native\\nativea.dll"));
}
static int ini_fixed(const char *file, const char *section, const char *key, char *out, size_t outsz) {
    const char *base = file, *path = file;
    size_t i;
    if (!file || !section || !key) return 0;
    for (; *file; file++) if (*file == '\\' || *file == '/') base = file + 1;
    if (ieq(base, "thrash.ini") && native_drv_file(path) && ieq(section, "THRASH")) {
        for (i = 0; i < sizeof g_thrash_fixed / sizeof g_thrash_fixed[0]; i++)
            if (ieq(key, g_thrash_fixed[i].key)) { snprintf(out, outsz, "%s", g_thrash_fixed[i].value); return 1; }
        return 0;
    }
    if (!ieq(base, "nfs3.ini") || !ieq(section, "NFS3")) return 0;
    if (ieq(key, "ThrashDriver")) { snprintf(out, outsz, "native"); return 1; }
    if (ieq(key, "Language")) {     /* port.txt language: one of the game's six, else nfs3.ini's own */
        static const char *const langs[] = {"english", "german", "french", "spanish", "italian", "swedish"};
        const char *want = rt_cfg_str("language", "game");
        for (i = 0; i < sizeof langs / sizeof langs[0]; i++)
            if (ieq(want, langs[i])) { snprintf(out, outsz, "%s", langs[i]); return 1; }
        return 0;
    }
    for (i = 0; i < sizeof g_ini_fixed / sizeof g_ini_fixed[0]; i++)
        if (ieq(key, g_ini_fixed[i].key)) { snprintf(out, outsz, "%s", g_ini_fixed[i].value); return 1; }
    return 0;
}

API(GetPrivateProfileIntA) {
    char v[128];
    int ok = ini_fixed(gstr(ARG(3)), gstr(ARG(0)), gstr(ARG(1)), v, sizeof v) || ini_get(gstr(ARG(3)), gstr(ARG(0)), gstr(ARG(1)), v, sizeof v);
    uint32_t r = ok ? (uint32_t)strtol(v, NULL, 10) : ARG(2);
    API_TRACE("GetPrivateProfileIntA([%s] %s) -> %u%s", gstr(ARG(0)), gstr(ARG(1)), r, ok ? "" : " (default)");
    RET(4, r);
}
API(GetPrivateProfileStringA) {
    char v[256];
    uint32_t buf = ARG(3), size = ARG(4), n;
    int ok = ARG(0) && ARG(1) && (ini_fixed(gstr(ARG(5)), gstr(ARG(0)), gstr(ARG(1)), v, sizeof v) ||
                                  ini_get(gstr(ARG(5)), gstr(ARG(0)), gstr(ARG(1)), v, sizeof v));
    if (!ok) snprintf(v, sizeof v, "%s", ARG(2) ? gstr(ARG(2)) : "");
    API_TRACE("GetPrivateProfileStringA(%s, [%s] %s) -> '%s'%s", gstr(ARG(5)), ARG(0) ? gstr(ARG(0)) : "", ARG(1) ? gstr(ARG(1)) : "", v, ok ? "" : " (default)");
    n = (uint32_t)strlen(v);
    if (!size) RET(6, 0);
    if (n >= size) n = size - 1;
    memcpy(X86_PTR(buf), v, n);
    ST8(buf + n, 0);
    RET(6, n);
}
API(GetPrivateProfileSectionA) {
    /* returns "key=value\0key=value\0\0" */
    char host[1200], line[512], cur[128] = "";
    uint32_t buf = ARG(1), size = ARG(2), n = 0;
    FILE *f;
    if (size >= 2) { ST8(buf, 0); ST8(buf + 1, 0); }
    if (!rt_host_path(gstr(ARG(3)), host, sizeof host) || !(f = fopen(host, "r"))) RET(4, 0);
    while (fgets(line, sizeof line, f)) {
        char *s = line, *e;
        uint32_t l;
        while (*s == ' ' || *s == '\t') s++;
        e = s + strlen(s);
        while (e > s && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ')) *--e = 0;
        if (*s == '[') { char *r = strchr(s, ']'); if (r) { *r = 0; snprintf(cur, sizeof cur, "%s", s + 1); } continue; }
        if (!*s || *s == ';' || !ieq(cur, gstr(ARG(0)))) continue;
        l = (uint32_t)strlen(s);
        if (n + l + 2 > size) break;
        memcpy(X86_PTR(buf + n), s, l + 1);
        n += l + 1;
    }
    fclose(f);
    if (n + 1 <= size) ST8(buf + n, 0);
    API_TRACE("GetPrivateProfileSectionA([%s]) -> %u bytes", gstr(ARG(0)), n);
    RET(4, n);
}

/* ---- serial ports, resources: not present ----------------------------------------- */
API(fail1) { RET(1, 0); }
API(fail2) { RET(2, 0); }
API(fail3) { RET(3, 0); }

const HleEntry hle_kernel32[] = {
#define K(n) {"KERNEL32", #n, k_##n}
    K(GetVersion), K(GetCommandLineA), K(GetCommandLineW), K(GetModuleFileNameA), K(GetModuleFileNameW),
    K(GetEnvironmentStrings), K(FreeEnvironmentStringsA), K(SetEnvironmentVariableA),
    K(SetEnvironmentVariableW), K(GetStdHandle), K(SetStdHandle), K(GetFileType), K(GetConsoleMode),
    K(SetConsoleMode), K(SetConsoleCtrlHandler), K(PeekConsoleInputA), K(ReadConsoleInputA), K(WriteConsoleA),
    K(GetACP), K(GetOEMCP), K(GetCPInfo), K(MultiByteToWideChar), K(WideCharToMultiByte),
    K(SetUnhandledExceptionFilter), K(UnhandledExceptionFilter), K(SetErrorMode), K(GetLastError), K(SetLastError),
    K(GetCurrentThreadId), K(GetCurrentProcessId), K(GetCurrentProcess), K(GetCurrentThread), K(ExitProcess),
    K(OutputDebugStringA), K(DebugBreak), K(GetWindowsDirectoryA),
    K(TlsAlloc), K(TlsFree), K(TlsGetValue), K(TlsSetValue),
    K(GetProcessHeap), K(HeapAlloc), K(HeapFree), K(HeapReAlloc), K(HeapSize),
    K(VirtualAlloc), K(VirtualFree), K(VirtualQuery), K(GlobalMemoryStatus), K(GetSystemInfo),
    K(GetTickCount), K(GetLocalTime), K(GetTimeZoneInformation),
    K(CreateFileA), K(ReadFile), K(WriteFile), K(SetFilePointer), K(GetFileSize), K(FlushFileBuffers),
    K(SetEndOfFile), K(CloseHandle), K(DeleteFileA), K(MoveFileA), K(CreateDirectoryA), K(RemoveDirectoryA),
    K(GetFileAttributesA), K(SetFileAttributesA), K(GetCurrentDirectoryA), K(SetCurrentDirectoryA),
    K(GetFullPathNameA), K(GetDiskFreeSpaceA), K(FindFirstFileA), K(FindNextFileA), K(FindClose),
    K(GetPrivateProfileIntA), K(GetPrivateProfileStringA), K(GetPrivateProfileSectionA),
    K(CreateFileMappingA), K(MapViewOfFile), K(UnmapViewOfFile),
    {"KERNEL32", "FindResourceA", k_fail3}, {"KERNEL32", "LoadResource", k_fail2},
    {"KERNEL32", "LockResource", k_fail1}, {"KERNEL32", "SizeofResource", k_fail2},
    {"KERNEL32", "PurgeComm", k_fail2}, {"KERNEL32", "GetCommState", k_fail2},
    {"KERNEL32", "SetCommState", k_fail2}, {"KERNEL32", "SetCommTimeouts", k_fail2},
    {"KERNEL32", "EscapeCommFunction", k_fail2}, {"KERNEL32", "GetCommModemStatus", k_fail2},
    {"KERNEL32", "GetCommProperties", k_fail2},
    {NULL, NULL, NULL}
};
