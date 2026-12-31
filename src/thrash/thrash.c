/* Native "thrash" renderer driver: the 34 _THRASH_* entry points NFS3 resolves from its renderer
 * DLL, implemented once for every platform on top of the gfx_* backend (gfx.h).
 *
 * Behaviour follows the Modern Patch v1.6.1 DX7 driver as documented by AZHP
 * (github.com/americusmaximus/AZHP, MIT licence, (c) 2023 Americus Maximus): state handling, CPU
 * back-face culling, fog through the alpha table, depth bias, flat shading, texture formats and
 * the window lock protocol. Differences: the device is the console's own display at its native
 * resolution, the only modes reported are that resolution, and rendering is always 32-bit.
 *
 * Everything the game passes in (vertices, indices, pixels, palettes) lives in guest memory and is
 * read through the LD/ST accessors, so the driver is byte-order safe. */
#include <stdlib.h>
#include <math.h>
#include <string.h>

#define GFX_CAPTURE_WIDTH T.PW          /* gfx.h, PC capture: the width of the rows gfx_write_rows gets */
#include "gfx.h"
#include "plat.h"
#include "rt.h"
#include "vjob.h"
#include "thrash_vjob.h"

/* time spent converting locked surfaces, logged every 100 unlocks */
static uint32_t prof_lock_ms, prof_unlock_ms, prof_n;

/* NFS3_TTRACE=1 logs the first calls of each entry point and every 1000th after */
static void tcount(const char *name) {
    static const char *names[64];
    static uint32_t counts[64];
    static int on = -1;
    int i;
    if (on < 0) on = getenv("NFS3_TTRACE") != NULL;
    if (!on) return;
    for (i = 0; i < 64 && names[i] && names[i] != name; i++) {}
    if (i == 64) return;
    names[i] = name;
    if (++counts[i] <= 3 || counts[i] % 1000 == 0) rt_log("thrash call %s #%u", name, counts[i]);
}
/* With the profiler on, the time spent in each entry point (the guest profile counts it to the
 * caller), logged with each 100 page flips. */
static struct { const char *name; uint64_t us; uint32_t n; } tprof[64];
static void tprof_add(const char *name, uint64_t us) {
    int i;
    for (i = 0; i < 64 && tprof[i].name && tprof[i].name != name; i++) {}
    if (i == 64) return;
    tprof[i].name = name; tprof[i].us += us; tprof[i].n++;
}
static void tprof_dump(void) {
    char line[1024];
    int i, k = 0;
    for (i = 0; i < 64 && tprof[i].name; i++) {
        if (tprof[i].us >= 1000 && k < (int)sizeof line - 48)
            k += snprintf(line + k, sizeof line - k, " %s:%ums/%uk", tprof[i].name, (unsigned)(tprof[i].us / 1000), tprof[i].n / 1000);
        tprof[i].us = 0; tprof[i].n = 0;
    }
    if (k) rt_log("thrash time:%s", line);
}
#define API(name) static void t_##name##_(Cpu *c);     static void t_##name(Cpu *c) {         tcount(#name);         if (rt_prof_on()) { uint64_t t0_ = plat_ticks_us(); t_##name##_(c); tprof_add(#name, plat_ticks_us() - t0_); }         else t_##name##_(c);     }     static void t_##name##_(Cpu *c)
#define SUCCESS 1
#define FAILURE 0

/* state numbers (RendererModule.Basic.hxx in AZHP) */
enum {
    ST_TEXTURE = 1, ST_CULL = 2, ST_MATERIAL = 3, ST_DEPTH = 4, ST_DITHER = 5, ST_SHADE = 6, ST_FILTER = 7,
    ST_LOD_BIAS = 8, ST_ANTIALIAS = 9, ST_BLEND = 10, ST_MIP = 11, ST_CHROMA = 12, ST_ADDRESS = 13,
    ST_FOG_DENSITY = 14, ST_FOG_COLOR = 15, ST_LINE_WIDTH = 16, ST_FLAT_FANS = 17, ST_WINDOW_MODE = 18,
    ST_LAMBDAS = 19, ST_FOG_ALPHAS = 20, ST_FOG = 21, ST_FOG_START = 22, ST_FOG_END = 23, ST_DEPTH_BIAS = 24,
    ST_WINDOW = 25, ST_LOG_LAMBDA = 26, ST_WINDOW_LOCK_STATE = 29, ST_LINE_VERTEX_SIZE = 30, ST_VERSION = 31,
    ST_RESTORE_SURFACES = 35, ST_ALPHA_TEST = 36, ST_INSTANCE = 38, ST_SELECT_STATE_LAMBDA = 39,
    ST_DEPTH_FUNC = 40, ST_STAGE_BLEND = 41, ST_BLEND_FUNC = 56, ST_INDEX_SIZE = 70, ST_DEPTH_BIAS_ALT = 102,
    ST_BLEND_FUNC_ALT = 104, ST_FOG_ALPHAS_ALT = 105,
};
enum { PIX_P8 = 2, PIX_R5G5B5 = 3, PIX_R5G6B5 = 4, PIX_R8G8B8 = 5, PIX_A8R8G8B8 = 6, PIX_R4G4B4 = 7 };

#define CULL_CW 0x00000000u
#define CULL_NONE 0x00000001u
#define CULL_CCW 0x80000000u

#define MAX_BATCH 6144
#define MAX_TEX 4096
#define TEX_BLOCK 64                    /* guest RendererTexture block; +60 holds our index + 1 */

typedef struct Tex {
    uint32_t guest;
    int gfx;
    uint32_t w, h, format, levels, palette;
    uint32_t auto_levels;               /* > 1: the driver makes this many levels from the game's one */
} Tex;

/* Mipmaps for the game's textures (it gives none): far road and scenery no longer shimmer.
 * mipmaps = 0 in USER/port.txt turns it off. */
static uint32_t automip_levels(uint32_t w, uint32_t h, uint32_t game_levels) {
    static int on = -1;
    uint32_t n = 1;
    if (on < 0) { on = rt_cfg_int("mipmaps", 1) != 0; rt_log("thrash: mipmaps %s", on ? "on" : "off"); }
    if (!on || game_levels != 1 || w < 8 || h < 8 || (w & (w - 1)) || (h & (h - 1))) return 0;
    while ((w | h) > 1) { w = w > 1 ? w >> 1 : 1; h = h > 1 ? h >> 1 : 1; n++; }
    return n;
}

/* The next level down of a w x h level (each side halved, at least 1). Colour-keyed textures (every
 * alpha 0 or 255) keep their cut-outs: a texel is opaque when at least two of its four sources are,
 * with their average colour, so far trees and fences keep their shape under the game's alpha test
 * instead of fading out. Other textures (smoke, glows) average colour weighted by alpha, and alpha. */
static void mip_down(const uint32_t *src, uint32_t w, uint32_t h, uint32_t *dst, int keyed) {
    uint32_t W = w > 1 ? w >> 1 : 1, H = h > 1 ? h >> 1 : 1, x, y;
    for (y = 0; y < H; y++)
        for (x = 0; x < W; x++) {
            uint32_t xs[2] = {x * 2, w > 1 ? x * 2 + 1 : x * 2}, ys[2] = {y * 2, h > 1 ? y * 2 + 1 : y * 2};
            uint32_t r = 0, g = 0, b = 0, a = 0, wsum = 0, opaque = 0, i, j;
            for (j = 0; j < 2; j++)
                for (i = 0; i < 2; i++) {
                    uint32_t c = src[ys[j] * w + xs[i]], al = c >> 24;
                    uint32_t wt = keyed ? (al > 16 ? 1 : 0) : al;
                    opaque += al > 16;
                    r += ((c >> 16) & 255) * wt; g += ((c >> 8) & 255) * wt; b += (c & 255) * wt;
                    a += al; wsum += wt;
                }
            if (keyed) a = opaque >= 2 ? 255 : 0;
            else a = (a + 2) / 4;
            dst[y * W + x] = wsum ? (a << 24) | ((r + wsum / 2) / wsum) << 16 | ((g + wsum / 2) / wsum) << 8 | ((b + wsum / 2) / wsum)
                                  : 0;
        }
}

static struct {
    int ready;
    uint32_t W, H, bits;                /* the current mode, as the game sees it */
    uint32_t DW, DH;                    /* the display */
    uint32_t nmodes, LN;                /* display modes offered, 0 included; the largest one's pixels */
    uint32_t PW, PH;                    /* the surface drawn to: the display, or the mode when it is smaller */
    float scx;                          /* sc across: another than down only where the pixels are not square (4:3 at 480 or 576 lines) */
    float sc, ox, oy;                   /* mode -> surface: scaled to fit, centred (1 and 0 with a mode-sized surface) */
    float shownx, shown;                      /* mode -> display scale */
    int scaled;                         /* not the identity */
    /* Display column / row -> the mode pixel it starts in and that pixel's share of it (0..256; the
     * rest is the next one's), or ~0 outside the picture. Software frames are scaled by area: at a
     * scale that is not whole (2.25 at 1080p, 1.13 on the Vita) nearest pixel made some source pixels
     * a screen pixel wider than others, which showed as jagged edges and vertical lines. */
    uint32_t *xmap, *ymap;
    uint16_t *xw, *yw;
    uint32_t desc, modes, fmt_states, unknowns, lock, lock_buf, strings;
    uint8_t *shadow;                    /* lock_buf as last synchronised with the image */
    int shadow_ok;
    uint32_t shadow_bpp, shadow_mode;   /* the depth and size (w << 16 | h) the shadow holds */
    int locked;
    uint32_t cb_select_state, cb_log;
    GfxState st;
    uint32_t cull;
    int flat;                           /* SHADE_FLAT: vertex colour forced to white (DX7 FlatShading=1) */
    float depth_bias;
    uint8_t fog_table[256];
    int fog_alphas;                     /* fog factor taken from the alpha table by depth */
    /* Table (W) fog, as a DX7 device with W-fog runs it. The game selects exp fog (mode 4) at start
     * (its Fog setting is greyed out when that fails), then per race sends the density, the colour
     * and state 1. The factor comes from each vertex's eye distance 1/rhw; the renderers take it
     * from the specular alpha like vertex fog. */
    uint32_t fog_mode;
    float fog_density;
    uint32_t index_size, vertex_size;
    uint32_t version;
    uint32_t window;                    /* selected surface: 1 = front buffer (writes show at once), else back */                   /* interface version the game asked for; echoed in the descriptor */
    int vx, vy, vw, vh;                 /* clip rectangle: origin and size, as the DX7 driver keeps it */
    uint32_t material;                  /* clear colour */
    GfxVertex batch[MAX_BATCH];
    GfxVertex *vbuf;                    /* the open batch: batch, or the renderer's room (gfx_vertex_space) */
    uint32_t nbatch;
    int prim;
    GfxState bstate;
    Tex tex[MAX_TEX];
    int ntex;
} T;

/* The state drawing a vertex needs (see vertex_wf), taken from T when a primitive is drawn. */
typedef struct {
    float ox, oy, scx, sc, bias;
    int scaled, flat, fog;              /* fog: 0 none, 1 by depth (alpha table), 2 by rhw */
    const uint8_t *fz, *fr;
    uint32_t fz0;
} VCtx;
/* Drawing's own copy of the state (see "the driver worker" below): the GPU state, the cull mode and
 * the vertex state. The game's calls change T; a primitive takes a snapshot of T into R when T
 * changed since the last one (r_dirty), directly or through the worker's queue. */
typedef struct { GfxState st; uint32_t cull; VCtx k; } RState;
static RState R;
static int r_dirty = 1;

/* ---- vertex jobs (vjob.h) ----------------------------------------------------------- */
const VJobOps *thrash_vjob;
uint32_t gfx_rhw_hint;
static VJob *vj;                        /* the open job, or NULL */
static uint8_t *vj_next;                /* where its next room has to start */
static uint32_t vj_tgen;                /* fog table generation */
static uint32_t vj_mx;                  /* the open batch's largest positive finite rhw word */
static int vj_batch;                    /* the open batch came through jobs */
static int vj_chk;                      /* R was taken again since the open job began */

static void vj_close(void) {
    if (vj) { thrash_vjob->submit(vj); vj = NULL; }
}
/* every job finished: before anything reads the batch's vertices or a fog table changes */
static void vj_sync(void) {
    if (thrash_vjob) { vj_close(); thrash_vjob->sync(); }
}

static void vj_run_cpu(VJob *j);
static VJob vj_cpu_job;
static VJob *vj_get_cpu(void) { return &vj_cpu_job; }
static void vj_sync_cpu(void) {}
const VJobOps thrash_vjob_cpu = {vj_get_cpu, vj_run_cpu, vj_sync_cpu};

