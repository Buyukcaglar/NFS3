/* Graphics backend interface used by the native thrash driver (thrash.c).
 * One implementation per platform: OpenGL (PC reference build), RSX (PS3), GXM (Vita).
 *
 * Coordinates are the game's pre-transformed screen-space vertices: x, y in pixels of the
 * display mode, z in 0..1, rhw = 1/w. Pixel centres follow the modern convention (x + 0.5),
 * which equals Direct3D 7 with the half-pixel offset the DX7 driver applies.
 * Colours are 0xAARRGGBB host-order words. */
#ifndef GFX_H
#define GFX_H

#include <stdint.h>

typedef struct GfxVertex {
    float x, y, z, rhw;
    uint32_t color;                     /* diffuse */
    uint32_t spec;                      /* rgb: specular, a: fog factor (255 = no fog) */
    float u, v;
} GfxVertex;

enum { GFX_TRIS, GFX_LINES, GFX_POINTS };
enum { GFX_CMP_NEVER, GFX_CMP_LESS, GFX_CMP_EQUAL, GFX_CMP_LEQUAL, GFX_CMP_GREATER, GFX_CMP_NOTEQUAL,
       GFX_CMP_GEQUAL, GFX_CMP_ALWAYS };
enum { GFX_ADDR_CLAMP, GFX_ADDR_WRAP, GFX_ADDR_MIRROR };
enum { GFX_TEX_MODULATE, GFX_TEX_DECAL, GFX_TEX_ADD, GFX_TEX_MODULATE2X, GFX_TEX_MODULATE4X };
/* blend factors (src, dst) when blending is on; the DX7 driver's four */
enum { GFX_BLEND_ALPHA,                 /* src alpha, inverse src alpha */
       GFX_BLEND_ADD,                   /* src alpha, one: light shafts, glows */
       GFX_BLEND_DARKEN,                /* zero, inverse src alpha */
       GFX_BLEND_MULTIPLY };            /* dest colour, zero */

typedef struct GfxState {
    int tex;                            /* 0: untextured */
    uint8_t blend;                      /* blending on */
    uint8_t blend_fn;                   /* GFX_BLEND_* */
    uint8_t alpha_test, alpha_func, alpha_ref;
    uint8_t depth_test, depth_write, depth_func;
    uint8_t linear, mip, address;
    uint8_t fog, specular, texop;
    uint32_t fog_color;
} GfxState;

/* The game's lights on surfaces (headlights on the road at night) are additive draws over geometry
 * already drawn, with depth test less-or-equal and depth write on. Where the light reuses the road's triangles, its depth
 * is the road's, but the GPUs round z * w / w differently for its other rhw (the light's projection);
 * where the game clipped the light's polygons itself (screen edges, near the car), the corners it made
 * are a few depth steps off the road's. Either way the light failed the depth test at scattered pixels
 * and the lit road showed stripes (GitHub #6, #8; up to about 40 steps of a 24-bit depth buffer
 * measured on the PC). The renderers draw such passes with the GPU's depth offset towards the viewer:
 * this many steps, plus this factor times the polygon's depth slope (the rasterizer's error grows
 * where the road recedes at a grazing angle: the other cars' lights far ahead kept their stripes on
 * the PS3 with the steps alone). Far too little to show a light through a car or a wall.
 * Such passes also do not write depth: the road is drawn in pieces, near to far, each piece's ground
 * first, then the lights on it, then the road surface with its markings, tested less-or-equal
 * against what the light wrote. That passes only where the two depths are exactly equal, which they
 * are not here, so the far road (the other cars' lights) showed the stripes on its markings. The
 * light only brightens the surface under it, whose own depth stays for the draws after it. */
#define GFX_LIGHT_DEPTH_OFFSET 128
#define GFX_LIGHT_DEPTH_SLOPE 2
static inline int gfx_light_pass(const GfxState *s) {
    return s->blend && s->blend_fn == GFX_BLEND_ADD && s->depth_test;
}

