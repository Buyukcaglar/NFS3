/* PC reference build input: SDL keyboard, the first two SDL game controllers (the second for
 * player 2 in split screen), and one steering wheel or other joystick that is not a game controller
 * (player 1's, merged with the first controller), with force feedback through SDL_Haptic.
 * Events arrive on the render thread (gfx_gl.c owns the window); the game reads the state from
 * its own threads, so everything here is under one mutex. */
#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "input.h"
#include "keyq.h"
#include "plat.h"
#include "rt.h"

static SDL_mutex *g_m;
static SDL_GameController *g_pad, *g_pad2;
static int g_script_loaded;

/* ---- the wheel (or joystick) -------------------------------------------------------------------
 * Any joystick SDL has no game-controller mapping for, and any that SDL knows as a wheel (those are
 * never taken as controllers). Axes, read with USER/port.txt (wheel_* keys):
 *   steering   wheel_steer (axis number, default 0). As in the original game the wheel's whole turn is
 *              the game's full lock (#17), whatever its driver sets. wheel_rotation, when given above
 *              wheel_lock (default 270), is how far the driver lets it turn lock to lock (900 for
 *              example), and the game's full lock is then at wheel_lock degrees.
 *              A joystick that is not a wheel steers with its whole axis, unless wheel_rotation is given (a
 *              wheel SDL does not know as one: PXN's V99).
 *   pedals     an axis whose first reported value is at one end of its range is a pedal; in axis
 *              order the first is the accelerator and the second the brake (Logitech and most others:
 *              Y and Rz). A wheel SDL also maps as a game controller (an XInput wheel, say) takes its
 *              right trigger's axis as the accelerator and its left trigger's as the brake.
 *              wheel_gas / wheel_brake (axis numbers) choose them. Each counts from the end it rests
 *              at. With no pedal axes, axis 1 is a lever (forward accelerates, back brakes), as a
 *              joystick's Y or combined pedals.
 *              A real wheel's axes have no value yet when it is opened (SDL reads them at the next
 *              update, or at the first movement), so each axis is sorted out when its first value
 *              arrives (#11: every axis read 0, nothing looked like a pedal, and the accelerator
 *              became half of a lever).
 *   buttons    wheel_buttons: the pad button each wheel button stands for, in order (cross, circle,
 *              square, triangle, l1, r1, l2, r2, select, start, l3, r3, up, down, left, right or
 *              none). The default suits Logitech's G29 / G920 layout: the right paddle shifts up and
 *              the left one down, as triangle and square do on the pad. The hat is the D-pad.
 *              A button with no pad button, or with one an earlier button has (the paddles), is also
 *              a joystick button of its own, 17 up, so the Controllers screen can bind it (#11). */
/*   gears      an H-shifter's buttons (#24), held while the lever is in a gear: wheel_gears = 1st, 2nd,
 *              ... and reverse last (wheel button numbers from 0). auto knows Logitech's Driving Force
 *              shifter on a G29 or G923 (PlayStation): 12 to 17, reverse 18; off = none. */
static int g_gear_btn[10], g_gears;     /* the buttons, reverse last */
static int g_gears_own;                 /* given in port.txt */
static SDL_Joystick *g_wheel;
static SDL_Haptic *g_haptic;
static int g_wheel_is_wheel, g_wheel_steer, g_wheel_gas = -1, g_wheel_brake = -1, g_wheel_lever = -1;
static int g_wheel_rest[16];            /* each axis's resting end: +32767, -32768, or 0 (centred) */
static uint8_t g_wheel_known[16];       /* the axis's first value has come (g_wheel_rest is set) */
static uint8_t g_wheel_zero[16];        /* ... but it has read nothing but 0: centred for now (wheel_assign) */
static int g_wheel_all_known;           /* every axis is in g_wheel_known */
static int last_gas, last_brk, last_lever;   /* wheel_assign's last choice, for the log */
static int g_wheel_naxes;
static int g_wheel_cfg_gas, g_wheel_cfg_brake;   /* port.txt, else the controller mapping's triggers; -1 none */
static float g_wheel_scale = 1.0f;      /* steering: axis value times this is the game's -1..1 */
static int8_t g_wheel_map[32];          /* wheel button -> PAD_* bit, -1 none */
static int8_t g_wheel_ext[32];          /* wheel button -> extra button 0..15 (InputPad.ext), -1 none */
static int g_haptic_fx[4] = {-1, -1, -1, -1};   /* SDL effects: spring, two waves, knock */
static int g_haptic_run[4];             /* running (not every device reports an effect's status) */
static unsigned g_haptic_ok;            /* SDL_HapticQuery */
static int g_haptic_emulate;            /* no spring: one constant force worked out at each poll */
static WheelFx g_fx;
static uint32_t g_wheel_log;
static int g_wheel_virtual;             /* the test wheel (NFS3_TEST_WHEEL) */

/* the test key script, NFS3_KEYS (keyq.h); times count from SDL_Init */
static void script_run(void) {           /* under g_m */
    if (!g_script_loaded) { g_script_loaded = 1; keyq_script(getenv("NFS3_KEYS")); }
    keyq_script_run(x86_det || rt_fixclock ? rt_guest_ms() : SDL_GetTicks());   /* det mode: the virtual clock */
}