#if defined(__vita__)
void gfx_viewport_note(int x0, int y0, int x1, int y1);   /* gfx_vita.c: the game thread's copy */
#define VP_NOTE(a, b, c, d) gfx_viewport_note(a, b, c, d)
#else
#define VP_NOTE(a, b, c, d) ((void)0)
#endif
/* ---- batching --------------------------------------------------------------------- */
/* a rectangle of the mode in display pixels */
static int px_x(int x) { return (int)(T.ox + (float)x * T.scx + 0.5f); }
static int px_y(int y) { return (int)(T.oy + (float)y * T.sc + 0.5f); }
static void viewport(int x0, int y0, int x1, int y1) {
    VP_NOTE(px_x(x0), px_y(y0), px_x(x1), px_y(y1));
    gfx_viewport(px_x(x0), px_y(y0), px_x(x1), px_y(y1));
}
static void clear(int x0, int y0, int x1, int y1, uint32_t c) { gfx_clear(px_x(x0), px_y(y0), px_x(x1), px_y(y1), c, 1, 1); }

static void dirty(void);
static void drain_at(int line);
#define DRAIN_SITES 12
static uint32_t drain_line[DRAIN_SITES], drain_n[DRAIN_SITES];
#define drain() drain_at(__LINE__)          /* the line: the worker's statistics name what drains */
static void q_cmd(uint32_t type, const uint32_t *w, uint32_t n);   /* the worker's queue, in order */
static void worker_start(void);
static uint64_t w_drains, w_wait_us;    /* the game thread's waits for the worker */
static volatile uint64_t w_busy_us, w_wakes, w_posts;   /* the worker's time awake, its sleeps, the game's wake calls */
int thrash_worker_on;                   /* set by the platform's main: draw on a worker thread */
static int worker_up;
/* milliseconds since the driver's first use: the debug logs' clock (plat_ticks_ms counts from an
 * arbitrary point, system start on PC) */
static uint32_t log_ms(void) {
    static uint32_t t0;
    static int set;
    if (!set) { t0 = plat_ticks_ms(); set = 1; }
    return plat_ticks_ms() - t0;
}

/* NFS3_DRAWLOG=s (debug aid): log the state of the 3000 draws that follow s seconds after start;
 * NFS3_DRAWLOG=fN: from page flip N on (with NFS3_DET, the frame numbers of the det lines) */
static uint32_t flips_seen;
static void draw_log(void) {
    static int at = -1, left = 3000, by_flip;   /* about 25 menu frames */
    const GfxState *s = &T.bstate;
    const GfxVertex *v = T.vbuf;
    if (at < 0) { const char *e = getenv("NFS3_DRAWLOG"); by_flip = e && *e == 'f'; at = e ? atoi(e + by_flip) * (by_flip ? 1 : 1000) : 0; if (!e) left = 0; }
    if (!left || (by_flip ? flips_seen : log_ms()) < (uint32_t)at) return;
    left--;
    {
        float u0 = v->u, u1 = v->u, v0 = v->v, v1 = v->v, x0 = v->x, x1 = v->x, y0 = v->y, y1 = v->y;
        uint32_t i;
        for (i = 1; i < T.nbatch; i++) {
            if (v[i].x < x0) x0 = v[i].x;
            if (v[i].x > x1) x1 = v[i].x;
            if (v[i].y < y0) y0 = v[i].y;
            if (v[i].y > y1) y1 = v[i].y;
            if (v[i].u < u0) u0 = v[i].u;
            if (v[i].u > u1) u1 = v[i].u;
            if (v[i].v < v0) v0 = v[i].v;
            if (v[i].v > v1) v1 = v[i].v;
        }
        rt_log("draw: n%u tex%d blend%u/%u at%u>%u texop%u spec%u fog%u depth%u/%u/%u addr%u col%08x spec%08x u%.2f..%.2f v%.2f..%.2f z%.4f lin%d xy%.0f..%.0f,%.0f..%.0f",
               T.nbatch, s->tex, s->blend, s->blend_fn, s->alpha_test, s->alpha_ref, s->texop,
               s->specular, s->fog, s->depth_test, s->depth_write, s->depth_func, s->address, v->color, v->spec,
               u0, u1, v0, v1, v->z, s->linear, x0, x1, y0, y1);
    }
}

/* The front end draws its art (backdrops, the NFS logo) as whole-texture tiles with filtering off:
 * exact at 640x480, but scaled 2.25 (1080p) or 1.13 (Vita) nearest texel made every edge a
 * staircase of uneven steps. Such tiles are filtered when the screen is scaled. Only triangles that
 * each span the whole texture qualify (clamped, filtering then has nothing outside to bleed in);
 * parts of a texture atlas stay unfiltered. */
static int whole_texture_tris(void) {
    uint32_t i;
    if (T.prim != GFX_TRIS || !T.bstate.tex || T.bstate.address != GFX_ADDR_CLAMP) return 0;
    for (i = 0; i + 2 < T.nbatch; i += 3) {
        const GfxVertex *v = T.vbuf + i;
        float u0 = v[0].u, u1 = v[0].u, v0 = v[0].v, v1 = v[0].v;
        int k;
        for (k = 1; k < 3; k++) {
            if (v[k].u < u0) u0 = v[k].u;
            if (v[k].u > u1) u1 = v[k].u;
            if (v[k].v < v0) v0 = v[k].v;
            if (v[k].v > v1) v1 = v[k].v;
        }
        if (u0 > 0.01f || u1 < 0.99f || v0 > 0.01f || v1 < 0.99f || u0 < -0.01f || u1 > 1.01f || v0 < -0.01f || v1 > 1.01f) return 0;
    }
    return 1;
}

/* A filtered draw with wrapping texture addresses whose every u and v lies in [0, 1] repeats nothing,
 * but at its edges the filter reaches across to the texture's opposite side. The game's trees are a
 * half-tree texture drawn on two mirrored quads with u from 0 to 1: the opposite column is the tree's
 * opaque middle at one edge and transparent black at the other, so every far tree got a line at its
 * outer edges (up into the sky) and a dark seam down its middle (owner report, 2026-12-03). Such
 * draws are sampled clamped: inside the texture nothing changes, at the edges the texture's own
 * edge texels are used. Draws that tile (any u or v outside [0, 1], such as the road) keep wrapping. */
static inline uint32_t uv_out(float f) {               /* 1 unless -1/4096 <= f <= 1 + 1/4096 (NaN: 1) */
    uint32_t b, a;
    memcpy(&b, &f, 4);
    a = b & 0x7fffffffu;                                /* positive: up to 1 + 2^-12; negative: down to -2^-12 */
    return a > (0x3f800800u - (b >> 31) * (0x3f800800u - 0x39800000u));
}
static int uv_inside_unit(void) {                       /* integer and branch-free: it sees every vertex of most batches */
    uint32_t i, out = 0;
    for (i = 0; i < T.nbatch; i++) out |= uv_out(T.vbuf[i].u) | uv_out(T.vbuf[i].v);
    return !out;
}

static uint32_t fr_why[], fr_draws, fr_verts;
static void flush(void) {
    if (T.nbatch) {
        fr_why[9]++; fr_draws++; fr_verts += T.nbatch;     /* FR_OTHER unless reserve() names the reason */
        if (vj_batch) {
            if (thrash_vjob == &thrash_vjob_cpu) vj_close();   /* the copy below reads the batch */
            /* the checks below read the vertices: wait for them (menus, the drawing log) */
            static int dl = -1;
            if (dl < 0) dl = getenv("NFS3_DRAWLOG") != NULL;
            if ((!T.bstate.linear && (T.sc != 1.0f || T.scx != 1.0f)) || T.bstate.address == GFX_ADDR_WRAP || dl) vj_sync();
            gfx_rhw_hint = vj_mx + 1u;
        }
        draw_log();
        if (!T.bstate.linear && (T.sc != 1.0f || T.scx != 1.0f) && whole_texture_tris()) T.bstate.linear = 1;
        if (T.bstate.address == GFX_ADDR_WRAP && T.bstate.tex && (T.bstate.linear || T.bstate.mip) && uv_inside_unit())
            T.bstate.address = GFX_ADDR_CLAMP;
        gfx_draw(&T.bstate, T.prim, T.vbuf, T.nbatch);
        gfx_rhw_hint = 0;
        dirty();
    }
    T.nbatch = 0;
    vj_batch = 0; vj_mx = 0;
}

/* Why batches end (audit P1, T2.P2): counted where the next primitive cannot join the open batch, by
 * the first thing that differs, in this order. "other" is every flush from elsewhere (the frame's end,
 * a lock, a texture upload, a clear). Logged every 600 page flips; counting only, nothing changes. */
enum { FR_PRIM, FR_TEX, FR_BLEND, FR_ALPHA, FR_DEPTH, FR_FILTER, FR_FOG, FR_TEXOP, FR_FULL, FR_OTHER, FR_COUNT };
static uint32_t fr_why[FR_COUNT], fr_draws, fr_verts, fr_prims_in;
static int flush_reason(int prim, uint32_t n) {
    const GfxState *a = &T.bstate, *b = &R.st;
    (void)n;
    if (T.prim != prim) return FR_PRIM;
    if (a->tex != b->tex) return FR_TEX;
    if (a->blend != b->blend || a->blend_fn != b->blend_fn) return FR_BLEND;
    if (a->alpha_test != b->alpha_test || a->alpha_func != b->alpha_func || a->alpha_ref != b->alpha_ref) return FR_ALPHA;
    if (a->depth_test != b->depth_test || a->depth_write != b->depth_write || a->depth_func != b->depth_func) return FR_DEPTH;
    if (a->linear != b->linear || a->mip != b->mip || a->address != b->address) return FR_FILTER;
    if (a->fog != b->fog || a->fog_color != b->fog_color || a->specular != b->specular) return FR_FOG;
    if (a->texop != b->texop) return FR_TEXOP;
    return FR_FULL;                     /* the same state: the batch is full (or padding differs) */
}
static void flush_stats(void) {
    static uint32_t flips;
    if (++flips % 600u) return;
    rt_log("thrash: batches end: prim %u, texture %u, blend %u, alpha test %u, depth %u, filter/address %u, fog/specular %u, texture op %u, full %u, other %u; "
           "%u draws, %u vertices, %u primitives reserved (600 flips)",
           fr_why[FR_PRIM], fr_why[FR_TEX], fr_why[FR_BLEND], fr_why[FR_ALPHA], fr_why[FR_DEPTH], fr_why[FR_FILTER], fr_why[FR_FOG], fr_why[FR_TEXOP],
           fr_why[FR_FULL], fr_why[FR_OTHER], fr_draws, fr_verts, fr_prims_in);
    memset(fr_why, 0, sizeof fr_why); fr_draws = fr_verts = fr_prims_in = 0;
}

static GfxVertex *reserve(int prim, uint32_t n) {
    GfxVertex *v;
    fr_prims_in++;
    if (T.nbatch && (T.prim != prim || memcmp(&T.bstate, &R.st, sizeof R.st) || T.nbatch + n > MAX_BATCH)) {
        fr_why[T.nbatch + n > MAX_BATCH && T.prim == prim && !memcmp(&T.bstate, &R.st, sizeof R.st) ? FR_FULL : flush_reason(prim, n)]++;
        fr_why[FR_OTHER]--;             /* flush counts itself as "other" below */
        flush();
    }
    if (!T.nbatch) {
        T.prim = prim; T.bstate = R.st;
        T.vbuf = gfx_vertex_space(MAX_BATCH);
        if (!T.vbuf) T.vbuf = T.batch;
    }
    v = T.vbuf + T.nbatch;
    T.nbatch += n;
    if (T.vbuf != T.batch) gfx_vertex_touch(v, n);
    return v;
}

/* Fog per vertex, from the integer bits of the vertex's rhw (exponential fog: 255 * exp(-d) with
 * d = density / rhw, squared in mode 8) or of its z (the game's own table of fog amounts by depth):
 * a byte per value of the top 16 bits, which keeps 7 bits of mantissa, about 0.8 % of the value.
 * A race switches between two densities every frame (the game sends 475 and 2375), so the last few
 * density and mode pairs keep their tables; the depth table is rebuilt when the game's changes. On
 * the PS3 a float computed from guest data has to go through memory twice (to the FPU, then the index
 * back), each a load-hit-store stall, and the divide is slow: fog the float way cost about 1 ms a
 * frame. */