/* display: the size the game renders at (the native output) */
void gfx_open(uint32_t *width, uint32_t *height);
void gfx_close(void);
/* PS3: called from another thread before exit. The next present finishes all GPU work and parks
 * the drawing thread, so the system gets the GPU back idle; returns 1 when that happened within ms. */
int gfx_stop(uint32_t ms);

/* The surface drawn to. w = 0: the display (the default). Otherwise a w x h surface of its own
 * (a mode smaller than the display): viewport, clear, draw, read and write then use its
 * coordinates, and each present shows it scaled by scx across and sc down at (ox, oy) on the display, filtered, with
 * black around it. */
void gfx_target(uint32_t w, uint32_t h, float scx, float sc, float ox, float oy);

void gfx_viewport(int x0, int y0, int x1, int y1);
void gfx_clear(int x0, int y0, int x1, int y1, uint32_t color, int clear_color, int clear_depth);
void gfx_draw(const GfxState *s, int prim, const GfxVertex *v, uint32_t n);
void gfx_present(int vsync);
/* Optional: room for up to n vertices in the renderer's own vertex memory, so the caller builds a
 * batch where the GPU reads it and gfx_draw (given that pointer) skips its copy. NULL where the
 * platform has none. Until that draw, no other gfx call may come. gfx_vertex_touch announces each
 * stretch of the room before it is written (the PS3 zeroes whole cache lines first, so stores do
 * not fetch them from memory). */
GfxVertex *gfx_vertex_space(uint32_t n);
void gfx_vertex_touch(GfxVertex *v, uint32_t n);

/* textures: RGBA words; levels are uploaded one by one, level 0 first. levels | GFX_TEX_AUTOMIP: the
 * game gave one level and the driver made the smaller ones (power-of-two sizes only); the renderer
 * filters such a texture trilinearly (and anisotropically where it can) whenever the game asks for
 * linear filtering, whatever the game's mip filter state says. */
#define GFX_TEX_AUTOMIP 0x100u
int gfx_tex_new(uint32_t w, uint32_t h, uint32_t levels);
void gfx_tex_upload(int id, uint32_t level, uint32_t w, uint32_t h, const uint32_t *argb);
void gfx_tex_free(int id);

/* the colour buffer, width * height words, top row first (frame locks, screenshots) */
void gfx_read(uint32_t *argb);
void gfx_write(const uint32_t *argb);
void gfx_write_rows(const uint32_t *argb, uint32_t y0, uint32_t y1);   /* rows y0..y1-1; argb is row y0 */

/* PC reference build: the driver's calls go through the command capture first (gfxcap.c), which
 * hashes them in order for the deterministic check and then calls the renderer. */
#ifdef GFX_CAPTURE
void gfxcap_target(uint32_t w, uint32_t h, float scx, float sc, float ox, float oy);
void gfxcap_viewport(int x0, int y0, int x1, int y1);
void gfxcap_clear(int x0, int y0, int x1, int y1, uint32_t color, int clear_color, int clear_depth);
void gfxcap_draw(const GfxState *s, int prim, const GfxVertex *v, uint32_t n);
void gfxcap_present(int vsync);
int gfxcap_tex_new(uint32_t w, uint32_t h, uint32_t levels);
void gfxcap_tex_upload(int id, uint32_t level, uint32_t w, uint32_t h, const uint32_t *argb);
void gfxcap_tex_free(int id);
void gfxcap_read(uint32_t *argb);
void gfxcap_write_rows(const uint32_t *argb, uint32_t y0, uint32_t y1, uint32_t width);
#ifndef GFX_CAPTURE_IMPL
#define gfx_target gfxcap_target
#define gfx_viewport gfxcap_viewport
#define gfx_clear gfxcap_clear
#define gfx_draw gfxcap_draw
#define gfx_present gfxcap_present
#define gfx_tex_new gfxcap_tex_new
#define gfx_tex_upload gfxcap_tex_upload
#define gfx_tex_free gfxcap_tex_free
#define gfx_read gfxcap_read
#define gfx_write_rows(argb, y0, y1) gfxcap_write_rows(argb, y0, y1, GFX_CAPTURE_WIDTH)
#endif
#endif

#endif
