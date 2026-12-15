/* PS Vita input: the built-in controls as the pad of input.h.
 *   left stick / D-pad   steer, menus          R  (R2)  gas      L (L2)  brake
 *   face buttons, Start, Select as on the PS3   rear touch, upper left / right  L1 / R1
 * The Vita has no analog triggers, so gas and brake are full or nothing. On a PlayStation TV with a
 * DUALSHOCK 3 or 4, that controller's motors take the game's force feedback (the handheld has
 * none). No keyboard, apart from the test key script: USER/keys.txt, read once and removed. */
#include <stdio.h>
#include <string.h>

#include <psp2/ctrl.h>
#include <psp2/ime_dialog.h>
#include <psp2/libime.h>
#include <psp2/touch.h>

#include "input.h"

static volatile int osk_state;           /* on-screen keyboard: 0 idle, 1 open */
#include "keyq.h"
#include "plat.h"
#include "rt.h"

#define KEYS_FILE "ux0:data/NFS3/USER/keys.txt"

static int g_init;
static uint32_t g_t0;
static int g_rumble_port;               /* 0: no controller with motors */

static void ensure_init(void) {
    FILE *f;
    if (g_init) return;
    g_init = 1;
    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG_WIDE);
    sceTouchSetSamplingState(SCE_TOUCH_PORT_BACK, SCE_TOUCH_SAMPLING_STATE_START);
    {
        SceCtrlPortInfo pi;
        int i;
        if (sceCtrlGetControllerPortInfo(&pi) >= 0)
            for (i = 1; i < 5; i++) if (pi.port[i] == SCE_CTRL_TYPE_DS3 || pi.port[i] == SCE_CTRL_TYPE_DS4) { g_rumble_port = i; break; }
        rt_log("input: %s", g_rumble_port ? "a controller with vibration motors" : "built-in controls (no vibration)");
    }
    g_t0 = rt_guest_ms();
    if ((f = fopen(KEYS_FILE, "r")) != NULL) {
        static char spec[8192];
        size_t n = fread(spec, 1, sizeof spec - 1, f);
        fclose(f);
        spec[n] = 0;
        remove(KEYS_FILE);
        keyq_script(spec);
    }
}

static int16_t stick(unsigned v) {
    int s = ((int)v - 128) * 256;       /* 0..255, 128 centre */
    return (int16_t)(s < -32768 ? -32768 : s > 32767 ? 32767 : s);
}

void input_poll(uint8_t keys[256], InputPad *pad) {
    SceCtrlData d;
    SceTouchData t;
    InputPad p;
    uint32_t b;
    ensure_init();
    keyq_script_run(rt_guest_ms() - g_t0);
    keyq_state(keys);
    memset(&p, 0, sizeof p);
    memset(&d, 0, sizeof d);
    if (x86_det) {                      /* deterministic mode: only the key script; a pad that nobody touches */
        p.connected = 1;
        *pad = p;
        keyq_pad(pad);
        return;
    }
    if (sceCtrlPeekBufferPositive(0, &d, 1) >= 0) {
        b = d.buttons;
        p.connected = 1;
        p.lx = stick(d.lx); p.ly = stick(d.ly);
        p.rx = stick(d.rx); p.ry = stick(d.ry);
#define B(bit, mask) if (b & (mask)) p.buttons |= 1u << (bit)
        B(PAD_CROSS, SCE_CTRL_CROSS); B(PAD_CIRCLE, SCE_CTRL_CIRCLE); B(PAD_SQUARE, SCE_CTRL_SQUARE); B(PAD_TRIANGLE, SCE_CTRL_TRIANGLE);
        B(PAD_L1, SCE_CTRL_L1); B(PAD_R1, SCE_CTRL_R1); B(PAD_L2, SCE_CTRL_LTRIGGER); B(PAD_R2, SCE_CTRL_RTRIGGER);
        B(PAD_SELECT, SCE_CTRL_SELECT); B(PAD_START, SCE_CTRL_START); B(PAD_L3, SCE_CTRL_L3); B(PAD_R3, SCE_CTRL_R3);
        B(PAD_UP, SCE_CTRL_UP); B(PAD_DOWN, SCE_CTRL_DOWN); B(PAD_LEFT, SCE_CTRL_LEFT); B(PAD_RIGHT, SCE_CTRL_RIGHT);
#undef B
        /* pedals: R gas, square brake (L is a game button: reset; see SLOT_BUTTON in dinput.c) */
        p.l2 = (b & SCE_CTRL_SQUARE) ? 255 : 0;
        p.r2 = (b & SCE_CTRL_RTRIGGER) ? 255 : 0;
    }
    memset(&t, 0, sizeof t);
    if (sceTouchPeek(SCE_TOUCH_PORT_BACK, &t, 1) >= 0) {
        unsigned i;
        for (i = 0; i < t.reportNum && i < SCE_TOUCH_MAX_REPORT; i++)
            if (t.report[i].y < 445)    /* upper half of the 1920x890 rear panel: where the fingers rest less */
                p.buttons |= 1u << (t.report[i].x < 960 ? PAD_L1 : PAD_R1);
    }
    {   /* the keyboard has the buttons, and after it closes they stay released until every one is let
         * go: the Cross that confirmed it must not also act on the menu behind */
        static int hold;
        if (osk_state) hold = 1;
        else if (hold && !p.buttons && p.l2 < 32 && p.r2 < 32) hold = 0;
        if (hold) { memset(&p, 0, sizeof p); p.connected = 1; }
    }
    *pad = p;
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
    static uint8_t sent[2];
    static uint32_t sent_t;
    static uint32_t n, t0;
    static float pl, ps;
    SceCtrlActuator a;
    uint8_t lg, sm;
    if (large > pl) pl = large;
    if (small > ps) ps = small;
    n++;
    if (plat_ticks_ms() - t0 >= 5000) {  /* the log shows whether the game drives the motors */
        if (pl > 0 || ps > 0) rt_log("rumble: %u updates, peak large %.2f small %.2f%s", n, (double)pl, (double)ps, g_rumble_port ? "" : " (no motors)");
        n = 0; pl = ps = 0; t0 = plat_ticks_ms();
    }
    if (!g_rumble_port) return;
    lg = (uint8_t)(large <= 0.02f ? 0 : large >= 1 ? 255 : 40 + large * 215);
    sm = small >= 0.4f ? 255 : 0;
    if (sent[0] == lg && sent[1] == sm && (!(lg | sm) || plat_ticks_ms() - sent_t < 500)) return;
    memset(&a, 0, sizeof a);
    a.large = lg; a.small = sm;
    if (sceCtrlSetActuator(g_rumble_port, &a) >= 0) { sent[0] = lg; sent[1] = sm; sent_t = plat_ticks_ms(); }
}