#define FOG_SLOTS 4
static struct { float density; uint32_t mode, used; uint8_t t[0x8000] __attribute__((aligned(128))); } fog_slot[FOG_SLOTS];   /* tables 128-aligned: the SPUs fetch them */
static const uint8_t *fog_rhw_cur;      /* NULL: density or mode changed, look again */
static uint8_t fog_by_z[0x8000] __attribute__((aligned(128)));
static int fog_z_ok;

static const uint8_t *fog_rhw_table(void) {
    static uint32_t clock;
    if (!fog_rhw_cur) {
        int i, best = 0;
        for (i = 0; i < FOG_SLOTS; i++) {
            if (fog_slot[i].mode == T.fog_mode && fog_slot[i].density == T.fog_density) break;
            if (fog_slot[i].used < fog_slot[best].used) best = i;
        }
        if (i == FOG_SLOTS) {             /* build it in the least recently chosen slot */
            uint32_t k;
            if (worker_up) drain();       /* queued vertices may still read it */
            vj_sync(); vj_tgen++;         /* and vertex jobs */
            i = best;
            for (k = 0; k < 0x8000u; k++) {
                uint32_t bits = k << 16 | 0x8000u;       /* the middle of the bucket */
                float r, d;
                memcpy(&r, &bits, 4);
                d = T.fog_density / r;
                if (T.fog_mode == 8) d *= d;
                fog_slot[i].t[k] = d < 12.0f ? (uint8_t)(expf(-d) * 255.0f + 0.5f) : 0;    /* NaN: 0 */
            }
            fog_slot[i].mode = T.fog_mode;
            fog_slot[i].density = T.fog_density;
        }
        fog_slot[i].used = ++clock;
        fog_rhw_cur = fog_slot[i].t;
    }
    return fog_rhw_cur;
}

static const uint8_t *fog_z_table(void) {
    if (!fog_z_ok) {
        uint32_t k;
        if (worker_up) drain();
        vj_sync(); vj_tgen++;
        for (k = 0; k < 0x8000u; k++) {
            uint32_t bits = k << 16 | 0x8000u;
            float z, f;
            memcpy(&z, &bits, 4);
            f = z * 255.0f;
            fog_by_z[k] = T.fog_table[f <= 0.0f ? 0 : f >= 255.0f ? 255 : (uint32_t)f];
        }
        fog_z_ok = 1;
    }
    return fog_by_z;
}

/* A vertex is taken in two steps. First its eight words, copied as integers (byte-swapped on
 * big-endian hosts), with what can be done on them: flat shading's white and the fog factor. Then,
 * after the culling tests, the float fix-ups, which the races mostly do not need: the scaling to the
 * display (the races run at the display's own size) and the depth bias. On the PS3 a float read
 * straight from guest memory has to go integer register -> memory -> float register, and the Cell
 * stalls (load-hit-store) on each; the culling tests read the batch's copy, after all of the
 * primitive's words were stored, and only need signs, which the scaling does not change. */
/* The words stay in registers and are stored once each: through an array on the stack, every word
 * was stored and read straight back, a load-hit-store stall per word on the PPU (about 400 cycles a
 * vertex). */
static inline uint32_t spec_word(uint32_t w2, uint32_t w3, uint32_t w5) {    /* the fog factor */
    if (T.fog_alphas)
        return (uint32_t)(w2 & 0x80000000u ? T.fog_table[0] : fog_z_table()[w2 >> 16]) << 24;
    if (T.fog_mode && T.st.fog && (int32_t)w3 > 0)            /* 2D (rhw 0) has no distance: no fog */
        return (w5 & 0xFFFFFFu) | (uint32_t)fog_rhw_table()[w3 >> 16] << 24;
    return w5;
}

static inline void raw_vertex(GfxVertex *o, uint32_t a) {
    uint32_t w0 = LD32(a), w1 = LD32(a + 4u), w2 = LD32(a + 8u), w3 = LD32(a + 12u);
    uint32_t w4 = LD32(a + 16u), w5 = LD32(a + 20u), w6 = LD32(a + 24u), w7 = LD32(a + 28u);
    if (T.flat) w4 = 0xFFFFFFFFu;
    w5 = spec_word(w2, w3, w5);
    memcpy(&o->x, &w0, 4); memcpy(&o->y, &w1, 4); memcpy(&o->z, &w2, 4); memcpy(&o->rhw, &w3, 4);
    o->color = w4; o->spec = w5; memcpy(&o->u, &w6, 4); memcpy(&o->v, &w7, 4);
}

static inline void fix_vertex(GfxVertex *o) {
    if (T.scaled) { o->x = T.ox + o->x * T.scx; o->y = T.oy + o->y * T.sc; }
    if (T.depth_bias != 0.0f) o->z += T.depth_bias;
}

/* the DX7 driver's back-face test: sign of the truncated screen-space cross product (mode
 * coordinates, before scaling to the display) */
static inline float cross2(float ax, float ay, float bx, float by, float cx, float cy) {
    return (bx - ax) * (cy - ay) - (cx - ax) * (by - ay);
}
static inline int visible_f(float cr) {
    if (R.cull == CULL_NONE) return 1;
    return ((uint32_t)(int32_t)cr & CULL_CCW) != R.cull;
}
static int visible(const GfxVertex *a, const GfxVertex *b, const GfxVertex *c) {
    return visible_f(cross2(a->x, a->y, b->x, b->y, c->x, c->y));
}

/* The DX7 driver also sets the device's cull mode, so the GPU then drops each back-facing triangle by
 * its exact winding. That catches the small ones whose truncated cross product above is 0, and the
 * second triangle of a quad. Without it they show where nothing hides them: the menus draw the 3D car
 * without a depth buffer, and its far side came through as flickering specks. */
static inline int gpu_culled_f(float f) {
    if (R.cull == CULL_NONE) return 0;
    return R.cull == CULL_CCW ? f < 0.0f : f > 0.0f;
}
static int gpu_culled(const GfxVertex *a, const GfxVertex *b, const GfxVertex *c) {
    return gpu_culled_f(cross2(a->x, a->y, b->x, b->y, c->x, c->y));
}

/* the game's vertices (guest addresses) as the words the primitive entries below take */
static inline void words(uint32_t *w, uint32_t a) {
    w[0] = LD32(a); w[1] = LD32(a + 4u); w[2] = LD32(a + 8u); w[3] = LD32(a + 12u);
    w[4] = LD32(a + 16u); w[5] = LD32(a + 20u); w[6] = LD32(a + 24u); w[7] = LD32(a + 28u);
}
static void prim_words(int type, const uint32_t *w, uint32_t nv);
static void tri_culled(uint32_t a, uint32_t b, uint32_t c) {
    uint32_t w[24];
    words(w, a); words(w + 8, b); words(w + 16, c);
    prim_words(3, w, 3);
}
static void quad_culled(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    uint32_t w[32];
    words(w, a); words(w + 8, b); words(w + 16, c); words(w + 24, d);
    prim_words(4, w, 4);
}
static void line(uint32_t a, uint32_t b) {
    uint32_t w[16];
    words(w, a); words(w + 8, b);
    prim_words(2, w, 2);
}
static void point(uint32_t a) {
    uint32_t w[8];
    words(w, a);
    prim_words(1, w, 1);
}

static uint32_t vtx(uint32_t base, uint32_t i) { return base + T.vertex_size * i; }
static uint32_t idx(uint32_t list, uint32_t i) { return LD16(list + T.index_size * i); }

/* ---- textures --------------------------------------------------------------------- */
static Tex *tex_of(uint32_t guest) {
    uint32_t i;
    if (!guest) return NULL;
    i = LD32(guest + 60);
    if (!i || i > (uint32_t)T.ntex || T.tex[i - 1].guest != guest) return NULL;
    return &T.tex[i - 1];
}

static uint32_t bytes_per_pixel(uint32_t f) {
    return f == PIX_A8R8G8B8 ? 4 : f == PIX_R8G8B8 ? 3 : f == PIX_P8 ? 1 : 2;
}

static uint32_t expand(uint32_t f, uint32_t a, uint32_t pal) {
    uint32_t p, r, g, b, al;
    switch (f) {
    case PIX_A8R8G8B8: return LD32(a);
    case PIX_R8G8B8: return 0xFF000000u | LD8(a) | (LD8(a + 1) << 8) | (LD8(a + 2) << 16);
    case PIX_P8: return pal ? (0xFF000000u | (LD32(pal + 4 * LD8(a)) & 0xFFFFFFu)) : 0xFFFFFFFFu;
    case PIX_R4G4B4:
        p = LD16(a);
        return ((p >> 12) & 15) * 0x11000000u | ((p >> 8) & 15) * 0x110000u | ((p >> 4) & 15) * 0x1100u | (p & 15) * 0x11u;
    case PIX_R5G6B5:
        p = LD16(a);
        r = (p >> 11) & 31; g = (p >> 5) & 63; b = p & 31;
        return 0xFF000000u | ((r << 3 | r >> 2) << 16) | ((g << 2 | g >> 4) << 8) | (b << 3 | b >> 2);
    default:                            /* A1R5G5B5 */
        p = LD16(a);
        al = (p & 0x8000) ? 0xFF000000u : 0;
        r = (p >> 10) & 31; g = (p >> 5) & 31; b = p & 31;
        return al | ((r << 3 | r >> 2) << 16) | ((g << 3 | g >> 2) << 8) | (b << 3 | b >> 2);
    }
}

/* Transparent texels keep their colour key's RGB (often bright green). Bilinear filtering mixes it
 * into the visible texels beside them, which drew thin coloured lines along cut-out edges (the menu
 * buttons' end caps). Each transparent texel next to visible ones takes their average colour, still
 * transparent, so filtering only blends in colours that belong there. */
static void bleed(uint32_t *p, uint32_t w, uint32_t h) {
    uint32_t x, y;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            uint32_t *q = p + y * w + x, r = 0, g = 0, b = 0, n = 0;
            int dx, dy;
            if (*q >> 24) continue;
            for (dy = -1; dy <= 1; dy++)
                for (dx = -1; dx <= 1; dx++) {
                    uint32_t c;
                    if ((!dx && !dy) || (y == 0 && dy < 0) || (y + 1 == h && dy > 0) || (x == 0 && dx < 0) || (x + 1 == w && dx > 0)) continue;
                    c = q[dy * (int)w + dx];
                    if ((c >> 24) <= 16) continue;      /* the game's alpha test drops these too */
                    r += (c >> 16) & 0xFF; g += (c >> 8) & 0xFF; b += c & 0xFF; n++;
                }
            if (n) *q = (r / n) << 16 | (g / n) << 8 | (b / n);
            else *q &= 0u;                              /* inner transparent texels: black, never seen */
        }
}

static void tex_upload(Tex *t, uint32_t pixels, uint32_t pal) {
    uint32_t level, w = t->w, h = t->h, bpp = bytes_per_pixel(t->format), off = pixels;
    uint32_t *buf = (uint32_t *)malloc((size_t)w * h * 4), i, n;
    for (level = 0; level < t->levels && w && h; level++) {
        n = w * h;
        for (i = 0; i < n; i++) buf[i] = expand(t->format, off + i * bpp, pal);
        bleed(buf, w, h);
        if (!level && getenv("NFS3_TEXDUMP")) {   /* debug aid: each upload as tex_<id>_<fmt>.bmp, 32-bit with alpha */
            char name[64];
            FILE *f;
            snprintf(name, sizeof name, "tex_%d_f%u.bmp", t->gfx, t->format);
            if ((f = fopen(name, "wb"))) {
                uint8_t hdr[54] = {'B', 'M'};
                uint32_t v[] = {54 + n * 4, 0, 54, 40, w, (uint32_t)-(int32_t)h}, y;
                memcpy(hdr + 2, &v[0], 4); memcpy(hdr + 10, &v[2], 4); memcpy(hdr + 14, &v[3], 4);
                memcpy(hdr + 18, &v[4], 4); memcpy(hdr + 22, &v[5], 4);
                hdr[26] = 1; hdr[28] = 32;
                fwrite(hdr, 1, 54, f);
                for (y = 0; y < n; y++) { uint8_t p[4] = {(uint8_t)buf[y], (uint8_t)(buf[y] >> 8), (uint8_t)(buf[y] >> 16), (uint8_t)(buf[y] >> 24)}; fwrite(p, 1, 4, f); }
                fclose(f);
            }
        }
        gfx_tex_upload(t->gfx, level, w, h, buf);
        if (!level && t->auto_levels > 1) {           /* the smaller levels, made from this one */
            uint32_t *a = buf, *b = (uint32_t *)malloc((size_t)(w / 2 ? w / 2 : 1) * (h / 2 ? h / 2 : 1) * 4), l, lw = w, lh = h;
            int keyed = 1;
            for (i = 0; i < n && keyed; i++) keyed = (buf[i] >> 24) == 0 || (buf[i] >> 24) == 255;
            for (l = 1; l < t->auto_levels; l++) {
                uint32_t *tmp;
                mip_down(a, lw, lh, b, keyed);
                lw = lw > 1 ? lw >> 1 : 1; lh = lh > 1 ? lh >> 1 : 1;
                bleed(b, lw, lh);
                gfx_tex_upload(t->gfx, l, lw, lh, b);
                tmp = a; a = b; b = tmp;
                if (l == 1) b = (uint32_t *)malloc((size_t)lw * lh * 4);   /* buf stays level 0's; the two others swap */
            }
            if (a != buf) free(a);
            if (b != buf) free(b);
        }
        off += n * bpp;
        w >>= 1; h >>= 1;
    }
    free(buf);
}

