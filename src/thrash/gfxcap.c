/* Ordered driver-command capture (PC reference build only; CMake defines GFX_CAPTURE for the runtime).
 *
 * Every call the thrash driver makes into the renderer (gfx.h) passes through here first: its kind,
 * arguments and data (state, vertices, texels) are folded into a hash in call order, then the real
 * renderer runs. In deterministic mode each presented frame's line carries that hash and the command
 * count ("cmd <hash> n <count>"), so tools/det_check.py compares what was sent to the renderer, in
 * order, beside the guest-memory hash: two builds that draw the same pictures send the same stream.
 * A change that leaves guest memory alone but reorders, drops or alters draws shows here.
 *
 * NFS3_CMDLOG=<file> writes one line per command of the frames NFS3_CMDLOG_FRAMES=a-b (default 1-3):
 * frame, sequence number, kind, sizes and the running hash, to find where two streams part. */
#define GFX_CAPTURE_IMPL
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gfx.h"
#include "rt.h"

static uint64_t h = 0xcbf29ce484222325ull;
static uint32_t n_cmd, frame_no = 1;
static FILE *logf;
static uint32_t log_a = 1, log_b = 3;
static int inited;

static void mix(const void *p, size_t n) {
    const uint8_t *b = (const uint8_t *)p;
    size_t i = 0;
    for (; i + 8 <= n; i += 8) { uint64_t v; memcpy(&v, b + i, 8); h = (h ^ v) * 0x100000001B3ull; h ^= h >> 29; }
    for (; i < n; i++) h = (h ^ b[i]) * 0x100000001B3ull;
}
static void mix32(uint32_t v) { mix(&v, 4); }

static uint64_t take(uint32_t *n) {
    uint64_t r = h;
    if (n) *n = n_cmd;
    h = 0xcbf29ce484222325ull; n_cmd = 0; frame_no++;
    return r;
}

static void cmd(const char *kind, uint32_t a, uint32_t b) {
    if (!inited) {
        const char *e = getenv("NFS3_CMDLOG"), *r = getenv("NFS3_CMDLOG_FRAMES");
        inited = 1;
        rt_det_cmd_hook = take;
        if (r) { log_a = (uint32_t)strtoul(r, (char **)&r, 10); log_b = *r ? (uint32_t)strtoul(r + 1, NULL, 10) : log_a; }
        if (e) logf = fopen(e, "w");
    }
    n_cmd++;
    if (logf && frame_no >= log_a && frame_no <= log_b) fprintf(logf, "%u %u %s %u %u %016llx\n", frame_no, n_cmd, kind, a, b, (unsigned long long)h);
}

void gfxcap_target(uint32_t w, uint32_t hh, float scx, float sc, float ox, float oy) {
    mix32('T'); mix32(w); mix32(hh); mix(&sc, 4); mix(&ox, 4); mix(&oy, 4);
    if (scx != sc) mix(&scx, 4);
    cmd("target", w, hh);
    gfx_target(w, hh, scx, sc, ox, oy);
}
void gfxcap_viewport(int x0, int y0, int x1, int y1) {
    mix32('V'); mix32((uint32_t)x0); mix32((uint32_t)y0); mix32((uint32_t)x1); mix32((uint32_t)y1);
    cmd("viewport", (uint32_t)x1, (uint32_t)y1);
    gfx_viewport(x0, y0, x1, y1);
}
void gfxcap_clear(int x0, int y0, int x1, int y1, uint32_t color, int clear_color, int clear_depth) {
    mix32('C'); mix32((uint32_t)x0); mix32((uint32_t)y0); mix32((uint32_t)x1); mix32((uint32_t)y1);
    mix32(color); mix32((uint32_t)clear_color); mix32((uint32_t)clear_depth);
    cmd("clear", (uint32_t)clear_color, (uint32_t)clear_depth);
    gfx_clear(x0, y0, x1, y1, color, clear_color, clear_depth);
}
void gfxcap_draw(const GfxState *s, int prim, const GfxVertex *v, uint32_t n) {
    uint8_t st[16];
    mix32('D'); mix32((uint32_t)s->tex);
    st[0] = s->blend; st[1] = s->blend_fn; st[2] = s->alpha_test; st[3] = s->alpha_func; st[4] = s->alpha_ref;
    st[5] = s->depth_test; st[6] = s->depth_write; st[7] = s->depth_func; st[8] = s->linear; st[9] = s->mip; st[10] = s->address;
    st[11] = s->fog; st[12] = s->specular; st[13] = s->texop; st[14] = st[15] = 0;
    mix(st, sizeof st); mix32(s->fog_color); mix32((uint32_t)prim); mix32(n);
    mix(v, (size_t)n * sizeof *v);      /* GfxVertex has no padding: eight 4-byte fields */
    cmd("draw", (uint32_t)s->tex, n);
    gfx_draw(s, prim, v, n);
}
void gfxcap_present(int vsync) {
    mix32('P'); mix32((uint32_t)vsync);
    cmd("present", (uint32_t)vsync, 0);
    gfx_present(vsync);
}
int gfxcap_tex_new(uint32_t w, uint32_t hh, uint32_t levels) {
    int id = gfx_tex_new(w, hh, levels);
    mix32('N'); mix32(w); mix32(hh); mix32(levels); mix32((uint32_t)id);
    cmd("tex_new", w, hh);
    return id;
}
void gfxcap_tex_upload(int id, uint32_t level, uint32_t w, uint32_t hh, const uint32_t *argb) {
    mix32('U'); mix32((uint32_t)id); mix32(level); mix32(w); mix32(hh); mix(argb, (size_t)w * hh * 4u);
    cmd("tex_upload", (uint32_t)id, level);
    gfx_tex_upload(id, level, w, hh, argb);
}
void gfxcap_tex_free(int id) {
    mix32('F'); mix32((uint32_t)id);
    cmd("tex_free", (uint32_t)id, 0);
    gfx_tex_free(id);
}
void gfxcap_read(uint32_t *argb) {      /* what comes back is the renderer's picture, not a command: not hashed */
    mix32('R');
    cmd("read", 0, 0);
    gfx_read(argb);
}
void gfxcap_write_rows(const uint32_t *argb, uint32_t y0, uint32_t y1, uint32_t width) {
    mix32('W'); mix32(y0); mix32(y1);
    if (y1 > y0) mix(argb, (size_t)(y1 - y0) * width * 4u);
    cmd("write_rows", y0, y1);
    gfx_write_rows(argb, y0, y1);
}
