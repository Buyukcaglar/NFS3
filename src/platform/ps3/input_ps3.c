/* PS3 input: every connected controller, merged (so the pad works whatever slot it is in, e.g.
 * slot 2 when a webMAN virtual pad holds slot 1), with pressure-sensitive L2/R2 as analog triggers,
 * and its two rumble motors (DualShock 3) for the game's force feedback. Split screen: the second
 * connected controller is player 2's (input_poll_pad2); while the game uses player 2's joystick it
 * is left out of the merge. A Logitech wheel on USB (wheel_ps3.c) adds to player 1's pad: steering,
 * pedals, buttons, and real forces instead of rumble. No keyboard, apart from
 * the test key script: USER/keys.txt, read once at start-up and removed (keyq.h; times count from
 * the first poll). */
#include <io/pad.h>
#include <sys/memory.h>
#include <sysutil/osk.h>
#include <sysutil/sysutil.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <unistd.h>

#include "input.h"
#include "keyq.h"
#include "plat.h"
#include "rt.h"
#include "wheel_ps3.h"

#define KEYS_FILE "/dev_hdd0/game/NFS300001/USRDIR/USER/keys.txt"
static uint32_t g_t0;

static int g_init;
static u8 g_seen[MAX_PADS], g_pressure[MAX_PADS];
static InputPad g_pad[MAX_PADS];       /* last state of each slot (a read with len 0 means no change) */
static int g_npads;
static int g_split;                      /* the second pad is player 2's alone */
static volatile int osk_state;           /* on-screen keyboard: 0 idle, 1 open, 2 entered, 3 cancelled */

static void ensure_init(void) {
    FILE *f;
    if (g_init) return;
    ioPadInit(7);
    g_init = 1;
    {   /* the pads show up a moment after ioPadInit; the game enumerates its joystick (and with it
         * force feedback) only once, at start-up, so wait for one briefly */
        padInfo info;
        uint32_t t = plat_ticks_ms();
        int i, any = 0;
        while (!any && plat_ticks_ms() - t < 1000) {
            if (ioPadGetInfo(&info) == 0)
                for (i = 0; i < MAX_PADS; i++) if (info.status[i]) any = 1;
            if (!any) usleep(20000);
        }
        rt_log("input: %s after %u ms", any ? "pad connected" : "no pad", plat_ticks_ms() - t);
    }
    g_t0 = rt_guest_ms();
    if (!x86_det) wheel_init();         /* deterministic mode: the key script alone */
    if ((f = fopen(KEYS_FILE, "r")) != NULL) {
        static char spec[8192];
        size_t n = fread(spec, 1, sizeof spec - 1, f);
        fclose(f);
        spec[n] = 0;
        sysLv2FsUnlink(KEYS_FILE);       /* newlib unlink() does nothing here */
        keyq_script(spec);
    }
}

/* the slot of the second connected controller, -1 when there is none */
static int second_slot(void) {
    int i, n = 0;
    for (i = 0; i < MAX_PADS; i++) if (g_pad[i].connected && ++n == 2) return i;
    return -1;
}

static int16_t stick(unsigned v) {
    int s = ((int)v - 128) * 256;       /* 0..255, 128 centre */
    return (int16_t)(s < -32768 ? -32768 : s > 32767 ? 32767 : s);
}

