/* USER32 windows, window procedures and message queues, and wsprintfA.
 * There is no window system behind this: a window is a record holding its procedure and owner
 * thread, so that the game's message-driven code paths run as they do on Windows. */
#include <stdlib.h>

#include "plat.h"
#include "rt.h"

#define API(name) static void w_##name(Cpu *c)

#define WM_CREATE 0x0001
#define WM_DESTROY 0x0002
#define WM_ACTIVATE 0x0006
#define WM_SETFOCUS 0x0007
#define WM_QUIT 0x0012
#define WM_SHOWWINDOW 0x0018
#define WM_ACTIVATEAPP 0x001C

int rt_post(uint32_t tid, uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp);
int rt_get_message(Cpu *c, uint32_t ms, uint32_t *out5);

/* ---- classes and windows ---------------------------------------------------------- */
#define MAX_CLASSES 16
#define MAX_WINDOWS 32
#define HWND_BASE 0x00010020u

typedef struct WClass { char name[64]; uint32_t proc; } WClass;
typedef struct Wnd { int used, shown; uint32_t proc, tid, x, y, w, h, style; } Wnd;

static WClass g_classes[MAX_CLASSES];
static int g_nclasses;
static Wnd g_wnds[MAX_WINDOWS];

static Wnd *wnd(uint32_t h) {
    uint32_t i = (h - HWND_BASE) / 4u;
    if (h < HWND_BASE || (h & 3) || i >= MAX_WINDOWS || !g_wnds[i].used) return NULL;
    return &g_wnds[i];
}

static uint32_t send(Cpu *c, uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp) {
    Wnd *w = wnd(hwnd);
    if (!w || !w->proc) return 0;
    rt_call(c, w->proc, 4, hwnd, msg, wp, lp);
    return EAX;
}

API(RegisterClassA) {
    uint32_t wc = ARG(0);
    WClass *k;
    if (g_nclasses == MAX_CLASSES) RET(1, 0);
    k = &g_classes[g_nclasses++];
    k->proc = LD32(wc + 4);
    snprintf(k->name, sizeof k->name, "%s", LD32(wc + 36) < 0x10000 ? "#atom" : gstr(LD32(wc + 36)));
    API_TRACE("RegisterClassA(%s, proc %08x)", k->name, k->proc);
    RET(1, 0xC000u + (uint32_t)g_nclasses);
}

API(CreateWindowExA) {
    uint32_t ex = ARG(0), cls = ARG(1), name = ARG(2), style = ARG(3);
    uint32_t cs, i, hwnd;
    const char *cname = cls < 0x10000 ? "" : gstr(cls);
    WClass *k = NULL;
    Wnd *w;
    int j;
    for (j = 0; j < g_nclasses; j++)
        if (cls < 0x10000 ? cls == 0xC001u + (uint32_t)j : !strcmp(g_classes[j].name, cname)) k = &g_classes[j];
    for (i = 0; i < MAX_WINDOWS && g_wnds[i].used; i++) {}
    if (i == MAX_WINDOWS) RET(12, 0);
    w = &g_wnds[i];
    memset(w, 0, sizeof *w);
    w->used = 1;
    w->proc = k ? k->proc : 0;
    w->tid = c->thread_id;
    w->x = ARG(4); w->y = ARG(5); w->w = ARG(6); w->h = ARG(7);
    w->style = style;
    hwnd = HWND_BASE + 4u * i;
    API_TRACE("CreateWindowExA(class %s, '%s', %ux%u) -> %x", cname, name ? gstr(name) : "", w->w, w->h, hwnd);
    cs = galloc(48);                    /* CREATESTRUCTA for WM_CREATE */
    ST32(cs, ARG(11)); ST32(cs + 4, ARG(10)); ST32(cs + 8, ARG(9)); ST32(cs + 12, ARG(8));
    ST32(cs + 16, ARG(7)); ST32(cs + 20, ARG(6)); ST32(cs + 24, ARG(5)); ST32(cs + 28, ARG(4));
    ST32(cs + 32, style); ST32(cs + 36, name); ST32(cs + 40, cls); ST32(cs + 44, ex);
    if (send(c, hwnd, WM_CREATE, 0, cs) == 0xFFFFFFFFu) { gfree(cs); w->used = 0; RET(12, 0); }
    gfree(cs);
    RET(12, hwnd);
}

