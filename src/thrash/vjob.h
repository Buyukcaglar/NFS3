/* Vertex jobs: the driver's per-primitive work (culling tests, depth bias, scaling, flat colour,
 * fog factor) done away from the game thread, on the PS3's SPUs (src/platform/ps3/spu/vjob_spu.c),
 * or for testing on the CPU right away (NFS3_VJOB=1 on PC).
 *
 * The game thread reserves each primitive's room in the open batch as before, writes the
 * primitive's input words there (eight per vertex: x, y, z, rhw, colour, specular, u, v, which is
 * GfxVertex's layout) and records the primitive's kind in the open job. A job's primitives lie
 * back to back from vj->ea; each takes its output's room: a point 1 vertex, a line 2, a triangle 3,
 * a quad 6 (its four input vertices at the room's start). vjob_run turns each room into the output
 * vertices in place. A primitive the driver culls becomes a degenerate triangle (every corner the
 * first vertex), which the GPU drops: the vertex count of every draw is known on the game thread.
 *
 * The arithmetic is thrash.c's (r_tri, r_quad, vertex_wf, cross2, visible_f, gpu_culled_f) operation
 * for operation; VJ_ADD/VJ_SUB/VJ_MUL give the IEEE single result (on the SPU: in double precision,
 * rounded to single, since its single precision truncates and has no denormals). */
#ifndef VJOB_H
#define VJOB_H

#include <stdint.h>

#define VJOB_MAX 64                     /* primitives a job */
enum { VJ_POINT = 1, VJ_LINE = 2, VJ_TRI = 3, VJ_QUAD = 4 };
#define VJ_SCALED 1u
#define VJ_FLAT 2u
#define VJ_FOG_Z 4u                     /* fog by depth: the z table */
#define VJ_FOG_RHW 8u                   /* fog by rhw: the rhw table */
#define VJ_CULL_CW 0x00000000u          /* thrash.c's CULL_* */
#define VJ_CULL_NONE 0x00000001u
#define VJ_CULL_CCW 0x80000000u
#define VJ_TABLE 0x8000u                /* fog table bytes (top 16 bits of a positive float) */

typedef struct VJob {
    uint64_t ea;                        /* the first primitive's room */
    uint64_t fz_ea, fr_ea;              /* fog tables (VJ_FOG_Z, VJ_FOG_RHW) */
    uint32_t bytes, nprim;
    uint32_t tgen;                      /* table generation: bumped whenever a table is rebuilt */
    uint32_t flags;
    float ox, oy, scx, sc, bias;
    uint32_t cull, fz0;
    uint8_t kind[VJOB_MAX];
} __attribute__((aligned(128))) VJob;

static const uint32_t VJ_ROOM[5] = {0, 32, 64, 96, 192};   /* bytes a kind's room takes */

#ifndef VJ_ADD
#define VJ_ADD(a, b) ((a) + (b))
#define VJ_SUB(a, b) ((a) - (b))
#define VJ_MUL(a, b) ((a) * (b))
#endif

static inline float vj_f(uint32_t u) { union { uint32_t u; float f; } x; x.u = u; return x.f; }
static inline uint32_t vj_u(float f) { union { uint32_t u; float f; } x; x.f = f; return x.u; }

/* thrash.c cross2: the DX7 driver's truncated screen-space cross product */
static inline float vj_cross(const uint32_t *a, const uint32_t *b, const uint32_t *c) {
    float ax = vj_f(a[0]), ay = vj_f(a[1]), bx = vj_f(b[0]), by = vj_f(b[1]), cx = vj_f(c[0]), cy = vj_f(c[1]);
    return VJ_SUB(VJ_MUL(VJ_SUB(bx, ax), VJ_SUB(cy, ay)), VJ_MUL(VJ_SUB(cx, ax), VJ_SUB(by, ay)));
}
static inline int vj_visible(const VJob *j, float cr) {
    if (j->cull == VJ_CULL_NONE) return 1;
    return ((uint32_t)(int32_t)cr & VJ_CULL_CCW) != j->cull;
}
static inline int vj_gpu_culled(const VJob *j, float f) {
    if (j->cull == VJ_CULL_NONE) return 0;
    return j->cull == VJ_CULL_CCW ? (double)f < 0.0 : (double)f > 0.0;
}

