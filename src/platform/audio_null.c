/* No audio output yet (consoles until their audio ports are written): the sound module reports
 * no driver and the game runs silent. */
#include "audio.h"

int audio_open(uint32_t rate) { (void)rate; return 0; }
void audio_close(void) {}
uint32_t audio_queued(void) { return 0; }
void audio_push(const int16_t *lr, uint32_t frames) { (void)lr; (void)frames; }