API(ShowWindow) {
    /* first show: the window becomes the active, focused window of the active application */
    uint32_t hwnd = ARG(0), cmd = ARG(1);
    Wnd *w = wnd(hwnd);
    int was = w ? w->shown : 0;
    API_TRACE("ShowWindow(%x, %u)", hwnd, cmd);
    if (w && cmd && !w->shown) {
        w->shown = 1;
        send(c, hwnd, WM_SHOWWINDOW, 1, 0);
        send(c, hwnd, WM_ACTIVATEAPP, 1, 0);
        send(c, hwnd, WM_ACTIVATE, 1, 0);
        send(c, hwnd, WM_SETFOCUS, 0, 0);
    }
    RET(2, was);
}

API(DestroyWindow) {
    uint32_t hwnd = ARG(0);
    Wnd *w = wnd(hwnd);
    API_TRACE("DestroyWindow(%x)", hwnd);
    if (!w) RET(1, 0);
    send(c, hwnd, WM_DESTROY, 0, 0);
    w->used = 0;
    RET(1, 1);
}

API(DefWindowProcA) { RET(4, 0); }

/* ---- messages --------------------------------------------------------------------- */
/* virtual-key code of a DirectInput key code (US layout), 0 = none */
static uint32_t vk_of(uint8_t d) {
    static const char row1[] = "1234567890", rowq[] = "QWERTYUIOP", rowa[] = "ASDFGHJKL", rowz[] = "ZXCVBNM";
    switch (d) {
    case 0x01: return 0x1B; case 0x0E: return 0x08; case 0x0F: return 0x09; case 0x1C: return 0x0D;
    case 0x9C: return 0x0D; case 0x1D: case 0x9D: return 0x11; case 0x2A: case 0x36: return 0x10;
    case 0x38: case 0xB8: return 0x12; case 0x39: return 0x20; case 0xC8: return 0x26; case 0xD0: return 0x28;
    case 0xCB: return 0x25; case 0xCD: return 0x27; case 0xC9: return 0x21; case 0xD1: return 0x22;
    case 0xC7: return 0x24; case 0xCF: return 0x23; case 0xD2: return 0x2D; case 0xD3: return 0x2E;
    case 0xC5: return 0x13;
    /* punctuation (VK_OEM_*, #18: the '.' of an IP address) and the number pad (Num Lock on). The
     * pad's digits go as the digit keys: the game's text fields take '0'-'9' and not VK_NUMPAD0-9 */
    case 0x0C: return 0xBD; case 0x0D: return 0xBB; case 0x1A: return 0xDB; case 0x1B: return 0xDD;
    case 0x27: return 0xBA; case 0x28: return 0xDE; case 0x29: return 0xC0; case 0x2B: return 0xDC;
    case 0x33: return 0xBC; case 0x34: return 0xBE; case 0x35: return 0xBF;
    case 0x37: return 0x6A; case 0x4A: return 0x6D; case 0x4E: return 0x6B; case 0x53: return 0x6E; case 0xB5: return 0x6F;
    case 0x52: return '0'; case 0x4F: return '1'; case 0x50: return '2'; case 0x51: return '3';
    case 0x4B: return '4'; case 0x4C: return '5'; case 0x4D: return '6';
    case 0x47: return '7'; case 0x48: return '8'; case 0x49: return '9';
    }
    if (d >= 0x02 && d <= 0x0B) return (uint32_t)row1[d - 0x02];
    if (d >= 0x10 && d <= 0x19) return (uint32_t)rowq[d - 0x10];
    if (d >= 0x1E && d <= 0x26) return (uint32_t)rowa[d - 0x1E];
    if (d >= 0x2C && d <= 0x32) return (uint32_t)rowz[d - 0x2C];
    if (d >= 0x3B && d <= 0x44) return 0x70u + (d - 0x3Bu);
    if (d == 0x57 || d == 0x58) return 0x7Au + (d - 0x57u);
    return 0;
}

static uint8_t g_vk_down[256];          /* key state as the posted messages have it */