static void tex_free_all(void) {
    int i;
    drain();
    for (i = 0; i < T.ntex; i++)
        if (T.tex[i].guest) { gfx_tex_free(T.tex[i].gfx); ST32(T.tex[i].guest + 60, 0); gfree(T.tex[i].guest); }
    T.ntex = 0;
    T.st.tex = 0;
    r_dirty = 1;
}

/* ---- device, descriptor, lock ----------------------------------------------------- */
/* The TV's shape (PS3; NFSPU issue 8 asked for it first): the game's Resolution list, which the Modern
 * Patch keeps at 0xa18260 (its length, the text ids 0x866 + n as 16-bit words, from 0xa18330 on entries of
 * 0x114 bytes: mode, width, height, bits, a flag, the text shown) and which its menu calls "Screen
 * Size", offers two race modes named 16:9 and 4:3. Everything else follows from the mode's size: the
 * Modern Patch lays the view and the HUD out for it. 16:9 is the whole display, as without the
 * option. 4:3 at 720 or 1080 lines, whose signal is always 16:9, is the middle of it; at 480 or 576
 * lines a 4:3 TV shows the 720 columns over its whole width, so there the picture fills the display,
 * its pixels not square (T.scx). Filled in here, the list is not built from the modes (0x448320). */
int thrash_screen_shapes;
static int shape43;                     /* 4:3 chosen */
#define SHAPE_N    0xa18260u
#define SHAPE_INDEX 0xa1825cu           /* the one chosen */
#define SHAPE_IDS  0xa18264u
#define SHAPE_LIST 0xa18330u
static int sd_display(void) { return T.DH <= 576 && T.DW * 9u < T.DH * 16u; }
static uint32_t shape43_w(void) { return (T.DH * 4u / 3u + 1u) & ~1u; }
static void shapes_list(void) {
    int i;
    ST32(SHAPE_N, 2);
    for (i = 0; i < 2; i++) {           /* 4:3 first: the game takes the last one for "the largest", its default */
        uint32_t e = SHAPE_LIST + 0x114u * (uint32_t)i, m = i ? 2u : 3u;
        ST16(SHAPE_IDS + 2u * (uint32_t)i, 0x866 + i);
        ST32(e, m); ST32(e + 4, LD32(T.modes + 40 * m)); ST32(e + 8, LD32(T.modes + 40 * m + 4));
        ST32(e + 12, 32); ST32(e + 16, 1);
        strcpy((char *)X86_PTR(e + 20), i ? "16:9" : "4:3");
    }
}

static void setup(void) {
    static const char name[] = "Native thrash", author[] = "nfs3 port";
    uint32_t i;
    if (T.ready) return;
    T.ready = 1;
    gfx_open(&T.DW, &T.DH);
    T.PW = T.DW; T.PH = T.DH;
    T.W = T.PW; T.H = T.PH; T.sc = T.scx = 1; T.ox = T.oy = 0; T.scaled = 0;
    T.index_size = 4;
    T.vertex_size = 32;
    T.version = 107;
    T.cull = CULL_CCW;
    T.st.depth_func = GFX_CMP_LEQUAL;
    T.st.alpha_func = GFX_CMP_GREATER;

    T.strings = galloc(64);
    memcpy(X86_PTR(T.strings), author, sizeof author);
    /* texture formats the device takes: 1555, 565, 8888, 4444 (as a DX7 driver on a modern GPU) */
    T.fmt_states = galloc(22 * 4);
    for (i = 0; i < 22; i++) ST32(T.fmt_states + 4 * i, 0);
    ST32(T.fmt_states + 4 * PIX_R5G5B5, 1); ST32(T.fmt_states + 4 * PIX_R5G6B5, 1);
    ST32(T.fmt_states + 4 * PIX_A8R8G8B8, 1); ST32(T.fmt_states + 4 * PIX_R4G4B4, 1);
    ST32(T.fmt_states + 4 * 21, 0xFFFFFFFFu);
    T.unknowns = galloc(6 * 4);
    ST32(T.unknowns + 16, 5); ST32(T.unknowns + 20, 0xFFFFFFFFu);

    /* display modes: index 0 unused; 1 = 640x480x16, which the game looks for and draws the menus
     * and movies in; 2 = the native resolution in 32 bits, for the race. The resolution is the
     * port's choice, not a setting: with only these two, the race mode the game keeps in
     * config.dat (index 2 on a first run) is always the native one. */
    if (thrash_screen_shapes && T.DW * 3u <= T.DH * 4u && !sd_display()) thrash_screen_shapes = 0;    /* a 4:3 display already */
    T.nmodes = thrash_screen_shapes ? 4 : 3;
    T.modes = galloc(T.nmodes * 40);
    for (i = 1; i < T.nmodes; i++) {
        uint32_t m = T.modes + 40 * i;
        ST32(m, i == 1 ? 640 : i == 2 ? T.DW : shape43_w()); ST32(m + 4, i == 1 ? 480 : T.DH);
        ST32(m + 8, i == 1 ? 16 : 32); ST32(m + 12, i == 1 ? PIX_R5G6B5 : PIX_A8R8G8B8);
        ST32(m + 16, 1); ST32(m + 20, 3); ST32(m + 24, 3);
    }

    T.LN = T.DW * T.DH;                 /* the largest mode: 4:3 at 576 lines is 768 wide on a 720 wide display */
    if (thrash_screen_shapes) {
        if (shape43_w() * T.DH > T.LN) T.LN = shape43_w() * T.DH;
        shape43 = !strcmp(rt_cfg_str("aspect", "16:9"), "4:3");
        shapes_list();
        rt_log("thrash: screen %s", shape43 ? "4:3" : "16:9");
    }

    T.desc = galloc(208);
    ST32(T.desc + 0, 0x44334437u);      /* 'D3D7' */
    ST32(T.desc + 4, 208);
    ST32(T.desc + 8, 107);
    ST32(T.desc + 12, 0x20 | 0x1);      /* windowed, line width */
    ST32(T.desc + 16, 4); ST32(T.desc + 20, 2048); ST32(T.desc + 24, 1);
    ST32(T.desc + 28, 4); ST32(T.desc + 32, 2048); ST32(T.desc + 36, 1);
    ST32(T.desc + 40, 0);
    ST32(T.desc + 44, 20); ST32(T.desc + 48, T.fmt_states);
    ST32(T.desc + 52, 4); ST32(T.desc + 56, T.unknowns);
    ST32(T.desc + 60, T.nmodes); ST32(T.desc + 64, T.modes);
    ST32(T.desc + 68, 1);
    memcpy(X86_PTR(T.desc + 76), name, sizeof name);
    ST32(T.desc + 112, 256u << 20); ST32(T.desc + 116, 256u << 20);
    ST32(T.desc + 120, T.strings);
    ST32(T.desc + 124, 7);
    memcpy(X86_PTR(T.desc + 128), name, sizeof name);

    T.lock = galloc(36);
    rt_log("thrash: native driver, display %ux%u", T.DW, T.DH);
    if (thrash_worker_on) worker_start();
    if (worker_up) thrash_vjob = NULL;    /* one or the other */
    if (thrash_vjob) rt_log("thrash: vertex jobs on (%s)", thrash_vjob == &thrash_vjob_cpu ? "this thread" : "platform");
}

static uint32_t lock_format(void) { return T.bits == 16 ? PIX_R5G6B5 : PIX_A8R8G8B8; }

/* Converting a whole 1080p surface per lock costs over 100 ms on the PS3, and the movie locks the
 * front buffer every frame to fill only its own rectangle. So the lock buffer is kept between
 * locks: it is read back only when something drew in the meantime (shadow_ok cleared), and an
 * unlock converts and writes only the rows that differ from the copy taken at the last sync. */
static void dirty(void) { T.shadow_ok = 0; }

/* The span of mode pixels display pixel i covers: where it starts and how much of it is that pixel. */
static void area_map(uint32_t *map, uint16_t *wt, uint32_t n, float o, float sc, uint32_t size) {
    uint32_t i;
    for (i = 0; i < n; i++) {
        float a = ((float)i - o) / sc, b = ((float)i + 1.0f - o) / sc, f;
        uint32_t k;
        if (b <= 0.0f || a >= (float)size) { map[i] = ~0u; wt[i] = 256; continue; }
        if (a < 0.0f) a = 0.0f;
        if (b > (float)size) b = (float)size;
        k = (uint32_t)a;
        f = b <= (float)(k + 1) || k + 1 >= size ? 1.0f : ((float)(k + 1) - a) / (b - a);
        map[i] = k; wt[i] = (uint16_t)(f * 256.0f + 0.5f);
    }
}

/* a * w/256 + b * (1 - w/256), per channel */
static inline uint32_t mix(uint32_t a, uint32_t b, uint32_t w) {
    uint32_t v = 256 - w;
    if (w >= 256 || a == b) return a;
    return ((((a & 0xFF00FFu) * w + (b & 0xFF00FFu) * v) >> 8) & 0xFF00FFu) |
           ((((a >> 8) & 0xFF00FFu) * w + ((b >> 8) & 0xFF00FFu) * v) & 0xFF00FF00u);
}

/* A mode smaller than the display (the 640x480 menus and movies) is drawn exactly as the original:
 * into a surface of the mode's own size, with the game's own filtering, and every present shows
 * that surface scaled to fit, filtered once (gfx_target). Drawing it straight at the display's size
 * stretched each tile and glyph on its own: uneven texel widths (thin vertical lines through the
 * letters, stair-stepped edges on the logo and the highlight glow), and frame locks had to rebuild
 * mode pixels from already-scaled ones. NFS3_DIRECT_MENUS=1 brings that old way back (debug aid). */
static void set_mode(uint32_t w, uint32_t h) {
    float par = shape43 && sd_display() ? (float)(T.DW * 3u) / (float)(T.DH * 4u) : 1.0f;    /* a square's width in display columns, by its height in lines */
    float sx = (float)T.DW / par / (float)w, sy = (float)T.DH / (float)h, sc = sx < sy ? sx : sy, scx = sc * par;
    float ox = ((float)T.DW - (float)w * scx) * 0.5f, oy = ((float)T.DH - (float)h * sc) * 0.5f;
    static int direct = -1;
    if (direct < 0) direct = getenv("NFS3_DIRECT_MENUS") != NULL;
    T.W = w; T.H = h; T.shown = sc; T.shownx = scx;
    /* the 4:3 race is drawn straight at the display's size: full sharpness, and its anti-aliasing */
    if ((sc != 1.0f || scx != 1.0f || ox != 0.0f || oy != 0.0f) && !direct && !rt_race_display) {
        gfx_target(w, h, scx, sc, ox, oy);
        T.PW = w; T.PH = h; T.sc = T.scx = 1.0f; T.ox = T.oy = 0.0f;
    } else {
        gfx_target(0, 0, 1.0f, 1.0f, 0.0f, 0.0f);
        T.PW = T.DW; T.PH = T.DH; T.sc = sc; T.scx = scx; T.ox = ox; T.oy = oy;
    }
    T.scaled = T.sc != 1.0f || T.scx != 1.0f || T.ox != 0.0f || T.oy != 0.0f;
    if (!T.xmap) {
        T.xmap = (uint32_t *)malloc(T.DW * sizeof *T.xmap); T.xw = (uint16_t *)malloc(T.DW * sizeof *T.xw);
        T.ymap = (uint32_t *)malloc(T.DH * sizeof *T.ymap); T.yw = (uint16_t *)malloc(T.DH * sizeof *T.yw);
    }
    area_map(T.xmap, T.xw, T.PW, T.ox, T.scx, w);
    area_map(T.ymap, T.yw, T.PH, T.oy, T.sc, h);
    T.shadow_ok = 0;
}


