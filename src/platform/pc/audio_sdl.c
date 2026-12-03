/* PC reference build audio: an SDL queued output device. */
#include <SDL2/SDL.h>

#include "audio.h"
#include "rt.h"

static SDL_AudioDeviceID g_dev;

int audio_open(uint32_t rate) {
    SDL_AudioSpec want, have;
    if (g_dev) audio_close();
    if (SDL_InitSubSystem(SDL_INIT_AUDIO)) { rt_log("audio: %s", SDL_GetError()); return 0; }
    SDL_zero(want);
    want.freq = (int)rate;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = 512;
    g_dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (!g_dev) { rt_log("audio: %s", SDL_GetError()); return 0; }
    rt_log("audio: %u Hz stereo on %s", rate, SDL_GetCurrentAudioDriver());
    SDL_PauseAudioDevice(g_dev, 0);
    return 1;
}

void audio_close(void) {
    if (g_dev) SDL_CloseAudioDevice(g_dev);
    g_dev = 0;
}

uint32_t audio_queued(void) { return g_dev ? SDL_GetQueuedAudioSize(g_dev) / 4u : 0; }

void audio_push(const int16_t *lr, uint32_t frames) {
    if (g_dev) SDL_QueueAudio(g_dev, lr, frames * 4u);
}
