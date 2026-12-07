/* Test autopilot for benchmark races (autopilot.c). */
#ifndef AUTOPILOT_H
#define AUTOPILOT_H

#include "input.h"

/* While a race runs: steer the pad's left stick along the road and set gas / brake; returns 0 (pad
 * untouched) when no race is running. */
int autopilot_drive(InputPad *pad);

/* Debug aid (PC: NFS3_CARLOG=1; PS3: the one-shot file USER/carlog): twice a second while a race runs,
 * log each car's road node, its distance from the road's centre line, its heading against the road's
 * and its speed. Called at each presented frame. */
extern int autopilot_carlog_on;
/* Debug aid with it (PS3: a number of ms in USER/carlog): every 20 s of a race one frame is held that
 * long, as a console's one-off long frames hold it, to see what the game makes of the long step. */
extern uint32_t autopilot_hitch_ms;
void autopilot_carlog(void);

#endif
