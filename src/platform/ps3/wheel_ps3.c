/* PS3: Logitech steering wheels on USB, as an input and with force feedback.
 *
 * Taken from the owner's NFSSE port (src/host/ps3/wheel_ps3.c, tried there with a real Driving Force EX
 * under RPCS3: force direction right). The PS3's pad library has no force feedback, so the port drives the
 * wheel itself through the system's USB driver library (cellUsbd), as PS3 racing games do: it registers a
 * driver for Logitech's wheel product ids and talks Logitech's classic force feedback protocol on the
 * wheel's interrupt endpoints (references: Logitech Force Feedback Protocol V1.6; Linux
 * drivers/hid/hid-lg4ff.c; RPCS3's emulated G27, rpcs3/Emu/Io/LogitechG27.cpp).
 *
 * Wheels: Driving Force EX, Driving Force Pro, G25, Driving Force GT, G27 and G29 in its PS3 mode. Each
 * starts in a compatibility mode (product c294) with a short report; the driver asks it for its own mode
 * (the G29 for the G27's, as PS3 games do) and the wheel comes back with another product id: 14-bit
 * steering and separate pedals. It then turns wheel_lock degrees lock to lock (USER/port.txt, 40-900,
 * default 270), and the game's full lock is at the ends.
 *
 * Input (input_ps3.c merges it into player 1's pad): steering as the left stick, accelerator and brake as
 * R2 / L2, the buttons and the D-pad as the pad's; the paddles shift (as triangle and square do), the
 * wheel's own L2 / R2 buttons are L1 / R1 (horn, reset). The pedals' resting values are read when the
 * wheel comes; a pedal counts from its resting end.
 *
 * Forces: the game's effects as dinput.c hands them over (WheelFx), worked out into one constant force
 * (slot 1) every 4 ms at the wheel's position (wheelfx_force). Outside a race the wheel's own centring
 * spring holds it. port.txt: wheel = off leaves wheels to the system, wheel_compat = 1 keeps the
 * compatibility mode; wheel_force and wheel_invert are dinput.c's. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <ppu-types.h>
#include <ppu-asm.h>
#include <sys/thread.h>
#include <sys/systime.h>
#include <sysmodule/sysmodule.h>
#include <usb/usb.h>

#include "input.h"
#include "plat.h"
#include "rt.h"
#include "wheel_ps3.h"

/* PSL1GHT's register wrappers hand the system a copy of the driver table on their stack, which the system
   keeps; this one stays put. */
typedef struct {
    const char *name ATTRIBUTE_PRXPTR;
    opd32 *probe ATTRIBUTE_PRXPTR;
    opd32 *attach ATTRIBUTE_PRXPTR;
    opd32 *detach ATTRIBUTE_PRXPTR;
} ldd_ops_ex;
extern s32 usbRegisterExtraLdd2Ex(ldd_ops_ex *ops, u16 vendor_id, u16 product_id_min, u16 product_id_max);
extern s32 usbControlTransferEx(s32 pipe_id, usbDeviceRequest *req, void *buf, opd32 *opd, void *arg);
extern s32 usbInterruptTransferEx(s32 pipe_id, void *buf, s32 len, opd32 *opd, void *arg);

enum { M_NONE, M_DFEX, M_DFP, M_G25, M_DFGT, M_G27, M_G29 };
static const char *const model_name[] = {"?", "Driving Force EX", "Driving Force Pro", "G25", "Driving Force GT", "G27", "G29"};

static struct {
    volatile int dev;                   /* attached device id, -1: none */
    volatile int state;                 /* 0 none, 1 configuring, 2 running, 3 switching mode */
    int pid, bcd, model, native, layout;
    int ctrl, pin, pout, in_len;
    u8 *in_buf, *out_buf;
    volatile int in_busy, out_busy, cfg_done, cfg_result;
    volatile int in_result, in_count, out_result;
    u8 rep[32]; volatile int rep_len; volatile unsigned rep_n;
    double switch_t, ready_t;
} w = {.dev = -1};

static int enabled, keep_compat, range_deg = 270;
static volatile int running, stopping;
static unsigned long st_reports, st_forces, st_errors, st_cmds;
static int force_last = -1000;
static double force_last_t, last_report_log;

