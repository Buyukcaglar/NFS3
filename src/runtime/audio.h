/* Host audio output as the native sound module (src/sound/eacsnd.c) uses it: one stream of
 * interleaved signed 16-bit stereo, fed from the game's own mixer. One implementation per platform. */
#ifndef AUDIO_H
#define AUDIO_H

#include <stdint.h>

int audio_open(uint32_t rate);          /* 1 on success */
void audio_close(void);
uint32_t audio_queued(void);            /* frames written but not yet played */
void audio_push(const int16_t *lr, uint32_t frames);

#endif
