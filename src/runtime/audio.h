/* Host audio output as the native sound module (src/sound/eacsnd.c) uses it: one stream of
 * interleaved signed 16-bit samples, fed from the game's own mixer: stereo, or with surround as many
 * channels as the host's speakers (SDL's orders: 4 quad, 6 5.1, 8 7.1). One implementation per
 * platform; the consoles are stereo. */
#ifndef AUDIO_H
#define AUDIO_H

#include <stdint.h>

int audio_open(uint32_t rate, int surround);   /* 1 on success */
int audio_channels(void);               /* of the open stream: 2, 4, 6 or 8 */
void audio_close(void);
uint32_t audio_queued(void);            /* frames written but not yet played */
void audio_push(const int16_t *frames_, uint32_t frames);   /* audio_channels() samples a frame */

#endif