static uint8_t dik_of(SDL_Scancode s) {
    static const struct { SDL_Scancode s; uint8_t d; } map[] = {
        {SDL_SCANCODE_ESCAPE, 0x01}, {SDL_SCANCODE_1, 0x02}, {SDL_SCANCODE_2, 0x03}, {SDL_SCANCODE_3, 0x04},
        {SDL_SCANCODE_4, 0x05}, {SDL_SCANCODE_5, 0x06}, {SDL_SCANCODE_6, 0x07}, {SDL_SCANCODE_7, 0x08},
        {SDL_SCANCODE_8, 0x09}, {SDL_SCANCODE_9, 0x0A}, {SDL_SCANCODE_0, 0x0B}, {SDL_SCANCODE_MINUS, 0x0C},
        {SDL_SCANCODE_EQUALS, 0x0D}, {SDL_SCANCODE_BACKSPACE, 0x0E}, {SDL_SCANCODE_TAB, 0x0F},
        {SDL_SCANCODE_Q, 0x10}, {SDL_SCANCODE_W, 0x11}, {SDL_SCANCODE_E, 0x12}, {SDL_SCANCODE_R, 0x13},
        {SDL_SCANCODE_T, 0x14}, {SDL_SCANCODE_Y, 0x15}, {SDL_SCANCODE_U, 0x16}, {SDL_SCANCODE_I, 0x17},
        {SDL_SCANCODE_O, 0x18}, {SDL_SCANCODE_P, 0x19}, {SDL_SCANCODE_LEFTBRACKET, 0x1A},
        {SDL_SCANCODE_RIGHTBRACKET, 0x1B}, {SDL_SCANCODE_RETURN, 0x1C}, {SDL_SCANCODE_LCTRL, 0x1D},
        {SDL_SCANCODE_A, 0x1E}, {SDL_SCANCODE_S, 0x1F}, {SDL_SCANCODE_D, 0x20}, {SDL_SCANCODE_F, 0x21},
        {SDL_SCANCODE_G, 0x22}, {SDL_SCANCODE_H, 0x23}, {SDL_SCANCODE_J, 0x24}, {SDL_SCANCODE_K, 0x25},
        {SDL_SCANCODE_L, 0x26}, {SDL_SCANCODE_SEMICOLON, 0x27}, {SDL_SCANCODE_APOSTROPHE, 0x28},
        {SDL_SCANCODE_GRAVE, 0x29}, {SDL_SCANCODE_LSHIFT, 0x2A}, {SDL_SCANCODE_BACKSLASH, 0x2B},
        {SDL_SCANCODE_Z, 0x2C}, {SDL_SCANCODE_X, 0x2D}, {SDL_SCANCODE_C, 0x2E}, {SDL_SCANCODE_V, 0x2F},
        {SDL_SCANCODE_B, 0x30}, {SDL_SCANCODE_N, 0x31}, {SDL_SCANCODE_M, 0x32}, {SDL_SCANCODE_COMMA, 0x33},
        {SDL_SCANCODE_PERIOD, 0x34}, {SDL_SCANCODE_SLASH, 0x35}, {SDL_SCANCODE_RSHIFT, 0x36},
        {SDL_SCANCODE_KP_MULTIPLY, 0x37}, {SDL_SCANCODE_LALT, 0x38}, {SDL_SCANCODE_SPACE, 0x39},
        {SDL_SCANCODE_CAPSLOCK, 0x3A}, {SDL_SCANCODE_F1, 0x3B}, {SDL_SCANCODE_F2, 0x3C}, {SDL_SCANCODE_F3, 0x3D},
        {SDL_SCANCODE_F4, 0x3E}, {SDL_SCANCODE_F5, 0x3F}, {SDL_SCANCODE_F6, 0x40}, {SDL_SCANCODE_F7, 0x41},
        {SDL_SCANCODE_F8, 0x42}, {SDL_SCANCODE_F9, 0x43}, {SDL_SCANCODE_F10, 0x44},
        {SDL_SCANCODE_NUMLOCKCLEAR, 0x45}, {SDL_SCANCODE_SCROLLLOCK, 0x46}, {SDL_SCANCODE_KP_7, 0x47},
        {SDL_SCANCODE_KP_8, 0x48}, {SDL_SCANCODE_KP_9, 0x49}, {SDL_SCANCODE_KP_MINUS, 0x4A},
        {SDL_SCANCODE_KP_4, 0x4B}, {SDL_SCANCODE_KP_5, 0x4C}, {SDL_SCANCODE_KP_6, 0x4D},
        {SDL_SCANCODE_KP_PLUS, 0x4E}, {SDL_SCANCODE_KP_1, 0x4F}, {SDL_SCANCODE_KP_2, 0x50},
        {SDL_SCANCODE_KP_3, 0x51}, {SDL_SCANCODE_KP_0, 0x52}, {SDL_SCANCODE_KP_PERIOD, 0x53},
        {SDL_SCANCODE_F11, 0x57}, {SDL_SCANCODE_F12, 0x58}, {SDL_SCANCODE_KP_ENTER, 0x9C},
        {SDL_SCANCODE_RCTRL, 0x9D}, {SDL_SCANCODE_KP_DIVIDE, 0xB5}, {SDL_SCANCODE_RALT, 0xB8},
        {SDL_SCANCODE_PAUSE, 0xC5}, {SDL_SCANCODE_HOME, 0xC7}, {SDL_SCANCODE_UP, 0xC8},
        {SDL_SCANCODE_PAGEUP, 0xC9}, {SDL_SCANCODE_LEFT, 0xCB}, {SDL_SCANCODE_RIGHT, 0xCD},
        {SDL_SCANCODE_END, 0xCF}, {SDL_SCANCODE_DOWN, 0xD0}, {SDL_SCANCODE_PAGEDOWN, 0xD1},
        {SDL_SCANCODE_INSERT, 0xD2}, {SDL_SCANCODE_DELETE, 0xD3},
    };
    size_t i;
    for (i = 0; i < sizeof map / sizeof map[0]; i++) if (map[i].s == s) return map[i].d;
    return 0;
}

void input_sdl_init(void) {
    g_m = SDL_CreateMutex();
    if (getenv("NFS3_TEST_WHEEL")) SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");   /* test runs: no focused window */
    SDL_InitSubSystem(SDL_INIT_JOYSTICK | SDL_INIT_GAMECONTROLLER | SDL_INIT_HAPTIC);
    /* tests: NFS3_TEST_WHEEL=steer,accelerator,brake (-1..1, 0..1, 0..1) attaches a virtual wheel
     * (steering, two pedals resting at +32767) that is held there from 5 s after start, or follows a
     * timeline: ms:steer,accelerator,brake[,buttons in hex];... NFS3_TEST_AXES gives it eight axes with a
     * timeline of their own, over the wheel's three: ms:a,b,c,d,e,f,g,h;... (-1..1 each) */
    if (getenv("NFS3_TEST_WHEEL") && !x86_det) {
        SDL_VirtualJoystickDesc d;
        SDL_zero(d);
        d.version = SDL_VIRTUAL_JOYSTICK_DESC_VERSION;
        d.type = SDL_JOYSTICK_TYPE_WHEEL; d.naxes = getenv("NFS3_TEST_AXES") ? 8 : 3; d.nbuttons = 25; d.nhats = 1;
        if (getenv("NFS3_TEST_WHEEL_NAME") && !SDL_strcasestr(getenv("NFS3_TEST_WHEEL_NAME"), "wheel") &&
            !SDL_strcasestr(getenv("NFS3_TEST_WHEEL_NAME"), "racing")) d.type = SDL_JOYSTICK_TYPE_FLIGHT_STICK;   /* a joystick (#22) */
        d.vendor_id = 0x046d; d.product_id = 0xc24f;   /* a G29 */
        if (d.type == SDL_JOYSTICK_TYPE_FLIGHT_STICK) { d.vendor_id = 0x044f; d.product_id = 0xb67c; }   /* a T.Flight Hotas 4 */
        d.name = getenv("NFS3_TEST_WHEEL_NAME") ? getenv("NFS3_TEST_WHEEL_NAME") : "Test wheel";
        if (SDL_JoystickAttachVirtualEx(&d) < 0) rt_log("input: test wheel: %s", SDL_GetError());
    }
}

static void test_wheel(SDL_Joystick *j, int start) {   /* under g_m */
    const char *t = getenv("NFS3_TEST_WHEEL");
    float st = 0, gas = 0, brk = 0;
    unsigned buttons = 0;
    int i;
    if (!t || !g_wheel_virtual) return;
    if (start && getenv("NFS3_TEST_WHEEL_LATE")) return;   /* as a real wheel: no values until the first update */
    if (getenv("NFS3_TEST_WHEEL_ZERO") && SDL_GetTicks() < 3000) {   /* as some wheels on Windows: every axis */
        for (i = 0; i < 3; i++) SDL_JoystickSetVirtualAxis(j, i, 0);   /* reads 0 until real values come */
        SDL_JoystickUpdate();
        return;
    }
    /* until 5 s the wheel is held at rest, so the first values it reports are the resting ones */
    if (strchr(t, ':')) {               /* a timeline: the last step whose time has come (its first at once) */
        const char *q = t;
        while (q && *q) {
            unsigned ms, bt = 0; float a, g, k;
            if (sscanf(q, "%u:%f,%f,%f,%x", &ms, &a, &g, &k, &bt) < 4 || SDL_GetTicks() < ms) break;
            st = a; gas = g; brk = k; buttons = bt;
            q = strchr(q, ';');
            if (q) q++;
        }
        for (i = 0; i < 25; i++) SDL_JoystickSetVirtualButton(j, i, (buttons >> i) & 1);
    } else if (!start && SDL_GetTicks() >= 5000) sscanf(t, "%f,%f,%f", &st, &gas, &brk);
    SDL_JoystickSetVirtualAxis(j, 0, (Sint16)(st * 32767));
    SDL_JoystickSetVirtualAxis(j, 1, (Sint16)(32767 - gas * 65535));
    SDL_JoystickSetVirtualAxis(j, 2, (Sint16)(32767 - brk * 65535));
    if (getenv("NFS3_TEST_AXES")) {
        const char *q = getenv("NFS3_TEST_AXES");
        float v[8];
        unsigned ms;
        while (q && *q && sscanf(q, "%u:%f,%f,%f,%f,%f,%f,%f,%f", &ms, v, v + 1, v + 2, v + 3, v + 4, v + 5, v + 6, v + 7) == 9 && SDL_GetTicks() >= ms) {
            for (i = 0; i < 8; i++) SDL_JoystickSetVirtualAxis(j, i, (Sint16)(v[i] * 32767));
            if ((q = strchr(q, ';'))) q++;
        }
    }
    SDL_JoystickUpdate();                /* the test runs on the game thread: apply the values now */
}

