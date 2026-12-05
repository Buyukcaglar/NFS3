/* Keyboard state, key queues and the test key script (keyq.h). */
#include <stdlib.h>
#include <string.h>

#include "keyq.h"
#include "rt.h"
#include "autopilot.h"

typedef struct { uint8_t dik, down; } Ev;
typedef struct { Ev q[256]; unsigned head, len; } Queue;
typedef struct { uint32_t at; uint16_t dik; uint8_t down; } Step;

static uint8_t g_keys[256];
static Queue g_events, g_msgs;
static Step g_script[512];
static int g_nscript, g_next;
static int g_pad_used;                  /* the script works the pad */
static uint32_t g_pad_buttons, g_pad_axes;   /* held buttons (1 << PAD_*), held axis codes (1 << (code - 0x200)) */
static int g_pad2_used;                 /* the script works a second pad (codes 0x300-0x405) */
static uint32_t g_pad2_buttons, g_pad2_axes;

static void push(Queue *q, uint8_t dik, int down) {
    if (q->len == 256) return;
    q->q[(q->head + q->len) & 255].dik = dik;
    q->q[(q->head + q->len) & 255].down = (uint8_t)down;
    q->len++;
}

static int pop(Queue *q, uint8_t *dik, int *down) {
    if (!q->len) return 0;
    *dik = q->q[q->head].dik;
    *down = q->q[q->head].down;
    q->head = (q->head + 1) & 255;
    q->len--;
    return 1;
}

void keyq_set(uint8_t dik, int down) {
    if (!dik || g_keys[dik] == (uint8_t)down) return;
    g_keys[dik] = (uint8_t)down;
    push(&g_events, dik, down);
    push(&g_msgs, dik, down);
}

void keyq_state(uint8_t keys[256]) { memcpy(keys, g_keys, 256); }
int keyq_event(uint8_t *dik, int *down) { return pop(&g_events, dik, down); }
int keyq_msg(uint8_t *dik, int *down) { return pop(&g_msgs, dik, down); }

static int step_cmp(const void *a, const void *b) {
    const Step *x = (const Step *)a, *y = (const Step *)b;
    return x->at < y->at ? -1 : x->at > y->at;
}

void keyq_script(const char *e) {
    g_nscript = g_next = 0;
    while (e && *e && g_nscript + 2 <= (int)(sizeof g_script / sizeof g_script[0])) {
        char *end;
        double t = strtod(e, &end), hold = 0.15;
        unsigned k;
        if (*end != ':') break;
        k = (unsigned)strtoul(end + 1, &end, 16);
        if (*end == '+') hold = strtod(end + 1, &end);
        if (k >= 0x300) g_pad2_used = 1;
        else if (k >= 0x100) g_pad_used = 1;
        g_script[g_nscript].at = (uint32_t)(t * 1000); g_script[g_nscript].dik = (uint16_t)k; g_script[g_nscript++].down = 1;
        g_script[g_nscript].at = (uint32_t)((t + hold) * 1000); g_script[g_nscript].dik = (uint16_t)k; g_script[g_nscript++].down = 0;
        if (*end != ',') break;
        e = end + 1;
    }
    qsort(g_script, (size_t)g_nscript, sizeof g_script[0], step_cmp);
    if (g_nscript) rt_log("input: key script with %d presses", g_nscript / 2);
}

void keyq_script_run(uint32_t now) {
    while (g_next < g_nscript && now >= g_script[g_next].at) {
        unsigned k = g_script[g_next].dik;
        if (k >= 0x400 && k < 0x406) {
            if (g_script[g_next].down) g_pad2_axes |= 1u << (k - 0x400); else g_pad2_axes &= ~(1u << (k - 0x400));
        } else if (k >= 0x300 && k < 0x300 + PAD_COUNT) {
            if (g_script[g_next].down) g_pad2_buttons |= 1u << (k - 0x300); else g_pad2_buttons &= ~(1u << (k - 0x300));
        } else if (k >= 0x200 && k < 0x207) {
            if (g_script[g_next].down) g_pad_axes |= 1u << (k - 0x200); else g_pad_axes &= ~(1u << (k - 0x200));
        } else if (k >= 0x100 && k < 0x100 + PAD_COUNT) {
            if (g_script[g_next].down) g_pad_buttons |= 1u << (k - 0x100); else g_pad_buttons &= ~(1u << (k - 0x100));
        } else
            keyq_set((uint8_t)k, g_script[g_next].down);
        rt_log("input: script key %02x %s at %.1f s", (unsigned)g_script[g_next].dik, g_script[g_next].down ? "down" : "up", now / 1000.0);
        g_next++;
    }
}

int keyq_pad2_used(void) { return g_pad2_used; }
void keyq_pad2(InputPad *pad) {
    if (!g_pad2_used) return;
    pad->connected = 1;
    pad->buttons |= g_pad2_buttons;
    if (g_pad2_axes & 1u) pad->lx = -32768;
    if (g_pad2_axes & 2u) pad->lx = 32767;
    if (g_pad2_axes & 4u) pad->ly = -32768;
    if (g_pad2_axes & 8u) pad->ly = 32767;
    if (g_pad2_axes & 16u) { pad->l2 = 255; pad->buttons |= 1u << PAD_L2; }
    if (g_pad2_axes & 32u) { pad->r2 = 255; pad->buttons |= 1u << PAD_R2; }
}

static int g_ap_racing;                  /* 0 not yet, 1 the autopilot drives, 2 it has finished */
void keyq_pad(InputPad *pad) {
    if (!g_pad_used) return;
    pad->connected = 1;
    pad->buttons |= g_pad_buttons;
    if (g_pad_axes & 1u) pad->lx = -32768;
    if (g_pad_axes & 2u) pad->lx = 32767;
    if (g_pad_axes & 4u) pad->ly = -32768;
    if (g_pad_axes & 8u) pad->ly = 32767;
    if (g_pad_axes & 16u) { pad->l2 = 255; pad->buttons |= 1u << PAD_L2; }
    if (g_pad_axes & 32u) { pad->r2 = 255; pad->buttons |= 1u << PAD_R2; }
    if (g_pad_axes & 64u) {
        if (autopilot_drive(pad) && !g_ap_racing) { g_ap_racing = 1; rt_frame_stat_restart("autopilot: race"); }
    } else if (g_ap_racing == 1) {       /* the script's autopilot time is over: the measurement ends here */
        g_ap_racing = 2;
        rt_frame_dump("autopilot: end");
    }
}