void input_poll(uint8_t keys[256], InputPad *pad) {
    padInfo info;
    padData d;
    int i;
    ensure_init();
    keyq_script_run(rt_guest_ms() - g_t0);
    keyq_state(keys);
    if (x86_det) {                      /* deterministic mode: only the key script; a pad that nobody touches */
        memset(pad, 0, sizeof *pad);
        pad->connected = 1;
        keyq_pad(pad);
        return;
    }
    if (ioPadGetInfo(&info) == 0) {
        g_npads = 0;
        for (i = 0; i < MAX_PADS; i++) {
            if (!info.status[i]) { g_seen[i] = 0; memset(&g_pad[i], 0, sizeof g_pad[i]); continue; }
            g_npads++;
            if (!g_seen[i]) {
                g_seen[i] = 1;
                g_pressure[i] = ioPadSetPressMode((u32)i, 1) == 0;
                rt_log("input: pad in slot %d", i + 1);
            }
            memset(&d, 0, sizeof d);
            if (ioPadGetData((u32)i, &d) == 0 && d.len > 0) {
                InputPad p;
                memset(&p, 0, sizeof p);
                p.connected = 1;
                p.lx = stick(d.ANA_L_H); p.ly = stick(d.ANA_L_V);
                p.rx = stick(d.ANA_R_H); p.ry = stick(d.ANA_R_V);
#define B(bit, field) if (d.field) p.buttons |= 1u << (bit)
                B(PAD_CROSS, BTN_CROSS); B(PAD_CIRCLE, BTN_CIRCLE); B(PAD_SQUARE, BTN_SQUARE); B(PAD_TRIANGLE, BTN_TRIANGLE);
                B(PAD_L1, BTN_L1); B(PAD_R1, BTN_R1); B(PAD_L2, BTN_L2); B(PAD_R2, BTN_R2);
                B(PAD_SELECT, BTN_SELECT); B(PAD_START, BTN_START); B(PAD_L3, BTN_L3); B(PAD_R3, BTN_R3);
                B(PAD_UP, BTN_UP); B(PAD_DOWN, BTN_DOWN); B(PAD_LEFT, BTN_LEFT); B(PAD_RIGHT, BTN_RIGHT);
#undef B
                if (g_pressure[i] && d.len >= 20) { p.l2 = (uint8_t)d.PRE_L2; p.r2 = (uint8_t)d.PRE_R2; }
                else { p.l2 = d.BTN_L2 ? 255 : 0; p.r2 = d.BTN_R2 ? 255 : 0; }
                g_pad[i] = p;
            }
        }
    }
    {   /* merge: buttons of every pad, triggers at the highest, each stick from the pad that moves it most */
        InputPad m;
        int skip = g_split ? second_slot() : -1;
        memset(&m, 0, sizeof m);
        for (i = 0; i < MAX_PADS; i++) {
            const InputPad *q = &g_pad[i];
            if (!q->connected || i == skip) continue;
            m.connected = 1;
            m.buttons |= q->buttons;
            if (q->l2 > m.l2) m.l2 = q->l2;
            if (q->r2 > m.r2) m.r2 = q->r2;
            if (abs(q->lx) + abs(q->ly) > abs(m.lx) + abs(m.ly)) { m.lx = q->lx; m.ly = q->ly; }
            if (abs(q->rx) + abs(q->ry) > abs(m.rx) + abs(m.ry)) { m.rx = q->rx; m.ry = q->ry; }
        }
        {   /* the wheel: steering where it turns further than the stick is pushed, the pedals where they
             * press further than the triggers; the paddles shift (triangle up, square down as on the pad),
             * its L2 / R2 buttons are L1 / R1 (horn, reset), the rest as the pad's */
            wheel_input wh;
            if (wheel_poll(&wh)) {
                int sx = wh.steer * 32767 / 1000;
                uint8_t gas = (uint8_t)(wh.gas * 255.0f + 0.5f), brk = (uint8_t)(wh.brake * 255.0f + 0.5f);
                m.connected = 1;
                if (abs(sx) > abs(m.lx)) m.lx = (int16_t)sx;
                if (gas > m.r2) m.r2 = gas;
                if (brk > m.l2) m.l2 = brk;
#define W(f, bit) if (wh.f) m.buttons |= 1u << (bit)
                W(cross, PAD_CROSS); W(circle, PAD_CIRCLE); W(square, PAD_SQUARE); W(triangle, PAD_TRIANGLE);
                W(r1, PAD_TRIANGLE); W(l1, PAD_SQUARE); W(l2, PAD_L1); W(r2, PAD_R1);
                W(select, PAD_SELECT); W(start, PAD_START); W(l3, PAD_L3); W(r3, PAD_R3);
                W(up, PAD_UP); W(down, PAD_DOWN); W(left, PAD_LEFT); W(right, PAD_RIGHT);
#undef W
            }
        }
        {   /* the keyboard has the pad, and after it closes the pad stays released until every button is
             * let go: the Cross that confirmed it must not also act on the menu behind */
            static int hold;
            if (osk_state == 1) hold = 1;
            else if (hold && !m.buttons && m.l2 < 32 && m.r2 < 32) hold = 0;
            if (hold) { memset(&m, 0, sizeof m); m.connected = 1; }
        }
        *pad = m;
    }
    keyq_pad(pad);
}

int input_key_event(uint8_t *dik, int *down) {
    ensure_init();
    keyq_script_run(rt_guest_ms() - g_t0);
    return keyq_event(dik, down);
}

int input_key_msg(uint8_t *dik, int *down) {
    ensure_init();
    keyq_script_run(rt_guest_ms() - g_t0);
    return keyq_msg(dik, down);
}

void input_rumble(float large, float small) {
    static uint32_t n, t0;
    static float pl, ps;
    padActParam a;
    int i;
    if (large > pl) pl = large;
    if (small > ps) ps = small;
    n++;
    if (plat_ticks_ms() - t0 >= 5000) {  /* the log shows whether the game drives the motors */
        if (pl > 0 || ps > 0) rt_log("rumble: %u updates, peak large %.2f small %.2f%s", n, (double)pl, (double)ps, g_npads ? "" : " (no pad)");
        n = 0; pl = ps = 0; t0 = plat_ticks_ms();
    }
    if (!g_npads) return;
    memset(&a, 0, sizeof a);
    a.large_motor = (u8)(large <= 0 ? 0 : large >= 1 ? 255 : 30 + large * 225);   /* below ~30 the motor does not turn */
    a.small_motor = small > 0.25f ? 1 : 0;   /* the small motor is on/off only */
    {
        int skip = g_split ? second_slot() : -1;
        for (i = 0; i < MAX_PADS; i++) if (g_seen[i] && i != skip) { rt_waiting = "a controller's motors"; ioPadSetActDirect((u32)i, &a); rt_waiting = NULL; }   /* every pad (a virtual one ignores it) */
    }
}

