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