static int pad_bit_of(const char *n) {
    static const char *const names[PAD_COUNT] = {
        "cross", "circle", "square", "triangle", "l1", "r1", "l2", "r2",
        "select", "start", "l3", "r3", "up", "down", "left", "right",
    };
    int i;
    for (i = 0; i < PAD_COUNT; i++) if (!SDL_strcasecmp(n, names[i])) return i;
    return -1;
}

static void wheel_buttons(void) {        /* g_wheel_map from wheel_buttons */
    /* G29 / G920 on Windows: cross, square, circle, triangle, right paddle, left paddle, R2, L2,
     * share, options, R3, L3 (a G920: A, B, X, Y, paddles, menu, view, RSB, LSB, Xbox) */
    const char *def = g_wheel_is_wheel ? "cross,square,circle,triangle,triangle,square,r2,l2,select,start,r3,l3"
                                       : "cross,circle,triangle,square,l1,r1,down,up,select,start,l3,r3,l2,r2,left,right";
    const char *v = rt_cfg_str("wheel_buttons", def);
    char buf[256], *t, *save = NULL;
    int i = 0;
    memset(g_wheel_map, -1, sizeof g_wheel_map);
    SDL_strlcpy(buf, v, sizeof buf);
    for (t = SDL_strtokr(buf, ", ", &save); t && i < 32; t = SDL_strtokr(NULL, ", ", &save), i++)
        g_wheel_map[i] = (int8_t)pad_bit_of(t);
    {
        uint32_t used = 0;
        int n = 0, have = SDL_JoystickNumButtons(g_wheel);
        for (i = 0; i < 32; i++) {
            int m = g_wheel_map[i];
            g_wheel_ext[i] = -1;
            if (i < have && n < 16 && (m < 0 || (used >> m & 1))) g_wheel_ext[i] = (int8_t)n++;
            if (m >= 0) used |= 1u << m;
        }
    }
}

static void wheel_gears(void) {          /* under g_m; g_gear_btn from wheel_gears */
    const char *v = rt_cfg_str("wheel_gears", "auto");
    uint16_t id = SDL_JoystickGetProduct(g_wheel);
    int i, have = SDL_JoystickNumButtons(g_wheel);
    g_gears = g_gears_own = 0;
    if (!SDL_strcasecmp(v, "auto")) {
        if (SDL_JoystickGetVendor(g_wheel) == 0x046d && (id == 0xc24f || id == 0xc266 || id == 0xc267) && have > 18)
            for (i = 0; i < 7; i++) g_gear_btn[g_gears++] = 12 + i;
    } else {
        char buf[128], *t, *save = NULL;
        SDL_strlcpy(buf, v, sizeof buf);
        for (t = SDL_strtokr(buf, ", ", &save); t && g_gears < 10; t = SDL_strtokr(NULL, ", ", &save)) {
            char *e;
            long b = strtol(t, &e, 10);
            if (e == t || *e || b < 0 || b >= have) {   /* off, or not one of this wheel's buttons */
                if (SDL_strcasecmp(v, "off")) rt_log("input:   wheel_gears: \"%s\" is not one of the wheel's %d buttons: no shifter", t, have);
                g_gears = 0;
                break;
            }
            g_gear_btn[g_gears++] = (int)b;
        }
        if (g_gears == 1) g_gears = 0;
        g_gears_own = g_gears > 0;
    }
    if (g_gears) rt_log("input:   H-shifter: gears 1 to %d from button %d, reverse button %d%s", g_gears - 1, g_gear_btn[0], g_gear_btn[g_gears - 1],
                        g_gears_own ? " (port.txt)" : "");
}

int input_gear(int *own) {
    int i, g = 0;
    if (x86_det) return 0;
    SDL_LockMutex(g_m);
    *own = g_wheel && g_gears ? g_gears_own : -1;
    if (*own >= 0)
        for (i = 0; i < g_gears && !g; i++)
            if (SDL_JoystickGetButton(g_wheel, g_gear_btn[i])) g = i == g_gears - 1 ? -1 : i + 1;
    SDL_UnlockMutex(g_m);
    return g;
}

/* ---- a Logitech wheel's rev lights (#26) --------------------------------------------------------
 * The G27, G29 and G923 (PlayStation version) light them on the HID report F8 12 <mask> 00 00 00 00,
 * bit 0 the first (outer, green) step to bit 4 the last (red) one, as Linux's lg4ff driver sends it.
 * The G923's Xbox version speaks another protocol; the G920 has no lights. A thread of its own writes
 * them, as a write can block. It also puts them out when the game stops saying what to show (a pause,
 * the menus). port.txt: wheel_lights = 0 leaves them alone. */
static SDL_mutex *g_lm;                 /* guards the four below; taken inside g_m, never around it */
static SDL_cond *g_lc;
static SDL_hid_device *g_light_dev;     /* what the thread writes to; the thread closes it */
static int g_light_n, g_light_quit;
static uint32_t g_light_at;
static volatile int g_light_on;         /* a wheel with lights is in use (the test wheel: only logged) */
static SDL_atomic_t g_light_done;

static int lights_thread(void *arg) {
    SDL_hid_device *dev = NULL;
    int shown = 0, fails = 0;
    (void)arg;
    SDL_LockMutex(g_lm);
    for (;;) {
        uint32_t now = SDL_GetTicks();
        int quit = g_light_quit, n = quit || now - g_light_at > 300u ? 0 : g_light_n;
        int mask = n > 5 ? (now / 60u & 1u ? 31 : 0) : (1 << n) - 1;
        SDL_hid_device *want = g_light_dev;
        SDL_UnlockMutex(g_lm);
        if (want != dev) {
            if (dev) SDL_hid_close(dev);
            dev = want; fails = 0;
        }
        if (mask != shown) {
            if (dev && fails < 5) {
                unsigned char r[8] = {0, 0xf8, 0x12, 0, 0, 0, 0, 0};   /* [0]: the report's number, none */
                r[3] = (unsigned char)mask;
                if (SDL_hid_write(dev, r, sizeof r) >= 0) fails = 0;
                else if (++fails == 5) rt_log("input: the wheel does not take its rev lights: %s", SDL_GetError());
            }
            if (g_wheel_virtual) rt_log("input: rev lights %02x at %u ms", (unsigned)mask, now);
            shown = mask;
        }
        SDL_LockMutex(g_lm);
        if (quit) break;
        SDL_CondWaitTimeout(g_lc, g_lm, n > 5 ? 20 : n ? 100 : 1000);
    }
    SDL_UnlockMutex(g_lm);
    SDL_AtomicSet(&g_light_done, 1);
    return 0;
}

static void lights_exit(void) {          /* at exit: they would stay lit */
    int i;
    SDL_LockMutex(g_lm); g_light_quit = 1; SDL_CondSignal(g_lc); SDL_UnlockMutex(g_lm);
    for (i = 0; i < 50 && !SDL_AtomicGet(&g_light_done); i++) SDL_Delay(10);
}

