/* PC reference build input: SDL keyboard and the first two SDL game controllers (the second for
 * player 2 in split screen).
 * Events arrive on the render thread (gfx_gl.c owns the window); the game reads the state from
 * its own threads, so everything here is under one mutex. */
#include <SDL2/SDL.h>
#include <stdlib.h>
#include <string.h>

#include "input.h"
#include "keyq.h"
#include "plat.h"
#include "rt.h"

static SDL_mutex *g_m;
static SDL_GameController *g_pad, *g_pad2;
static int g_script_loaded;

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
    SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER | SDL_INIT_HAPTIC);
}

/* called on the render thread for every SDL event */
void input_sdl_event(const SDL_Event *e) {
    if (x86_det) return;                /* det mode: only the key script */
    SDL_LockMutex(g_m);
    if (e->type == SDL_KEYDOWN || e->type == SDL_KEYUP) {
        uint8_t d = dik_of(e->key.keysym.scancode);
        int down = e->type == SDL_KEYDOWN;
        if (d && !e->key.repeat) keyq_set(d, down);
    } else if (e->type == SDL_CONTROLLERDEVICEADDED && (!g_pad || !g_pad2)) {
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

void input_poll(uint8_t keys[256], InputPad *pad) {
    SDL_LockMutex(g_m);
    script_run();
    keyq_state(keys);
    read_pad(g_pad, pad);
    keyq_pad(pad);
    SDL_UnlockMutex(g_m);
}

/* Two joysticks when a second controller is connected when the game looks (SDL reports the ones
 * present at start-up right away), or when the key script works a second pad. */
int input_pads(void) {
    int n;
    SDL_LockMutex(g_m);
    script_run();
    n = g_pad2 || keyq_pad2_used() || SDL_NumJoysticks() >= 2 ? 2 : 1;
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
