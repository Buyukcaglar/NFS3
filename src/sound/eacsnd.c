/* Native replacement for eacsnd.dll, the game's sound back end.
 *
 * The game mixes most sounds itself; the back end asks for mixed samples through the AcquireData
 * callback and drives the game's 100 Hz sound tick (the fifth callback) while doing so, and streams
 * the result to the host (audio.h).
 *
 * 3D sound (the game's "D3D/EAX" sound mode, #19). The original module offers it when the sound card
 * has hardware DirectSound3D voices: the game then plays its positional sounds through 3D buffers
 * instead of its own stereo mix, and the card placed them around the listener, on every speaker it
 * has. Here the module offers it on the PC and does that
 * itself: each 3D sound is decoded once by the game (the convert callback, as the original fills its
 * DirectSound buffer), and played back by this mixer, panned between the two speakers nearest its
 * direction on whatever layout Windows has (stereo, quad, 5.1, 7.1), beside the game's own mix on
 * the front pair. Nothing needs installing. The game asks for no EAX effects itself (no EAX property
 * set is used by the game or the original module): the card's drivers added their own room.
 * The calls, as the original makes them (DirectSound 5):
 *   create3dbuf(a0, a1, rate, frames, loop_start, loop_end, data) -> buffer 1..63, 0 none: a mono
 *       16-bit buffer of frames (loop_end > 0: loop_end - loop_start + 1, the looped part alone),
 *       filled by convert(data, a1, a0, loop_start, loop_end, frames, dst, 0, 1);
 *   play3d(buffer, voice 0..15, loop, rate, volume, pos_a, pos_b): play from the start, once or
 *       looping, with rate (SetFrequency), volume and position as below;
 *   pos3d(voice, a, b): the game's position callback turns (a, b) into a direction (x right,
 *       y up, z ahead, in 1/65536 units; DirectSound's default listener, which the original never
 *       turns); vol(voice, 0..127): the original's decibel table; rate(voice, Hz);
 *   stopbuf(voice): stop, then the game's stop callback; removebuf(buffer): forget the buffer
 *       (a voice still playing it keeps it, as DirectSound's duplicates do).
 *
 * The export contract (names, arguments, return codes, capability bits, the tick arithmetic in
 * pull()) follows AZHP's DirectSound 5 module (MIT, (c) 2023 Americus Maximus). */
#include <math.h>
#include <stdlib.h>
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
#define CAP_3D 0x20000u                     /* 3D buffers (the game's D3D/EAX mode) */

#define LATENCY_MS 80u                      /* how far ahead of the device the mixer runs */
#define CHUNK_FRAMES 8192u
#define MAX_BUFS 64                         /* 3D buffers 1..63, as the original */
#define MAX_VOICES 16
#define MAX_CH 8

typedef struct Buf3 {                       /* a decoded 3D sound */
    int16_t *pcm;
    uint32_t frames, rate;
    int refs;                               /* the buffer itself while it is created, and each voice playing it */
} Buf3;

typedef struct Voice3 {
    Buf3 *buf;                              /* playing when set */
    int loop;
    double pos;                             /* frames into buf */
    uint32_t rate;                          /* Hz, 0: the buffer's own */
    float amp;                              /* from the volume table */
    float dir[3];                           /* x right, y up, z ahead */
    float gain[MAX_CH];                     /* per output channel, last used (ramped towards the new) */
    int fresh;                              /* gain[] not set yet */
} Voice3;

static struct {
    uint32_t acquire, stop_buffer, log, l4, tick, l6, position, convert;   /* guest callbacks */
    int live;
    uint32_t rate;
    uint32_t tick_left, ticks, tick_frames;  /* frames left in the current tick; ticks so far */
    uint32_t gbuf;                           /* guest buffer the game mixes into */
    int null_sink;                           /* no host device: consume at real-time rate */
    uint32_t null_t0, null_pushed;
    int16_t host[CHUNK_FRAMES * 2];
    /* 3D */
    int offer3d;                             /* CAP_3D offered (PC, not det mode, sound_3d in port.txt) */
    int on3d;                                /* the game started in 3D mode */
    int ch;                                  /* output channels */
    uint32_t gvec;                           /* guest scratch for the position callback */
    Buf3 *bufs[MAX_BUFS];
    Voice3 voice[MAX_VOICES];
    float mix[CHUNK_FRAMES * MAX_CH];
    int16_t out[CHUNK_FRAMES * MAX_CH];
    uint32_t log_ms, clipped;
} S;

