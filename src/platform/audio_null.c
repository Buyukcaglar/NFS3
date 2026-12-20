/* No audio output yet (consoles until their audio ports are written): the sound module reports
 * no driver and the game runs silent. */
#include "audio.h"

int audio_open(uint32_t rate, int surround) { (void)rate; (void)surround; return 0; }
int audio_channels(void) { return 2; }
void audio_close(void) {}
uint32_t audio_queued(void) { return 0; }
void audio_push(const int16_t *lr, uint32_t frames) { (void)lr; (void)frames; }