int input_pads(void) { return 2; }      /* player 2's pad is usually connected later */

void input_poll_pad2(InputPad *pad) {
    int s = second_slot();
    if (s >= 0) *pad = g_pad[s]; else memset(pad, 0, sizeof *pad);
    keyq_pad2(pad);
}

void input_split(int on) {
    if (on != g_split) rt_log("input: split screen %s", on ? "on: the second pad is player 2's" : "off");
    g_split = on;
}

void input_rumble2(float large, float small) {
    padActParam a;
    int s = second_slot();
    if (s < 0 || !g_split) return;
    memset(&a, 0, sizeof a);
    a.large_motor = (u8)(large <= 0 ? 0 : large >= 1 ? 255 : 30 + large * 225);
    a.small_motor = small > 0.25f ? 1 : 0;
    rt_waiting = "the second controller's motors";
    ioPadSetActDirect((u32)s, &a);
    rt_waiting = NULL;
}

/* ---- on-screen keyboard (system OSK) ---------------------------------------------------
 * Opened from the game thread; the system reports through the sysutil callback, which only runs
 * on the primary thread (main_ps3.c forwards OSK events to input_osk_event). The text buffers are
 * static: the system needs 32-bit addresses. */
static sys_mem_container_t osk_mem;
static uint16_t osk_title[64], osk_start[64], osk_out[64];
static oskInputFieldInfo osk_field;
static oskParam osk_param;
static oskCallbackReturnParam osk_ret;

static void to_utf16(uint16_t *d, const char *s, int n) {
    int i;
    for (i = 0; i < n - 1 && s[i]; i++) d[i] = (uint8_t)s[i];
    d[i] = 0;
}

int input_osk_open(const char *title, const char *text, int maxlen) {
    s32 r;
    if (osk_state == 1) return 0;
    if (maxlen > 63) maxlen = 63;
    to_utf16(osk_title, title, 64);
    to_utf16(osk_start, text, maxlen + 1);
    memset(osk_out, 0, sizeof osk_out);
    osk_field.message = osk_title;
    osk_field.startText = osk_start;
    osk_field.maxLength = maxlen;
    memset(&osk_param, 0, sizeof osk_param);
    osk_param.allowedPanels = OSK_PANEL_TYPE_ALPHABET | OSK_PANEL_TYPE_NUMERAL;
    osk_param.firstViewPanel = OSK_PANEL_TYPE_ALPHABET;
    osk_param.prohibitFlags = OSK_PROHIBIT_RETURN;
    osk_ret.res = OSK_OK;
    osk_ret.len = maxlen;
    osk_ret.str = osk_out;
    if ((r = sysMemContainerCreate(&osk_mem, 4u * 1024u * 1024u)) != 0) { rt_log("osk: no memory container (%08x)", (unsigned)r); return -1; }
    oskSetInitialInputDevice(OSK_DEVICE_PAD);
    oskSetKeyLayoutOption(OSK_FULLKEY_PANEL);
    oskSetLayoutMode(OSK_LAYOUTMODE_HORIZONTAL_ALIGN_CENTER | OSK_LAYOUTMODE_VERTICAL_ALIGN_CENTER);
    osk_state = 1;
    if ((r = oskLoadAsync(osk_mem, &osk_param, &osk_field)) != 0) {
        rt_log("osk: not opened (%08x)", (unsigned)r);
        sysMemContainerDestroy(osk_mem);
        osk_state = 0;
        return -1;
    }
    rt_log("osk: open");
    return 0;
}

/* main_ps3.c: sysutil events, on the primary thread */
void input_osk_event(u64 status) {
    if (status == SYSUTIL_OSK_INPUT_CANCELED) { oskAbort(); osk_ret.res = OSK_CANCELED; oskUnloadAsync(&osk_ret); }
    else if (status == SYSUTIL_OSK_DONE) oskUnloadAsync(&osk_ret);
    else if (status == SYSUTIL_OSK_UNLOADED && osk_state == 1) {
        sysMemContainerDestroy(osk_mem);
        osk_state = osk_ret.res == OSK_OK ? 2 : 3;
    }
}

void input_osk_close(void) {
    if (osk_state != 1) return;
    rt_log("osk: closed (the text field went away)");
    oskAbort();                         /* the sysutil events then unload it (input_osk_event) */
}

int input_osk_poll(char *out, int size) {
    int i, k = 0;
    if (osk_state == 1) return 0;
    if (osk_state == 0) return -1;
    if (osk_state == 3) { osk_state = 0; rt_log("osk: cancelled"); return -1; }
    for (i = 0; osk_out[i] && k < size - 1; i++)
        if (osk_out[i] >= 32 && osk_out[i] < 127) out[k++] = (char)osk_out[i];
    out[k] = 0;
    osk_state = 0;
    rt_log("osk: entered \"%s\"", out);
    return 1;
}

/* no mouse here */
int input_mouse_pos(float *u, float *v) { (void)u; (void)v; return 0; }
int input_mouse_button(int *button, int *down) { (void)button; (void)down; return 0; }
int input_mouse_wheel(void) { return 0; }