#define API(name) static void s_##name(Cpu *c)

API(dllversion) { RET(0, SND_VERSION); }
API(directcaps) {
    uint32_t caps = CAP_16BIT_STEREO | CAP_11025 | CAP_22050 | CAP_44100;
#if !defined(__PPU__) && !defined(__vita__)
    S.offer3d = !x86_det && rt_cfg_int("sound_3d", 1) != 0;
#endif
    if (S.offer3d) caps |= CAP_3D;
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
    S.on3d = S.offer3d && (opts & CAP_3D);
    S.null_sink = x86_det || !audio_open(S.rate, S.on3d);  /* det mode: the silent sink, on the virtual clock */
    if (S.null_sink) { rt_log("eacsnd: no audio device; mixing to a silent real-time sink"); S.null_t0 = plat_ticks_ms(); S.null_pushed = 0; }
    S.ch = S.null_sink ? 2 : audio_channels();
    if (S.ch < 2 || S.ch > MAX_CH) S.ch = 2;
    { static int last = -1;
      if (last != S.on3d * 16 + S.ch) rt_log("eacsnd: %u Hz, %s sound, %d channels out", S.rate, S.on3d ? "3D" : "stereo", S.ch);
      last = S.on3d * 16 + S.ch; }
    { int v; for (v = 0; v < MAX_VOICES; v++) S.voice[v].fresh = 1; }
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

static int voices_playing(void);
static void mix3d(uint32_t frames);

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
    else if (S.ch == 2 && !voices_playing()) audio_push(S.host, need);
    else { mix3d(need); audio_push(S.out, need); }
    RET(0, SND_OK);
}

/* ---- 3D sound ---------------------------------------------------------------------------- */

/* The original's volume table: DirectSound attenuation (1/100 dB) for the game's 0..127 */
static const int16_t VOL_MB[128] = {
    -10000, -4200, -3700, -3300, -3000, -2800, -2615, -2458, -2353, -2260, -2175, -2098, -2027, -1962, -1901, -1843,
    -1790, -1739, -1691, -1646, -1602, -1561, -1522, -1484, -1448, -1413, -1380, -1347, -1316, -1286, -1257, -1229,
    -1202, -1175, -1150, -1125, -1100, -1077, -1054, -1031, -1009, -988, -967, -947, -927, -907, -888, -870,
    -851, -834, -816, -799, -782, -765, -749, -733, -717, -702, -687, -672, -657, -643, -629, -615,
    -601, -588, -574, -561, -548, -535, -523, -510, -498, -486, -474, -462, -451, -439, -428, -417,
    -406, -395, -384, -374, -363, -353, -343, -333, -323, -313, -303, -293, -284, -274, -265, -255,
    -246, -237, -228, -219, -210, -202, -193, -185, -176, -168, -159, -151, -143, -135, -127, -119,
    -111, -103, -95, -88, -80, -73, -65, -58, -50, -43, -36, -29, -22, -14, -7, 0,
};
static float vol_amp(uint32_t v) {
    if (v > 127) v = 127;
    return v ? powf(10.0f, VOL_MB[v] / 2000.0f) : 0.0f;
}

static void buf_unref(Buf3 *b) {
    if (b && --b->refs <= 0) { free(b->pcm); free(b); }
}

static int voices_playing(void) {
    int v;
    for (v = 0; v < MAX_VOICES; v++) if (S.voice[v].buf) return 1;
    return 0;
}

/* Speakers (SDL's channel orders), by azimuth in degrees, clockwise from ahead; the LFE gets none */
typedef struct { int ch; float az; } Spk;
static int speakers(Spk *sp) {
    static const Spk quad[4] = {{0, -45}, {1, 45}, {3, 135}, {2, -135}};
    static const Spk s51[5] = {{2, 0}, {1, 30}, {5, 110}, {4, -110}, {0, -30}};
    static const Spk s71[7] = {{2, 0}, {1, 30}, {7, 90}, {5, 150}, {4, -150}, {6, -90}, {0, -30}};
    const Spk *t = S.ch == 4 ? quad : S.ch == 6 ? s51 : S.ch == 8 ? s71 : NULL;
    int n = S.ch == 4 ? 4 : S.ch == 6 ? 5 : S.ch == 8 ? 7 : 0, i;
    for (i = 0; i < n; i++) sp[i] = t[i];
    return n;                           /* listed in clockwise order */
}