/* the game's forces (input_wheel_fx on the game thread, read by the worker): a sequence lock */
static WheelFx g_fx;
static volatile unsigned g_fx_seq;

/* ------------------------------------------------------------------ helpers */
static double t_ms(void) { return (double)sysGetSystemTime() / 1000.0; }
static int rd16le(const u8 *p) { return p[0] | p[1] << 8; }

static void hex(char *out, size_t cap, const u8 *p, int n) {
    size_t o = 0;
    int i;
    out[0] = 0;
    for (i = 0; i < n && o + 4 < cap; i++) o += (size_t)snprintf(out + o, cap - o, "%02x ", p[i]);
    if (o) out[o - 1] = 0;
}

/* the descriptor's 16-bit fields: little-endian as on the wire; read both ways, the vendor id decides */
static int desc_ids(const u8 *d, int *vid, int *pid, int *bcd) {
    int v = rd16le(d + 8);
    if (v == 0x046d) { *vid = v; *pid = rd16le(d + 10); *bcd = rd16le(d + 12); return 1; }
    v = d[8] << 8 | d[9];
    if (v == 0x046d) { *vid = v; *pid = d[10] << 8 | d[11]; *bcd = d[12] << 8 | d[13]; return 2; }
    *vid = rd16le(d + 8); *pid = rd16le(d + 10); *bcd = rd16le(d + 12);
    return 0;
}

static int model_of(int pid, int bcd) {
    switch (pid) {
    case 0xc298: return M_DFP;
    case 0xc299: return M_G25;
    case 0xc29a: return M_DFGT;
    case 0xc29b: return M_G27;
    case 0xc24f: return M_G29;
    case 0xc294:        /* compatibility mode: the release number says which wheel (hid-lg4ff's table) */
        if ((bcd & 0xfff8) == 0x1350 || (bcd & 0xff00) == 0x8900) return M_G29;
        if ((bcd & 0xff00) == 0x1300) return M_DFGT;
        if ((bcd & 0xfff0) == 0x1230) return M_G27;
        if ((bcd & 0xff00) == 0x1200) return M_G25;
        if ((bcd & 0xf000) == 0x1000) return M_DFP;
        return M_DFEX;
    }
    return M_NONE;
}

/* ------------------------------------------------------------------ commands to the wheel (7 bytes) */
#define QN 16
static u8 cq[QN][7];
static volatile int cq_h, cq_t;
static void cmd(u8 a, u8 b, u8 c, u8 d, u8 e, u8 f, u8 g) {
    int n = (cq_t + 1) % QN;
    u8 *p;
    if (n == cq_h) return;
    p = cq[cq_t];
    p[0] = a; p[1] = b; p[2] = c; p[3] = d; p[4] = e; p[5] = f; p[6] = g;
    cq_t = n;
}

/* ------------------------------------------------------------------ transfer callbacks (the USB driver's thread) */
static void in_done(s32 result, s32 count, void *arg) {
    (void)arg;
    w.in_result = result; w.in_count = count;
    if (result == 0 && count > 0) {
        int n = count < (int)sizeof w.rep ? count : (int)sizeof w.rep;
        memcpy(w.rep, w.in_buf, (size_t)n);
        w.rep_len = n; w.rep_n++;
    }
    __sync_synchronize();
    w.in_busy = 0;
}
static void out_done(s32 result, s32 count, void *arg) {
    (void)arg; (void)count;
    w.out_result = result;
    __sync_synchronize();
    w.out_busy = 0;
}
static void cfg_done(s32 result, s32 count, void *arg) {
    (void)arg; (void)count;
    w.cfg_result = result;
    __sync_synchronize();
    w.cfg_done = 1;
}

/* ------------------------------------------------------------------ the driver */
static s32 ldd_probe(s32 dev_id) {
    const u8 *d = (const u8 *)usbScanStaticDescriptor(dev_id, NULL, USB_DESCRIPTOR_TYPE_DEVICE);
    int vid, pid, bcd, order;
    char h[64];
    if (!d) { rt_log("wheel: probe %d: no device descriptor", (int)dev_id); return USB_PROBE_FAILED; }
    order = desc_ids(d, &vid, &pid, &bcd);
    hex(h, sizeof h, d, 18);
    rt_log("wheel: probe device %d: %04x:%04x release %04x (%s) [%s]", (int)dev_id, vid, pid, bcd,
           order == 1 ? "little-endian fields" : order == 2 ? "big-endian fields" : "not Logitech", h);
    if (vid != 0x046d || model_of(pid, bcd) == M_NONE) return USB_PROBE_FAILED;
    if (w.dev >= 0) { rt_log("wheel: a wheel is already attached; this one is left alone"); return USB_PROBE_FAILED; }
    return USB_PROBE_SUCCEEDED;
}