static void lights_open(void) {          /* under g_m, the wheel just opened */
    uint16_t id = SDL_JoystickGetProduct(g_wheel);
    SDL_hid_device *dev = NULL;
    if (SDL_JoystickGetVendor(g_wheel) != 0x046d || (id != 0xc24f && id != 0xc266 && id != 0xc29b)) return;
    if (!rt_cfg_int("wheel_lights", 1)) { rt_log("input:   rev lights: off (port.txt)"); return; }
    if (!g_wheel_virtual) {
        SDL_hid_device_info *all = SDL_hid_enumerate(0x046d, id), *d;
        for (d = all; d && !dev; d = d->next)
            if (d->usage_page == 1 && d->usage == 4) dev = SDL_hid_open_path(d->path, 0);   /* the joystick itself */
        if (all) SDL_hid_free_enumeration(all);
        if (!dev) { rt_log("input:   rev lights: the wheel's HID device does not open (%s)", SDL_GetError()); return; }
    }
    if (!g_lm) {
        SDL_Thread *t;
        g_lc = SDL_CreateCond(); g_lm = SDL_CreateMutex();
        t = g_lm && g_lc ? SDL_CreateThread(lights_thread, "rev lights", NULL) : NULL;
        if (!t) { rt_log("input:   rev lights: %s", SDL_GetError()); if (dev) SDL_hid_close(dev); return; }
        SDL_DetachThread(t);
        atexit(lights_exit);
    }
    SDL_LockMutex(g_lm); g_light_dev = dev; g_light_n = 0; SDL_CondSignal(g_lc); SDL_UnlockMutex(g_lm);
    g_light_on = 1;
    rt_log("input:   rev lights%s", dev ? "" : " (test wheel: only logged)");
}

static void lights_close(void) {         /* under g_m */
    g_light_on = 0;
    if (g_lm) { SDL_LockMutex(g_lm); g_light_dev = NULL; g_light_n = 0; SDL_CondSignal(g_lc); SDL_UnlockMutex(g_lm); }
}

int input_has_rev_lights(void) { return g_light_on; }

void input_rev_lights(int n) {
    if (!g_light_on) return;
    SDL_LockMutex(g_lm);
    g_light_at = SDL_GetTicks();
    if (n != g_light_n) { g_light_n = n; SDL_CondSignal(g_lc); }
    SDL_UnlockMutex(g_lm);
}

/* Tests: NFS3_FFSIM=file gives the test wheel force feedback that is only written down, a line per call to the
 * driver, for tools/tests/ff_sim.py to work out the force a wheel makes of them; NFS3_FFSIM_CONST=1: a wheel that
 * knows only the constant force. */
static FILE *g_ffsim;
static const char *const ffsim_what[] = {"new", "update", "run", "stop"};
static void ffsim(int what, int k, const SDL_HapticEffect *e) {
    static const SDL_HapticEffect none;
    if (!e) e = &none;
    if (e->type == SDL_HAPTIC_CONSTANT)
        fprintf(g_ffsim, "%u,%s,%d,constant,%d,0,0,0,%d\n", plat_ticks_ms(), ffsim_what[what], k, e->constant.level, (int)e->constant.length);
    else if (e->type == SDL_HAPTIC_SPRING)
        fprintf(g_ffsim, "%u,%s,%d,spring,%d,%d,%d,0,%d\n", plat_ticks_ms(), ffsim_what[what], k, e->condition.center[0],
                e->condition.right_coeff[0], e->condition.left_coeff[0], (int)e->condition.length);
    else
        fprintf(g_ffsim, "%u,%s,%d,%s,%d,%d,%d,%d,%d\n", plat_ticks_ms(), ffsim_what[what], k,
                e->type == SDL_HAPTIC_SINE ? "sine" : e->type == SDL_HAPTIC_TRIANGLE ? "triangle" : "-",
                e->periodic.magnitude, e->periodic.period, e->periodic.phase, e->periodic.offset, (int)e->periodic.length);
    fflush(g_ffsim);
}
static int hx_new(int k, SDL_HapticEffect *e) {
    if (!g_ffsim) return SDL_HapticNewEffect(g_haptic, e);
    ffsim(0, k, e);
    return k;
}
static void hx_update(int k, SDL_HapticEffect *e) {
    if (g_ffsim) ffsim(1, k, e); else SDL_HapticUpdateEffect(g_haptic, g_haptic_fx[k], e);
}
static void hx_run(int k) { if (g_ffsim) ffsim(2, k, NULL); else SDL_HapticRunEffect(g_haptic, g_haptic_fx[k], 1); }
static void hx_stop(int k) { if (g_ffsim) ffsim(3, k, NULL); else SDL_HapticStopEffect(g_haptic, g_haptic_fx[k]); }

static void haptic_close(void) {         /* under g_m */
    int k;
    if (!g_haptic) return;
    SDL_HapticStopAll(g_haptic);
    for (k = 0; k < 4; k++) if (g_haptic_fx[k] >= 0) SDL_HapticDestroyEffect(g_haptic, g_haptic_fx[k]);
    for (k = 0; k < 4; k++) g_haptic_fx[k] = -1, g_haptic_run[k] = 0;
    SDL_HapticClose(g_haptic);
    g_haptic = NULL;
}

static void wheel_close(void) {          /* under g_m */
    haptic_close();
    lights_close();
    if (g_wheel) SDL_JoystickClose(g_wheel);
    g_wheel = NULL;
}

/* the pedals (or the lever) from the axes whose first value has come; logs when the choice changes.
 * Returns whether every axis is known for good.
 * An axis that has read exactly 0 and nothing else may not have reported yet: on Windows some wheels
 * and sticks read 0 on every axis when opened, pedals that rest at one end too (#11, v1.3.4: the
 * accelerator then braked at rest and the brake did nothing). Such an axis counts as centred until
 * it reports, and its first other value decides: straight from 0 to near one end, with no values
 * between, is a pedal at rest reporting, not a pedal or stick moving from the centre. */
static int wheel_assign(void) {          /* under g_m */
    int a, n = g_wheel_naxes, all = 1, gas = -1, brk = -1, lever = -1;
    Sint16 v;
    for (a = 0; a < n; a++) {
        if (g_wheel_known[a] && !g_wheel_zero[a]) continue;
        if (!g_wheel_known[a] && !SDL_JoystickGetAxisInitialState(g_wheel, a, &v)) { all = 0; continue; }
        v = SDL_JoystickGetAxis(g_wheel, a);
        if (a != g_wheel_steer && v == 0) {   /* nothing but 0 so far */
            if (!g_wheel_known[a]) rt_log("input:   axis %d reads 0: centred until it reports", a);
            g_wheel_known[a] = 1; g_wheel_zero[a] = 1; g_wheel_rest[a] = 0;
            all = 0;
            continue;
        }
        g_wheel_rest[a] = a == g_wheel_steer ? 0 : v >= 24000 ? 32767 : v <= -24000 ? -32768 : 0;
        rt_log("input:   axis %d %s %d%s", a, g_wheel_zero[a] ? "reports, from 0 to" : "first reads", v,
               a == g_wheel_steer ? " (steering)" : g_wheel_rest[a] ? ": rests at one end" : ": centred");
        g_wheel_known[a] = 1; g_wheel_zero[a] = 0;
    }
    for (a = 0; a < n; a++) {
        if (!g_wheel_known[a] || !g_wheel_rest[a] || a == g_wheel_cfg_gas || a == g_wheel_cfg_brake) continue;
        if (gas < 0 && g_wheel_cfg_gas < 0) gas = a;
        else if (brk < 0 && g_wheel_cfg_brake < 0) brk = a;
    }
    if (g_wheel_cfg_gas >= 0) gas = g_wheel_cfg_gas;
    if (g_wheel_cfg_brake >= 0) brk = g_wheel_cfg_brake;
    for (a = 0; a < n; a++)             /* a pedal chosen in port.txt that rested centred: count from its low end */
        if ((a == gas || a == brk) && g_wheel_known[a] && !g_wheel_rest[a]) g_wheel_rest[a] = 32767;
    /* no pedals: axis 1 is a lever, once its own first value has come */
    if (gas < 0 && brk < 0 && n > 1 && g_wheel_known[1] && g_wheel_steer != 1) lever = 1;
    g_wheel_gas = gas; g_wheel_brake = brk; g_wheel_lever = lever;
    if (gas != last_gas || brk != last_brk || lever != last_lever) {
        if (lever >= 0) rt_log("input:   axis 1 as a gas / brake lever");
        else if (gas >= 0 || brk >= 0) rt_log("input:   accelerator axis %d, brake axis %d", gas, brk);
        else if (all) rt_log("input:   no pedals");
        last_gas = gas; last_brk = brk; last_lever = lever;
    }
    return all;
}