/* Gains for a direction: constant-power panning between the two speakers either side of it; on
 * stereo, left to right by the sideways part (front and back sound alike, as DirectSound3D on two
 * speakers without HRTF) */
static void pan(const float *dir, float *g) {
    float x = dir[0], z = dir[2], az, h = sqrtf(x * x + z * z);
    Spk sp[8];
    int n = speakers(sp), i;
    memset(g, 0, sizeof(float) * MAX_CH);
    if (n == 0) {
        float p = h > 1e-4f ? x / sqrtf(x * x + z * z + dir[1] * dir[1]) : 0.0f;   /* -1 left .. 1 right */
        float a = (p + 1.0f) * 0.25f * 3.14159265f;
        g[0] = cosf(a); g[1] = sinf(a);
        return;
    }
    if (h < 1e-4f) {                    /* straight up or down: the front pair */
        g[0] = g[1] = 0.70710678f;
        return;
    }
    az = atan2f(x, z) * (180.0f / 3.14159265f);   /* -180..180, + right */
    for (i = 0; i < n; i++) {
        const Spk *a = &sp[i], *b = &sp[(i + 1) % n];
        float span = b->az - a->az, d = az - a->az;
        if (span <= 0) span += 360.0f;
        if (d < 0) d += 360.0f;
        if (d <= span) {
            float t = d / span * 1.57079633f;
            g[a->ch] += cosf(t); g[b->ch] += sinf(t);
            return;
        }
    }
    g[0] = g[1] = 0.70710678f;
}

/* The game's stereo mix on the front pair, every playing 3D voice where it is, into S.out */
static void mix3d(uint32_t frames) {
    int ch = S.ch, v, k;
    uint32_t i, n = frames * (uint32_t)ch;
    float *m = S.mix;
    memset(m, 0, sizeof(float) * n);
    for (i = 0; i < frames; i++) { m[i * ch] = S.host[2 * i]; m[i * ch + 1] = S.host[2 * i + 1]; }
    for (v = 0; v < MAX_VOICES; v++) {
        Voice3 *vc = &S.voice[v];
        Buf3 *b = vc->buf;
        float g[MAX_CH], dg[MAX_CH];
        double step;
        if (!b) continue;
        pan(vc->dir, g);
        for (k = 0; k < ch; k++) {
            g[k] *= vc->amp;
            if (vc->fresh) vc->gain[k] = g[k];
            dg[k] = (g[k] - vc->gain[k]) / (float)frames;
        }
        vc->fresh = 0;
        step = (double)(vc->rate ? vc->rate : b->rate) / (double)S.rate;
        for (i = 0; i < frames; i++) {
            uint32_t p0 = (uint32_t)vc->pos, p1 = p0 + 1;
            float f = (float)(vc->pos - p0), s;
            if (p1 >= b->frames) p1 = vc->loop ? 0 : p0;
            s = b->pcm[p0] + (b->pcm[p1] - b->pcm[p0]) * f;
            for (k = 0; k < ch; k++) { vc->gain[k] += dg[k]; m[i * ch + k] += s * vc->gain[k]; }
            vc->pos += step;
            if (vc->pos >= b->frames) {
                if (!vc->loop) { buf_unref(b); vc->buf = NULL; break; }
                vc->pos = fmod(vc->pos, (double)b->frames);
            }
        }
        if (vc->buf) for (k = 0; k < ch; k++) vc->gain[k] = g[k];
    }
    for (i = 0; i < n; i++) {
        float s = m[i];
        if (s > 32767.0f || s < -32768.0f) S.clipped++;
        S.out[i] = (int16_t)(s > 32767.0f ? 32767 : s < -32768.0f ? -32768 : (int)s);
    }
    {   /* every 20 s while 3D sounds play: what the log shows */
        int nv = 0, nb = 0;
        for (v = 0; v < MAX_VOICES; v++) nv += S.voice[v].buf != NULL;
        for (v = 1; v < MAX_BUFS; v++) nb += S.bufs[v] != NULL;
        if (nv && plat_ticks_ms() - S.log_ms >= 20000u) {
            S.log_ms = plat_ticks_ms();
            rt_log("eacsnd: 3D: %d sounds playing, %d buffers, %u samples clipped", nv, nb, S.clipped);
        }
    }
}