static s32 ldd_attach(s32 dev_id) {
    const u8 *d = (const u8 *)usbScanStaticDescriptor(dev_id, NULL, USB_DESCRIPTOR_TYPE_DEVICE);
    const u8 *cfgd = (const u8 *)usbScanStaticDescriptor(dev_id, NULL, USB_DESCRIPTOR_TYPE_CONFIG);
    int vid, pid, bcd, i, lin = 0, lout = 0;
    u8 ein = 0, eout = 0;
    void *p;
    usbEndpointDescriptor *epin = NULL, *epout = NULL;
    static usbDeviceRequest req;
    s32 r;
    if (!d || !cfgd) { rt_log("wheel: attach %d: descriptors missing", (int)dev_id); return USB_ATTACH_FAILED; }
    desc_ids(d, &vid, &pid, &bcd);
    w.pid = pid; w.bcd = bcd; w.model = model_of(pid, bcd); w.native = pid != 0xc294;
    w.layout = w.native ? (w.model == M_G29 ? M_G27 : w.model) : M_DFEX;
    /* endpoints: the first interrupt IN and OUT */
    p = (void *)cfgd;
    for (i = 0; i < 8; i++) {
        const u8 *e;
        p = usbScanStaticDescriptor(dev_id, p, USB_DESCRIPTOR_TYPE_ENDPOINT);
        if (!p) break;
        e = (const u8 *)p;
        if ((e[3] & 3) != USB_ENDPOINT_TRANSFER_TYPE_INTERRUPT) continue;
        if ((e[2] & 0x80) && !ein) { ein = e[2]; lin = e[4]; epin = (usbEndpointDescriptor *)p; }
        else if (!(e[2] & 0x80) && !eout) { eout = e[2]; lout = e[4]; epout = (usbEndpointDescriptor *)p; }
    }
    rt_log("wheel: attach device %d: Logitech %s (%04x, release %04x, %s mode), configuration %d, endpoints in %02x (%d) out %02x (%d)",
           (int)dev_id, model_name[w.model], pid, bcd, w.native ? "native" : "compatibility", cfgd[5], ein, lin, eout, lout);
    if (!ein || !eout) { rt_log("wheel: no interrupt endpoints"); return USB_ATTACH_FAILED; }
    w.ctrl = usbOpenPipe(dev_id, NULL);
    w.pin = usbOpenPipe(dev_id, epin);
    w.pout = usbOpenPipe(dev_id, epout);
    if (w.ctrl < 0 || w.pin < 0 || w.pout < 0) {
        rt_log("wheel: pipes could not be opened (%x %x %x)", w.ctrl, w.pin, w.pout);
        if (w.ctrl >= 0) usbClosePipe(w.ctrl);
        if (w.pin >= 0) usbClosePipe(w.pin);
        if (w.pout >= 0) usbClosePipe(w.pout);
        return USB_ATTACH_FAILED;
    }
    w.in_len = lin > 0 && lin <= 64 ? lin : 32;
    w.in_busy = w.out_busy = 0; w.cfg_done = 0; w.rep_len = 0;
    cq_h = cq_t = 0; force_last = -1000;
    w.dev = dev_id; w.state = 1;
    req.bmRequestType = 0x00; req.bRequest = USB_REQUEST_SET_CONFIGURATION;
    req.wValue = cfgd[5]; req.wIndex = 0; req.wLength = 0;
    r = usbControlTransferEx(w.ctrl, &req, NULL, (opd32 *)__get_opd32(cfg_done), NULL);
    if (r != 0) { rt_log("wheel: set configuration failed to start (%x)", (unsigned)r); w.cfg_done = 1; w.cfg_result = r; }
    return USB_ATTACH_SUCCEEDED;
}

