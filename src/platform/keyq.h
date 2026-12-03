/* Keyboard state and key-transition queues shared by the platform input layers (input.h):
 * one queue for DirectInput's buffered data, one for the game window's WM_KEYDOWN / WM_KEYUP.
 * Also the key script for unattended test runs: "t:k[+hold],..." presses DirectInput key k (hex)
 * t seconds after start-up for hold seconds (default 0.15), e.g. "5:01,9:1c,10:d0+0.5".
 * Codes from 0x100 work the pad instead: 0x100 + PAD_* holds that button; 0x200 left stick left,
 * 0x201 right, 0x202 up, 0x203 down; 0x204 L2 and 0x205 R2 fully pressed; 0x206 the test autopilot
 * (autopilot.h: steers along the road, gas and brake, while a race runs). A script using them makes
 * a pad present from the start (also on a PC without one), so the game sees its joystick.
 * Codes from 0x300 work a second pad the same way (0x300 + PAD_*; 0x400-0x405 its stick and
 * triggers), which also makes the game see two joysticks (split screen tests).
 * Not thread-safe: the caller serialises (the PC layer holds its mutex). */
#ifndef KEYQ_H
#define KEYQ_H

#include <stdint.h>

#include "input.h"

void keyq_set(uint8_t dik, int down);           /* a key changed: state and both queues */
void keyq_state(uint8_t keys[256]);             /* current state, indexed by DIK code */
int keyq_event(uint8_t *dik, int *down);        /* next transition for DirectInput, 0 = none */
int keyq_msg(uint8_t *dik, int *down);          /* next transition for window messages, 0 = none */
void keyq_script(const char *spec);             /* replace the key script (NULL or "" = none) */
void keyq_script_run(uint32_t now_ms);          /* apply the script's transitions that are due */
void keyq_pad(InputPad *pad);                   /* overlay the script's pad presses (if it has any) */
void keyq_pad2(InputPad *pad);                  /* the same for the second pad */
int keyq_pad2_used(void);                       /* the script works a second pad */

#endif
