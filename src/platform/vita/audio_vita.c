/* PS Vita audio output (audio.h): one main SceAudio port, 48 kHz stereo, 512 frames a block.
 * As on the PS3, the sound module pushes the game's mix (22.05 or 44.1 kHz, 16-bit stereo) into a
 * ring from the game thread, and a thread of its own resamples it into port blocks;
 * sceAudioOutOutput waits until the port takes the next one. One writer and one reader, so the
 * ring needs no lock: each side only moves its own index. */
#include <string.h>

#include <psp2/audioout.h>
#include <psp2/kernel/threadmgr.h>

#include "audio.h"
#include "rt.h"

#define RING 16384u                     /* frames; a power of two */
#define OUT_RATE 48000u
#define GRAIN 512u                      /* frames a block: 10.7 ms */

static int16_t ring[RING * 2];
static volatile uint32_t wpos, rpos;    /* frames written / consumed, wrapping */
static uint32_t step;                   /* source frames per output frame, 16.16 */
static uint32_t frac;
static int port = -1;
static volatile int running;
static SceUID tid = -1;
static uint32_t underruns;

static void fill(int16_t *dst) {
    uint32_t i, r = rpos, avail = wpos - r;
    for (i = 0; i < GRAIN; i++) {
        if (avail < 2) {                /* starved: silence, keep the position */
            dst[2 * i] = dst[2 * i + 1] = 0;
            if (i == 0) underruns++;
            continue;
        }
        {
            const int16_t *a = &ring[(r & (RING - 1)) * 2], *b = &ring[((r + 1) & (RING - 1)) * 2];
            int32_t t = (int32_t)frac;
            dst[2 * i] = (int16_t)(a[0] + (((b[0] - a[0]) * t) >> 16));
            dst[2 * i + 1] = (int16_t)(a[1] + (((b[1] - a[1]) * t) >> 16));
        }
        frac += step;
        r += frac >> 16;
        avail -= frac >> 16;
        frac &= 0xFFFFu;
    }
    __sync_synchronize();               /* samples read before the index moves */
    rpos = r;
}

static int audio_loop(SceSize args, void *argp) {
    extern void plat_fp_setup(void);
    static int16_t out[2][2 * GRAIN];
    int b = 0;
    uint32_t n = 0, starved0 = 0;
    int peak = 0;
    (void)args; (void)argp;
    plat_fp_setup();                    /* the game's mixing callbacks may run here */
    while (running) {
        uint32_t i;
        fill(out[b]);
        for (i = 0; i < 2 * GRAIN; i++) { int v = out[b][i] < 0 ? -out[b][i] : out[b][i]; if (v > peak) peak = v; }
        sceAudioOutOutput(port, out[b]);
        b ^= 1;
        if (++n % 500 == 0) {           /* a level line about every 5 s, so the log shows the sound is not silent */
            rt_log("audio: peak %.2f, %u starved blocks, %u frames queued", peak / 32768.0, underruns - starved0, wpos - rpos);
            peak = 0; starved0 = underruns;
        }
    }
    sceAudioOutOutput(port, NULL);      /* the last block played */
    return 0;
}

int audio_channels(void) { return 2; }

int audio_open(uint32_t rate, int surround) {
    (void)surround;               /* stereo only */
    if (!rate) return 0;
    step = (uint32_t)(((uint64_t)rate << 16) / OUT_RATE);
    wpos = rpos = 0; frac = 0;
    if (port >= 0) return 1;            /* the port stays open between starts; only the rate changes */
    port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_MAIN, GRAIN, OUT_RATE, SCE_AUDIO_OUT_MODE_STEREO);
    if (port < 0) { rt_log("audio: no output port (%08x)", (unsigned)port); return 0; }
    {
        int vol[2] = {SCE_AUDIO_VOLUME_0DB, SCE_AUDIO_VOLUME_0DB};
        sceAudioOutSetVolume(port, (SceAudioOutChannelFlag)(SCE_AUDIO_VOLUME_FLAG_L_CH | SCE_AUDIO_VOLUME_FLAG_R_CH), vol);
    }
    running = 1;
    tid = sceKernelCreateThread("nfs3_audio", audio_loop, 64, 0x4000, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL);
    if (tid < 0 || sceKernelStartThread(tid, 0, NULL) < 0) { rt_log("audio: no thread"); running = 0; return 0; }
    rt_log("audio: port %d, %u Hz resampled to %u Hz", port, rate, OUT_RATE);
    return 1;
}

void audio_close(void) {
    if (port < 0) return;
    running = 0;
    if (tid >= 0) sceKernelWaitThreadEnd(tid, NULL, NULL);
    sceAudioOutReleasePort(port);
    port = -1;
    if (underruns) rt_log("audio: %u blocks started starved", underruns);
}

/* frames pushed but not yet played: what the ring holds, plus about two port blocks in flight */
uint32_t audio_queued(void) {
    return (wpos - rpos) + (uint32_t)(((uint64_t)2 * GRAIN * step) >> 16);
}

void audio_push(const int16_t *lr, uint32_t frames) {
    uint32_t w = wpos, room = RING - 1 - (w - rpos), i;
    if (port < 0) return;
    if (frames > room) frames = room;   /* full: drop the rest (the sound module keeps about 80 ms queued) */
    for (i = 0; i < frames; i++) {
        ring[(w & (RING - 1)) * 2] = lr[2 * i];
        ring[(w & (RING - 1)) * 2 + 1] = lr[2 * i + 1];
        w++;
    }
    __sync_synchronize();               /* samples written before the index moves */
    wpos = w;
}