static s32 ldd_detach(s32 dev_id) {
    rt_log("wheel: device %d gone%s", (int)dev_id, w.state == 3 ? " (switching to its own mode)" : "");
    if (w.dev == dev_id) {
        w.dev = -1;
        if (w.state != 3) w.state = 0;
        usbClosePipe(w.pin); usbClosePipe(w.pout); usbClosePipe(w.ctrl);
    }
    return USB_DETACH_SUCCEEDED;
}

static ldd_ops_ex ops_a, ops_b;

/* ------------------------------------------------------------------ input */
static wheel_input in_state;
static int ped_rest[2] = {-1, -1};

static float pedal(int v, int which) {
    int r, p;
    float f;
    if (ped_rest[which] < 0) ped_rest[which] = v;
    r = ped_rest[which]; p = r >= 0x80 ? r - v : v - r;
    f = (float)p / (float)(r >= 0x80 ? (r ? r : 1) : (255 - r ? 255 - r : 1));
    return f < 0 ? 0 : f > 1 ? 1 : f;
}

static void parse(const u8 *b, int n) {
    wheel_input s;
    int steer = 8192, dpad = 8, gas = -1, brk = -1, x;
    memset(&s, 0, sizeof s);
    s.present = 1;
    switch (w.layout) {
    case M_G27: case M_G25: case M_DFGT:
        if (n < 8) return;
        dpad = b[0] & 15;
        s.cross = b[0] >> 4 & 1; s.square = b[0] >> 5 & 1; s.circle = b[0] >> 6 & 1; s.triangle = b[0] >> 7 & 1;
        s.r1 = b[1] & 1; s.l1 = b[1] >> 1 & 1; s.r2 = b[1] >> 2 & 1; s.l2 = b[1] >> 3 & 1;
        s.select = b[1] >> 4 & 1; s.start = b[1] >> 5 & 1; s.r3 = b[1] >> 6 & 1; s.l3 = b[1] >> 7 & 1;
        if (w.layout == M_DFGT) { steer = rd16le(b + 4) & 0x3fff; gas = b[6]; brk = b[7]; }
        else { steer = rd16le(b + 3) >> 2; gas = b[5]; brk = b[6]; }
        break;
    case M_DFP:
        if (n < 7) return;
        steer = rd16le(b) & 0x3fff;
        s.cross = b[1] >> 6 & 1; s.square = b[1] >> 7 & 1;
        s.circle = b[2] & 1; s.triangle = b[2] >> 1 & 1; s.r1 = b[2] >> 2 & 1; s.l1 = b[2] >> 3 & 1;
        s.r2 = b[2] >> 4 & 1; s.l2 = b[2] >> 5 & 1; s.select = b[2] >> 6 & 1; s.start = b[2] >> 7 & 1;
        s.r3 = b[3] & 1; s.l3 = b[3] >> 1 & 1; dpad = b[3] >> 4;
        gas = b[5]; brk = b[6];
        break;
    default:
        if (n >= 7 && n < 19) {
            /* compatibility mode, the classic USB report of the Driving Force family (Linux hid-lg's fixed
               descriptor): 10 bits of steering, 12 buttons, 2 bits, combined pedals (8), hat (4) and 4 bits,
               accelerator, brake (255 released). A real wheel under RPCS3 (046d:c294 release 22.01) sent these
               8 bytes; RPCS3's own emulated wheel sends the long one. */
            unsigned bt = (unsigned)(b[1] >> 2) | (unsigned)(b[2] & 0x3f) << 6;
            steer = (b[0] | (b[1] & 3) << 8) << 4;
            s.cross = bt & 1; s.square = bt >> 1 & 1; s.circle = bt >> 2 & 1; s.triangle = bt >> 3 & 1;
            s.r1 = bt >> 4 & 1; s.l1 = bt >> 5 & 1; s.r2 = bt >> 6 & 1; s.l2 = bt >> 7 & 1;
            s.select = bt >> 8 & 1; s.start = bt >> 9 & 1; s.r3 = bt >> 10 & 1; s.l3 = bt >> 11 & 1;
            dpad = b[4] & 15; gas = b[5]; brk = b[6];
            break;
        }
        /* compatibility mode, the PS3's long report (RPCS3's emulated Driving Force EX) */
        if (n < 19) return;
        s.square = b[0] & 1; s.cross = b[0] >> 1 & 1; s.circle = b[0] >> 2 & 1; s.triangle = b[0] >> 3 & 1;
        s.l1 = b[0] >> 4 & 1; s.r1 = b[0] >> 5 & 1; s.l2 = b[0] >> 6 & 1; s.r2 = b[0] >> 7 & 1;
        s.select = b[1] & 1; s.start = b[1] >> 1 & 1; s.l3 = b[1] >> 2 & 1; s.r3 = b[1] >> 3 & 1;
        dpad = b[2] & 15; steer = b[3] << 6 | b[3] >> 2;
        brk = b[17]; gas = b[18];
        break;
    }
    s.up = dpad == 7 || dpad == 0 || dpad == 1;
    s.right = dpad >= 1 && dpad <= 3;
    s.down = dpad >= 3 && dpad <= 5;
    s.left = dpad >= 5 && dpad <= 7;
    x = (steer - 8192) * 1000 / 8192;
    x = x < -1000 ? -1000 : x > 1000 ? 1000 : x;
    s.pos = x / 1000.0f;                /* the wheel's own position, for the forces */
    /* 5 % either side of the middle is straight ahead (NFSSE's owner test): a wheel held by its spring rests a
       little off; the rest of the turn is stretched so full lock stays full lock */
    if (x > -50 && x < 50) x = 0;
    else x = (x > 0 ? x - 50 : x + 50) * 1000 / 950;
    s.steer = x;
    s.gas = gas >= 0 ? pedal(gas, 0) : 0;
    s.brake = brk >= 0 ? pedal(brk, 1) : 0;
    in_state = s;
}