static void wheel_open(int index) {      /* under g_m */
    SDL_Joystick *j = SDL_JoystickOpen(index);
    int n, axis_cfg;
    if (!j) return;
    g_wheel = j;
    g_wheel_virtual = SDL_JoystickIsVirtual(index);
    test_wheel(j, 1);
    n = SDL_JoystickNumAxes(j);
    if (n > 16) n = 16;
    g_wheel_naxes = n;
    g_wheel_is_wheel = SDL_JoystickGetType(j) == SDL_JOYSTICK_TYPE_WHEEL ||
                       (SDL_JoystickName(j) && (SDL_strcasestr(SDL_JoystickName(j), "wheel") || SDL_strcasestr(SDL_JoystickName(j), "racing")));
    g_wheel_steer = rt_cfg_int("wheel_steer", 0);
    if (g_wheel_steer < 0 || g_wheel_steer >= n) g_wheel_steer = 0;
    memset(g_wheel_known, 0, sizeof g_wheel_known);
    memset(g_wheel_zero, 0, sizeof g_wheel_zero);
    last_gas = last_brk = last_lever = -2;
    memset(g_wheel_rest, 0, sizeof g_wheel_rest);
    g_wheel_cfg_gas = g_wheel_cfg_brake = -1;
    if (SDL_IsGameController(index)) {  /* a mapped wheel: its triggers are the pedals */
        SDL_GameController *gc = SDL_GameControllerOpen(index);
        if (gc) {
            SDL_GameControllerButtonBind r = SDL_GameControllerGetBindForAxis(gc, SDL_CONTROLLER_AXIS_TRIGGERRIGHT);
            SDL_GameControllerButtonBind l = SDL_GameControllerGetBindForAxis(gc, SDL_CONTROLLER_AXIS_TRIGGERLEFT);
            if (r.bindType == SDL_CONTROLLER_BINDTYPE_AXIS && r.value.axis < n) g_wheel_cfg_gas = r.value.axis;
            if (l.bindType == SDL_CONTROLLER_BINDTYPE_AXIS && l.value.axis < n) g_wheel_cfg_brake = l.value.axis;
            SDL_GameControllerClose(gc);
        }
    }
    if ((axis_cfg = rt_cfg_int("wheel_gas", -1)) >= 0 && axis_cfg < n) g_wheel_cfg_gas = axis_cfg;
    if ((axis_cfg = rt_cfg_int("wheel_brake", -1)) >= 0 && axis_cfg < n) g_wheel_cfg_brake = axis_cfg;
    g_wheel_scale = 1.0f;
    if (g_wheel_is_wheel || rt_cfg_int("wheel_rotation", 0) >= 40) {   /* given: a wheel, whatever it calls itself */
        int rot = rt_cfg_int("wheel_rotation", 0), lock = rt_cfg_int("wheel_lock", 270);
        if (rot >= 40 && lock >= 40 && lock < rot) g_wheel_scale = (float)rot / (float)lock;
    }
    wheel_buttons();
    rt_log("input: %s \"%s\" (%04x:%04x)%s: %d axes, %d buttons, %d hats; steering axis %d (x%.2f)",
           g_wheel_is_wheel ? "wheel" : "joystick", SDL_JoystickName(j) ? SDL_JoystickName(j) : "?",
           SDL_JoystickGetVendor(j), SDL_JoystickGetProduct(j), SDL_IsGameController(index) ? ", mapped as a controller" : "",
           n, SDL_JoystickNumButtons(j), SDL_JoystickNumHats(j), g_wheel_steer, (double)g_wheel_scale);
    wheel_gears();
    lights_open();
    if (g_wheel_cfg_gas >= 0 || g_wheel_cfg_brake >= 0)
        rt_log("input:   pedals set: accelerator axis %d, brake axis %d", g_wheel_cfg_gas, g_wheel_cfg_brake);
    if (!(g_wheel_all_known = wheel_assign())) rt_log("input:   the pedals are sorted out when the axes report their first values");
    /* forces */
    g_haptic = SDL_JoystickIsHaptic(j) == SDL_TRUE ? SDL_HapticOpenFromJoystick(j) : NULL;
    if (g_haptic) {
        g_haptic_ok = SDL_HapticQuery(g_haptic);
        g_haptic_emulate = !(g_haptic_ok & SDL_HAPTIC_SPRING) || !(g_haptic_ok & SDL_HAPTIC_SINE) ||
                           (!SDL_strcasecmp(rt_cfg_str("wheel_effects", "auto"), "constant") && (g_haptic_ok & SDL_HAPTIC_CONSTANT));
        if (g_haptic_emulate && !(g_haptic_ok & SDL_HAPTIC_CONSTANT)) {
            rt_log("input: the wheel has neither spring and sine nor constant force effects: no forces");
            SDL_HapticClose(g_haptic); g_haptic = NULL;
        } else {
            if (g_haptic_ok & SDL_HAPTIC_AUTOCENTER) SDL_HapticSetAutocenter(g_haptic, 0);
            if (g_haptic_ok & SDL_HAPTIC_GAIN) SDL_HapticSetGain(g_haptic, 100);
            rt_log("input: force feedback on %d axes (effects %x)%s", SDL_HapticNumAxes(g_haptic), g_haptic_ok,
                   g_haptic_emulate ? ": one constant force, worked out at each poll" : "");
        }
    } else rt_log("input: no force feedback (%s)", SDL_GetError());
    if (!g_haptic && g_wheel_virtual && getenv("NFS3_FFSIM") && (g_ffsim = fopen(getenv("NFS3_FFSIM"), "w")) != NULL) {
        g_haptic_ok = SDL_HAPTIC_SINE | SDL_HAPTIC_TRIANGLE | SDL_HAPTIC_SPRING | SDL_HAPTIC_CONSTANT;
        g_haptic_emulate = getenv("NFS3_FFSIM_CONST") != NULL;
    }
    memset(&g_fx, 0, sizeof g_fx);
}

/* ---- forces (under g_m) ---- */
/* Effects go to the driver only when they change (#29). An update may start a playing effect over (DirectInput's
 * SetParameters without DIEP_NORESTART, which SDL never sets). All four used to go out with every change of the
 * spring or the engine's hum, up to every tick: a road vibration of 45 to 140 ms a cycle then kept beginning again
 * with its positive half, and had a steady pull to one side in it. tools/tests/ff_sim.py measures it. */
static SDL_HapticEffect g_haptic_sent[4];
/* create, update, start or stop effect k; restart: start it again even if it runs (the knock, which
 * ends by itself after its time) */
static void fx_run(int k, SDL_HapticEffect *e, int on, int restart) {
    if (!on) {
        if (g_haptic_fx[k] >= 0 && g_haptic_run[k]) hx_stop(k);
        g_haptic_run[k] = 0;
        return;
    }
    if (g_haptic_fx[k] < 0) {
        g_haptic_fx[k] = hx_new(k, e);
        if (g_haptic_fx[k] < 0) { rt_log("input: force effect %d: %s", k, SDL_GetError()); return; }
    } else if (memcmp(&g_haptic_sent[k], e, sizeof *e)) hx_update(k, e);
    g_haptic_sent[k] = *e;
    if (!g_haptic_run[k] || restart) { hx_run(k); g_haptic_run[k] = 1; }
}

/* Vibration k (effects 1 and 2). A change waits until the one playing is at the end of a cycle, WAVE_HOLD ms or more
 * after the last, and goes on at the phase it is at: whether or not the driver starts it over, whole cycles are
 * played and the force's mean stays 0. */
