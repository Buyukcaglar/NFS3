/* USER32 and the small DLLs. Grows as the game's startup path reaches each call. */
#include "plat.h"
#include "rt.h"

#define API(name) static void u_##name(Cpu *c)

void x86_rdtsc(Cpu *c) {
    uint64_t t = (uint64_t)plat_ticks_ms() * 200000u;   /* pretend 200 MHz */
    EAX = (uint32_t)t;
    EDX = (uint32_t)(t >> 32);
}

void x86_cpuid(Cpu *c) {
    switch (EAX) {
    case 0: EAX = 1; EBX = 0x756E6547; EDX = 0x49656E69; ECX = 0x6C65746E; break;      /* GenuineIntel */
    /* A modern CPU: the Modern Patch picks the default graphics settings from the class cpuid gives
     * (family, MMX/SSE/SSE2). A Pentium II with MMX only got every setting at its lowest. Family 6
     * model 15; FPU, TSC, CX8, CMOV, MMX, FXSR, SSE, SSE2; SSE3. */
    case 1: EAX = 0x000006F6; EBX = 0; ECX = 0x00000001; EDX = 0x07808111; break;
    default: EAX = EBX = ECX = EDX = 0; break;
    }
}

API(MessageBoxA) {
    rt_log("MessageBox [%s]: %s", ARG(2) ? gstr(ARG(2)) : "", ARG(1) ? gstr(ARG(1)) : "");
    rt_dump(c);
    if (rt_message_hook && ARG(1)) rt_message_hook(gstr(ARG(1)));
    RET(4, 1);
}
API(GetSystemMetrics) {
    uint32_t i = ARG(0);
    /* SM_NETWORK (63): bit 0 = a network is present. The TCP/IP driver probe (0x4f7830) tests it
     * before WSAStartup and socket; 0 left TCP/IP greyed out in Connect players (#13) */
    RET(1, i == 0 ? 1920 : i == 1 ? 1080 : i == 63 ? 1 : 0);
}
API(CharUpperA) {
    uint32_t p = ARG(0);
    if (p < 0x10000) { RET(1, (p >= 'a' && p <= 'z') ? p - 32 : p); }
    { uint8_t *s = X86_PTR(p); for (; *s; s++) if (*s >= 'a' && *s <= 'z') *s -= 32; }
    RET(1, p);
}
API(CharUpperBuffA) {
    uint32_t p = ARG(0), n = ARG(1), i;
    for (i = 0; i < n; i++) { uint8_t ch = LD8(p + i); if (ch >= 'a' && ch <= 'z') ST8(p + i, ch - 32); }
    RET(2, n);
}

/* fixed-result calls: no window system, registry or shell behind them */
#define FIXED(name, nargs, value) static void f_##name(Cpu *c) { API_TRACE(#name); RET(nargs, value); }
FIXED(timeBeginPeriod, 1, 0) FIXED(timeEndPeriod, 1, 0) FIXED(PlaySoundA, 3, 1)
FIXED(RegOpenKeyExA, 5, 2) FIXED(RegQueryValueExA, 6, 2) FIXED(RegCloseKey, 1, 0) FIXED(RegFlushKey, 1, 0)
FIXED(ShellExecuteA, 6, 33) FIXED(GetStockObject, 1, 0x200)
FIXED(SetWindowPos, 7, 1) FIXED(SetForegroundWindow, 1, 1) FIXED(GetDesktopWindow, 0, 0x10010)
FIXED(AdjustWindowRect, 3, 1) FIXED(ClientToScreen, 2, 1) FIXED(GetWindowLongA, 2, 0) FIXED(GetWindowDC, 1, 0x300)
FIXED(FindWindowA, 2, 0) FIXED(IsIconic, 1, 0)
FIXED(LoadIconA, 2, 0x400) FIXED(SetCursor, 1, 0) FIXED(ShowCursor, 1, 0) FIXED(SetCursorPos, 2, 1)
FIXED(SwapMouseButton, 1, 0) FIXED(SystemParametersInfoA, 4, 1) 
FIXED(GetKeyboardType, 1, 4) FIXED(keybd_event, 4, 0) FIXED(SetWindowsHookExA, 4, 0x500) FIXED(UnhookWindowsHookEx, 1, 1)
FIXED(CallNextHookEx, 4, 0) FIXED(DdeInitializeA, 4, 1) FIXED(DdeUninitialize, 1, 1)

/* A thread reading the clock is usually polling it in a wait loop: let the others run (the
 * scheduler is cooperative, Windows would preempt). */
static void f_timeGetTime(Cpu *c) { rt_yield(c); RET(0, rt_guest_ms()); }
static void f_timeGetDevCaps(Cpu *c) { ST32(ARG(0), 1); ST32(ARG(0) + 4, 1000000); RET(2, 0); }
static void f_GetDeviceCaps(Cpu *c) {
    uint32_t i = ARG(1);
    RET(2, i == 12 ? 32 : i == 8 ? 1920 : i == 10 ? 1080 : i == 14 ? 1 : 0);
}
static void f_CoCreateGuid(Cpu *c) {
    uint32_t i, p = ARG(0), t = plat_ticks_ms();
    for (i = 0; i < 16; i++) { t = t * 1664525u + 1013904223u; ST8(p + i, (uint8_t)(t >> 24)); }
    RET(1, 0);
}
static void f_SetActiveWindow(Cpu *c) { RET(1, ARG(0)); }
static void f_GetClientRect(Cpu *c) {
    uint32_t p = ARG(1);
    ST32(p, 0); ST32(p + 4, 0); ST32(p + 8, 1920); ST32(p + 12, 1080);
    RET(2, 1);
}

const HleEntry hle_user32[] = {
#define U(n) {"USER32", #n, u_##n}
    U(MessageBoxA), U(GetSystemMetrics), U(CharUpperA), U(CharUpperBuffA),
#define F(dll, n) {dll, #n, f_##n}
    F("USER32", SetWindowPos), F("USER32", SetForegroundWindow), F("USER32", GetDesktopWindow),
    F("USER32", AdjustWindowRect), F("USER32", ClientToScreen), F("USER32", GetWindowLongA), F("USER32", GetWindowDC),
    F("USER32", FindWindowA), F("USER32", IsIconic),
    F("USER32", LoadIconA), F("USER32", SetCursor), F("USER32", ShowCursor), F("USER32", SetCursorPos),
    F("USER32", SwapMouseButton), F("USER32", SystemParametersInfoA),
    F("USER32", GetKeyboardType), F("USER32", keybd_event),
    F("USER32", SetWindowsHookExA), F("USER32", UnhookWindowsHookEx), F("USER32", CallNextHookEx),
    F("USER32", DdeInitializeA), F("USER32", DdeUninitialize), F("USER32", SetActiveWindow), F("USER32", GetClientRect),
    {NULL, NULL, NULL}
};

const HleEntry hle_misc[] = {
    F("WINMM", timeGetTime), F("WINMM", timeBeginPeriod), F("WINMM", timeEndPeriod), F("WINMM", timeGetDevCaps), F("WINMM", PlaySoundA),
    F("ADVAPI32", RegOpenKeyExA), F("ADVAPI32", RegQueryValueExA), F("ADVAPI32", RegCloseKey), F("ADVAPI32", RegFlushKey),
    F("SHELL32", ShellExecuteA), F("GDI32", GetStockObject), F("GDI32", GetDeviceCaps), F("OLE32", CoCreateGuid),
    {NULL, NULL, NULL}
};