int wheel_poll(wheel_input *out) {
    static unsigned seen;
    if (!enabled || w.state != 2) { memset(out, 0, sizeof *out); return 0; }
    if (w.rep_n != seen) {
        u8 b[32];
        int n = w.rep_len;
        double t = t_ms();
        seen = w.rep_n;
        memcpy(b, w.rep, sizeof b);
        parse(b, n);
        if (t - w.ready_t < 60000 && t - last_report_log > 2000) {     /* the first minute */
            char h[100];
            hex(h, sizeof h, b, n);
            last_report_log = t;
            rt_log("wheel: report [%s] steer %d accelerator %.2f brake %.2f", h, in_state.steer, (double)in_state.gas, (double)in_state.brake);
        }
    }
    *out = in_state;
    return out->present;
}

/* ------------------------------------------------------------------ forces */
int input_wheel(void) { return enabled && w.state == 2 && (w.native || w.model == M_DFEX); }

void input_wheel_fx(const WheelFx *fx) {      /* the game thread */
    g_fx_seq++;
    __sync_synchronize();
    g_fx = *fx;
    __sync_synchronize();
    g_fx_seq++;
}

static void fx_get(WheelFx *out) {
    unsigned s;
    do {
        while ((s = g_fx_seq) & 1) {}
        __sync_synchronize();
        *out = g_fx;
        __sync_synchronize();
    } while (s != g_fx_seq);
}

static int spring_on = -1;
static void forces(double t) {
    /* a wheel that stays in its compatibility mode (a Driving Force EX, or one not known to have another mode)
       takes the same constant force command (Linux lg4ff plays them on 046d:c294 too); one that is about to be
       switched gets its forces once it is back in its own mode */
    WheelFx fx;
    int active, spring, lv;
    fx_get(&fx);
    active = fx.on && (w.native || w.model == M_DFEX);
    spring = !active;
    if (spring != spring_on) {
        spring_on = spring;
        if (spring) { cmd(0xf3, 0, 0, 0, 0, 0, 0); cmd(0xfe, 0x0d, 0x03, 0x03, 0x60, 0, 0); cmd(0x14, 0, 0, 0, 0, 0, 0); }
        else cmd(0xf5, 0, 0, 0, 0, 0, 0);          /* the game's spring centres the wheel in a race */
        force_last = -1000;
        rt_log("wheel: %s", spring ? "centring spring on" : "race forces on");
    }
    if (!active) return;
    /* level 0: the strongest force clockwise (to the right), 0x80 none, 0xff anticlockwise */
    lv = 0x80 - (int)lrintf(wheelfx_force(&fx, in_state.pos, plat_ticks_ms()) * 127.0f);
    if (lv == force_last && t - force_last_t < 100) return;
    if (w.out_busy || cq_h != cq_t) return;
    force_last = lv; force_last_t = t;
    cmd(0x11, 0x08, (u8)lv, 0x80, 0, 0, 0);
    st_forces++;
}