static uint32_t to_argb(uint32_t f, const uint8_t *s) {
    if (f == PIX_R5G6B5) {
        uint32_t p = (uint32_t)s[0] | (uint32_t)s[1] << 8, r = (p >> 11) & 31, g = (p >> 5) & 63, b = p & 31;
        return 0xFF000000u | ((r << 3 | r >> 2) << 16) | ((g << 2 | g >> 4) << 8) | (b << 3 | b >> 2);
    }
    return (uint32_t)s[0] | (uint32_t)s[1] << 8 | (uint32_t)s[2] << 16 | (uint32_t)s[3] << 24;
}

static uint32_t do_lock(void) {
    uint32_t bpp = T.bits == 16 ? 2 : 4, n = T.W * T.H, i, x, y, *buf, t0 = plat_ticks_ms();
    if (T.locked) rt_log("thrash: lock while locked");
    drain();
    if (!T.lock_buf) T.lock_buf = galloc(T.LN * 4);
    if (!T.shadow) T.shadow = (uint8_t *)malloc((size_t)T.LN * 4);
    if (!T.shadow_ok || T.shadow_bpp != bpp) {
        uint8_t *d = X86_PTR(T.lock_buf);
        buf = (uint32_t *)malloc((size_t)T.PW * T.PH * 4);
        gfx_read(buf);
        /* A display pixel blends up to four mode pixels, so it cannot always be read back exactly
         * (at scales below 2). Where the display still shows what the last frame put there, the
         * mode pixel comes from that frame (the shadow); elsewhere 3D was drawn and is read. */
        int same = T.shadow_bpp == bpp && T.shadow_mode == (T.W << 16 | T.H) &&
                   (lock_format() == PIX_R5G6B5 || lock_format() == PIX_A8R8G8B8);
        uint32_t f = lock_format(), pitch = T.W * bpp;
        for (y = 0, i = 0; y < T.H; y++) {
            /* the display pixel at the centre of each mode pixel */
            uint32_t py = (uint32_t)(T.oy + ((float)y + 0.5f) * T.sc);
            const uint32_t *row;
            uint32_t r0, r1, yw;
            if (py >= T.PH) py = T.PH - 1;
            row = buf + py * T.PW;
            r0 = T.ymap[py]; yw = T.yw[py];
            if (r0 == ~0u) r0 = y;
            r1 = r0 + 1 < T.H ? r0 + 1 : r0;
            for (x = 0; x < T.W; x++, i++) {
                uint32_t px = (uint32_t)(T.ox + ((float)x + 0.5f) * T.scx), p;
                if (px >= T.PW) px = T.PW - 1;
                p = row[px];
                if (same && T.xmap[px] != ~0u) {
                    uint32_t m = T.xmap[px], n = m + 1 < T.W ? m + 1 : m, e;
                    const uint8_t *s0 = T.shadow + r0 * pitch, *s1 = T.shadow + r1 * pitch;
                    e = mix(to_argb(f, s0 + m * bpp), to_argb(f, s0 + n * bpp), T.xw[px]);
                    if (yw < 256) e = mix(e, mix(to_argb(f, s1 + m * bpp), to_argb(f, s1 + n * bpp), T.xw[px]), yw);
                    if (e == p) { memcpy(d + bpp * i, T.shadow + y * pitch + x * bpp, bpp); continue; }
                }
                if (bpp == 4) { d[4 * i] = (uint8_t)p; d[4 * i + 1] = (uint8_t)(p >> 8); d[4 * i + 2] = (uint8_t)(p >> 16); d[4 * i + 3] = (uint8_t)(p >> 24); }
                else {
                    uint32_t q = ((p >> 8) & 0xF800) | ((p >> 5) & 0x7E0) | ((p >> 3) & 0x1F);
                    d[2 * i] = (uint8_t)q; d[2 * i + 1] = (uint8_t)(q >> 8);
                }
            }
        }
        free(buf);
        memcpy(T.shadow, d, (size_t)n * bpp);
        T.shadow_ok = 1; T.shadow_bpp = bpp; T.shadow_mode = T.W << 16 | T.H;
    }
    ST32(T.lock, T.lock_buf); ST32(T.lock + 4, T.W * bpp); ST32(T.lock + 8, lock_format());
    ST32(T.lock + 12, T.W); ST32(T.lock + 16, T.H);
    T.locked = 1;
    prof_lock_ms += plat_ticks_ms() - t0;
    return T.lock;
}

/* The movie player writes its 320x240 frames to every other row of the 640x480 screen and leaves
 * the rows between black: scanlines. A frame with picture on the even rows and every odd row black
 * is shown with each picture row doubled instead, as a full-height movie. */
static int movie_lines(const uint8_t *src, uint32_t pitch) {
    uint32_t y, x, lit = 0;
    if (T.W != 640 || T.H != 480) return 0;
    for (y = 1; y < T.H; y += 2)
        for (x = 0; x < pitch; x++) if (src[y * pitch + x]) return 0;
    for (y = 0; y < T.H && lit < 8; y += 2)
        for (x = 0; x < pitch; x++) if (src[y * pitch + x]) { lit++; break; }
    return lit >= 8;
}

/* Mode row r of the lock buffer as ARGB, through a two-row cache (rows are asked for in order). */
typedef struct { uint32_t row[2], *line[2]; } Rows;
static const uint32_t *lock_row(Rows *c, uint32_t r, uint32_t f, uint32_t bpp) {
    const uint8_t *s = X86_PTR(T.lock_buf) + r * T.W * bpp;
    uint32_t k, x, *d;
    if (c->row[0] == r) return c->line[0];
    if (c->row[1] == r) return c->line[1];
    k = c->row[0] == ~0u ? 0 : c->row[1] == ~0u ? 1 : c->row[0] < c->row[1] ? 0 : 1;
    d = c->line[k]; c->row[k] = r;
    if (f == PIX_R5G6B5 || f == PIX_A8R8G8B8) for (x = 0; x < T.W; x++) d[x] = to_argb(f, s + x * bpp);
    else for (x = 0; x < T.W; x++) d[x] = expand(f, T.lock_buf + r * T.W * bpp + x * bpp, 0);
    return d;
}

/* display pixel (x, y) of the area-scaled frame whose rows a and b (the next) are given */
static inline uint32_t area_px(const uint32_t *a, const uint32_t *b, uint32_t x, uint32_t yw) {
    uint32_t m = T.xmap[x], n, c;
    if (m == ~0u) return 0xFF000000u;
    n = m + 1 < T.W ? m + 1 : m;
    c = mix(a[m], a[n], T.xw[x]);
    return b == a ? c : mix(c, mix(b[m], b[n], T.xw[x]), yw);
}

/* Changed rows of the lock buffer, converted and scaled to the display by area. */
static void do_unlock(void) {
    uint32_t bpp = T.bits == 16 ? 2 : 4, pitch = T.W * bpp, f = lock_format(), y, y0, x, t0 = plat_ticks_ms();
    const uint8_t *src = X86_PTR(T.lock_buf);
    uint32_t *buf;
    Rows c;
    int doubled;
    if (!T.locked) return;
    if (worker_up) drain();               /* the rows go to the renderer */
    doubled = movie_lines(src, pitch);
    c.row[0] = c.row[1] = ~0u;
    c.line[0] = (uint32_t *)malloc((size_t)T.W * 4);
    c.line[1] = (uint32_t *)malloc((size_t)T.W * 4);
    buf = (uint32_t *)malloc((size_t)T.PW * T.PH * 4);
    for (y = 0; y < T.H; ) {
        uint32_t p0, p1, py;
        float e;
        if (!memcmp(src + y * pitch, T.shadow + y * pitch, pitch)) { y++; continue; }
        for (y0 = y; y < T.H && memcmp(src + y * pitch, T.shadow + y * pitch, pitch); y++) {}
        if (doubled && (y & 1) && y < T.H) y++;   /* the black row under a movie row shows it too */
        /* every display row the changed mode rows reach */
        e = T.oy + (float)y0 * T.sc; p0 = e < 0.0f ? 0 : (uint32_t)e;
        e = T.oy + (float)y * T.sc; p1 = (uint32_t)e; if ((float)p1 < e) p1++;
        if (p1 > T.PH) p1 = T.PH;
        for (py = p0; py < p1; py++) {
            uint32_t ly = T.ymap[py], *o = buf + (py - p0) * T.PW, r0, r1;
            const uint32_t *a, *b;
            if (ly == ~0u) { for (x = 0; x < T.PW; x++) o[x] = 0xFF000000u; continue; }
            r0 = ly; r1 = ly + 1 < T.H ? ly + 1 : ly;
            if (doubled) { r0 &= ~1u; r1 &= ~1u; }    /* a movie row also fills the black row under it */
            a = lock_row(&c, r0, f, bpp);
            b = T.yw[py] >= 256 || r1 == r0 ? a : lock_row(&c, r1, f, bpp);
            for (x = 0; x < T.PW; x++) o[x] = area_px(a, b, x, T.yw[py]);
        }
        memcpy(T.shadow + y0 * pitch, src + y0 * pitch, (y - y0) * pitch);
        gfx_write_rows(buf, p0, p1);
    }
    free(buf);
    free(c.line[0]); free(c.line[1]);
    T.locked = 0;
    prof_unlock_ms += plat_ticks_ms() - t0;
    if (++prof_n % 100 == 0) {
        rt_log("thrash: %u unlocks; per pair %u ms lock, %u ms unlock", prof_n, prof_lock_ms / 100, prof_unlock_ms / 100);
        prof_lock_ms = prof_unlock_ms = 0;
    }
    /* A locked front buffer is the screen itself in DirectDraw: what the game wrote there
     * (movie frames, for one) is visible without a page flip. */
    if (T.window == 1) { flips_seen++; gfx_present(0); }
}

/* ---- entry points ----------------------------------------------------------------- */
API(about) { setup(); ST32(T.desc + 8, T.version); RET(0, T.desc); }
API(init) { setup(); RET(0, 1); }
API(is) { RET(0, 85); }
API(selectdisplay) { setup(); RET(1, SUCCESS); }
API(restore) { RET(0, SUCCESS); }
API(idle) { RET(0, 0); }
API(window) { T.window = ARG(0); RET(1, SUCCESS); }

