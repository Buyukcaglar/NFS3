/* Test autopilot for benchmark races (autopilot.c). */
#ifndef AUTOPILOT_H
#define AUTOPILOT_H

#include "input.h"

/* While a race runs: steer the pad's left stick along the road and set gas / brake; returns 0 (pad
 * untouched) when no race is running. */
int autopilot_drive(InputPad *pad);

#endif