#define WAVE_HOLD 200u
static struct { SDL_HapticEffect want; uint32_t at; float phase; uint32_t cycle; int pending; } g_wave[2];
static void wave_run(int k, SDL_HapticEffect *e, int on) {
    uint32_t now = plat_ticks_ms();
    float pos = 0;
    if (on && g_haptic_run[1 + k]) {
        if (!memcmp(&g_wave[k].want, e, sizeof *e)) { g_wave[k].pending = 0; return; }
        pos = g_wave[k].phase + (float)(now - g_wave[k].at) / (float)g_wave[k].want.periodic.period;
        if (!g_wave[k].pending || now - g_wave[k].at < WAVE_HOLD || (uint32_t)pos == g_wave[k].cycle) {
            g_wave[k].pending = 1; g_wave[k].cycle = (uint32_t)pos;
            return;
        }
        pos -= (float)(uint32_t)pos;
    }
    g_wave[k].pending = 0;
    if (on) { g_wave[k].want = *e; g_wave[k].at = now; g_wave[k].phase = pos; }
    e->periodic.phase = (Uint16)(pos * 36000.0f);
    fx_run(1 + k, e, on, 0);
}

static Sint16 s16(float v) { v *= 32767.0f; return (Sint16)(v > 32767 ? 32767 : v < -32767 ? -32767 : v); }
static Uint16 u16(float v) { v = v < 0 ? -v : v; v *= 65535.0f; return (Uint16)(v > 65535 ? 65535 : v); }

static void haptic_apply(void) {
    SDL_HapticEffect e;
    const WheelFx *f = &g_fx;
    float g = f->gain < 0 ? -f->gain : f->gain;
    int inv = f->gain < 0, k;
    uint32_t now = plat_ticks_ms();      /* the clock of the knock's end (dinput.c) */
    static uint32_t knock_was;
    if (!g_haptic && !g_ffsim) return;
    if (g_haptic_emulate) {
        float pos = g_wheel ? SDL_JoystickGetAxis(g_wheel, g_wheel_steer) / 32768.0f : 0;
        float force = f->on ? wheelfx_force(f, pos, now) : (inv ? 0.25f : -0.25f) * pos;   /* outside a race: light centring */
        memset(&e, 0, sizeof e);
        e.type = SDL_HAPTIC_CONSTANT;
        e.constant.direction.type = SDL_HAPTIC_CARTESIAN;
        e.constant.direction.dir[0] = -1;  /* a direction is where the force comes from: + pushes to the right */
        e.constant.length = SDL_HAPTIC_INFINITY;
        e.constant.level = s16(force);
        fx_run(3, &e, 1, 0);
        return;
    }
    /* the spring: the game's in a race, a light one outside */
    memset(&e, 0, sizeof e);
    e.type = SDL_HAPTIC_SPRING;
    e.condition.direction.type = SDL_HAPTIC_CARTESIAN;
    e.condition.direction.dir[0] = 1;
    e.condition.length = SDL_HAPTIC_INFINITY;
    if (f->on && f->spring) {
        /* an inverted wheel: the pull goes to the other side (offset and coefficients swap sides) */
        e.condition.center[0] = s16(inv ? -f->offset : f->offset);
        e.condition.right_coeff[0] = s16((inv ? f->neg_coef : f->pos_coef) * g);
        e.condition.left_coeff[0] = s16((inv ? f->pos_coef : f->neg_coef) * g);
        e.condition.right_sat[0] = u16((inv ? f->neg_sat : f->pos_sat) * g);
        e.condition.left_sat[0] = u16((inv ? f->pos_sat : f->neg_sat) * g);
        e.condition.deadband[0] = u16(f->dead);
    } else {
        e.condition.right_coeff[0] = e.condition.left_coeff[0] = s16(0.25f);
        e.condition.right_sat[0] = e.condition.left_sat[0] = u16(0.4f);
    }
    fx_run(0, &e, 1, 0);
    for (k = 0; k < 2; k++) {           /* the vibrations along the steering axis */
        int on = f->on && f->wave[k].on;
        memset(&e, 0, sizeof e);
        /* the game's square waves too (#29): PXN's wheels claim every shape but play only sines (Linux's
         * hid-universal-pidff sends them nothing else); the triangles sent before pulled a V99 to one side */
        e.type = SDL_HAPTIC_SINE;
        e.periodic.direction.type = SDL_HAPTIC_CARTESIAN;
        e.periodic.direction.dir[0] = 1;
        e.periodic.length = SDL_HAPTIC_INFINITY;
        e.periodic.period = (Uint16)(f->wave[k].period_us / 1000u ? f->wave[k].period_us / 1000u : 1u);
        e.periodic.magnitude = s16(f->wave[k].mag * g);
        wave_run(k, &e, on);
    }
    {   /* the jolt: a 20 Hz knock for its time */
        int32_t left = (int32_t)(f->knock_until - now);
        int on = f->on && f->knock > 0 && left > 0, cycles = on && left > 75 ? (left + 25) / 50 : 1;
        static int side = 1;
        if (on && g_haptic_run[3] && f->knock_until == knock_was) return;   /* it is playing */
        if (on) side = -side;            /* one jolt may cut the last one short: they start to either side in turn */
        memset(&e, 0, sizeof e);
        e.type = SDL_HAPTIC_SINE;
        e.periodic.direction.type = SDL_HAPTIC_CARTESIAN;
        e.periodic.direction.dir[0] = 1;
        e.periodic.period = (Uint16)(on && left > cycles ? left / cycles : 1);   /* about 50 ms: whole cycles */
        e.periodic.length = (Uint32)(cycles * e.periodic.period);
        e.periodic.magnitude = (Sint16)(side * s16(f->knock * 0.8f * g));
        fx_run(3, &e, on, on);
        knock_was = on ? f->knock_until : 0;
    }
}

int input_wheel(void) {
    int r;
    if (x86_det) return 0;
    SDL_LockMutex(g_m);
    r = g_haptic != NULL || g_ffsim != NULL;
    SDL_UnlockMutex(g_m);
    return r;
}

void input_wheel_fx(const WheelFx *fx) {
    SDL_LockMutex(g_m);
    g_fx = *fx;
    if (!g_haptic_emulate) haptic_apply();
    SDL_UnlockMutex(g_m);
}

/* ---- the mouse (#12) ---------------------------------------------------------------------------
 * Its position over the game's picture, as 0..1 across it (gfx_window_to_game), and its buttons and
 * wheel; dinput.c makes the game's own pointer follow it. Over the picture the system's cursor is
 * hidden: the game draws its pointer itself. Tests: NFS3_TEST_MOUSE=ms:u,v[,click];... moves it (and
 * clicks the left button with ,1: pressed, released 120 ms later, as a hand does) at those times on
 * the key script's clock, det mode too. */
int gfx_window_to_game(int x, int y, float *u, float *v);
static float g_mouse_u, g_mouse_v;
static int g_mouse_moved, g_mouse_wheel, g_cursor_hidden = -1;
static struct { uint8_t button, down; } g_mouse_q[64];
static unsigned g_mouse_qh, g_mouse_qn;

static void mouse_button(int b, int down) {   /* under g_m */
    if (g_mouse_qn == 64) return;
    g_mouse_q[(g_mouse_qh + g_mouse_qn++) & 63].button = (uint8_t)b;
    g_mouse_q[(g_mouse_qh + g_mouse_qn - 1) & 63].down = (uint8_t)down;
}