API(setstate) {
    uint32_t state = ARG(0), value = ARG(1), s = state & 0xFFFF, r = SUCCESS;
    float f;
    setup();
    if ((s >= ST_FOG_DENSITY && s <= ST_FOG_COLOR) || (s >= ST_FOG_ALPHAS && s <= ST_FOG_END) || s == ST_FOG_ALPHAS_ALT)
        API_TRACE("thrash: fog state %u = %x", s, value);
    switch (s) {
    case ST_TEXTURE: { Tex *t = tex_of(value); T.st.tex = t ? t->gfx : 0; break; }
    case ST_CULL:
        if (value == 0) T.cull = CULL_NONE;
        else if (value == 1) T.cull = CULL_CCW;
        else if (value == 2) T.cull = CULL_CW;
        else r = FAILURE;
        break;
    case ST_MATERIAL: T.material = value; break;
    case ST_DEPTH:
        T.st.depth_test = T.st.depth_write = value != 0;
        if (value == 2) r = FAILURE;     /* no W buffer, as on a DX7 device without one */
        break;
    case ST_DITHER: break;
    case ST_SHADE:
        if (value == 0) T.flat = 1;
        else if (value == 1) { T.flat = 0; T.st.specular = 0; }
        else if (value == 2) { T.flat = 0; T.st.specular = 1; }
        else r = FAILURE;
        break;
    case ST_FILTER: T.st.linear = value != 0; break;
    case ST_LOD_BIAS: break;
    case ST_ANTIALIAS: break;
    case ST_BLEND:
        if (value == 0) T.st.blend = 0;
        else if (value == 2) T.st.blend = 1;
        else r = FAILURE;
        break;
    case ST_BLEND_FUNC: case ST_BLEND_FUNC_ALT:   /* the factors: 1 is additive (the light shafts) */
        if (value <= 3) {
            static uint32_t seen;
            if (!(seen >> value & 1)) { seen |= 1u << value; rt_log("thrash: blend factors %u first used", value); }
            T.st.blend_fn = (uint8_t)value;
        } else r = FAILURE;
        break;
    case ST_MIP:T.st.mip = (uint8_t)value; break;
    case ST_ADDRESS: if (value <= 2) T.st.address = (uint8_t)value; else r = FAILURE; break;
    case ST_FOG_DENSITY:               /* small values are a divisor (the game sends 475), others a float */
        {
            float d;
            if (value && !(value & 0xFFFF0000u)) d = 1.0f / (float)value;
            else memcpy(&d, &value, 4);
            if (d != T.fog_density) { T.fog_density = d; fog_rhw_cur = NULL; }
        }
        break;
    case ST_FOG_START: case ST_FOG_END: break;
    case ST_FOG_COLOR: T.st.fog_color = value & 0xFFFFFFu; break;
    case ST_WINDOW_MODE: break;
    case ST_LAMBDAS:
        T.cb_log = value ? LD32(value + 24) : 0;
        break;
    case ST_FOG_ALPHAS: case ST_FOG_ALPHAS_ALT:
        if (value) {                      /* 64 fog amounts by depth -> 256 fog factors */
            uint32_t i;
            for (i = 0; i < 256; i++) {
                float p = (float)i * 63.0f / 255.0f;
                uint32_t k = (uint32_t)p;
                float d = p - (float)k, amount = (float)LD8(value + k);
                if (d > 0.0f && k < 63) amount += ((float)LD8(value + k + 1) - amount) * d;
                T.fog_table[i] = (uint8_t)(255.0f - amount + 0.5f);
            }
            fog_z_ok = 0;
        }
        T.fog_alphas = 1;
        break;
    case ST_FOG:
        if (value == 0) { T.st.fog = 0; T.fog_alphas = 0; }
        else if (value == 1) T.st.fog = 1;
        else if (value == 2 || value == 4 || value == 8) { if (T.fog_mode != value) fog_rhw_cur = NULL; T.fog_mode = value; }
        else r = FAILURE;
        break;
    case ST_DEPTH_BIAS: case ST_DEPTH_BIAS_ALT:
        memcpy(&f, &value, 4);
        T.depth_bias = f * 0.000030517578f;
        break;
    case ST_VERSION:                    /* the game checks that the descriptor reports this exact value */
        T.version = value;
        break;
    case ST_WINDOW: case ST_LOG_LAMBDA: break;
    case ST_LINE_VERTEX_SIZE: break;
    case ST_SELECT_STATE_LAMBDA: T.cb_select_state = value; break;
    case ST_RESTORE_SURFACES: break;
    case ST_ALPHA_TEST:
        T.st.alpha_test = value != 0;
        T.st.alpha_ref = (uint8_t)value;
        break;
    case ST_INSTANCE: r = FAILURE; break;
    case ST_DEPTH_FUNC: if (value <= 7) T.st.depth_func = (uint8_t)value; else r = FAILURE; break;
    case ST_STAGE_BLEND:
        if ((state >> 16) != 0) { r = value == 0 ? SUCCESS : FAILURE; break; }   /* one texture stage */
        if (value == 0) T.st.texop = GFX_TEX_MODULATE;
        else if (value == 1) T.st.texop = GFX_TEX_ADD;
        else if (value == 6) T.st.texop = GFX_TEX_MODULATE2X;
        else if (value == 7) T.st.texop = GFX_TEX_MODULATE4X;
        else r = FAILURE;
        break;
    case ST_INDEX_SIZE:
        if (value == 1 || value == 2 || value == 4 || value == 8) T.index_size = value;
        else r = FAILURE;
        break;
    default:
        API_TRACE("thrash: setstate(%u, %x) not handled", state, value);
        r = FAILURE;
        break;
    }
    if (r == FAILURE && state != ST_DEPTH) API_TRACE("thrash: setstate(%u, %x) refused", state, value);
    r_dirty = 1;
    RET(2, r);
}

API(setvideomode) {
    int32_t mode = (int32_t)ARG(0);
    uint32_t depth = ARG(2);
    setup();
    drain();
    T.bits = depth == 1 ? 16 : depth == 2 ? 32 : depth;
    if (mode < 1 || mode >= (int32_t)T.nmodes) { rt_log("thrash: setvideomode(%d) not in the mode list", mode); RET(3, FAILURE); }
    rt_race_display = mode >= 2;
    if (LD32(T.modes + 40 * (uint32_t)mode + 8) < T.bits) T.bits = 16;
    set_mode(LD32(T.modes + 40 * (uint32_t)mode), LD32(T.modes + 40 * (uint32_t)mode + 4));
    rt_log("thrash: setvideomode(%d, %u, %u) -> %ux%u, %u bit, shown at %.0fx%.0f", mode, ARG(1), depth, T.W, T.H, T.bits,
           T.W * T.shownx, T.H * T.shown);
    /* the DX7 driver's defaults after a mode change */
    T.st.tex = 0;
    T.cull = CULL_CCW;
    T.st.linear = 1;
    T.flat = 0; T.st.specular = 0;
    T.st.blend = 1; T.st.blend_fn = GFX_BLEND_ALPHA;
    T.st.alpha_test = 1; T.st.alpha_ref = 16; T.st.alpha_func = GFX_CMP_GREATER;
    T.st.mip = 1;
    T.material = 0;
    T.st.fog = 0; T.fog_alphas = 0;
    T.vx = T.vy = 0; T.vw = (int)T.W; T.vh = (int)T.H;
    VP_NOTE(0, 0, (int)T.PW, (int)T.PH);
    gfx_viewport(0, 0, (int)T.PW, (int)T.PH);
    gfx_clear(0, 0, (int)T.PW, (int)T.PH, 0, 1, 1);   /* the side bars too */
    viewport(0, 0, (int)T.W, (int)T.H);
    dirty();
    /* tell the game the lock layout through its state callback, as the DX7 driver does */
    do_lock();
    do_unlock();
    if (T.cb_select_state) {
        uint32_t l = galloc(36);
        ST32(l, 0); ST32(l + 4, LD32(T.lock + 4)); ST32(l + 8, LD32(T.lock + 8));
        ST32(l + 12, T.W); ST32(l + 16, T.H);
        rt_call(c, T.cb_select_state, 2, ST_WINDOW_LOCK_STATE, l);
    }
    tex_free_all();
    RET(3, SUCCESS);
}

/* With the worker, the viewport, clears and flushes go into its queue in order (T3.V1): nothing in them
 * is read back by the game, so it need not wait. The worker ends the open batch first, as drain would. */
#define Q_VIEWPORT 5u
#define Q_CLEAR    6u
#define Q_FLUSH    7u
API(clip) {
    int32_t x0 = (int32_t)ARG(0), y0 = (int32_t)ARG(1), x1 = (int32_t)ARG(2), y1 = (int32_t)ARG(3);
    T.vx = x0; T.vy = y0; T.vw = x1 - x0; T.vh = y1 - y0;
    if (worker_up) {
        uint32_t w[4] = {(uint32_t)px_x(x0), (uint32_t)px_y(y0), (uint32_t)px_x(x1), (uint32_t)px_y(y1)};
        VP_NOTE((int)w[0], (int)w[1], (int)w[2], (int)w[3]);
        q_cmd(Q_VIEWPORT, w, 4);
        RET(4, SUCCESS);
    }
    drain();
    viewport(x0, y0, x1, y1);
    RET(4, SUCCESS);
}
API(clearwindow) {
    int x0 = 0, y0 = 0, x1 = (int)T.W, y1 = (int)T.H;
    if (T.vw > 0) { x0 = T.vx; y0 = T.vy; x1 = T.vx + T.vw; y1 = T.vy + T.vh; }
    if (worker_up) {
        uint32_t w[5] = {(uint32_t)px_x(x0), (uint32_t)px_y(y0), (uint32_t)px_x(x1), (uint32_t)px_y(y1), T.material};
        q_cmd(Q_CLEAR, w, 5);
        dirty();
        RET(0, SUCCESS);
    }
    drain();
    clear(x0, y0, x1, y1, T.material);
    dirty();
    RET(0, SUCCESS);
}
API(flushwindow) {
    if (worker_up) q_cmd(Q_FLUSH, NULL, 0);
    else drain();
    RET(0, SUCCESS);
}
/* The race resolution is the port's choice: the native mode. The game keeps the settings it loads
 * from config.dat at 0x6fbb40 (0x446550); the resolution chosen in Options is the 16-bit width and
 * height at +0xd8 / +0xda with bit 0 of +0xd4 for 32 bits. The Modern Patch's 0x448394 looks that up
 * in the mode list when a race starts and selects it (copying it to +0x16a4). Kept at the native
 * mode here; the default, before a config.dat exists, is 640x480x16. */
#define CFG_RES_FLAGS 0x6fbc14u
#define CFG_RES_W     0x6fbc18u
#define CFG_RES_H     0x6fbc1au
static void force_race_mode(void) {
    uint32_t w = LD16(CFG_RES_W), h = LD16(CFG_RES_H), f = LD32(CFG_RES_FLAGS);
    uint32_t rw = shape43 ? shape43_w() : T.DW;
    static int picked;                  /* the menu's highlight is on the other shape: it moves some frames before the
                                         * width does (Done), while settings loaded from a file change both at once */
    if (w == rw && h == T.DH && (f & 1)) {
        picked = thrash_screen_shapes && LD32(SHAPE_INDEX) == (shape43 ? 1u : 0u);
        return;
    }
    if (!w || !h) return;               /* the settings are not loaded yet */
    if (thrash_screen_shapes && picked && (f & 1)
        && ((shape43 && ((w == T.DW && h == T.DH) || w == 0x7FFF)) || (!shape43 && w == shape43_w() && h == T.DH))) {
        picked = 0;
        shape43 = !shape43;
        rt_log("thrash: screen %s chosen", shape43 ? "4:3" : "16:9");
        rt_cfg_save("aspect", shape43 ? "4:3" : "16:9");
        ST16(CFG_RES_W, shape43 ? shape43_w() : T.DW); ST16(CFG_RES_H, T.DH);
        if (!rt_race_display && sd_display()) {     /* the menus change shape too, at once */
            drain();
            set_mode(T.W, T.H);
            viewport(T.vx, T.vy, T.vx + T.vw, T.vy + T.vh);
            r_dirty = 1;
        }
        return;
    }
    picked = 0;
    if (thrash_screen_shapes) ST32(SHAPE_INDEX, shape43 ? 0 : 1);
    rt_log("thrash: race resolution %ux%u%s in the settings set to %ux%ux32", w, h, f & 1 ? "x32" : "x16", rw, T.DH);
    ST16(CFG_RES_W, rw); ST16(CFG_RES_H, T.DH); ST32(CFG_RES_FLAGS, f | 1);
}

API(pageflip) {
    force_race_mode();
    drain();
    if (T.locked) rt_log("thrash: pageflip while locked");
    flush_stats();
    flips_seen++;
    gfx_present(1);
    {   static uint32_t flips;
        if (rt_prof_on() && ++flips % 100 == 0) tprof_dump(); }
    if (worker_up) {
        static uint32_t n;
        if (++n % 300 == 0) {
            rt_log("thrash worker: %u drains a frame, the game waited %.2f ms a frame; worker awake %.2f ms, %u sleeps, %u wake calls a frame",
                   (unsigned)(w_drains / 300), (double)w_wait_us / 300000.0, (double)w_busy_us / 300000.0, (unsigned)(w_wakes / 300), (unsigned)(w_posts / 300));
            {   char b[160]; int i, o = 0;
                for (i = 0; i < DRAIN_SITES && drain_line[i] && o < (int)sizeof b - 24; i++)
                    o += snprintf(b + o, sizeof b - o, " %u:%u", (unsigned)drain_line[i], (unsigned)(drain_n[i] / 300));
                b[o] = 0;
                rt_log("thrash worker: drains by thrash.c line (a frame):%s", o ? b : " none");
                memset(drain_n, 0, sizeof drain_n);
            }
            w_drains = w_wait_us = 0; w_busy_us = w_wakes = w_posts = 0;
        }
    }
    dirty();                            /* a flip swaps in the other buffer */
    RET(0, 0);
}
API(sync) {
    if (worker_up) q_cmd(Q_FLUSH, NULL, 0);   /* nothing is read back: ordering is enough */
    else drain();
    RET(1, FAILURE);
}
API(lockwindow) { setup(); RET(0, do_lock()); }
API(unlockwindow) { do_unlock(); RET(1, SUCCESS); }

API(readrect) {
    uint32_t x = ARG(0), y = ARG(1), w = ARG(2), h = ARG(3), out = ARG(4), bpp, row, len;
    do_lock();
    bpp = T.bits == 16 ? 2 : 4;
    len = w * bpp;
    for (row = 0; row < h; row++)
        memcpy(X86_PTR(out + row * len), X86_PTR(T.lock_buf + (y + row) * T.W * bpp + x * bpp), len);
    T.locked = 0;                       /* nothing changed: no write-back */
    RET(5, SUCCESS);
}
API(writerect) {
    uint32_t x = ARG(0), y = ARG(1), w = ARG(2), h = ARG(3), in = ARG(4), bpp, row, len;
    do_lock();
    bpp = T.bits == 16 ? 2 : 4;
    len = w * bpp;
    for (row = 0; row < h; row++)
        memcpy(X86_PTR(T.lock_buf + (y + row) * T.W * bpp + x * bpp), X86_PTR(in + row * len), len);
    do_unlock();
    RET(5, SUCCESS);
}

