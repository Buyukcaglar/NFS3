/* Host input as the DirectInput layer (dinput.c) consumes it. One implementation per platform:
 * SDL on PC, the pad library on PS3 and Vita. */
#ifndef INPUT_H
#define INPUT_H

#include <stdint.h>

/* buttons, in the order the DirectInput joystick reports them (button 0 first) */
enum {
    PAD_CROSS, PAD_CIRCLE, PAD_SQUARE, PAD_TRIANGLE, PAD_L1, PAD_R1, PAD_L2, PAD_R2,
    PAD_SELECT, PAD_START, PAD_L3, PAD_R3, PAD_UP, PAD_DOWN, PAD_LEFT, PAD_RIGHT, PAD_COUNT
};

typedef struct InputPad {
    int connected;
    int16_t lx, ly, rx, ry;             /* -32768..32767, +y down */
    uint8_t l2, r2;                     /* analog triggers 0..255 */
    uint32_t buttons;                   /* 1 << PAD_* */
    int own_pedals;                     /* a wheel with a separate axis for each pedal is in use (PC) */
    /* PC: a wheel's buttons beyond the pad's, which are joystick buttons 17 up of their own (#11) */
    uint32_t wheel_lr;                  /* 1 << PAD_L2 / PAD_R2: held by a wheel button, not by a pedal or trigger */
    uint32_t ext;                       /* 1 << n: extra button n is down */
    int8_t ext_pad[16];                 /* the pad button extra n works as until it is bound itself, -1 none */
    /* PC: a joystick that is not a wheel (a flight stick, a HOTAS) also shows its own first eight axes as
     * the game's X, Y, Z, Rx, Ry, Rz and two sliders, as DirectInput did, so each can be bound (#22) */
    int jraw;                           /* jaxis[] is set */
    int jn;                             /* how many it has, at most 8 */
    int16_t jaxis[8];                   /* -32768..32767 as the device reports them */
    uint8_t pad_l2, pad_r2;             /* with jraw: l2, r2 of a controller alone, without the joystick's axes taken as pedals */
} InputPad;

/* Current state: keys[] indexed by DirectInput key code (DIK_*), non-zero = down. */
void input_poll(uint8_t keys[256], InputPad *pad);
/* Next queued key transition since the last call; returns 0 when there is none. */
int input_key_event(uint8_t *dik, int *down);
/* The same transitions in a second queue, for the game window's WM_KEYDOWN / WM_KEYUP (the movie
 * player and other code that does not use DirectInput). */
int input_key_msg(uint8_t *dik, int *down);
/* Rumble, 0..1 each: large (low frequency) and small (high frequency) motor. */
void input_rumble(float large, float small);
/* Split screen (the game's Two Players mode): a second pad for player 2.
 * input_pads: how many pads to offer the game as joysticks, asked when it enumerates them (once, at
 * start-up): 2 where a second pad can take part (PS3 always: pads connect later), else 1.
 * input_poll_pad2: the second pad. While input_split(1) is on (the game has player 2's joystick in
 * use) that pad belongs to player 2 alone; otherwise every pad also drives input_poll's pad.
 * input_rumble2: the second pad's motors. */
int input_pads(void);
void input_poll_pad2(InputPad *pad);
void input_split(int on);
void input_rumble2(float large, float small);
/* Steering wheels: real forces instead of rumble. dinput.c keeps the game's four effects (a centring
 * spring on the steering axis, two vibrations, a jolt) and hands their state over whenever it changes;
 * the platform plays it on a wheel: SDL_Haptic effects on PC, Logitech's own protocol on PS3. Forces
 * are along the steering axis, + to the right, 1 = the wheel's strongest. */
typedef struct WheelFx {
    int on;                             /* 0: none from the game (menus, pause): only a light centring */
    float gain;                         /* the game's force strength times the port's (wheel_force) */
    /* the game's condition effect on the steering axis (DICONDITION, scaled to -1..1) */
    int spring;
    float offset, pos_coef, neg_coef, pos_sat, neg_sat, dead;
    /* the game's vibrations (periodic effects), without a direction: along the steering axis;
     * [0] the square one (crashes, rough ground), [1] the others (the engine's hum) */
    struct { int on, square; float mag; uint32_t period_us; } wave[2];
    /* the game's jolt (a constant force with no sideways direction): a short knock until this time */
    float knock;
    uint32_t knock_until;               /* plat_ticks_ms() */
} WheelFx;
/* 1 while player 1 drives a device that takes forces (dinput.c then sends no rumble to it) */
int input_wheel(void);
/* PC: the name of joystick pad 0 / 1 (the wheel's or controller's own), NULL for the default */
const char *input_pad_name(int pad);
void input_wheel_fx(const WheelFx *fx);
/* The force a WheelFx gives at a steering position (-1..1) and time, -1..1 (dinput.c): for a wheel
 * whose own effects cannot hold the game's (the PS3's constant force, updated every few ms). */
float wheelfx_force(const WheelFx *fx, float pos, uint32_t now_ms);

/* PC: the gear an H-shifter's lever is in (#24): 1 up, -1 reverse, 0 when it is in none or there is no
 * shifter. port.txt wheel_gears names its buttons; own: 1 they were given there, 0
 * found by themselves, -1 no shifter. */
int input_gear(int *own);
/* PC: a wheel's rev lights (#26). input_rev_lights: how many of the five steps are lit, 6 = all of them
 * flashing; to be called at every tick of a race: without a call for a moment they go out.
 * input_has_rev_lights: 1 while a wheel that has them is in use. */
int input_has_rev_lights(void);
void input_rev_lights(int n);

/* The mouse (PC only; consoles report none). input_mouse_pos: 1 when it moved since the last call,
 * with its position as 0..1 across the game's picture (beyond that outside it). input_mouse_button:
 * the next queued button change (0 left, 1 right, 2 middle, 3 the first extra), 0 when none.
 * input_mouse_wheel: wheel steps since the last call, + away from the user. */
int input_mouse_pos(float *u, float *v);
int input_mouse_button(int *button, int *down);
int input_mouse_wheel(void);

/* The system's on-screen keyboard (PS3 OSK, Vita IME dialog), for the game's text fields: open it
 * with a title and the current text (ASCII); then poll: 0 still open, 1 entered (ASCII text in out,
 * other characters dropped), -1 cancelled or not available. While it is open the pad reads as
 * released, so the game does not act on the keyboard's button presses. */
int input_osk_open(const char *title, const char *text, int maxlen);
int input_osk_poll(char *out, int size);
/* close an open on-screen keyboard (the game's text field went away first); input_osk_poll then
 * reports it finished */
void input_osk_close(void);

#endif