static Voice3 *voice_of(uint32_t v) { return v < MAX_VOICES ? &S.voice[v] : NULL; }

static void set_pos(Cpu *c, Voice3 *vc, uint32_t a, uint32_t b) {
    uint32_t i, w;
    float f[3], len;
    if (!S.gvec) S.gvec = galloc(16);
    if (!S.position || !S.gvec) return;
    rt_call(c, S.position, 3, a, b, S.gvec);
    for (i = 0; i < 3; i++) { w = LD32(S.gvec + 4u * i); memcpy(&f[i], &w, 4); }
    len = sqrtf(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
    if (!(len > 1e-6f)) { vc->dir[0] = vc->dir[1] = 0; vc->dir[2] = 1; return; }
    for (i = 0; i < 3; i++) vc->dir[i] = f[i] / len;
}

API(directcreate3dbuf) {
    uint32_t a0 = ARG(0), a1 = ARG(1), rate = ARG(2) & 0xFFFFu, frames = ARG(3), lo = ARG(4), hi = ARG(5), data = ARG(6);
    uint32_t n, dst, i;
    int slot;
    Buf3 *b;
    if (!S.on3d) RET(7, 0);
    for (slot = 1; slot < MAX_BUFS && S.bufs[slot]; slot++) ;
    if (slot >= MAX_BUFS) RET(7, 0);
    n = (int32_t)hi > 0 ? hi - lo + 1 : frames;
    if (!n || n > 0x1000000u || !(dst = galloc(n * 2u))) RET(7, 0);
    rt_call(c, S.convert, 9, data, a1, a0, lo, hi, frames, dst, 0, 1);
    b = calloc(1, sizeof *b);
    if (!b || !(b->pcm = malloc(n * sizeof(int16_t)))) { free(b); gfree(dst); RET(7, 0); }
    for (i = 0; i < n; i++) b->pcm[i] = (int16_t)LD16(dst + 2u * i);
    gfree(dst);
    b->frames = n; b->rate = rate ? rate : S.rate; b->refs = 1;
    S.bufs[slot] = b;
    API_TRACE("eacsnd: 3D buffer %d: %u frames at %u Hz (%u..%u of %u)", slot, n, rate, lo, hi, frames);
    RET(7, (uint32_t)slot);
}
API(directremovebuf) {
    uint32_t slot = ARG(0);
    if (!S.on3d) RET(1, SND_FAIL);
    if (slot > 0 && slot < MAX_BUFS && S.bufs[slot]) { buf_unref(S.bufs[slot]); S.bufs[slot] = NULL; }
    RET(1, SND_OK);
}
API(directplay3d) {
    uint32_t slot = ARG(0), v = ARG(1), loop = ARG(2), rate = ARG(3), vol = ARG(4), pa = ARG(5), pb = ARG(6);
    Voice3 *vc = voice_of(v);
    Buf3 *b = slot > 0 && slot < MAX_BUFS ? S.bufs[slot] : NULL;
    if (!vc || !b || !S.on3d) RET(7, SND_FAIL);
    if (vc->buf) buf_unref(vc->buf);
    b->refs++;
    vc->buf = b; vc->loop = loop != 0; vc->pos = 0;
    vc->rate = rate & 0xFFFFFu; vc->amp = vol_amp(vol); vc->fresh = 1;
    set_pos(c, vc, pa, pb);
    RET(7, SND_OK);
}
API(directpos3d) {
    uint32_t v = ARG(0), a = ARG(1), b = ARG(2);
    Voice3 *vc = voice_of(v);
    if (vc) set_pos(c, vc, a, b);
    RET(3, SND_OK);
}
API(directrate) {
    Voice3 *vc = voice_of(ARG(0));
    if (vc) vc->rate = ARG(1) & 0xFFFFFu;
    RET(2, SND_OK);
}
API(directvol) {
    Voice3 *vc = voice_of(ARG(0));
    if (vc) vc->amp = vol_amp(ARG(1));
    RET(2, SND_OK);
}
API(directstopbuf) {
    uint32_t i = ARG(0);
    Voice3 *vc = voice_of(i);
    if (vc && vc->buf) { buf_unref(vc->buf); vc->buf = NULL; }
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