/* ------------------------------------------------------------------ the worker */
static void mode_switch(void) {
    u8 sw = 0;
    switch (w.model) {
    case M_G29: case M_G27: sw = 4; break;          /* G27 */
    case M_DFGT: sw = 3; break;
    case M_G25: cmd(0xf8, 0x10, 0, 0, 0, 0, 0); break;
    case M_DFP: cmd(0xf8, 0x01, 0, 0, 0, 0, 0); break;
    default: return;
    }
    if (sw) {
        cmd(0xf8, 0x0a, 0, 0, 0, 0, 0);             /* back to the compatibility mode when the USB resets */
        cmd(0xf8, 0x09, sw, 0x01, 0, 0, 0);         /* own mode, with a detach */
    }
    w.state = 3; w.switch_t = t_ms();
    rt_log("wheel: asking the %s for its own mode", model_name[w.model]);
}

static void worker(void *arg) {
    double stat_t = t_ms();
    int was_dev = -1;
    (void)arg;
    while (running) {
        double t;
        usleep(4000);
        t = t_ms();
        if (w.dev < 0) {
            if (was_dev >= 0) { was_dev = -1; in_state.present = 0; spring_on = -1; }
            if (w.state == 3 && t - w.switch_t > 5000) { rt_log("wheel: it did not come back after the mode switch"); w.state = 0; }
            continue;
        }
        was_dev = w.dev;
        if (w.state == 1) {
            if (!w.cfg_done) continue;
            if (w.cfg_result) rt_log("wheel: set configuration: result %x (going on)", (unsigned)w.cfg_result);
            w.state = 2; ped_rest[0] = ped_rest[1] = -1; spring_on = -1; w.ready_t = t;
            st_reports = st_forces = st_errors = st_cmds = 0;
            if (!w.native && !keep_compat && w.model != M_DFEX) mode_switch();
            else {
                if (w.native && w.model != M_DFP && w.model != M_DFEX) cmd(0xf8, 0x81, (u8)(range_deg & 0xff), (u8)(range_deg >> 8), 0, 0, 0);
                else if (w.native && w.model == M_DFP) cmd(0xf8, range_deg > 200 ? 0x03 : 0x02, 0, 0, 0, 0, 0);
                if (w.native) rt_log("wheel: ready, %d degrees lock to lock", w.model == M_DFP ? (range_deg > 200 ? 900 : 200) : range_deg);
                else rt_log("wheel: ready in its compatibility mode (%s)", w.model == M_DFEX ? "no other mode known: forces in this mode, 200 degrees" : "input only, no forces");
            }
        }
        /* input */
        if (!w.in_busy && (w.state == 2 || w.state == 3)) {
            if (w.in_result != 0 && w.in_count >= 0) { st_errors++; w.in_result = 0; }
            w.in_busy = 1;
            if (usbInterruptTransferEx(w.pin, w.in_buf, w.in_len, (opd32 *)__get_opd32(in_done), NULL) != 0) { w.in_busy = 0; st_errors++; }
            else st_reports++;
        }
        /* output */
        if (w.state == 2 && !stopping) forces(t);
        if (!w.out_busy && cq_h != cq_t) {
            memcpy(w.out_buf, cq[cq_h], 7);
            if (w.out_buf[0] >= 0xf0) { char h[32]; hex(h, sizeof h, w.out_buf, 7); rt_log("wheel: send [%s]", h); }
            cq_h = (cq_h + 1) % QN;
            w.out_busy = 1;
            if (usbInterruptTransferEx(w.pout, w.out_buf, 7, (opd32 *)__get_opd32(out_done), NULL) != 0) { w.out_busy = 0; st_errors++; }
            else st_cmds++;
        }
        if (w.out_result) { st_errors++; if (st_errors < 20) rt_log("wheel: a command failed (%x)", (unsigned)w.out_result); w.out_result = 0; }
        if (t - stat_t >= 10000) {
            stat_t = t;
            rt_log("wheel: %lu reports, %lu commands (%lu forces), %lu errors in 10 s; steering %d, accelerator %.2f, brake %.2f",
                   st_reports, st_cmds, st_forces, st_errors, in_state.steer, (double)in_state.gas, (double)in_state.brake);
            st_reports = st_forces = st_errors = st_cmds = 0;
        }
    }
}