static void mouse_script(void) {        /* under g_m */
    static const char *next;
    static int started;
    static uint32_t release_at;
    const char *t = getenv("NFS3_TEST_MOUSE");
    uint32_t now = x86_det || rt_fixclock ? rt_guest_ms() : SDL_GetTicks();
    if (!t) return;
    if (!started) { started = 1; next = t; }
    if (release_at && now >= release_at) { mouse_button(0, 0); release_at = 0; }
    while (next && *next) {
        unsigned ms; float u, v; int click = 0, n = 0;
        if (sscanf(next, "%u:%f,%f%n,%d%n", &ms, &u, &v, &n, &click, &n) < 3) { next = NULL; break; }
        if (now < ms) break;
        g_mouse_u = u; g_mouse_v = v; g_mouse_moved = 1;
        if (click) { mouse_button(0, 1); release_at = now + 120; }
        rt_log("input: test mouse at %.3f,%.3f%s", (double)u, (double)v, click ? ", click" : "");
        next = strchr(next + n, ';');
        if (next) next++;
    }
}

int input_mouse_pos(float *u, float *v) {
    int r;
    SDL_LockMutex(g_m);
    mouse_script();
    r = g_mouse_moved;
    if (r) { *u = g_mouse_u; *v = g_mouse_v; g_mouse_moved = 0; }
    SDL_UnlockMutex(g_m);
    return r;
}

int input_mouse_button(int *button, int *down) {
    int r = 0;
    SDL_LockMutex(g_m);
    if (g_mouse_qn) {
        *button = g_mouse_q[g_mouse_qh & 63].button; *down = g_mouse_q[g_mouse_qh & 63].down;
        g_mouse_qh++; g_mouse_qn--; r = 1;
    }
    SDL_UnlockMutex(g_m);
    return r;
}

int input_mouse_wheel(void) {
    int r;
    SDL_LockMutex(g_m);
    r = g_mouse_wheel; g_mouse_wheel = 0;
    SDL_UnlockMutex(g_m);
    return r;
}

static void mouse_event(const SDL_Event *e) {   /* under g_m, render thread */
    float u, v;
    if (e->type == SDL_MOUSEMOTION) {
        int over;
        if (!gfx_window_to_game(e->motion.x, e->motion.y, &u, &v)) return;
        g_mouse_u = u; g_mouse_v = v; g_mouse_moved = 1;
        over = u >= 0 && u <= 1 && v >= 0 && v <= 1;
        if (over != g_cursor_hidden) { SDL_ShowCursor(over ? SDL_DISABLE : SDL_ENABLE); g_cursor_hidden = over; }
    } else if (e->type == SDL_MOUSEBUTTONDOWN || e->type == SDL_MOUSEBUTTONUP) {
        static const int8_t map[] = {-1, 0, 2, 1, 3};   /* SDL: left, middle, right, X1 */
        int b = e->button.button < sizeof map ? map[e->button.button] : -1;
        if (b >= 0) mouse_button(b, e->type == SDL_MOUSEBUTTONDOWN);
    } else if (e->type == SDL_MOUSEWHEEL) {
        g_mouse_wheel += e->wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -e->wheel.y : e->wheel.y;
    }
}

/* called on the render thread for every SDL event */
void input_sdl_event(const SDL_Event *e) {
    if (x86_det) return;                /* det mode: only the key script */
    SDL_LockMutex(g_m);
    if (e->type == SDL_MOUSEMOTION || e->type == SDL_MOUSEBUTTONDOWN || e->type == SDL_MOUSEBUTTONUP ||
        e->type == SDL_MOUSEWHEEL) {
        mouse_event(e);
    } else if (e->type == SDL_KEYDOWN || e->type == SDL_KEYUP) {
        uint8_t d = dik_of(e->key.keysym.scancode);
        int down = e->type == SDL_KEYDOWN;
        if (d && !e->key.repeat) keyq_set(d, down);
    } else if (e->type == SDL_JOYDEVICEADDED && !g_wheel &&
               (!SDL_IsGameController(e->jdevice.which) || SDL_JoystickGetDeviceType(e->jdevice.which) == SDL_JOYSTICK_TYPE_WHEEL)) {
        wheel_open(e->jdevice.which);
    } else if (e->type == SDL_JOYDEVICEREMOVED && g_wheel && e->jdevice.which == SDL_JoystickInstanceID(g_wheel)) {
        rt_log("input: the wheel is gone");
        wheel_close();
    } else if (e->type == SDL_CONTROLLERDEVICEADDED && (!g_pad || !g_pad2) &&
               SDL_JoystickGetDeviceType(e->cdevice.which) != SDL_JOYSTICK_TYPE_WHEEL) {
        SDL_GameController *p = SDL_GameControllerOpen(e->cdevice.which);
        if (p == g_pad || p == g_pad2) ;   /* already open */
        else if (!g_pad) g_pad = p;
        else g_pad2 = p;
    } else if (e->type == SDL_CONTROLLERDEVICEREMOVED) {
        if (g_pad && e->cdevice.which == SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(g_pad))) {
            SDL_GameControllerClose(g_pad);
            g_pad = g_pad2; g_pad2 = NULL;
        } else if (g_pad2 && e->cdevice.which == SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(g_pad2))) {
            SDL_GameControllerClose(g_pad2);
            g_pad2 = NULL;
        }
    }
    SDL_UnlockMutex(g_m);
}

static void read_pad(SDL_GameController *gc, InputPad *pad) {   /* under g_m */
    static const SDL_GameControllerButton b[PAD_COUNT] = {
        SDL_CONTROLLER_BUTTON_A, SDL_CONTROLLER_BUTTON_B, SDL_CONTROLLER_BUTTON_X, SDL_CONTROLLER_BUTTON_Y,
        SDL_CONTROLLER_BUTTON_LEFTSHOULDER, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, SDL_CONTROLLER_BUTTON_INVALID,
        SDL_CONTROLLER_BUTTON_INVALID, SDL_CONTROLLER_BUTTON_BACK, SDL_CONTROLLER_BUTTON_START,
        SDL_CONTROLLER_BUTTON_LEFTSTICK, SDL_CONTROLLER_BUTTON_RIGHTSTICK, SDL_CONTROLLER_BUTTON_DPAD_UP,
        SDL_CONTROLLER_BUTTON_DPAD_DOWN, SDL_CONTROLLER_BUTTON_DPAD_LEFT, SDL_CONTROLLER_BUTTON_DPAD_RIGHT,
    };
    int i;
    memset(pad, 0, sizeof *pad);
    if (!gc) return;
    pad->connected = 1;
    pad->lx = SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_LEFTX);
    pad->ly = SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_LEFTY);
    pad->rx = SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_RIGHTX);
    pad->ry = SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_RIGHTY);
    pad->l2 = (uint8_t)(SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_TRIGGERLEFT) >> 7);
    pad->r2 = (uint8_t)(SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) >> 7);
    for (i = 0; i < PAD_COUNT; i++)
        if (b[i] != SDL_CONTROLLER_BUTTON_INVALID && SDL_GameControllerGetButton(gc, b[i])) pad->buttons |= 1u << i;
    if (pad->l2 > 64) pad->buttons |= 1u << PAD_L2;
    if (pad->r2 > 64) pad->buttons |= 1u << PAD_R2;
}

/* a pedal 0..255 from its resting end */
static uint8_t pedal(int a) {
    int v, r;
    float f;
    if (a < 0 || a >= 16 || !g_wheel_known[a]) return 0;
    v = SDL_JoystickGetAxis(g_wheel, a); r = g_wheel_rest[a];
    f = (float)(r > 0 ? r - v : v - r) / 65535.0f;
    return (uint8_t)(f <= 0 ? 0 : f >= 1 ? 255 : f * 255.0f + 0.5f);
}

/* the wheel into player 1's pad: its steering where it turns further than the stick is pushed, the
 * pedals where they press further than the triggers, the buttons added */