void win_post_key(uint8_t dik, int down) {
    uint32_t vk = vk_of(dik), lp = 1u | (uint32_t)(dik & 0x7F) << 16 | (dik & 0x80 ? 1u << 24 : 0) | (down ? 0 : 0xC0000000u);
    int i;
    if (!vk) return;
    g_vk_down[vk] = (uint8_t)down;
    for (i = 0; i < MAX_WINDOWS; i++)
        if (g_wnds[i].used) { rt_post(g_wnds[i].tid, HWND_BASE + 4u * (uint32_t)i, down ? 0x0100u : 0x0101u, vk, lp); return; }
}

/* a typed character (WM_CHAR) to the game window: text from the consoles' on-screen keyboard */
void win_post_char(uint32_t ch) {
    int i;
    for (i = 0; i < MAX_WINDOWS; i++)
        if (g_wnds[i].used) { rt_post(g_wnds[i].tid, HWND_BASE + 4u * (uint32_t)i, 0x0102u, ch, 1u); return; }
}

API(GetMessageA) {
    uint32_t pmsg = ARG(0), m[5];
    rt_get_message(c, 0xFFFFFFFFu, m);
    ST32(pmsg, m[0]); ST32(pmsg + 4, m[1]); ST32(pmsg + 8, m[2]); ST32(pmsg + 12, m[3]);
    ST32(pmsg + 16, m[4]); ST32(pmsg + 20, 0); ST32(pmsg + 24, 0);
    RET(4, m[1] != WM_QUIT);
}

/* WM_KEYDOWN of a character key also posts WM_CHAR, as Windows does */
API(TranslateMessage) {
    uint32_t pmsg = ARG(0), vk = LD32(pmsg + 8), ch = 0;
    if (LD32(pmsg + 4) != 0x0100u) RET(1, 0);
    if (vk == 0x0D || vk == 0x1B || vk == 0x08 || vk == 0x09 || vk == 0x20 || (vk >= '0' && vk <= '9')) ch = vk;
    else if (vk >= 'A' && vk <= 'Z') ch = g_vk_down[0x10] ? vk : vk + 32;
    else if (vk >= 0x6A && vk <= 0x6F) ch = (uint32_t)"*+,-./"[vk - 0x6A];
    else {                              /* punctuation, US layout: unshifted, shifted */
        static const struct { uint8_t vk; char c, s; } oem[] = {
            {0xBA, ';', ':'}, {0xBB, '=', '+'}, {0xBC, ',', '<'}, {0xBD, '-', '_'}, {0xBE, '.', '>'},
            {0xBF, '/', '?'}, {0xC0, '`', '~'}, {0xDB, '[', '{'}, {0xDC, '\\', '|'}, {0xDD, ']', '}'},
            {0xDE, '\'', '"'},
        };
        size_t k;
        for (k = 0; k < sizeof oem / sizeof oem[0]; k++)
            if (oem[k].vk == vk) ch = (uint8_t)(g_vk_down[0x10] ? oem[k].s : oem[k].c);
    }
    if (!ch) RET(1, 0);
    rt_post(c->thread_id, LD32(pmsg), 0x0102u, ch, LD32(pmsg + 12));
    RET(1, 1);
}

API(GetKeyState) { RET(1, g_vk_down[ARG(0) & 255] ? 0xFFFF8000u : 0); }
API(GetAsyncKeyState) { RET(1, g_vk_down[ARG(0) & 255] ? 0x8000u : 0); }

API(DispatchMessageA) {
    uint32_t pmsg = ARG(0), r = send(c, LD32(pmsg), LD32(pmsg + 4), LD32(pmsg + 8), LD32(pmsg + 12));
    RET(1, r);
}

static int post(Cpu *c, uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp) {
    Wnd *w;
    if (!hwnd) return rt_post(c->thread_id, 0, msg, wp, lp);
    if (hwnd == 0xFFFFu) {
        int i, n = 0;
        for (i = 0; i < MAX_WINDOWS; i++)
            if (g_wnds[i].used) n += rt_post(g_wnds[i].tid, HWND_BASE + 4u * (uint32_t)i, msg, wp, lp);
        return n > 0;
    }
    w = wnd(hwnd);
    return w ? rt_post(w->tid, hwnd, msg, wp, lp) : 0;
}