/* thrash.c vertex_wf: one vertex's eight output words from its eight input words */
static inline void vj_vertex(const VJob *j, uint32_t *o, const uint32_t *w, const uint8_t *fz, const uint8_t *fr) {
    uint32_t x = w[0], y = w[1], z = w[2], w3 = w[3], w4 = w[4], w5 = w[5], w6 = w[6], w7 = w[7], spec;
    if (j->flags & VJ_SCALED) { x = vj_u(VJ_ADD(j->ox, VJ_MUL(vj_f(x), j->scx))); y = vj_u(VJ_ADD(j->oy, VJ_MUL(vj_f(y), j->sc))); }
    if (j->bias != 0.0f) z = vj_u(VJ_ADD(vj_f(z), j->bias));
    if (j->flags & VJ_FOG_Z) spec = (uint32_t)(w[2] & 0x80000000u ? j->fz0 : fz[w[2] >> 16]) << 24;
    else if ((j->flags & VJ_FOG_RHW) && (int32_t)w3 > 0) spec = (w5 & 0xFFFFFFu) | (uint32_t)fr[w3 >> 16] << 24;
    else spec = w5;
    o[0] = x; o[1] = y; o[2] = z; o[3] = w3;
    o[4] = (j->flags & VJ_FLAT) ? 0xFFFFFFFFu : w4;
    o[5] = spec; o[6] = w6; o[7] = w7;
}
static inline void vj_copy8(uint32_t *d, const uint32_t *s) {
    d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = s[3]; d[4] = s[4]; d[5] = s[5]; d[6] = s[6]; d[7] = s[7];
}

/* the job's rooms at data, in place */
static inline void vjob_run(const VJob *j, uint8_t *data, const uint8_t *fz, const uint8_t *fr) {
    uint32_t i;
    for (i = 0; i < j->nprim; i++) {
        uint32_t *p = (uint32_t *)data, in[32], a[8], b[8], c[8], d[8];
        int kind = j->kind[i];
        data += VJ_ROOM[kind & 7];
        switch (kind) {
        case VJ_POINT:
            vj_copy8(in, p); vj_vertex(j, p, in, fz, fr);
            break;
        case VJ_LINE:
            vj_copy8(in, p); vj_copy8(in + 8, p + 8);
            vj_vertex(j, p, in, fz, fr); vj_vertex(j, p + 8, in + 8, fz, fr);
            break;
        case VJ_TRI: {
            float cr;
            vj_copy8(in, p); vj_copy8(in + 8, p + 8); vj_copy8(in + 16, p + 16);
            cr = vj_cross(in, in + 8, in + 16);
            vj_vertex(j, a, in, fz, fr);
            if (!vj_visible(j, cr) || vj_gpu_culled(j, cr)) {
                vj_copy8(p, a); vj_copy8(p + 8, a); vj_copy8(p + 16, a);
            } else {
                vj_vertex(j, b, in + 8, fz, fr); vj_vertex(j, c, in + 16, fz, fr);
                vj_copy8(p, a); vj_copy8(p + 8, b); vj_copy8(p + 16, c);
            }
            break;
        }
        case VJ_QUAD: {   /* the same tests and halves as r_quad */
            int g1, g2;
            float cr1;
            uint32_t k;
            for (k = 0; k < 32; k++) in[k] = p[k];
            cr1 = vj_cross(in, in + 8, in + 16);
            vj_vertex(j, a, in, fz, fr);
            g1 = vj_gpu_culled(j, cr1);
            g2 = vj_gpu_culled(j, vj_cross(in, in + 16, in + 24));
            if (!vj_visible(j, cr1) || (g1 && g2)) {
                for (k = 0; k < 6; k++) vj_copy8(p + 8 * k, a);
                break;
            }
            vj_vertex(j, c, in + 16, fz, fr);
            if (g1 || g2) {                 /* one half: a, c, d or a, b, c; the other degenerate */
                vj_vertex(j, b, g1 ? in + 24 : in + 8, fz, fr);
                vj_copy8(p, a);
                if (g1) { vj_copy8(p + 8, c); vj_copy8(p + 16, b); }
                else { vj_copy8(p + 8, b); vj_copy8(p + 16, c); }
                vj_copy8(p + 24, a); vj_copy8(p + 32, a); vj_copy8(p + 40, a);
                break;
            }
            vj_vertex(j, b, in + 8, fz, fr);
            vj_vertex(j, d, in + 24, fz, fr);
            vj_copy8(p, a); vj_copy8(p + 8, b); vj_copy8(p + 16, c);
            vj_copy8(p + 24, a); vj_copy8(p + 32, c); vj_copy8(p + 40, d);
            break;
        }
        }
    }
}

#endif