static void read_wheel(InputPad *pad) {  /* under g_m */
    float x;
    int i, n, h;
    if (!g_wheel) return;
    test_wheel(g_wheel, 0);
    if (!g_wheel_all_known) g_wheel_all_known = wheel_assign();
    pad->connected = 1;
    x = SDL_JoystickGetAxis(g_wheel, g_wheel_steer) / 32768.0f * g_wheel_scale;
    if (x > 1) x = 1;
    if (x < -1) x = -1;
    if (abs((int)(x * 32767)) > abs(pad->lx)) pad->lx = (int16_t)(x * 32767);
    if (!g_wheel_is_wheel) {            /* a joystick: its own axes as well (#22) */
        pad->jraw = 1;
        pad->jn = SDL_min(g_wheel_naxes, 8);
        pad->pad_l2 = pad->l2; pad->pad_r2 = pad->r2;
        for (i = 0; i < pad->jn; i++) pad->jaxis[i] = SDL_JoystickGetAxis(g_wheel, i);
        /* a pedal in Y's place rests at one end: as Y it read full gas or full brake for ever (nfspu #2) */
        if (g_wheel_naxes > 1 && (!g_wheel_known[1] || g_wheel_rest[1])) pad->jaxis[1] = 0;
    }
    if (g_wheel_lever >= 0 && g_wheel_is_wheel) {   /* a joystick's Y reaches the game as Y itself (#22) */
        int v = SDL_JoystickGetAxis(g_wheel, g_wheel_lever);   /* -32768..32767: -v >> 7 reaches 256 */
        uint8_t gas = (uint8_t)(v < 0 ? SDL_min((-v) >> 7, 255) : 0), brk = (uint8_t)(v > 0 ? SDL_min(v >> 7, 255) : 0);
        if (gas > pad->r2) pad->r2 = gas;
        if (brk > pad->l2) pad->l2 = brk;
    } else if (g_wheel_lever < 0) {
        uint8_t gas = pedal(g_wheel_gas), brk = pedal(g_wheel_brake);
        pad->own_pedals = g_wheel_gas >= 0 && g_wheel_brake >= 0;
        if (gas > pad->r2) pad->r2 = gas;
        if (brk > pad->l2) pad->l2 = brk;
    }
    n = SDL_JoystickNumButtons(g_wheel);
    for (i = 0; i < n && i < 32; i++) {
        int m = g_wheel_map[i], x = g_wheel_ext[i];
        if (!SDL_JoystickGetButton(g_wheel, i)) continue;
        if (x >= 0) { pad->ext |= 1u << x; pad->ext_pad[x] = (int8_t)m; }
        else if (m >= 0) {
            pad->buttons |= 1u << m;
            if (m == PAD_L2 || m == PAD_R2) pad->wheel_lr |= 1u << m;
        }
    }
    if (SDL_JoystickNumHats(g_wheel) > 0) {
        h = SDL_JoystickGetHat(g_wheel, 0);
        if (h & SDL_HAT_UP) pad->buttons |= 1u << PAD_UP;
        if (h & SDL_HAT_DOWN) pad->buttons |= 1u << PAD_DOWN;
        if (h & SDL_HAT_LEFT) pad->buttons |= 1u << PAD_LEFT;
        if (h & SDL_HAT_RIGHT) pad->buttons |= 1u << PAD_RIGHT;
    }
    if (SDL_GetTicks() - g_wheel_log >= 10000u) {   /* the log shows what the wheel sends */
        g_wheel_log = SDL_GetTicks();
        rt_log("input: wheel steering %.2f, accelerator %d, brake %d, buttons %x, extra %x", (double)x,
               g_wheel_lever >= 0 ? -1 : pedal(g_wheel_gas), g_wheel_lever >= 0 ? -1 : pedal(g_wheel_brake), pad->buttons, pad->ext);
    }
}

void input_poll(uint8_t keys[256], InputPad *pad) {
    SDL_LockMutex(g_m);
    script_run();
    keyq_state(keys);
    read_pad(g_pad, pad);
    if (!x86_det) {
        read_wheel(pad);
        if (g_haptic_emulate || g_wave[0].pending || g_wave[1].pending) haptic_apply();
    }
    keyq_pad(pad);
    SDL_UnlockMutex(g_m);
}

/* The name the game shows for joystick pad (0 player 1's, 1 the second), as the original shows each
 * device's own (#17): player 1's wheel, else its controller; NULL when there is none, or in det mode. */
const char *input_pad_name(int pad) {
    static char name[2][128];
    const char *n = NULL;
    if (x86_det || pad < 0 || pad > 1) return NULL;
    SDL_LockMutex(g_m);
    if (pad == 0) n = g_wheel ? SDL_JoystickName(g_wheel) : g_pad ? SDL_GameControllerName(g_pad) : NULL;
    else n = g_pad2 ? SDL_GameControllerName(g_pad2) : NULL;
    if (n && *n) {                      /* long names end at a word, to fit the menus' boxes: */
        size_t k;                       /* "Logitech G923 Racing Wheel for PlayStation and PC" */
        SDL_strlcpy(name[pad], n, sizeof name[pad]);
        if (strlen(name[pad]) > 28) {
            for (k = 28; k > 8 && name[pad][k] != ' '; k--) ;
            name[pad][k > 8 ? k : 28] = 0;
        }
    }
    SDL_UnlockMutex(g_m);
    return n && *n ? name[pad] : NULL;
}

/* Two joysticks when a second controller is connected when the game looks (SDL reports the ones
 * present at start-up right away), or when the key script works a second pad. */
int input_pads(void) {
    int n;
    SDL_LockMutex(g_m);
    script_run();
    {   /* game controllers present (SDL may not have sent their events yet); a wheel is player 1's */
        int i, c = 0;
        for (i = 0; i < SDL_NumJoysticks(); i++)
            if (SDL_IsGameController(i) && SDL_JoystickGetDeviceType(i) != SDL_JOYSTICK_TYPE_WHEEL) c++;
        n = g_pad2 || keyq_pad2_used() || c >= 2 ? 2 : 1;
    }
    SDL_UnlockMutex(g_m);
    return n;
}

void input_poll_pad2(InputPad *pad) {
    SDL_LockMutex(g_m);
    read_pad(g_pad2, pad);
    keyq_pad2(pad);
    SDL_UnlockMutex(g_m);
}

void input_split(int on) { (void)on; }   /* each controller is one player's here */

void input_rumble2(float large, float small) {
    SDL_LockMutex(g_m);
    if (g_pad2) SDL_GameControllerRumble(g_pad2, (Uint16)(large * 65535.0f), (Uint16)(small * 65535.0f), 0xFFFF);
    SDL_UnlockMutex(g_m);
}

int input_key_event(uint8_t *dik, int *down) {
    int r;
    SDL_LockMutex(g_m);
    script_run();
    r = keyq_event(dik, down);
    SDL_UnlockMutex(g_m);
    return r;
}

int input_key_msg(uint8_t *dik, int *down) {
    int r;
    SDL_LockMutex(g_m);
    script_run();
    r = keyq_msg(dik, down);
    SDL_UnlockMutex(g_m);
    return r;
}

void input_rumble(float large, float small) {
    SDL_LockMutex(g_m);
    if (g_pad) SDL_GameControllerRumble(g_pad, (Uint16)(large * 65535.0f), (Uint16)(small * 65535.0f), 0xFFFF);
    SDL_UnlockMutex(g_m);
}

/* The PC has a keyboard: no on-screen one. For testing the consoles' path, NFS3_OSK=<text> makes
 * every text edit act as if the on-screen keyboard returned that text (NFS3_OSK=- : cancelled). */
static int osk_open;
int input_osk_open(const char *title, const char *text, int maxlen) {
    (void)title; (void)maxlen;
    if (!getenv("NFS3_OSK")) return -1;
    rt_log("osk: open (test), text \"%s\"", text);
    osk_open = 1;
    return 0;
}
void input_osk_close(void) { osk_open = 0; }
int input_osk_poll(char *out, int size) {
    const char *t = getenv("NFS3_OSK");
    if (!osk_open || !t) return -1;
    osk_open = 0;
    if (!strcmp(t, "-")) return -1;
    snprintf(out, (size_t)size, "%s", t);
    return 1;
}