API(PostMessageA) {
    API_TRACE("PostMessageA(%x, %04x, %x, %x)", ARG(0), ARG(1), ARG(2), ARG(3));
    RET(4, post(c, ARG(0), ARG(1), ARG(2), ARG(3)));
}
API(PostThreadMessageA) {
    API_TRACE("PostThreadMessageA(%x, %04x, %x, %x)", ARG(0), ARG(1), ARG(2), ARG(3));
    RET(4, rt_post(ARG(0), 0, ARG(1), ARG(2), ARG(3)));
}
API(PostQuitMessage) {
    API_TRACE("PostQuitMessage(%u)", ARG(0));
    rt_post(c->thread_id, 0, WM_QUIT, ARG(0), 0);
    RET(1, 0);
}
API(SendNotifyMessageA) {
    uint32_t hwnd = ARG(0), msg = ARG(1), wp = ARG(2), lp = ARG(3);
    Wnd *w = wnd(hwnd);
    if (w && w->tid == c->thread_id) { send(c, hwnd, msg, wp, lp); RET(4, 1); }
    RET(4, post(c, hwnd, msg, wp, lp));
}

API(BeginPaint) { memset(X86_PTR(ARG(1)), 0, 64); ST32(ARG(1), 0x300); RET(2, 0x300); }
API(EndPaint) { RET(2, 1); }

/* DDE: no other application to talk to */
API(DdeConnect) { RET(4, 0); }
API(DdeClientTransaction) { RET(8, 0); }
API(DdeCreateStringHandleA) { RET(3, 1); }
API(DdeGetLastError) { RET(1, 0); }
API(DdeQueryStringA) { if (ARG(2) && ARG(3)) ST8(ARG(2), 0); RET(5, 0); }

/* ---- wsprintfA (cdecl): integers, characters and strings, no floating point -------- */
API(wsprintfA) {
    uint32_t out = ARG(0), argp = ESP + 12, n = 0;
    const char *f = gstr(ARG(1));
    char buf[1100];
    while (*f && n < 1024) {
        char spec[16], tmp[300];
        int k = 0, len;
        if (*f != '%') { buf[n++] = *f++; continue; }
        spec[k++] = *f++;
        if (*f == '%') { buf[n++] = '%'; f++; continue; }
        while (*f && strchr("-#0 +", *f) && k < 8) spec[k++] = *f++;
        while (*f >= '0' && *f <= '9' && k < 10) spec[k++] = *f++;
        if (*f == '.') { spec[k++] = *f++; while (*f >= '0' && *f <= '9' && k < 13) spec[k++] = *f++; }
        while (*f == 'l' || *f == 'h') f++;
        if (!*f) break;
        spec[k++] = *f;
        spec[k] = 0;
        switch (*f++) {
        case 'd': case 'i': len = snprintf(tmp, sizeof tmp, spec, (int)LD32(argp)); argp += 4; break;
        case 'u': case 'x': case 'X': len = snprintf(tmp, sizeof tmp, spec, (unsigned)LD32(argp)); argp += 4; break;
        case 'c': len = snprintf(tmp, sizeof tmp, spec, (int)(uint8_t)LD32(argp)); argp += 4; break;
        case 's': {
            uint32_t s = LD32(argp);
            argp += 4;
            len = snprintf(tmp, sizeof tmp, spec, s ? gstr(s) : "(null)");
            break;
        }
        default: len = 0; break;
        }
        if (len < 0) len = 0;
        if (len > (int)sizeof tmp - 1) len = (int)sizeof tmp - 1;
        if (n + (uint32_t)len > 1024) len = (int)(1024 - n);
        memcpy(buf + n, tmp, (size_t)len);
        n += (uint32_t)len;
    }
    memcpy(X86_PTR(out), buf, n);
    ST8(out + n, 0);
    RET_CDECL(n);
}

const HleEntry hle_user[] = {
#define W(n) {"USER32", #n, w_##n}
    W(RegisterClassA), W(CreateWindowExA), W(ShowWindow), W(DestroyWindow), W(DefWindowProcA),
    W(GetMessageA), W(TranslateMessage), W(DispatchMessageA), W(PostMessageA), W(PostThreadMessageA),
    W(PostQuitMessage), W(SendNotifyMessageA), W(GetKeyState), W(GetAsyncKeyState), W(BeginPaint), W(EndPaint),
    W(DdeConnect), W(DdeClientTransaction), W(DdeCreateStringHandleA), W(DdeGetLastError), W(DdeQueryStringA),
    W(wsprintfA),
    {NULL, NULL, NULL}
};