/* ------------------------------------------------------------------ start and stop */
/* transfer memory from the USB library. Its address comes back as a 32-bit word (the system's pointers) or,
   as PSL1GHT declares it, as a 64-bit pointer: the half that is not zero is it. */
static void *usb_mem(size_t n) {
    u64 v = 0;
    s32 r = usbAllocateMemory((void **)&v, n);
    u32 hi = (u32)(v >> 32), lo = (u32)v, adr = lo ? lo : hi;
    if (r != 0 || !adr) { rt_log("wheel: USB memory: %x", (unsigned)r); return NULL; }
    return (void *)(uintptr_t)adr;
}

int wheel_init(void) {
    static const char name[] = "NFS3 wheel", name_b[] = "NFS3 wheel G29";
    const char *on = rt_cfg_str("wheel", "on");
    void *a, *b;
    s32 r, r1, r2;
    sys_ppu_thread_t id;
    if (!strcmp(on, "off") || !strcmp(on, "0")) { rt_log("wheel: off (port.txt wheel = off)"); return 0; }
    keep_compat = rt_cfg_int("wheel_compat", 0) != 0;
    r = rt_cfg_int("wheel_lock", 270);
    if (r >= 40 && r <= 900) range_deg = r;
    if ((r = sysModuleLoad(SYSMODULE_USB)) != 0) { rt_log("wheel: the USB driver module could not be loaded (%x)", (unsigned)r); return 0; }
    if ((r = usbInit()) != 0) { rt_log("wheel: USB driver library: init failed (%x)", (unsigned)r); return 0; }
    a = usb_mem(64); b = usb_mem(64);
    if (!a || !b) {
        static u8 bufs[2][64] __attribute__((aligned(128)));
        rt_log("wheel: transfer buffers from the program's memory");
        a = bufs[0]; b = bufs[1];
    }
    w.in_buf = (u8 *)a; w.out_buf = (u8 *)b;
    ops_a.name = name; ops_a.probe = (opd32 *)__get_opd32(ldd_probe); ops_a.attach = (opd32 *)__get_opd32(ldd_attach); ops_a.detach = (opd32 *)__get_opd32(ldd_detach);
    ops_b = ops_a;
    ops_b.name = name_b;
    r1 = usbRegisterExtraLdd2Ex(&ops_a, 0x046d, 0xc294, 0xc29b);   /* DF-EX (compatibility), DFP, G25, DFGT, G27 */
    r2 = usbRegisterExtraLdd2Ex(&ops_b, 0x046d, 0xc24f, 0xc24f);   /* G29 in its own mode */
    rt_log("wheel: driver for Logitech wheels registered (%x %x)%s, %d degrees lock to lock", (unsigned)r1, (unsigned)r2,
           keep_compat ? ", compatibility mode kept (wheel_compat)" : "", range_deg);
    enabled = 1; running = 1;
    sysThreadCreate(&id, worker, NULL, 900, 0x4000, THREAD_JOINABLE, (char *)"nfs3_wheel");
    return 1;
}

/* at exit: no force, the centring spring back, and the wheel back in the mode the system knows */
void wheel_stop(void) {
    double t0;
    if (!enabled || w.dev < 0 || w.state != 2) return;
    t0 = t_ms();
    stopping = 1;
    while (cq_h != cq_t && t_ms() - t0 < 100) usleep(2000);
    cmd(0x13, 0, 0, 0, 0, 0, 0);
    cmd(0xfe, 0x0d, 0x03, 0x03, 0x60, 0, 0); cmd(0x14, 0, 0, 0, 0, 0, 0);
    if (w.native && (w.model == M_G27 || w.model == M_G29 || w.model == M_DFGT)) cmd(0xf8, 0x09, 0x00, 0x01, 0, 0, 0);
    spring_on = 1;
    while (cq_h != cq_t && t_ms() - t0 < 300) usleep(2000);
    while (w.out_busy && t_ms() - t0 < 350) usleep(2000);
    rt_log("wheel: stopped");
}