/* ---- on-screen keyboard (IME dialog) ------------------------------------------------------
 * The dialog draws itself into each displayed frame: gfx_vita.c calls sceCommonDialogUpdate in
 * its present while input_osk_running() says so. */
static SceWChar16 osk_title[64], osk_start[64], osk_out[64];

int input_osk_running(void) { return osk_state; }

static void to_utf16(SceWChar16 *d, const char *s, int n) {
    int i;
    for (i = 0; i < n - 1 && s[i]; i++) d[i] = (uint8_t)s[i];
    d[i] = 0;
}

int input_osk_open(const char *title, const char *text, int maxlen) {
    SceImeDialogParam p;
    int r;
    if (osk_state) return 0;
    if (maxlen > 63) maxlen = 63;
    to_utf16(osk_title, title, 64);
    to_utf16(osk_start, text, maxlen + 1);
    memset(osk_out, 0, sizeof osk_out);
    sceImeDialogParamInit(&p);
    p.supportedLanguages = SCE_IME_LANGUAGE_ENGLISH;
    p.languagesForced = SCE_TRUE;
    p.type = SCE_IME_TYPE_BASIC_LATIN;
    p.option = SCE_IME_OPTION_NO_ASSISTANCE;
    p.dialogMode = SCE_IME_DIALOG_DIALOG_MODE_WITH_CANCEL;
    p.textBoxMode = SCE_IME_DIALOG_TEXTBOX_MODE_DEFAULT;
    p.title = osk_title;
    p.maxTextLength = (SceUInt32)maxlen;
    p.initialText = osk_start;
    p.inputTextBuffer = osk_out;
    if ((r = sceImeDialogInit(&p)) < 0) { rt_log("osk: not opened (%08x)", (unsigned)r); return -1; }
    osk_state = 1;
    rt_log("osk: open");
    return 0;
}

void input_osk_close(void) {
    if (!osk_state) return;
    rt_log("osk: closed (the text field went away)");
    sceImeDialogTerm();
    osk_state = 0;
}

int input_osk_poll(char *out, int size) {
    SceImeDialogResult res;
    int i, k = 0, ok;
    if (!osk_state) return -1;
    if (sceImeDialogGetStatus() != SCE_COMMON_DIALOG_STATUS_FINISHED) return 0;
    memset(&res, 0, sizeof res);
    sceImeDialogGetResult(&res);
    sceImeDialogTerm();
    osk_state = 0;
    ok = res.button == SCE_IME_DIALOG_BUTTON_ENTER;
    if (!ok) { rt_log("osk: cancelled"); return -1; }
    for (i = 0; osk_out[i] && k < size - 1; i++)
        if (osk_out[i] >= 32 && osk_out[i] < 127) out[k++] = (char)osk_out[i];
    out[k] = 0;
    rt_log("osk: entered \"%s\"", out);
    return 1;
}

/* split screen is a PS3 extra: the Vita offers one pad */
int input_pads(void) { return 1; }
void input_poll_pad2(InputPad *pad) { memset(pad, 0, sizeof *pad); }
void input_split(int on) { (void)on; }
void input_rumble2(float large, float small) { (void)large; (void)small; }

/* no steering wheels on the Vita */
int input_wheel(void) { return 0; }
void input_wheel_fx(const WheelFx *fx) { (void)fx; }

/* no mouse here */
int input_mouse_pos(float *u, float *v) { (void)u; (void)v; return 0; }
int input_mouse_button(int *button, int *down) { (void)button; (void)down; return 0; }
int input_mouse_wheel(void) { return 0; }
