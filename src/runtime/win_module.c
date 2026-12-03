/* LoadLibraryA / GetModuleHandleA / GetProcAddress / FreeLibrary.
 *
 * System DLLs resolve to the runtime's replacement tables. The game's two plug-in DLLs are
 * replaced by native modules: the renderer ("thrash" driver, any DLL under drivers\) and the
 * sound back end (eacsnd.dll). Their exports are registered by the renderer and sound code with
 * rt_native_export(); anything not registered yet resolves to a stub that stops with its name. */
#include <ctype.h>
#include <stdlib.h>

#include "rt.h"

#define MOD_BASE 0x70000000u

enum { M_SYSTEM, M_THRASH, M_EACSND };

typedef struct Module { const char *name; int kind; } Module;

static const Module g_mods[] = {
    {"KERNEL32", M_SYSTEM}, {"USER32", M_SYSTEM}, {"GDI32", M_SYSTEM}, {"WINMM", M_SYSTEM},
    {"ADVAPI32", M_SYSTEM}, {"OLE32", M_SYSTEM}, {"SHELL32", M_SYSTEM}, {"WSOCK32", M_SYSTEM},
    {"DINPUT", M_SYSTEM}, {"THRASH", M_THRASH}, {"EACSND", M_EACSND},
};
#define NMODS (sizeof g_mods / sizeof g_mods[0])

static uint32_t mod_handle(int i) { return MOD_BASE + 0x10000u * (uint32_t)i; }

/* base name without directory and extension, upper case */
static void base_name(const char *path, char *out, size_t outsz) {
    const char *b = path, *p;
    size_t n = 0;
    for (p = path; *p; p++) if (*p == '\\' || *p == '/' || *p == ':') b = p + 1;
    while (b[n] && b[n] != '.' && n + 1 < outsz) { out[n] = (char)toupper((unsigned char)b[n]); n++; }
    out[n] = 0;
}

static int find_module(const char *path) {
    char b[64];
    size_t i;
    const char *p;
    int in_drivers = 0;
    base_name(path, b, sizeof b);
    for (p = path; *p; p++)
        if ((p == path || p[-1] == '\\' || p[-1] == '/') && !strncmp(p, "drivers", 7) && (p[7] == '\\' || p[7] == '/'))
            in_drivers = 1;
    if (in_drivers) return 9;                        /* a renderer driver: the native thrash module */
    for (i = 0; i < NMODS; i++) if (!strcmp(b, g_mods[i].name)) return (int)i;
    return -1;
}

/* ---- native exports ----------------------------------------------------------------- */
#define MAX_NATIVE 128
typedef struct Export { int kind; const char *name; X86Fn fn; } Export;
static Export g_exports[MAX_NATIVE];
static int g_nexports;

void rt_native_export(int thrash, const char *name, X86Fn fn) {
    if (g_nexports == MAX_NATIVE) rt_fatal(NULL, "native export table full");
    g_exports[g_nexports].kind = thrash ? M_THRASH : M_EACSND;
    g_exports[g_nexports].name = name;
    g_exports[g_nexports].fn = fn;
    g_nexports++;
}

/* stubs for exports nobody registered yet: each knows its slot (numbers are octal, 000..077) */
static const char *g_stub_names[64];
static int g_nstubs;
static void missing(Cpu *c, int i) { rt_fatal(c, "native module export %s is not implemented yet", g_stub_names[i]); }
#define N1(n) static void ns_##n(Cpu *c) { missing(c, n); }
#define N8(n) N1(n##0) N1(n##1) N1(n##2) N1(n##3) N1(n##4) N1(n##5) N1(n##6) N1(n##7)
N8(00) N8(01) N8(02) N8(03) N8(04) N8(05) N8(06) N8(07)
#define M1(n) ns_##n,
#define M8(n) M1(n##0) M1(n##1) M1(n##2) M1(n##3) M1(n##4) M1(n##5) M1(n##6) M1(n##7)
static const X86Fn g_stub_fns[64] = { M8(00) M8(01) M8(02) M8(03) M8(04) M8(05) M8(06) M8(07) };

static uint32_t native_proc(int kind, const char *name) {
    int i;
    for (i = 0; i < g_nexports; i++)
        if (g_exports[i].kind == kind && !strcmp(g_exports[i].name, name)) return rt_host_fn(g_exports[i].fn, name);
    for (i = 0; i < g_nstubs; i++)
        if (!strcmp(g_stub_names[i], name)) return rt_host_fn(g_stub_fns[i], name);
    if (g_nstubs == 64) return 0;
    g_stub_names[g_nstubs] = strdup(name);
    return rt_host_fn(g_stub_fns[g_nstubs++], name);
}

static uint32_t system_proc(const char *dll, const char *name) {
    const HleEntry *tables[] = { hle_sched, hle_user, hle_module, hle_dinput, hle_kernel32, hle_user32, hle_misc };
    size_t t;
    for (t = 0; t < sizeof tables / sizeof tables[0]; t++) {
        const HleEntry *e;
        for (e = tables[t]; e->name; e++)
            if (!strcmp(e->name, name) && !strcmp(e->dll, dll)) return rt_host_fn(e->fn, name);
    }
    return 0;
}

#define API(name) static void m_##name(Cpu *c)

API(LoadLibraryA) {
    const char *path = gstr(ARG(0));
    int i = find_module(path);
    API_TRACE("LoadLibraryA(%s) -> %s", path, i < 0 ? "not available" : g_mods[i].name);
    if (i < 0) { rt_last_error(126); RET(1, 0); }
    RET(1, mod_handle(i));
}
API(GetModuleHandleA) {
    uint32_t name = ARG(0);
    int i;
    if (!name) RET(1, g_module->base);
    i = find_module(gstr(name));
    API_TRACE("GetModuleHandleA(%s) -> %s", gstr(name), i < 0 ? "not loaded" : g_mods[i].name);
    if (i < 0) { rt_last_error(126); RET(1, 0); }
    RET(1, mod_handle(i));
}
API(FreeLibrary) { RET(1, 1); }
API(GetProcAddress) {
    uint32_t h = ARG(0), pname = ARG(1), r = 0;
    uint32_t i = (h - MOD_BASE) / 0x10000u;
    char name[128];
    if (pname < 0x10000) snprintf(name, sizeof name, "#%u", pname);
    else snprintf(name, sizeof name, "%s", gstr(pname));
    if (h >= MOD_BASE && i < NMODS && !((h - MOD_BASE) & 0xFFFF)) {
        if (g_mods[i].kind == M_SYSTEM) r = system_proc(g_mods[i].name, name);
        else r = native_proc(g_mods[i].kind, name);
    }
    API_TRACE("GetProcAddress(%x, %s) -> %08x", h, name, r);
    if (!r) rt_last_error(127);
    RET(2, r);
}

const HleEntry hle_module[] = {
    {"KERNEL32", "LoadLibraryA", m_LoadLibraryA}, {"KERNEL32", "GetModuleHandleA", m_GetModuleHandleA},
    {"KERNEL32", "FreeLibrary", m_FreeLibrary}, {"KERNEL32", "GetProcAddress", m_GetProcAddress},
    {NULL, NULL, NULL}
};