API(settexture) { Tex *t = tex_of(ARG(0)); T.st.tex = t ? t->gfx : 0; r_dirty = 1; RET(1, SUCCESS); }

API(talloc) {
    uint32_t w = ARG(0), h = ARG(1), format = ARG(2), palette = ARG(3), state = ARG(4), g, mips;
    Tex *t;
    setup();
    if (format != PIX_R5G5B5 && format != PIX_R5G6B5 && format != PIX_A8R8G8B8 && format != PIX_R4G4B4 &&
        format != PIX_P8 && format != PIX_R8G8B8) {
        rt_log("thrash: talloc format %u not supported", format);
        RET(5, 0);
    }
    if (T.ntex == MAX_TEX) { rt_log("thrash: texture table full"); RET(5, 0); }
    mips = (state & 0xFFFF) ? (state & 0xFFFF) + 1 : 0;
    if (worker_up) drain();               /* the renderer's texture table changes */
    g = galloc(TEX_BLOCK);
    t = &T.tex[T.ntex++];
    t->guest = g; t->w = w; t->h = h; t->format = format; t->palette = palette;
    t->levels = mips ? mips : 1;
    t->auto_levels = automip_levels(w, h, t->levels);
    t->gfx = gfx_tex_new(w, h, t->auto_levels ? t->auto_levels | GFX_TEX_AUTOMIP : t->levels);
    ST32(g + 4, w); ST32(g + 8, h); ST32(g + 12, format & 0xFF); ST32(g + 16, palette); ST32(g + 20, mips);
    ST32(g + 24, (state >> 16) & 0xFFFF);
    ST32(g + 60, (uint32_t)T.ntex);
    RET(5, g);
}
API(tupdate) {
    Tex *t = tex_of(ARG(0));
    uint32_t pixels = ARG(1), pal = ARG(2);
    if (!t || (!pixels && !pal)) RET(3, 0);
    {   static int dl = -1, left = 200;
        if (dl < 0) { const char *e = getenv("NFS3_DRAWLOG"); dl = e ? atoi(e) * 1000 : 0; if (!e) left = 0; }
        if (left && log_ms() >= (uint32_t)dl) { left--; rt_log("tupdate: gfx%d %ux%u fmt%u levels%u pixels%x pal%x", t->gfx, t->w, t->h, t->format, t->levels, pixels, pal); }
    }
    if (pixels) {
        if (worker_up) drain();           /* the batch is the worker's */
        else if (T.nbatch && T.bstate.tex == t->gfx) flush();
        tex_upload(t, pixels, pal);
    }
    RET(3, ARG(0));
}
API(treset) { tex_free_all(); RET(0, SUCCESS); }

API(drawtri) { tri_culled(ARG(0), ARG(1), ARG(2)); RET(3, 0); }
API(drawquad) { quad_culled(ARG(0), ARG(1), ARG(2), ARG(3)); RET(4, 0); }

/* For the native quad and triangle routines (native.c): the guest addresses the game's renderer
 * table holds for drawquad and drawtri, and the same entries with the vertex pointers passed directly. Through the guest
 * stack, each pointer was stored and read straight back, a load-hit-store stall each on the PPU. */
uint32_t thrash_drawquad_addr(void) {
    static uint32_t a;
    if (!a) a = rt_host_fn(t_drawquad, "_THRASH_drawquad@16");
    return a;
}
void thrash_drawquad(uint32_t a, uint32_t b, uint32_t c, uint32_t d) { quad_culled(a, b, c, d); }
uint32_t thrash_drawtri_addr(void) {
    static uint32_t a;
    if (!a) a = rt_host_fn(t_drawtri, "_THRASH_drawtri@12");
    return a;
}
void thrash_drawtri(uint32_t a, uint32_t b, uint32_t c) { tri_culled(a, b, c); }

/* The same triangle with its vertices already in hand (native.c, the car triangles): w holds each
 * vertex's eight words (x, y, z, rhw, colour, specular, u, v; 8 per vertex), f the float fields of the
 * same words (x, y, z, rhw, u, v; 6 per vertex; only x, y and z are read: rhw, u and v are stored
 * from w as they are). The caller made both from values it had in
 * registers, so nothing here reads back a word just stored to guest memory, and no float comes out
 * of an integer register through memory: each of those stalls the PPU (load-hit-store). */
/* The driver state a vertex needs, read once per primitive: a store through a vertex pointer may
 * alias T (the batch array is in it), so reading T per vertex made the compiler reload every field
 * after every store. Vertices are computed in registers and stored, each to every slot it fills:
 * reading back a vertex just stored to the ring goes to L2 on the PPU (its L1 does not keep the lines
 * it stores to). */
static void vctx_init(VCtx *k) {
    k->scaled = T.scaled; k->ox = T.ox; k->oy = T.oy; k->sc = T.sc; k->scx = T.scx; k->bias = T.depth_bias; k->flat = T.flat;
    k->fz = k->fr = NULL; k->fz0 = 0;
    if (T.fog_alphas) { k->fog = 1; k->fz = fog_z_table(); k->fz0 = T.fog_table[0]; }
    else if (T.fog_mode && T.st.fog) { k->fog = 2; k->fr = fog_rhw_table(); }
    else k->fog = 0;
}
static inline GfxVertex vertex_wf(const VCtx *k, const uint32_t *w, const float *f) {   /* as spec_word */
    GfxVertex o;
    float x = f[0], y = f[1], z = f[2];
    uint32_t w2 = w[2], w3 = w[3], w5 = w[5];
    if (k->scaled) { x = k->ox + x * k->scx; y = k->oy + y * k->sc; }
    if (k->bias != 0.0f) z += k->bias;
    o.x = x; o.y = y; o.z = z;
    memcpy(&o.rhw, &w[3], 4);           /* rhw, u, v as the words they are (no float on the way) */
    o.color = k->flat ? 0xFFFFFFFFu : w[4];
    if (k->fog == 1) o.spec = (uint32_t)(w2 & 0x80000000u ? k->fz0 : k->fz[w2 >> 16]) << 24;
    else if (k->fog == 2 && (int32_t)w3 > 0) o.spec = (w5 & 0xFFFFFFu) | (uint32_t)k->fr[w3 >> 16] << 24;
    else o.spec = w5;
    memcpy(&o.u, &w[6], 4); memcpy(&o.v, &w[7], 4);
    return o;
}

/* ---- vertex jobs: the primitive's words go to its room, the job does the rest ------- */
static void vj_run_cpu(VJob *j) {
    vjob_run(j, (uint8_t *)(uintptr_t)j->ea, (const uint8_t *)(uintptr_t)j->fz_ea, (const uint8_t *)(uintptr_t)j->fr_ea);
}

static void vj_open(GfxVertex *v) {
    const VCtx *k = &R.k;
    vj = thrash_vjob->get();
    vj->ea = (uint64_t)(uintptr_t)v;
    vj->fz_ea = (uint64_t)(uintptr_t)k->fz; vj->fr_ea = (uint64_t)(uintptr_t)k->fr;
    vj->bytes = 0; vj->nprim = 0; vj->tgen = vj_tgen;
    vj->flags = (k->scaled ? VJ_SCALED : 0) | (k->flat ? VJ_FLAT : 0) | (k->fog == 1 ? VJ_FOG_Z : k->fog == 2 ? VJ_FOG_RHW : 0);
    vj->ox = k->ox; vj->oy = k->oy; vj->sc = k->sc; vj->scx = k->scx; vj->bias = k->bias;
    vj->cull = R.cull; vj->fz0 = k->fz0;
}

/* the open job was made with R's vertex state and cull mode */
static int vj_same(void) {
    const VCtx *k = &R.k;
    uint32_t fl = (k->scaled ? VJ_SCALED : 0) | (k->flat ? VJ_FLAT : 0) | (k->fog == 1 ? VJ_FOG_Z : k->fog == 2 ? VJ_FOG_RHW : 0);
    return vj->flags == fl && vj->cull == R.cull && vj->tgen == vj_tgen && vj->fz0 == k->fz0
        && vj->fz_ea == (uint64_t)(uintptr_t)k->fz && vj->fr_ea == (uint64_t)(uintptr_t)k->fr
        && vj->ox == k->ox && vj->oy == k->oy && vj->sc == k->sc && vj->scx == k->scx && vj->bias == k->bias;
}

/* a primitive's room of nout vertices in the open job */
static GfxVertex *vj_room(int prim, int kind, uint32_t nout) {
    GfxVertex *v = reserve(prim, nout);          /* may draw the open batch */
    if (vj && ((uint8_t *)v != vj_next || vj->nprim == VJOB_MAX || (vj_chk && !vj_same()))) vj_close();
    vj_chk = 0;
    if (!vj) vj_open(v);
    vj->kind[vj->nprim++] = (uint8_t)kind;
    vj->bytes += nout * (uint32_t)sizeof(GfxVertex);
    vj_next = (uint8_t *)(v + nout);
    vj_batch = 1;
    return v;
}

/* one primitive of nv input vertices whose room is nout vertices */
static void vj_prim(int prim, int kind, const uint32_t *w, uint32_t nv, uint32_t nout) {
    GfxVertex *v = vj_room(prim, kind, nout);
    uint32_t *d = (uint32_t *)v, i, mx = vj_mx;
    for (i = 0; i < nv; i++, d += 8, w += 8) {
        uint32_t b = w[3];
        d[0] = w[0]; d[1] = w[1]; d[2] = w[2]; d[3] = b;
        d[4] = w[4]; d[5] = w[5]; d[6] = w[6]; d[7] = w[7];
        if ((int32_t)b > (int32_t)mx && b < 0x7f800000u) mx = b;
    }
    vj_mx = mx;
}

/* ---- drawing a primitive (the worker, or the game thread when there is none) ------- */
/* w: each vertex's eight words; f: the same words as floats, 8 per vertex (only x, y, z are read) */
static void r_tri(const uint32_t *w, const float *f) {
    GfxVertex *v, a, b, c;
    VCtx k = R.k;
    if (thrash_vjob) { vj_prim(GFX_TRIS, VJ_TRI, w, 3, 3); return; }
    float cr = cross2(f[0], f[1], f[8], f[9], f[16], f[17]);
    if (!visible_f(cr) || gpu_culled_f(cr)) return;
    a = vertex_wf(&k, w, f); b = vertex_wf(&k, w + 8, f + 8); c = vertex_wf(&k, w + 16, f + 16);
    v = reserve(GFX_TRIS, 3);
    v[0] = a; v[1] = b; v[2] = c;
}

/* a quad: the same tests and halves as the DX7 driver's (one half may be culled by the GPU's test) */
static void r_quad(const uint32_t *w, const float *f) {
    GfxVertex *v, a, b, c, d;
    VCtx k = R.k;
    int g1, g2;
    if (thrash_vjob) { vj_prim(GFX_TRIS, VJ_QUAD, w, 4, 6); return; }
    if (!visible_f(cross2(f[0], f[1], f[8], f[9], f[16], f[17]))) return;
    g1 = gpu_culled_f(cross2(f[0], f[1], f[8], f[9], f[16], f[17]));
    g2 = gpu_culled_f(cross2(f[0], f[1], f[16], f[17], f[24], f[25]));
    if (g1 && g2) return;
    a = vertex_wf(&k, w, f);
    c = vertex_wf(&k, w + 16, f + 16);
    if (g1 || g2) {                                     /* one half: a, c, d or a, b, c */
        b = g1 ? vertex_wf(&k, w + 24, f + 24) : vertex_wf(&k, w + 8, f + 8);
        v = reserve(GFX_TRIS, 3);
        if (g1) { v[0] = a; v[1] = c; v[2] = b; }
        else { v[0] = a; v[1] = b; v[2] = c; }
        return;
    }
    b = vertex_wf(&k, w + 8, f + 8);
    d = vertex_wf(&k, w + 24, f + 24);
    v = reserve(GFX_TRIS, 6);
    v[0] = a; v[1] = b; v[2] = c;
    v[3] = a; v[4] = c; v[5] = d;
}

static void r_prim(int type, const uint32_t *w, const float *f) {
    VCtx k = R.k;
    GfxVertex *v;
    switch (type) {
    case 3: r_tri(w, f); break;
    case 4: r_quad(w, f); break;
    case 2: if (thrash_vjob) { vj_prim(GFX_LINES, VJ_LINE, w, 2, 2); break; }
        v = reserve(GFX_LINES, 2); v[0] = vertex_wf(&k, w, f); v[1] = vertex_wf(&k, w + 8, f + 8); break;
    case 1: if (thrash_vjob) { vj_prim(GFX_POINTS, VJ_POINT, w, 1, 1); break; }
        v = reserve(GFX_POINTS, 1); v[0] = vertex_wf(&k, w, f); break;
    }
}

