/* Native replacement for eacsnd.dll, the game's sound back end.
 *
 * The game mixes every sound itself; the back end only asks for mixed samples through the
 * AcquireData callback and drives the game's 100 Hz sound tick (the fifth callback) while doing
 * so. This module offers plain 16-bit stereo output with no 3D buffers, so the game's software
 * mixer handles all voices, and streams the result to the host (audio.h).
 *
 * The export contract (names, arguments, return codes, capability bits, the tick arithmetic in
 * pull()) follows AZHP's DirectSound 5 module (MIT, (c) 2023 Americus Maximus). */
#include <string.h>

#include "audio.h"
#include "plat.h"
#include "rt.h"

#define SND_VERSION ((16u << 16) | 3u)
#define SND_OK 0u
#define SND_FAIL 0xFFFFFFFFu                /* -1 */
#define SND_NO_DRIVER 0xFFFFFFF6u           /* -10 */
#define CAP_16BIT_STEREO 0x8u
#define CAP_11025 0x200u
#define CAP_22050 0x800u
#define CAP_44100 0x2000u

#define LATENCY_MS 80u                      /* how far ahead of the device the mixer runs */
#define CHUNK_FRAMES 8192u

static struct {
    uint32_t acquire, stop_buffer, log, l4, tick, l6, position, convert;   /* guest callbacks */
    int live;
    uint32_t rate;
    uint32_t tick_left, ticks, tick_frames;  /* frames left in the current tick; ticks so far */
    uint32_t gbuf;                           /* guest buffer the game mixes into */
    int null_sink;                           /* no host device: consume at real-time rate */
    uint32_t null_t0, null_pushed;
    int16_t host[CHUNK_FRAMES * 2];
} S;

#define API(name) static void s_##name(Cpu *c)

API(dllversion) { RET(0, SND_VERSION); }
API(directcaps) {
    uint32_t caps = CAP_16BIT_STEREO | CAP_11025 | CAP_22050 | CAP_44100;
    API_TRACE("eacsnd: caps -> %x", caps);
    RET(1, caps);
}
API(directsetfunctions) {
    S.acquire = ARG(0); S.stop_buffer = ARG(1); S.log = ARG(2); S.l4 = ARG(3);
    S.tick = ARG(4); S.l6 = ARG(5); S.position = ARG(6); S.convert = ARG(7);
    RET(8, SND_OK);
}
API(directstart) {
    uint32_t opts = ARG(0);
    if (S.live) { audio_close(); S.live = 0; }
    S.rate = (opts & CAP_44100) ? 44100 : (opts & CAP_22050) ? 22050 : (opts & CAP_11025) ? 11025 : 0;
    API_TRACE("eacsnd: start(options %x) -> %u Hz", opts, S.rate);
    if (!S.rate || !(opts & CAP_16BIT_STEREO)) RET(2, SND_FAIL);
    /* Without a device, still consume samples in real time: the game's sound clock (and
     * the movie player paced by it) must keep running. */
    S.null_sink = x86_det || !audio_open(S.rate);  /* det mode: the silent sink, on the virtual clock */
    if (S.null_sink) { rt_log("eacsnd: no audio device; mixing to a silent real-time sink"); S.null_t0 = plat_ticks_ms(); S.null_pushed = 0; }
    if (!S.gbuf) S.gbuf = galloc(CHUNK_FRAMES * 4u);
    S.tick_left = S.ticks = S.tick_frames = 0;
    S.live = 1;
    RET(2, SND_OK);
}
API(directstop) {
    if (S.live && !S.null_sink) audio_close();
    S.live = 0;
    RET(0, SND_OK);
}

/* Ask the game for `frames` mixed frames at S.gbuf, advancing its sound tick every 1/100 s of
 * audio. */
static void pull(Cpu *c, uint32_t frames) {
    uint32_t at = S.gbuf;
    while (frames) {
        uint32_t n;
        if (S.tick_left < 1) {
            S.ticks++;
            rt_call(c, S.tick, 0);
            S.tick_left = ((S.ticks * S.rate) / 100u - S.tick_frames) & 0xFFFFFF0u;
            S.tick_frames += S.tick_left;
            if (S.ticks > 30000) S.ticks = S.tick_frames = 0;
            if (!S.tick_left) continue;
        }
        n = S.tick_left < frames ? S.tick_left : frames;
        S.tick_left -= n;
        rt_call(c, S.acquire, 2, at, n);
        at += n * 4u;
        frames -= n;
    }
}

API(directserve) {
    uint32_t target, queued, need, i;
    { static uint32_t n; if (++n <= 3 || n % 500 == 0) API_TRACE("eacsnd: serve #%u (live %d)", n, S.live); }
    if (!S.live) RET(0, SND_OK);
    target = S.rate * LATENCY_MS / 1000u;
    if (S.null_sink) {
        uint32_t played = (uint32_t)((uint64_t)(plat_ticks_ms() - S.null_t0) * S.rate / 1000u);
        if (played > S.null_pushed) { S.null_t0 = plat_ticks_ms(); S.null_pushed = 0; played = 0; }   /* underrun: restart */
        queued = S.null_pushed - played;
    } else queued = audio_queued();
    if (queued + 16 > target) RET(0, SND_OK);
    need = (target - queued) & ~15u;
    if (need > CHUNK_FRAMES) need = CHUNK_FRAMES;
    /* The game's mixer and sound tick run here, inside the game's own sound lock (the critical
     * section its service thread holds around this call), so they may run beside the other game
     * threads, as on Windows: with rt_par_sound the run token goes to another thread meanwhile
     * (sched.c rt_par_begin; never in deterministic mode). */
    rt_par_begin(c);
    pull(c, need);
    rt_par_end(c);
    for (i = 0; i < need * 2; i++) S.host[i] = (int16_t)LD16(S.gbuf + i * 2u);   /* the game writes little-endian */
    rt_det_audio(S.host, need);         /* deterministic check: the sound stream (core.c) */
    if (S.null_sink) S.null_pushed += need;
    else audio_push(S.host, need);
    RET(0, SND_OK);
}

/* 3D buffers are never offered (no CAP 0x20000), so the game keeps these on its software path */
API(directcreate3dbuf) { RET(7, 0); }
API(directplay3d) { RET(7, SND_OK); }
API(directpos3d) { RET(3, SND_OK); }
API(directrate) { RET(2, SND_OK); }
API(directvol) { RET(2, SND_OK); }
API(directremovebuf) { RET(1, SND_FAIL); }
API(directstopbuf) {
    uint32_t i = ARG(0);
    if (S.stop_buffer) rt_call(c, S.stop_buffer, 1, i);
    RET(1, SND_OK);
}
API(directrecordstart) { RET(4, SND_FAIL); }
API(directrecordpacket) { RET(1, SND_OK); }
API(directrecordstop) { RET(0, SND_OK); }

void eacsnd_register(void) {
#define E(n, args) rt_native_export(0, "_iSND" #n "@" #args, s_##n)
    E(dllversion, 0);
    E(directcaps, 4);
    E(directsetfunctions, 32);
    E(directstart, 8);
    E(directstop, 0);
    E(directserve, 0);
    E(directcreate3dbuf, 28);
    E(directplay3d, 28);
    E(directpos3d, 12);
    E(directrate, 8);
    E(directvol, 8);
    E(directremovebuf, 4);
    E(directstopbuf, 4);
    E(directrecordstart, 16);
    E(directrecordpacket, 4);
    E(directrecordstop, 0);
#undef E
}
