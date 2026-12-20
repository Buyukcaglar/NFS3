/* PS3 audio output (audio.h): one libaudio port, 48 kHz, 2 channels, 8 blocks of 256 samples.
 * The sound module pushes the game's mix (44.1 or 22.05 kHz, 16-bit stereo) into a ring from the
 * game thread; a thread woken by the port's notify queue resamples it into the next port block.
 * One writer and one reader, so the ring needs no lock: each side only moves its own index. */
#include <audio/audio.h>
#include <ppu-types.h>
#include <string.h>
#include <sys/event_queue.h>
#include <sys/thread.h>

#include "audio.h"
#include "rt.h"

#define RING 16384u                     /* frames; a power of two */
#define OUT_RATE 48000u

static int16_t ring[RING * 2];
static volatile uint32_t wpos, rpos;    /* frames written / consumed, wrapping */
static uint32_t step;                   /* source frames per output frame, 16.16 */
static uint32_t frac;                   /* position between rpos and rpos + 1, 16.16 */

static u32 port;
static audioPortConfig cfg;
static sys_event_queue_t evq;
static u64 evkey;
static volatile int running;
static int ready;                       /* libaudio and the port are open */
static sys_ppu_thread_t tid;
static uint32_t underruns;

static void fill(float *dst) {
    uint32_t i, r = rpos, avail = wpos - r;
    for (i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
        if (avail < 2) {                /* starved: silence, keep the position */
            dst[2 * i] = dst[2 * i + 1] = 0.0f;
            if (i == 0) underruns++;
            continue;
        }
        {
            const int16_t *a = &ring[(r & (RING - 1)) * 2], *b = &ring[((r + 1) & (RING - 1)) * 2];
            float t = (float)frac * (1.0f / 65536.0f);
            dst[2 * i] = ((float)a[0] + ((float)b[0] - (float)a[0]) * t) * (1.0f / 32768.0f);
            dst[2 * i + 1] = ((float)a[1] + ((float)b[1] - (float)a[1]) * t) * (1.0f / 32768.0f);
        }
        frac += step;
        r += frac >> 16;
        avail -= frac >> 16;
        frac &= 0xFFFFu;
    }
    __sync_synchronize();               /* samples read before the index moves */
    rpos = r;
}

static void audio_loop(void *arg) {
    float block[2 * AUDIO_BLOCK_SAMPLES];
    (void)arg;
    while (running) {
        sys_event_t ev;
        u64 cur;
        f32 *dst;
        sysEventQueueReceive(evq, &ev, 20 * 1000);
        cur = *(volatile u64 *)(u64)cfg.readIndex;
        dst = (f32 *)(u64)cfg.audioDataStart + cfg.channelCount * AUDIO_BLOCK_SAMPLES * (u32)((cur + 1) % cfg.numBlocks);
        fill(block);
        memcpy(dst, block, sizeof block);
        {   /* a level line about every 5 s, so the log shows the sound is not silent */
            static uint32_t n, starved0;
            static float peak;
            int i;
            for (i = 0; i < 2 * AUDIO_BLOCK_SAMPLES; i++) { float v = block[i] < 0 ? -block[i] : block[i]; if (v > peak) peak = v; }
            if (++n % 1000 == 0) {
                rt_log("audio: peak %.2f, %u starved blocks, %u frames queued", (double)peak, underruns - starved0, wpos - rpos);
                peak = 0; starved0 = underruns;
            }
        }
    }
    sysThreadExit(0);
}

int audio_channels(void) { return 2; }

int audio_open(uint32_t rate, int surround) {
    audioPortParam p;
    (void)surround;               /* stereo only */
    if (!rate) return 0;
    step = (uint32_t)(((uint64_t)rate << 16) / OUT_RATE);
    wpos = rpos = 0; frac = 0;
    if (ready) return 1;                /* the port stays open between starts; only the rate changes */
    if (audioInit() != 0) { rt_log("audio: audioInit failed"); return 0; }
    p.numChannels = AUDIO_PORT_2CH;
    p.numBlocks = AUDIO_BLOCK_8;
    p.attrib = AUDIO_PORT_INITLEVEL;
    p.level = 1.0f;
    if (audioPortOpen(&p, &port) != 0) { rt_log("audio: audioPortOpen failed"); audioQuit(); return 0; }
    audioGetPortConfig(port, &cfg);
    audioCreateNotifyEventQueue(&evq, &evkey);
    audioSetNotifyEventQueue(evkey);
    sysEventQueueDrain(evq);
    memset((void *)(u64)cfg.audioDataStart, 0, cfg.portSize);
    running = 1;
    audioPortStart(port);
    sysThreadCreate(&tid, audio_loop, NULL, 400, 0x10000, THREAD_JOINABLE, (char *)"audio");
    ready = 1;
    rt_log("audio: port %u, %u Hz resampled to %u Hz", port, rate, OUT_RATE);
    return 1;
}

void audio_close(void) {
    u64 rv;
    if (!ready) return;
    ready = 0;
    running = 0;
    sysThreadJoin(tid, &rv);
    audioPortStop(port);
    audioRemoveNotifyEventQueue(evkey);
    audioPortClose(port);
    sysEventQueueDestroy(evq, 0);
    audioQuit();
    if (underruns) rt_log("audio: %u blocks started starved", underruns);
}

/* frames pushed but not yet played: what the ring holds, plus about two port blocks in flight */
uint32_t audio_queued(void) {
    uint32_t inring = wpos - rpos;
    return inring + (uint32_t)(((uint64_t)2 * AUDIO_BLOCK_SAMPLES * step) >> 16);
}

void audio_push(const int16_t *lr, uint32_t frames) {
    uint32_t w = wpos, room = RING - 1 - (w - rpos), i;
    if (!ready) return;
    if (frames > room) frames = room;   /* full: drop the rest (the sound module keeps 80 ms queued) */
    for (i = 0; i < frames; i++) {
        ring[(w & (RING - 1)) * 2] = lr[2 * i];
        ring[(w & (RING - 1)) * 2 + 1] = lr[2 * i + 1];
        w++;
    }
    __sync_synchronize();               /* samples written before the index moves */
    wpos = w;
}