static void r_snapshot(RState *s) {
    if (s == &R) vj_chk = 1;            /* the open job may have the old state */
    memset(s, 0, sizeof *s);            /* compared with memcmp: no stray padding bytes */
    s->st = T.st; s->cull = T.cull;
    vctx_init(&s->k);
}

/* ---- the driver worker ------------------------------------------------------------- */
/* With thrash_worker_on, a host thread does the drawing: culling, vertices, batches and the
 * renderer's draws. The game thread's entries put each primitive's words in a queue, after a
 * snapshot of the drawing state when the game changed it; every other entry that reaches the
 * renderer (clear, flip, lock, textures, mode, viewport) first waits for the queue to empty and the
 * open batch to be drawn (drain), then runs as without the worker. The worker never touches guest
 * memory or the guest scheduler, and the fog tables it reads are rebuilt only after a drain. On the
 * PS3 it takes the second hardware thread; one queue record is a primitive's words (an integer
 * becomes a float there without the load-hit-store stall, the words having been stored long before). */
#define QN (1u << 18)                   /* queue words (1 MB) */
#define Q_WRAP 0xFFFFFFFFu
#define RSW ((uint32_t)((sizeof(RState) + 3) / 4))
static uint32_t *Q;
static volatile uint32_t q_head, q_tail;          /* published: written up to / read up to */
static uint32_t q_w, q_r, q_unpub;                /* the game's write position, the worker's read position */
static volatile int w_sleeping, w_drain, g_waiting;
static PlatSem *s_wake, *s_done, *s_space;
static RState r_sent;
static int r_sent_ok;

/* A sleeping worker is woken only when a good part of a frame waits for it (or at a drain): each
 * wake is a system call on both threads, and with one every 32 primitives (about 200 a frame) the
 * PS3's game thread lost more than the worker took from it. */
uint32_t thrash_wake_words = 8192u;   /* platforms may set it (Vita: USER/wake) for comparisons */
#define WAKE_WORDS thrash_wake_words
static void q_publish_wake(int force) {
    __sync_synchronize();
    q_head = q_w;
    __sync_synchronize();
    if (w_sleeping && (force || ((q_w + QN - q_tail) & (QN - 1)) >= WAKE_WORDS)) { plat_sem_post(s_wake); w_posts++; }
    q_unpub = 0;
}
static void q_publish(void) { q_publish_wake(0); }
static void q_wait_free(uint32_t need) {
    for (;;) {
        uint32_t used = (q_w + QN - q_tail) & (QN - 1);
        if (QN - 1 - used >= need) return;
        q_publish_wake(1);
        g_waiting = 1;
        __sync_synchronize();
        used = (q_w + QN - q_tail) & (QN - 1);
        if (QN - 1 - used >= need) { g_waiting = 0; return; }
        plat_sem_wait(s_space);
    }
}
static void q_raw(uint32_t type, const uint32_t *w, uint32_t n) {
    uint32_t need = n + 1;
    if (q_w + need > QN) {
        q_wait_free(QN - q_w + need);
        if (q_w < QN) Q[q_w] = Q_WRAP;
        q_w = 0;
    } else q_wait_free(need);
    Q[q_w] = type | n << 8;
    memcpy(Q + q_w + 1, w, n * 4u);
    q_w += need;
    if (++q_unpub >= 32) q_publish();
}

static void q_cmd(uint32_t type, const uint32_t *w, uint32_t n) {
    uint32_t none = 0;
    q_raw(type, n ? w : &none, n);
    q_publish();                        /* a command ends a run of primitives: let the worker see it */
}

static void worker_main(void *arg) {
    uint32_t done = 0;
    uint64_t t0 = plat_ticks_us();
    (void)arg;
    for (;;) {
        uint32_t h = q_head;
        __sync_synchronize();
        while (q_r != h) {
            uint32_t hd, n;
            const uint32_t *p;
            if (q_r == QN || Q[q_r] == Q_WRAP) { q_r = 0; continue; }
            hd = Q[q_r]; n = hd >> 8; p = Q + q_r + 1;
            switch (hd & 0xFF) {
            case 0: memcpy(&R, p, sizeof R); break;
            case Q_VIEWPORT: flush(); gfx_viewport((int)p[0], (int)p[1], (int)p[2], (int)p[3]); break;
            case Q_CLEAR: flush(); gfx_clear((int)p[0], (int)p[1], (int)p[2], (int)p[3], p[4], 1, 1); break;
            case Q_FLUSH: flush(); break;
            default: r_prim((int)(hd & 0xFF), p, (const float *)p);
            }
            q_r += n + 1;
            if (++done % 64u == 0) {
                __sync_synchronize();
                q_tail = q_r;
                __sync_synchronize();
                if (g_waiting) { g_waiting = 0; plat_sem_post(s_space); }
            }
        }
        __sync_synchronize();
        q_tail = q_r;
        __sync_synchronize();
        if (g_waiting) { g_waiting = 0; plat_sem_post(s_space); }
        if (w_drain) {
            if (q_head != q_r) continue;   /* published before the request: draw it first */
            flush();
            w_drain = 0;
            __sync_synchronize();
            plat_sem_post(s_done);
            continue;
        }
        w_sleeping = 1;
        __sync_synchronize();
        if (q_head == q_r && !w_drain) {
            w_busy_us += plat_ticks_us() - t0;
            plat_sem_wait(s_wake);
            t0 = plat_ticks_us(); w_wakes++;
        }
        w_sleeping = 0;
    }
}

static void worker_start(void) {
    Q = (uint32_t *)malloc(QN * 4u);
    s_wake = plat_sem_new(); s_done = plat_sem_new(); s_space = plat_sem_new();
    if (!Q || !s_wake || !s_done || !s_space || plat_worker_start(worker_main, NULL, 256u * 1024u)) {
        rt_log("thrash: worker not started");
        return;
    }
    worker_up = 1;
    rt_log("thrash: drawing on a worker thread");
}

/* the game thread: everything queued so far drawn, the worker idle */
static void drain_at(int line) {
    if (worker_up) {
        uint64_t t0 = plat_ticks_us();
        int i;
        for (i = 0; i < DRAIN_SITES && drain_line[i] && drain_line[i] != (uint32_t)line; i++) ;
        if (i < DRAIN_SITES) { drain_line[i] = (uint32_t)line; drain_n[i]++; }
        q_publish();
        w_drain = 1;
        __sync_synchronize();
        plat_sem_post(s_wake);
        plat_sem_wait(s_done);
        __sync_synchronize();
        w_drains++; w_wait_us += plat_ticks_us() - t0;
    } else flush();
    r_dirty = 1;                        /* the caller may change what the snapshot holds */
}

static void prim_words(int type, const uint32_t *w, uint32_t nv) {
    if (worker_up) {
        if (r_dirty) {
            RState st;
            r_snapshot(&st);
            r_dirty = 0;
            if (!r_sent_ok || memcmp(&st, &r_sent, sizeof st)) {
                r_sent = st; r_sent_ok = 1;
                q_raw(0, (const uint32_t *)&st, RSW);
            }
        }
        q_raw((uint32_t)type, w, nv * 8u);
        return;
    }
    if (r_dirty) { r_snapshot(&R); r_dirty = 0; }
    r_prim(type, w, (const float *)w);
}

/* The native quad and car triangle routines (native.c) pass the words, and the floats they made in
 * registers (8 per vertex, x, y, z set), so nothing reads back a word just stored: on the PPU each
 * such read stalls (load-hit-store). */
void thrash_drawtri_wf(const uint32_t *w, const float *f) {
    if (worker_up || r_dirty) { prim_words(3, w, 3); return; }
    r_tri(w, f);
}
void thrash_drawquad_wf(const uint32_t *w, const float *f) {
    if (worker_up || r_dirty) { prim_words(4, w, 4); return; }
    r_quad(w, f);
}
API(drawtrifan) {
    uint32_t n = ARG(0), v = ARG(1), i;
    for (i = 0; i < n; i++) tri_culled(v, vtx(v, i + 1), vtx(v, i + 2));
    RET(2, 0);
}
API(drawtristrip) {
    /* vertex order 0 1 2, 1 3 2, 2 3 4, 3 5 4, ... */
    uint32_t n = ARG(0), v = ARG(1), i;
    if (n) {
        tri_culled(v, vtx(v, 1), vtx(v, 2));
        for (i = 1; i < n; i += 2) {
            tri_culled(vtx(v, i), vtx(v, i + 2), vtx(v, i + 1));
            if (i + 1 < n) tri_culled(vtx(v, i + 1), vtx(v, i + 2), vtx(v, i + 3));
        }
    }
    RET(2, 0);
}
API(drawtrimesh) {
    uint32_t n = ARG(0), v = ARG(1), l = ARG(2), i;
    for (i = 0; i < n; i++) tri_culled(vtx(v, idx(l, 3 * i)), vtx(v, idx(l, 3 * i + 1)), vtx(v, idx(l, 3 * i + 2)));
    RET(3, 0);
}
API(drawquadmesh) {
    uint32_t n = ARG(0), v = ARG(1), l = ARG(2), i;
    for (i = 0; i < n; i++)
        quad_culled(vtx(v, idx(l, 4 * i)), vtx(v, idx(l, 4 * i + 1)), vtx(v, idx(l, 4 * i + 2)), vtx(v, idx(l, 4 * i + 3)));
    RET(3, 0);
}
API(drawline) { line(ARG(0), ARG(1)); RET(2, 0); }
API(drawlinestrip) {
    uint32_t n = ARG(0), v = ARG(1), i;
    for (i = 0; i < n; i++) line(vtx(v, i), vtx(v, i + 1));
    RET(2, 0);
}
API(drawlinemesh) {
    uint32_t n = ARG(0), v = ARG(1), l = ARG(2), i;
    for (i = 0; i < n; i++) line(vtx(v, idx(l, 2 * i)), vtx(v, idx(l, 2 * i + 1)));
    RET(3, 0);
}
API(drawpoint) { point(ARG(0)); RET(1, 0); }
API(drawpointstrip) {
    uint32_t n = ARG(0), v = ARG(1), i;
    for (i = 0; i < n; i++) point(vtx(v, i));
    RET(2, 0);
}
API(drawpointmesh) {
    uint32_t n = ARG(0), v = ARG(1), l = ARG(2), i;
    for (i = 0; i < n; i++) point(vtx(v, idx(l, i)));
    RET(3, 0);
}

void thrash_register(void) {
#define E(n, args) rt_native_export(1, "_THRASH_" #n "@" #args, t_##n)
    E(about, 0); E(clearwindow, 0); E(clip, 16); E(drawline, 8); E(drawlinemesh, 12); E(drawlinestrip, 8);
    E(drawpoint, 4); E(drawpointmesh, 12); E(drawpointstrip, 8); E(drawquad, 16); E(drawquadmesh, 12);
    E(drawtri, 12); E(drawtrifan, 8); E(drawtrimesh, 12); E(drawtristrip, 8); E(flushwindow, 0); E(idle, 0);
    E(init, 0); E(is, 0); E(lockwindow, 0); E(pageflip, 0); E(readrect, 20); E(restore, 0); E(selectdisplay, 4);
    E(setstate, 8); E(settexture, 4); E(setvideomode, 12); E(sync, 4); E(talloc, 20); E(treset, 0);
    E(tupdate, 12); E(unlockwindow, 4); E(window, 4); E(writerect, 20);
#undef E
}

/* every vertex job submitted and finished (the PS3 renderer, before the RSX may read the vertices) */
void thrash_vertex_sync(void) { vj_sync(); }

/* The native quad routine's fast way with vertex jobs: it stores the quad's 32 input words (x, y,
 * z, rhw, colour, specular, u, v a vertex) straight into the room returned here, then calls
 * thrash_quad_done with the largest positive finite rhw word among them (0 if none). NULL: no
 * vertex jobs; draw with thrash_drawquad_wf. Nothing else may reach the driver in between. */
uint32_t *thrash_quad_room(void) {
    if (!thrash_vjob || worker_up) return NULL;
    if (r_dirty) { r_snapshot(&R); r_dirty = 0; }
    return (uint32_t *)vj_room(GFX_TRIS, VJ_QUAD, 6);
}
void thrash_quad_done(uint32_t mx) {
    if ((int32_t)mx > (int32_t)vj_mx) vj_mx = mx;
}
