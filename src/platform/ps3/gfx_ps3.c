/* PS3 graphics: the RSX renderer behind the native thrash driver (gfx.h).
 *
 * The game draws into a persistent render target in RSX local memory (colour A8R8G8B8 + depth
 * Z24S8) at the display's resolution. gfx_present copies it into the back display buffer and
 * flips at vsync. Frame locks (gfx_read / gfx_write_rows) move rows between the render target and
 * a CPU image in main memory with RSX DMA, so the PPU never reads the slow local memory.
 *
 * Drawing follows the OpenGL reference (gfx_gl.c): one vertex program maps the game's
 * pre-transformed vertices to clip space with w = 1/rhw; one fragment program does the texture
 * stage, specular and fog, with the per-draw state handed down from vertex-program constants.
 * Alpha test, depth test and blending are the RSX's fixed-function units. Untextured draws use a
 * white 1x1 texture. Textures live in local memory as linear A8R8G8B8 (a big-endian 0xAARRGGBB
 * word already has that byte order); only level 0 is kept. Textures the driver made mipmaps for
 * (GFX_TEX_AUTOMIP, power-of-two sizes) are swizzled instead, with their levels after each other
 * unpadded: the RSX samples mip levels only from swizzled textures. They are filtered trilinearly
 * and anisotropically (USER/port.txt anisotropy) when the game filters linearly.
 *
 * Anti-aliasing (USER/port.txt antialias = 2 or 4): the display-sized render target is a
 * multisampled surface (2: two samples side by side, storage 2w x h; 4: 2w x 2h). It is resolved
 * by the RSX scaler, which at a ratio of 2 with bilinear filtering averages each pixel's samples,
 * into the back buffer at present and into the plain target before frame reads; frame writes are
 * scaled up into it. The scaler works in tiles of at most 960 texels a side.
 *
 * Vertices go to a ring in RSX-mapped main memory that restarts after each present, when the RSX
 * has finished everything. Display setup as in the NFSSE PS3 host. */
#include <malloc.h>
#include <rsx/rsx.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/thread.h>
#include <sys/systime.h>
#include <sys/file.h>
#include <sysutil/video.h>
#include <unistd.h>

#include "gfx.h"
#include "plat.h"
#include "rt.h"
#include "thrash_vjob.h"

void ps3_vjob_stats(void);

#include "gfx_vp_vpo.h"
#include "gfx_fp_fpo.h"

#define CB_SIZE   0x100000u
#define HOST_SIZE (32u * 1024u * 1024u)
#define IMG_SIZE  (9u * 1024u * 1024u)        /* 1920x1080 ARGB is 7.9 MB */
#define RING_SIZE (HOST_SIZE - CB_SIZE - IMG_SIZE)
#define MAX_TEX   4096

static gcmContextData *ctx;
static uint8_t *host_mem;
static u32 disp_w, disp_h, pitch;
static u32 color_off[2];
static u32 *disp_mem[2];                /* the display buffers as the PPU sees them (screenshots) */
/* gfx_target: the surface drawn to. tw x th at t_off/t_depth (pitch t_pitch): the render target, or
 * for a mode smaller than the display a surface of its own (s_*), which each present scales into
 * the display buffer at (out_x, out_y, out_w, out_h) with the RSX's bilinear scaler. */
static u32 tw, th, t_pitch, t_off, t_depth;
static u32 *t_mem;
static int small;
static u32 s_off, s_depth, s_bytes, out_x, out_y, out_w, out_h;
static u32 *s_mem;
static int bars;                        /* display buffers still to clear around the scaled picture */
static u32 rt_off, depth_off;           /* render target and depth buffer (local memory) */
/* anti-aliasing: aa_mode is the surface's GCM_SURFACE_* sample layout (0: off), aa_sx x aa_sy the
 * samples per pixel in storage; aa_on while the multisampled target is the one drawn to */
static u32 aa_mode, aa_sx = 1, aa_sy = 1, aa_off, aa_depth, aa_pitch;
static int aa_on;
static u32 aniso = GCM_TEXTURE_MAX_ANISO_1;
static u32 *rt_mem;                     /* the render target as the PPU sees it (slow to read) */
static u32 *img;                        /* CPU image (main memory) for frame locks, top row first */
static u32 img_off;
static uint8_t *ring;
static u32 ring_off, ring_pos, ring_base;   /* the ring is two halves, one per frame in flight */
static u32 fence[2];                    /* label 254 value that marks the end of each half's frame */
static u32 cur_fb;
static u32 label_val = 1;
static int pending;                     /* commands queued since the RSX was last known idle */

static rsxVertexProgram *vp;
static rsxFragmentProgram *fp;
static void *vp_ucode;
static u32 fp_off;
static rsxProgramConst *c_scale, *c_op, *c_flags, *c_fogcol;
static int a_pos, a_col, a_spec, a_uv, u_tex;

/* Textures are linear, level 0 only, unless the driver made mipmaps (swizzled, levels > 1). */
typedef struct { void *mem; u32 off, w, h, pitch, levels; } Tex;
static Tex tex[MAX_TEX];
static u32 white_off;

/* state as last sent to the RSX, so unchanged state is not sent again */
static struct {
    int valid, tex, blend, bfn, atest, afunc, aref, dtest, dwrite, dfunc, light, linear, addr, tex_modes, aniso;
    u32 attr_off;                       /* the vertex attributes are bound at this ring offset (0: not bound) */
    float op[4], flags[4], fog[4], scale[4];
} cur;

static uint32_t draws, frames, frames_t0, present_ms;
static void self_test(void);

/* frame statistics: the flip handler records how many vblanks each flipped frame stayed on screen */
static volatile u32 flip_vb_last, flip_vb_shown;
static uint64_t present_end_us;
static void on_flip(const u32 head) {
    u32 vb = (u32)gcmGetVBlankCount();
    (void)head;
    if (flip_vb_last) flip_vb_shown = vb - flip_vb_last;
    flip_vb_last = vb;
    rt_flip_event(vb, plat_ticks_us());     /* every flip, queued: the display's real cadence (core.c) */
}

/* RSX timestamps (asynchronous: the RSX stores its clock when it reaches the command, the PPU reads it
 * a frame later, when that frame's fence has passed anyway; nothing waits for them). Three a frame:
 * 0 at the frame's first command, 1 after its last draw (before the copy to the display buffer),
 * 2 after the wait for its flip. With the PPU's time at the final hand-over (the flush in present):
 *   scene      stamp 1 - stamp 0: the RSX on the frame's draws, including any time it waited for the
 *              PPU to hand over more commands (an upper bound of its drawing time);
 *   backlog    stamp 1 - hand-over: what was still to draw when the PPU had finished the frame
 *              (a lower bound of the drawing time; 0 when the RSX had kept up);
 *   to flip    stamp 2 - hand-over: until the frame was on screen (ends at a vertical blank). */
#define TS_BASE 64u
#define TS_RING 32u
static uint64_t ts_handover[TS_RING];   /* PPU time base at the frame's flush, in the RSX clock's unit (ns) */
static uint64_t ts_scene, ts_backlog, ts_toflip; static uint32_t ts_n, ts_bad;
static inline u32 ts_index(uint32_t frame, u32 k) { return TS_BASE + (frame % TS_RING) * 4u + k; }

/* Rows y0..y0+n of one full-width A8R8G8B8 image to the same rows of another. Not
 * rsxSetTransferData: PSL1GHT's version compares an unsigned pitch with a signed limit, takes its
 * "pitch out of range" branch every time and loops forever on an unsigned row count. */
static void set_surface(void);
static int sx0, sy0, sx1, sy1;
static void scissor(int x0, int y0, int x1, int y1);
/* One RSX method PSL1GHT has no call for: a NOP reserves the room (and wraps the buffer when needed),
 * then becomes the method. */
static void raw_method(u32 method, u32 value) {
    rsxSetNopCommand(ctx, 2);
    ctx->current[-2] = (1u << 18) | method;
    ctx->current[-1] = value;
}
/* A timestamp: NV4097_GET_REPORT with a pixel-count report, which the RSX stores with its clock
 * (gcmGetTimeStamp reads the clock part). PSL1GHT's rsxSetTimeStamp cannot be used: it writes its
 * argument one word too far, so the RSX gets an unset word as the argument and the real one as the
 * next command (seen on the console: the RSX stopped at the first frame). */
static void ts_stamp(u32 index) { raw_method(0x1800u, ((u32)GCM_ZPASS_PIXEL_CNT << 24) | (index << 4)); }
/* NV4097_SET_ANTI_ALIASING_CONTROL: bit 0 multisampling on, bits 16-31 the sample mask */
static void aa_control(int on) { raw_method(0x1d7c, on ? 0xFFFF0001u : 0xFFFF0000u); }

/* Rows ly0..ly1 (pixels of the logical w-wide image) from one A8R8G8B8 image to another, scaled by
 * the RSX in tiles: each logical pixel is ssx x ssy texels in the source and dsx x dsy in the
 * destination. Shrinking by 2 with bilinear filtering samples exactly between two texels and
 * averages them (the resolve); growing uses nearest. */
static void scale_rows(u8 mode, u32 src, u32 spitch, u32 ssx, u32 ssy, u32 dst, u32 dpitch, u32 dsx, u32 dsy,
                       u32 w, u32 ly0, u32 ly1) {
    const u32 L = 480;                  /* logical tile side: at most 960 texels, 64-byte aligned columns */
    gcmTransferScale sc;
    gcmTransferSurface su;
    u32 lx, ly;
    rsxSetTransferScaleMode(ctx, mode, GCM_TRANSFER_SURFACE);
    for (ly = ly0; ly < ly1; ly += L)
        for (lx = 0; lx < w; lx += L) {
            u32 lw = w - lx < L ? w - lx : L, lh = ly1 - ly < L ? ly1 - ly : L;
            memset(&sc, 0, sizeof sc);
            sc.conversion = GCM_TRANSFER_CONVERSION_TRUNCATE;
            sc.format = GCM_TRANSFER_SCALE_FORMAT_A8R8G8B8;
            sc.operation = GCM_TRANSFER_OPERATION_SRCCOPY;
            sc.clipX = 0; sc.clipY = 0; sc.clipW = (u16)(lw * dsx); sc.clipH = (u16)(lh * dsy);
            sc.outX = 0; sc.outY = 0; sc.outW = (u16)(lw * dsx); sc.outH = (u16)(lh * dsy);
            sc.ratioX = rsxGetFixedSint32((float)ssx / (float)dsx);
            sc.ratioY = rsxGetFixedSint32((float)ssy / (float)dsy);
            sc.inW = (u16)(lw * ssx); sc.inH = (u16)(lh * ssy);
            sc.pitch = (u16)spitch;
            sc.origin = GCM_TRANSFER_ORIGIN_CENTER;
            sc.interp = ssx > dsx || ssy > dsy ? GCM_TRANSFER_INTERPOLATOR_LINEAR : GCM_TRANSFER_INTERPOLATOR_NEAREST;
            sc.offset = src + ly * ssy * spitch + lx * ssx * 4u;
            memset(&su, 0, sizeof su);
            su.format = GCM_TRANSFER_SURFACE_FORMAT_A8R8G8B8;
            su.pitch = (u16)dpitch;
            su.offset = dst + ly * dsy * dpitch + lx * dsx * 4u;
            rsxSetTransferScaleSurface(ctx, &sc, &su);
        }
}

static void copy_rows(u8 mode, u32 dst, u32 src, u32 y0, u32 n) {    /* images of the current surface's size */
    rsxSetTransferImage(ctx, mode, dst, t_pitch, 0, y0, src, t_pitch, 0, y0, tw, n, 4);
    /* after a transfer the RSX no longer draws until the surface is set up again (found on
     * hardware: draws had no effect after the first present); the NFSSE renderer also does it
     * every frame */
    set_surface();
    scissor(sx0, sy0, sx1, sy1);
}

#define HALF (RING_SIZE / 2u)
static uint64_t cb_sync_us, cb_syncs;
static inline uint64_t tb_now(void) { uint64_t t; __asm__ volatile("mftb %0" : "=r"(t)); return t; }   /* no divide per draw */
static void wait_fence(u32 v) {
    if ((s32)(*(vu32 *)gcmGetLabelAddress(254) - v) >= 0) return;
    rt_waiting = "the RSX to finish the last frame";
    while ((s32)(*(vu32 *)gcmGetLabelAddress(254) - v) < 0) usleep(30);
    rt_waiting = NULL;
}

/* PSL1GHT's command buffer callback, run when the commands reach the end of the current segment:
 * it hands the segment to the RSX, so the SPUs' vertices have to be written first. The callback
 * is a 32-bit function descriptor (entry, TOC); ours wraps the library's. */
static u32 cb_orig;                     /* the library's descriptor */
static u32 cb_opd[2] __attribute__((aligned(8)));
static s32 __attribute__((noinline)) cb_call_orig(gcmContextData *context, u32 count) {
    register uint64_t result asm("r3") = (uint64_t)(uintptr_t)context;   /* the arguments in r3, r4 */
    register uint64_t r4 asm("r4") = count;
    __asm__ __volatile__(
        "stdu   1,-128(1)\n"
        "mr     31,2\n"
        "lwz    0,0(%2)\n"
        "lwz    2,4(%2)\n"
        "mtctr  0\n"
        "bctrl\n"
        "mr     2,31\n"
        "addi   1,1,128\n"
        : "+r"(result), "+r"(r4)
        : "b"((uintptr_t)cb_orig)
        : "r31", "r0", "r5", "r6", "r7", "r8", "r9", "r10", "r11", "r12", "lr", "ctr", "cr0", "cr1", "cr5", "cr6", "cr7", "xer", "memory");
    return (s32)result;
}
static s32 cb_wrap(gcmContextData *context, u32 count) {
    if (thrash_vjob) {
        uint64_t t = tb_now();
        thrash_vertex_sync();
        cb_sync_us += tb_now() - t;
    }
    cb_syncs++;
    return cb_call_orig(context, count);
}
static void cb_install(void) {
    const uint64_t *opd = (const uint64_t *)(void *)cb_wrap;     /* the 64-bit descriptor: entry, TOC */
    cb_orig = (u32)(uintptr_t)ctx->callback;
    cb_opd[0] = (u32)opd[0]; cb_opd[1] = (u32)opd[1];
    ctx->callback = (gcmContextCallback)(void *)cb_opd;
}

static void wait_label(void) {
    if (thrash_vjob) thrash_vertex_sync();   /* the SPUs' vertices written before the RSX reads */
    rsxSetWriteBackendLabel(ctx, 255, label_val);
    rsxFlushBuffer(ctx);
    rt_waiting = "the RSX to finish its commands";
    while (*(vu32 *)gcmGetLabelAddress(255) != label_val) usleep(30);
    rt_waiting = NULL;
    label_val++;
    pending = 0;
}

static int pick_resolution(void) {
    static const u8 order[] = {VIDEO_RESOLUTION_1080, VIDEO_RESOLUTION_720, VIDEO_RESOLUTION_576, VIDEO_RESOLUTION_480};
    unsigned i;
    videoState st;
    for (i = 0; i < sizeof order; i++)
        if (videoGetResolutionAvailability(VIDEO_PRIMARY, order[i], VIDEO_ASPECT_AUTO, 0) == 1) return order[i];
    videoGetState(0, 0, &st);
    return st.displayMode.resolution;
}

static void set_surface(void) {
    gcmSurface sf;
    f32 scale[4], offset[4];
    int i;
    memset(&sf, 0, sizeof sf);
    sf.colorFormat = GCM_SURFACE_A8R8G8B8; sf.colorTarget = GCM_SURFACE_TARGET_0;
    sf.colorLocation[0] = GCM_LOCATION_RSX; sf.colorOffset[0] = t_off; sf.colorPitch[0] = t_pitch;
    for (i = 1; i < 4; i++) { sf.colorLocation[i] = GCM_LOCATION_RSX; sf.colorOffset[i] = 0; sf.colorPitch[i] = 64; }
    sf.depthFormat = GCM_SURFACE_ZETA_Z24S8; sf.depthLocation = GCM_LOCATION_RSX; sf.depthOffset = t_depth; sf.depthPitch = t_pitch;
    sf.type = GCM_SURFACE_TYPE_LINEAR; sf.antiAlias = aa_on ? (u8)aa_mode : GCM_SURFACE_CENTER_1;
    sf.width = (u16)tw; sf.height = (u16)th; sf.x = 0; sf.y = 0;
    rsxSetSurface(ctx, &sf);
    aa_control(aa_on);
    rsxSetColorMask(ctx, GCM_COLOR_MASK_B | GCM_COLOR_MASK_G | GCM_COLOR_MASK_R | GCM_COLOR_MASK_A);
    rsxSetColorMaskMrt(ctx, 0);
    rsxSetCullFaceEnable(ctx, GCM_FALSE);
    rsxSetBlendFunc(ctx, GCM_SRC_ALPHA, GCM_ONE_MINUS_SRC_ALPHA, GCM_SRC_ALPHA, GCM_ONE_MINUS_SRC_ALPHA);
    rsxSetBlendEquation(ctx, GCM_FUNC_ADD, GCM_FUNC_ADD);
    scale[0] = tw * 0.5f; scale[1] = th * -0.5f; scale[2] = 0.5f; scale[3] = 0;
    offset[0] = tw * 0.5f; offset[1] = th * 0.5f; offset[2] = 0.5f; offset[3] = 0;
    rsxSetViewport(ctx, 0, 0, (u16)tw, (u16)th, 0.0f, 1.0f, scale, offset);
    for (i = 0; i < 8; i++) rsxSetViewportClip(ctx, (u8)i, (u16)tw, (u16)th);
    rsxSetZMinMaxControl(ctx, GCM_FALSE, GCM_TRUE, GCM_FALSE);
    rsxSetUserClipPlaneControl(ctx, 0, 0, 0, 0, 0, 0);
    rsxSetScissor(ctx, 0, 0, (u16)tw, (u16)th);
    cur.valid = 0;
    cur.attr_off = 0;
}

/* A fragment program blob in writable memory, every used texture coordinate set to 2D interpolation.
 * cgcomp marks the float4 varyings (colour, specular, per-draw constants) as 4D; the RSX then
 * interpolates them as projective coordinates and the program read them multiplied by 1/w in
 * some instructions (the road darkened towards the horizon; see the start-up self-test). */
static rsxFragmentProgram *fp_2d(const unsigned char *blob, size_t size) {
    rsxFragmentProgram *p = (rsxFragmentProgram *)memalign(128, size);
    memcpy(p, blob, size);
    rt_log("gfx: fragment program texcoords %04x, 2D %04x, 3D %04x -> all 2D", p->texcoords, p->texcoord2D, p->texcoord3D);
    p->texcoord2D = p->texcoords;
    p->texcoord3D = 0;
    return p;
}

/* RSX memory for the buffers the renderer cannot do without. A failed allocation used to be used
 * unchecked; it is at least named in the log before whatever follows. */
static void *rsx_need(u32 align, u32 n, const char *what) {
    void *p = rsxMemalign(align, n);
    if (!p) { rt_resource(what, n, 0); rt_log("FATAL: no RSX memory for %s (%u bytes)", what, (unsigned)n); }
    return p;
}

static void *to_local(const void *src, u32 n, u32 *off) {
    void *d = rsx_need(128, n, "PS3: a shader or vertex program");
    memcpy(d, src, n);
    rsxAddressToOffset(d, off);
    return d;
}

void gfx_open(uint32_t *width, uint32_t *height) {
    videoResolution res;
    videoConfiguration vc;
    rsxProgramAttrib *a;
    void *uc;
    u32 n, white = 0xFFFFFFFFu;
    int r, i;
    host_mem = (uint8_t *)memalign(1024 * 1024, HOST_SIZE);
    rsxInit(&ctx, CB_SIZE, HOST_SIZE, host_mem);
    if (thrash_vjob) cb_install();      /* only the SPU vertex jobs need it (started before this) */
    r = pick_resolution();
    videoGetResolution(r, &res);
    memset(&vc, 0, sizeof vc);
    vc.resolution = (u8)r;
    vc.format = VIDEO_BUFFER_FORMAT_XRGB;
    vc.pitch = res.width * 4;
    vc.aspect = VIDEO_ASPECT_AUTO;
    wait_label();
    videoConfigure(0, &vc, NULL, 0);
    gcmSetFlipMode(GCM_FLIP_VSYNC);
    gcmSetFlipHandler(on_flip);
    disp_w = res.width;
    disp_h = res.height;
    pitch = disp_w * 4;
    for (i = 0; i < 2; i++) {
        void *b = rsx_need(64, disp_h * pitch, "PS3: a display buffer");
        memset(b, 0, disp_h * pitch);
        rsxAddressToOffset(b, &color_off[i]);
        disp_mem[i] = (u32 *)b;
        gcmSetDisplayBuffer((u32)i, color_off[i], pitch, disp_w, disp_h);
    }
    rt_mem = (u32 *)rsx_need(64, disp_h * pitch, "PS3: the render target"); memset(rt_mem, 0, disp_h * pitch); rsxAddressToOffset(rt_mem, &rt_off);
    { void *b = rsx_need(64, disp_h * pitch, "PS3: the depth buffer"); rsxAddressToOffset(b, &depth_off); }
    tw = disp_w; th = disp_h; t_pitch = pitch; t_off = rt_off; t_depth = depth_off; t_mem = rt_mem;
    img = (u32 *)(host_mem + CB_SIZE);
    memset(img, 0, disp_h * pitch);
    rsxAddressToOffset(img, &img_off);
    ring = host_mem + CB_SIZE + IMG_SIZE;
    rsxAddressToOffset(ring, &ring_off);

    vp = (rsxVertexProgram *)gfx_vp_vpo;
    fp = fp_2d(gfx_fp_fpo, sizeof gfx_fp_fpo);
    rsxVertexProgramGetUCode(vp, &vp_ucode, &n);
    rsxFragmentProgramGetUCode(fp, &uc, &n);
    to_local(uc, n, &fp_off);
    c_scale = rsxVertexProgramGetConst(vp, "scale");
    c_op = rsxVertexProgramGetConst(vp, "op");
    c_flags = rsxVertexProgramGetConst(vp, "flags");
    c_fogcol = rsxVertexProgramGetConst(vp, "fogcol");
    a = rsxVertexProgramGetAttrib(vp, "pos"); a_pos = a ? a->index : 0;
    a = rsxVertexProgramGetAttrib(vp, "col"); a_col = a ? a->index : 3;
    a = rsxVertexProgramGetAttrib(vp, "spec"); a_spec = a ? a->index : 4;
    a = rsxVertexProgramGetAttrib(vp, "uv"); a_uv = a ? a->index : 8;
    a = rsxFragmentProgramGetAttrib(fp, "tex"); u_tex = a ? a->index : 0;
    to_local(&white, 4, &white_off);

    sx0 = 0; sy0 = 0; sx1 = (int)disp_w; sy1 = (int)disp_h;
    set_surface();
    rsxSetClearColor(ctx, 0);
    rsxSetClearDepthStencil(ctx, 0xFFFFFF00u);
    rsxClearSurface(ctx, GCM_CLEAR_R | GCM_CLEAR_G | GCM_CLEAR_B | GCM_CLEAR_A | GCM_CLEAR_Z | GCM_CLEAR_S);
    wait_label();
    *width = disp_w;
    *height = disp_h;
    self_test();
    {   /* anti-aliasing and anisotropic filtering (USER/port.txt), after the self-test on the plain target */
        int a = rt_cfg_int("antialias", 0), n = rt_cfg_int("anisotropy", 4);
        aniso = n >= 16 ? GCM_TEXTURE_MAX_ANISO_16 : n >= 12 ? GCM_TEXTURE_MAX_ANISO_12 : n >= 10 ? GCM_TEXTURE_MAX_ANISO_10
              : n >= 8 ? GCM_TEXTURE_MAX_ANISO_8 : n >= 6 ? GCM_TEXTURE_MAX_ANISO_6 : n >= 4 ? GCM_TEXTURE_MAX_ANISO_4
              : n >= 2 ? GCM_TEXTURE_MAX_ANISO_2 : GCM_TEXTURE_MAX_ANISO_1;
        if (a >= 2) {
            u32 bytes;
            void *c, *d;
            /* rsx_tiles (USER/port.txt; audit T2.P3; default 2 since 2026-12-04): 0 linear, as before; 1 the multisampled colour and
             * depth in tiled regions (the RSX's memory layout for render targets: pitch from its table,
             * 64 KB aligned); 2 tiled and compressed where that keeps the picture (below). Tiling and
             * compression are undone by the memory controller for every access through the region, so
             * only the RSX's memory traffic changes; the one exception found, 4x colour compression, is
             * left off. */
            int tiles = rt_cfg_int("rsx_tiles", 2);
            aa_mode = a >= 4 ? GCM_SURFACE_SQUARE_ROTATED_4 : GCM_SURFACE_DIAGONAL_CENTERED_2;
            aa_sx = 2; aa_sy = a >= 4 ? 2 : 1;
            aa_pitch = disp_w * 4u * aa_sx;
            if (tiles) aa_pitch = gcmGetTiledPitchSize(aa_pitch);
            bytes = aa_pitch * disp_h * aa_sy;
            if (tiles) {                /* whole tile rows (32 lines in local memory), whole 64 KB */
                u32 rows = (disp_h * aa_sy + GCM_TILE_LOCAL_ALIGN_HEIGHT - 1u) & ~(GCM_TILE_LOCAL_ALIGN_HEIGHT - 1u);
                bytes = (aa_pitch * rows + GCM_TILE_ALIGN_SIZE - 1u) & ~(GCM_TILE_ALIGN_SIZE - 1u);
            }
            c = rsxMemalign(tiles ? GCM_TILE_ALIGN_OFFSET : 64, bytes); d = rsxMemalign(tiles ? GCM_TILE_ALIGN_OFFSET : 64, bytes);
            if (c && d && !aa_pitch) { rsxFree(c); rsxFree(d); c = d = NULL; }
            if (c && d) {
                memset(c, 0, bytes);
                rsxAddressToOffset(c, &aa_off); rsxAddressToOffset(d, &aa_depth);
                if (tiles) {
                    u32 tags = bytes / GCM_TILE_ALIGN_SIZE;     /* compression tags: one per 64 KB */
                    /* with rsx_tiles 2, rsx_comp: 1 colour, 2 depth, 3 both. Default: everything that keeps the
                     * picture byte for byte (deterministic-mode captures, 2026-12-04): at 2x both; at 4x depth
                     * only, because the 2x2 colour compression changes edge pixels (4,290 bytes of a frame, up
                     * to 64 levels) */
                    int comp = rt_cfg_int("rsx_comp", a >= 4 ? 2 : 3);
                    u8 cc = tiles >= 2 && (comp & 1) ? (a >= 4 ? GCM_COMPMODE_C32_2X2 : GCM_COMPMODE_C32_2X1) : GCM_COMPMODE_DISABLED;
                    u8 zc = tiles >= 2 && (comp & 2) ? (a >= 4 ? GCM_COMPMODE_Z32_SEPSTENCIL_ROTATED : GCM_COMPMODE_Z32_SEPSTENCIL_DIAGONAL)
                                       : GCM_COMPMODE_DISABLED;
                    s32 e1 = gcmSetTileInfo(0, GCM_LOCATION_RSX, aa_off, bytes, aa_pitch, cc, 0, 0);
                    s32 e2 = gcmBindTile(0);
                    s32 e3 = gcmSetTileInfo(1, GCM_LOCATION_RSX, aa_depth, bytes, aa_pitch, zc, (u16)tags, 2);
                    s32 e4 = gcmBindTile(1);
                    rt_log("gfx: anti-aliasing surfaces tiled, pitch %u, %u bytes each, compression colour %s, depth %s (%d %d %d %d)",
                           aa_pitch, bytes, cc != GCM_COMPMODE_DISABLED ? "on" : "off", zc != GCM_COMPMODE_DISABLED ? "on" : "off", e1, e2, e3, e4);
                    if (e1 || e2 || e3 || e4) rt_resource("PS3: tiled anti-aliasing surfaces refused", (u32)tiles, 0);
                }
                tw = disp_w; th = disp_h; t_pitch = aa_pitch; t_off = aa_off; t_depth = aa_depth;
                aa_on = 1;
                set_surface();
                rsxClearSurface(ctx, GCM_CLEAR_R | GCM_CLEAR_G | GCM_CLEAR_B | GCM_CLEAR_A | GCM_CLEAR_Z | GCM_CLEAR_S);
                wait_label();
            } else {
                if (c) rsxFree(c);
                if (d) rsxFree(d);
                aa_mode = 0; aa_sx = aa_sy = 1;
                rt_log("gfx: no RSX memory for anti-aliasing");
            }
        }
        rt_log("gfx: anti-aliasing %ux, anisotropic filtering level %u", aa_on ? aa_sx * aa_sy : 1, aniso);
        /* requested against effective: a fallback (no RSX memory for the samples) must show in every log,
         * so a run at lower quality is never read as a faster one */
        rt_log("quality: display %ux%u; antialias requested %d, effective %ux%s; mipmaps %d; anisotropy requested %d, RSX level %u; "
               "surface layout rsx_tiles %d",
               disp_w, disp_h, a, aa_on ? aa_sx * aa_sy : 1, (a >= 2) != (aa_on != 0) ? " (FALLBACK: not as requested)" : "",
               rt_cfg_int("mipmaps", 1), n, aniso, aa_on ? rt_cfg_int("rsx_tiles", 2) : 0);
    }
    rt_log("gfx: RSX display %ux%u (resolution id %d); programs %s, attribs %d %d %d %d, texture unit %d", disp_w, disp_h, r,
           c_scale && c_op && c_flags && c_fogcol ? "ready" : "MISSING CONSTANTS", a_pos, a_col, a_spec, a_uv, u_tex);
}

void gfx_close(void) {}

/* Startup check of the draw and read-back paths: an untextured green square at (10,10)-(20,20),
 * read straight from local memory and through the DMA copy used by frame locks. */
static void self_test(void) {
    GfxState s;
    GfxVertex v[6];
    static const float xy[6][2] = {{10, 10}, {20, 10}, {20, 20}, {10, 10}, {20, 20}, {10, 20}};
    int i;
    memset(&s, 0, sizeof s);
    s.depth_func = GFX_CMP_ALWAYS; s.alpha_func = GFX_CMP_ALWAYS;
    memset(v, 0, sizeof v);
    for (i = 0; i < 6; i++) { v[i].x = xy[i][0]; v[i].y = xy[i][1]; v[i].z = 0.5f; v[i].rhw = 1; v[i].color = 0xFF00FF00u; v[i].spec = 0xFF000000u; }
    img[15 * disp_w + 15] = 0x12345678u;
    gfx_draw(&s, GFX_TRIS, v, 6);
    wait_label();
    rt_log("gfx: self-test drawn pixel %08x (expect ff00ff00), outside %08x", rt_mem[15 * disp_w + 15], rt_mem[5 * disp_w + 5]);
    copy_rows(GCM_TRANSFER_LOCAL_TO_MAIN, img_off, rt_off, 0, disp_h);
    wait_label();
    rt_log("gfx: self-test DMA read-back %08x (12345678 = the copy did nothing)", img[15 * disp_w + 15]);
    {   /* a road quad as the race draws it: perspective (rhw 0.32 near, 0.11 far), blended, depth-tested */
        static uint32_t texels[64 * 64];
        static const struct { float x, y, z, rhw, u, v; } q[6] = {
            {200, 700, 0.911f, 0.111f, 0, 0}, {900, 700, 0.911f, 0.111f, 1, 0}, {1100, 1079, 0.742f, 0.322f, 1, 1},
            {200, 700, 0.911f, 0.111f, 0, 0}, {1100, 1079, 0.742f, 0.322f, 1, 1}, {0, 1079, 0.742f, 0.322f, 0, 1}};
        int t = gfx_tex_new(64, 64, 1);
        for (i = 0; i < 64 * 64; i++) texels[i] = 0xFF808080u;
        gfx_tex_upload(t, 0, 64, 64, texels);
        memset(&s, 0, sizeof s);
        s.tex = t; s.blend = 1; s.alpha_test = 1; s.alpha_func = GFX_CMP_GREATER; s.alpha_ref = 16; s.linear = 1;
        s.depth_test = 1; s.depth_write = 1; s.depth_func = GFX_CMP_LEQUAL; s.texop = GFX_TEX_MODULATE;
        for (i = 0; i < 6; i++) {
            v[i].x = q[i].x; v[i].y = q[i].y; v[i].z = q[i].z; v[i].rhw = q[i].rhw; v[i].u = q[i].u; v[i].v = q[i].v;
            v[i].color = 0xFFFFFFD3u; v[i].spec = 0;
        }
        gfx_draw(&s, GFX_TRIS, v, 6);
        wait_label();
        rt_log("gfx: self-test road far %08x, middle %08x, near %08x (expect about ff808069)",
               rt_mem[705 * disp_w + 500], rt_mem[900 * disp_w + 600], rt_mem[1070 * disp_w + 600]);
        gfx_tex_free(t);
    }
    rsxSetClearColor(ctx, 0);
    rsxClearSurface(ctx, GCM_CLEAR_R | GCM_CLEAR_G | GCM_CLEAR_B | GCM_CLEAR_A | GCM_CLEAR_Z | GCM_CLEAR_S);
    wait_label();
    memset(img, 0, disp_h * pitch);
}

static void scissor(int x0, int y0, int x1, int y1) {
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (int)tw) x1 = (int)tw;
    if (y1 > (int)th) y1 = (int)th;
    if (x1 <= x0 || y1 <= y0) { rsxSetScissor(ctx, 0, 0, 1, 1); return; }   /* nothing visible */
    rsxSetScissor(ctx, (u16)x0, (u16)y0, (u16)(x1 - x0), (u16)(y1 - y0));
}

void gfx_target(uint32_t w, uint32_t h, float scx, float sc, float ox, float oy) {
    if (pending) wait_label();          /* queued work still uses the old surface */
    if (w && w <= disp_w && h <= disp_h) {
        u32 p = (w * 4u + 63u) & ~63u;
        if (!s_mem || p * h > s_bytes) {
            if (s_mem) { rsxFree(s_mem); }
            s_bytes = p * h;
            s_mem = (u32 *)rsx_need(64, s_bytes, "PS3: the mode-sized surface"); memset(s_mem, 0, s_bytes); rsxAddressToOffset(s_mem, &s_off);
            if (!s_depth) { void *b = rsx_need(64, disp_h * pitch, "PS3: the mode-sized surface's depth buffer"); rsxAddressToOffset(b, &s_depth); }   /* fits any mode */
        }
        tw = w; th = h; t_pitch = p; t_off = s_off; t_depth = s_depth; t_mem = s_mem;
        out_x = (u32)(ox + 0.5f); out_y = (u32)(oy + 0.5f);
        out_w = (u32)((float)w * scx + 0.5f); out_h = (u32)((float)h * sc + 0.5f);
        if (out_x + out_w > disp_w) out_w = disp_w - out_x;
        if (out_y + out_h > disp_h) out_h = disp_h - out_y;
        small = 1;
        bars = 2;
    } else {
        tw = disp_w; th = disp_h; t_pitch = pitch; t_off = rt_off; t_depth = depth_off; t_mem = rt_mem;
        if (aa_mode) { t_pitch = aa_pitch; t_off = aa_off; t_depth = aa_depth; }
        small = 0;
    }
    aa_on = !small && aa_mode;
    sx0 = 0; sy0 = 0; sx1 = (int)tw; sy1 = (int)th;
    set_surface();
    rt_log("gfx: drawing to %ux%u%s", tw, th, small ? ", scaled to the display at present" : "");
}

/* the mode-sized surface into the display buffer: black around it (once per buffer), the picture
 * scaled with bilinear filtering */
static void present_scaled(u32 fb) {
    gcmTransferScale sc;
    gcmTransferSurface su;
    if (bars > 0) {
        gcmSurface sf;
        int i;
        memset(&sf, 0, sizeof sf);
        sf.colorFormat = GCM_SURFACE_A8R8G8B8; sf.colorTarget = GCM_SURFACE_TARGET_0;
        sf.colorLocation[0] = GCM_LOCATION_RSX; sf.colorOffset[0] = color_off[fb]; sf.colorPitch[0] = pitch;
        for (i = 1; i < 4; i++) { sf.colorLocation[i] = GCM_LOCATION_RSX; sf.colorOffset[i] = 0; sf.colorPitch[i] = 64; }
        sf.depthFormat = GCM_SURFACE_ZETA_Z24S8; sf.depthLocation = GCM_LOCATION_RSX; sf.depthOffset = depth_off; sf.depthPitch = pitch;
        sf.type = GCM_SURFACE_TYPE_LINEAR; sf.antiAlias = GCM_SURFACE_CENTER_1;
        sf.width = (u16)disp_w; sf.height = (u16)disp_h;
        rsxSetSurface(ctx, &sf);
        aa_control(0);
        rsxSetScissor(ctx, 0, 0, (u16)disp_w, (u16)disp_h);
        rsxSetColorMask(ctx, GCM_COLOR_MASK_B | GCM_COLOR_MASK_G | GCM_COLOR_MASK_R | GCM_COLOR_MASK_A);
        rsxSetClearColor(ctx, 0xFF000000u);
        rsxClearSurface(ctx, GCM_CLEAR_R | GCM_CLEAR_G | GCM_CLEAR_B | GCM_CLEAR_A);
        bars--;
    }
    memset(&sc, 0, sizeof sc);
    sc.conversion = GCM_TRANSFER_CONVERSION_TRUNCATE;
    sc.format = GCM_TRANSFER_SCALE_FORMAT_A8R8G8B8;
    sc.operation = GCM_TRANSFER_OPERATION_SRCCOPY;
    sc.clipX = (s16)out_x; sc.clipY = (s16)out_y; sc.clipW = (u16)out_w; sc.clipH = (u16)out_h;
    sc.outX = (s16)out_x; sc.outY = (s16)out_y; sc.outW = (u16)out_w; sc.outH = (u16)out_h;
    sc.ratioX = rsxGetFixedSint32((float)tw / (float)out_w);
    sc.ratioY = rsxGetFixedSint32((float)th / (float)out_h);
    sc.inW = (u16)tw; sc.inH = (u16)th;
    sc.pitch = (u16)t_pitch;
    sc.origin = GCM_TRANSFER_ORIGIN_CENTER;
    sc.interp = GCM_TRANSFER_INTERPOLATOR_LINEAR;
    sc.offset = t_off;
    sc.inX = 0; sc.inY = 0;
    memset(&su, 0, sizeof su);
    su.format = GCM_TRANSFER_SURFACE_FORMAT_A8R8G8B8;
    su.pitch = (u16)pitch;
    su.offset = color_off[fb];
    rsxSetTransferScaleMode(ctx, GCM_TRANSFER_LOCAL_TO_LOCAL, GCM_TRANSFER_SURFACE);
    rsxSetTransferScaleSurface(ctx, &sc, &su);
    set_surface();
    scissor(sx0, sy0, sx1, sy1);
}

void gfx_viewport(int x0, int y0, int x1, int y1) {
    sx0 = x0; sy0 = y0; sx1 = x1; sy1 = y1;
    scissor(x0, y0, x1, y1);
}

void gfx_clear(int x0, int y0, int x1, int y1, uint32_t color, int clear_color, int clear_depth) {
    u32 mask = 0;
    if (clear_color) mask |= GCM_CLEAR_R | GCM_CLEAR_G | GCM_CLEAR_B | GCM_CLEAR_A;
    if (clear_depth) mask |= GCM_CLEAR_Z | GCM_CLEAR_S;
    if (!mask) return;
    scissor(x0, y0, x1, y1);
    rsxSetClearColor(ctx, color | 0xFF000000u);
    rsxSetClearDepthStencil(ctx, 0xFFFFFF00u);
    rsxClearSurface(ctx, mask);
    scissor(sx0, sy0, sx1, sy1);
    pending = 1;
}

static void bind_texture(const GfxState *s, int id) {
    const Tex *x = id ? &tex[id] : NULL;
    u32 wrap = !x ? GCM_TEXTURE_CLAMP_TO_EDGE : s->address == GFX_ADDR_WRAP ? GCM_TEXTURE_REPEAT
             : s->address == GFX_ADDR_MIRROR ? GCM_TEXTURE_MIRRORED_REPEAT : GCM_TEXTURE_CLAMP_TO_EDGE;
    u32 filt = x && s->linear ? GCM_TEXTURE_LINEAR : GCM_TEXTURE_NEAREST;
    int mipped = x && x->levels > 1 && s->linear;
    u32 minf = mipped ? GCM_TEXTURE_LINEAR_MIPMAP_LINEAR : filt, an = mipped ? aniso : GCM_TEXTURE_MAX_ANISO_1;
    if (cur.valid && cur.tex == id && cur.linear == (int)(minf << 8 | filt) && cur.aniso == (int)an && cur.addr == (int)wrap) return;
    /* nearly every draw of a race changes the texture: only the image is sent then; the unit keeps
     * its control, filter and wrap modes until they change */
    if (!cur.valid || cur.tex != id) {
        static int init;
        static gcmTexture t;
        if (!init) {
            init = 1;
            memset(&t, 0, sizeof t);
            t.format = GCM_TEXTURE_FORMAT_A8R8G8B8 | GCM_TEXTURE_FORMAT_LIN;
            t.mipmap = 1; t.dimension = GCM_TEXTURE_DIMS_2D; t.cubemap = GCM_FALSE;
            t.remap = GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_B_SHIFT | GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_G_SHIFT |
                      GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_R_SHIFT | GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_A_SHIFT |
                      GCM_TEXTURE_REMAP_COLOR_B << GCM_TEXTURE_REMAP_COLOR_B_SHIFT | GCM_TEXTURE_REMAP_COLOR_G << GCM_TEXTURE_REMAP_COLOR_G_SHIFT |
                      GCM_TEXTURE_REMAP_COLOR_R << GCM_TEXTURE_REMAP_COLOR_R_SHIFT | GCM_TEXTURE_REMAP_COLOR_A << GCM_TEXTURE_REMAP_COLOR_A_SHIFT;
            t.depth = 1; t.location = GCM_LOCATION_RSX;
        }
        t.width = (u16)(x ? x->w : 1); t.height = (u16)(x ? x->h : 1); t.pitch = x ? x->pitch : 64;
        t.offset = x ? x->off : white_off;
        t.mipmap = (u8)(x && x->levels > 1 ? x->levels : 1);
        t.format = GCM_TEXTURE_FORMAT_A8R8G8B8 | (t.mipmap > 1 ? GCM_TEXTURE_FORMAT_SWZ : GCM_TEXTURE_FORMAT_LIN);
        rsxLoadTexture(ctx, (u8)u_tex, &t);
    }
    if (!cur.valid || !cur.tex_modes || cur.aniso != (int)an) rsxTextureControl(ctx, (u8)u_tex, GCM_TRUE, 0, 12 << 8, (u8)an);
    if (!cur.valid || !cur.tex_modes || cur.linear != (int)(minf << 8 | filt)) rsxTextureFilter(ctx, (u8)u_tex, 0, (u8)minf, (u8)filt, GCM_TEXTURE_CONVOLUTION_QUINCUNX);
    if (!cur.valid || !cur.tex_modes || cur.addr != (int)wrap)
        rsxTextureWrapMode(ctx, (u8)u_tex, wrap, wrap, wrap, GCM_TEXTURE_UNSIGNED_REMAP_NORMAL, GCM_TEXTURE_ZFUNC_NEVER, 0);
    cur.tex = id; cur.linear = (int)(minf << 8 | filt); cur.aniso = (int)an; cur.addr = (int)wrap; cur.tex_modes = 1;
}

static void set_const(rsxProgramConst *c, float *have, float a, float b, float cc, float d) {
    f32 v[4];
    if (cur.valid && have[0] == a && have[1] == b && have[2] == cc && have[3] == d) return;
    have[0] = v[0] = a; have[1] = v[1] = b; have[2] = v[2] = cc; have[3] = v[3] = d;
    rsxSetVertexProgramParameter(ctx, vp, c, v);
}

static uint64_t draw_us, up_us, copy_us, verts;   /* profiling (draw_us, copy_us: in time-base ticks) */
static uint32_t ring_waits;              /* draws that had to wait for the RSX to read the vertex ring, per log line */
static uint64_t draw_tb_total;          /* gfx_draw's time-base ticks since start (per-frame records) */
static GfxVertex *space;                /* handed out by gfx_vertex_space, not yet drawn */
static uintptr_t space_zeroed;          /* the room's lines are zeroed up to here */
static float rhw_k;

GfxVertex *gfx_vertex_space(uint32_t n) {
    u32 bytes = n * (u32)sizeof(GfxVertex);
    if (bytes > HALF) return NULL;
    if (ring_pos + bytes > HALF) { wait_label(); ring_pos = 0; }    /* the RSX has read everything */
    space = (GfxVertex *)(ring + ring_base + ring_pos);
    space_zeroed = ((uintptr_t)space + 127u) & ~(uintptr_t)127u;   /* the first line may hold the last draw */
    return space;
}
void gfx_vertex_touch(GfxVertex *v, uint32_t n) {
    uintptr_t e = (uintptr_t)(v + n);
    while (space_zeroed < e) { __asm__ volatile("dcbz 0,%0" : : "r"(space_zeroed) : "memory"); space_zeroed += 128u; }
}
static uint32_t ups;

void gfx_draw(const GfxState *s, int prim, const GfxVertex *v, uint32_t n) {
    uint64_t p0 = tb_now();
    static const float OPS[5][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {2, 0, 0, 0}, {4, 0, 0, 0}};   /* gfx_fp.cg */
    u32 bytes = n * (u32)sizeof(GfxVertex), off;
    int id = s->tex > 0 && s->tex < MAX_TEX && tex[s->tex].mem ? s->tex : 0;
    const float *op = OPS[id && s->texop < 5 ? s->texop : 0];
    if (!n) return;
    if (bytes > HALF) { rt_resource("PS3: a draw larger than the vertex ring half was not drawn", n, HALF / (u32)sizeof(GfxVertex)); return; }
    if (ring_pos + bytes > HALF) { ring_waits++; wait_label(); ring_pos = 0; }    /* the RSX has read everything */
    /* Near the command buffer's end, PSL1GHT's callback hands the buffer to the RSX by itself: the
     * SPUs' vertices have to be written by then. */
    if (thrash_vjob && v != space && gfx_rhw_hint) thrash_vertex_sync();   /* copied below */
    {   /* 2D (menus) comes with rhw = 0: draw it with w = 1, as the OpenGL reference does. The menu
         * backdrop also comes with rhw = 1/65536, and the RSX drops primitives with w that large.
         * Perspective-correct interpolation does not change when every w of a draw is scaled by the
         * same factor, so the draw's rhw are scaled so the largest is in (0.5, 1]. The factor is a power
         * of two: that scaling is exact, so a vertex gets the same depth in every draw. With 1/max,
         * the car screens' reflections (drawn over the body with depth test less-or-equal, as their
         * own draw with another factor) failed the test on rounding at random pixels.
         * The vertex program applies the factor (constant scale.z) and turns rhw <= 0 (and NaN) into
         * 1, so the vertices are used as they are: built in place (gfx_vertex_space) or copied once.
         * Here only the largest positive finite rhw is found. A result the RSX would flush to zero
         * (rhw below 2^-126 of the draw's largest) also becomes 1 there; on the PPU it stayed. */
        const uint32_t *vw = (const uint32_t *)v;
        uint32_t i, mxb = 0;
        int32_t ex = 0;
        if (v != space) {               /* copy: zero the ring lines first (dcbz), so the PPU does not
                                           fetch lines it is about to overwrite; the start of the first
                                           may hold the previous draw, the end of the last is unused */
            uint32_t *qw = (uint32_t *)(ring + ring_base + ring_pos);
            uintptr_t l = ((uintptr_t)qw + 127u) & ~(uintptr_t)127u, e = (uintptr_t)qw + bytes;
            for (; l < e; l += 128u) __asm__ volatile("dcbz 0,%0" : : "r"(l) : "memory");
            for (i = 0; i < n; i++) {
                const uint32_t *a = vw + 8 * i;
                uint32_t *d = qw + 8 * i, b = a[3];
                d[0] = a[0]; d[1] = a[1]; d[2] = a[2]; d[3] = b;
                d[4] = a[4]; d[5] = a[5]; d[6] = a[6]; d[7] = a[7];
                if ((int32_t)b > (int32_t)mxb && b < 0x7f800000u) mxb = b;
            }
        } else if (gfx_rhw_hint) {
            mxb = gfx_rhw_hint - 1u;    /* vertex jobs: the driver found it (the SPUs may still write) */
        } else {
            for (i = 0; i < n; i++) {
                uint32_t b = vw[8 * i + 3];
                if ((int32_t)b > (int32_t)mxb && b < 0x7f800000u) mxb = b;
            }
        }
        space = NULL;
        /* mx = m * 2^ex with m in [0.5, 1): ex = exponent field - 126 (no positive rhw: no scaling) */
        if (mxb >= 0x00800000u) ex = (int32_t)(mxb >> 23) - 126;
        else if (mxb) { int e2; frexpf(*(const float *)&mxb, &e2); ex = e2; }   /* denormal */
        rhw_k = ldexpf(1.0f, -ex);
    }
    off = ring_off + ring_base + ring_pos;
    ring_pos = (ring_pos + bytes + 31u) & ~31u;   /* whole vertices from the ring's start (the draw's first index) */
    copy_us += tb_now() - p0;
    verts += n;

    if (!cur.valid) {
        rsxLoadVertexProgram(ctx, vp, vp_ucode);
        rsxLoadFragmentProgramLocation(ctx, fp, fp_off, GCM_LOCATION_RSX);
    }
    set_const(c_scale, cur.scale, 2.0f / (float)tw, 2.0f / (float)th, rhw_k, 0);
    if (!cur.valid || cur.blend != s->blend) rsxSetBlendEnable(ctx, s->blend ? GCM_TRUE : GCM_FALSE);
    if (!cur.valid || cur.bfn != s->blend_fn) {
        static const u16 SRC[4] = {GCM_SRC_ALPHA, GCM_SRC_ALPHA, GCM_ZERO, GCM_DST_COLOR};
        static const u16 DST[4] = {GCM_ONE_MINUS_SRC_ALPHA, GCM_ONE, GCM_ONE_MINUS_SRC_ALPHA, GCM_ZERO};
        rsxSetBlendFunc(ctx, SRC[s->blend_fn & 3], DST[s->blend_fn & 3], SRC[s->blend_fn & 3], DST[s->blend_fn & 3]);
        cur.bfn = s->blend_fn;
    }
    if (!cur.valid || cur.atest != s->alpha_test || cur.afunc != s->alpha_func || cur.aref != s->alpha_ref) {
        rsxSetAlphaTestEnable(ctx, s->alpha_test ? GCM_TRUE : GCM_FALSE);
        rsxSetAlphaFunc(ctx, GCM_NEVER + (s->alpha_func & 7u), s->alpha_ref);
    }
    {
        int dwrite = s->depth_write && !gfx_light_pass(s);      /* gfx.h */
        if (!cur.valid || cur.dtest != s->depth_test || cur.dwrite != dwrite || cur.dfunc != s->depth_func) {
            rsxSetDepthTestEnable(ctx, s->depth_test ? GCM_TRUE : GCM_FALSE);
            rsxSetDepthFunc(ctx, GCM_NEVER + (s->depth_func & 7u));
            rsxSetDepthWriteEnable(ctx, s->depth_test && dwrite ? GCM_TRUE : GCM_FALSE);
        }
    }
    {   /* the game's lights on surfaces: a depth offset towards the viewer (gfx.h) */
        int light = gfx_light_pass(s);
        if (!cur.valid || cur.light != light) {
            rsxSetPolygonOffsetFillEnable(ctx, light ? GCM_TRUE : GCM_FALSE);
            if (light) rsxSetPolygonOffset(ctx, -(f32)GFX_LIGHT_DEPTH_SLOPE, -(f32)GFX_LIGHT_DEPTH_OFFSET);
            cur.light = light;
        }
    }
    bind_texture(s, id);
    set_const(c_op, cur.op, op[0], op[1], op[2], op[3]);
    set_const(c_flags, cur.flags, s->specular ? 1.0f : 0.0f, s->fog ? 1.0f : 0.0f, 0, 0);
    set_const(c_fogcol, cur.fog, ((s->fog_color >> 16) & 255) / 255.0f, ((s->fog_color >> 8) & 255) / 255.0f, (s->fog_color & 255) / 255.0f, 1);
    cur.blend = s->blend; cur.atest = s->alpha_test; cur.afunc = s->alpha_func; cur.aref = s->alpha_ref;
    cur.dtest = s->depth_test; cur.dwrite = s->depth_write && !gfx_light_pass(s); cur.dfunc = s->depth_func;
    cur.valid = 1;

    /* The attributes are bound once at the ring's start and each draw names its first vertex (the
     * ring keeps vertices on 32-byte steps; the start field has 24 bits, the ring 0.7 M vertices):
     * rebinding the four per draw was most of a draw's commands. The vertex cache is still
     * invalidated per draw, since the ring's lines are rewritten. */
    if (cur.attr_off != ring_off) {
        rsxBindVertexArrayAttrib(ctx, (u8)a_pos, 0, ring_off, sizeof(GfxVertex), 4, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_CELL);
        rsxBindVertexArrayAttrib(ctx, (u8)a_col, 0, ring_off + 16, sizeof(GfxVertex), 4, GCM_VERTEX_DATA_TYPE_U8, GCM_LOCATION_CELL);
        rsxBindVertexArrayAttrib(ctx, (u8)a_spec, 0, ring_off + 20, sizeof(GfxVertex), 4, GCM_VERTEX_DATA_TYPE_U8, GCM_LOCATION_CELL);
        rsxBindVertexArrayAttrib(ctx, (u8)a_uv, 0, ring_off + 24, sizeof(GfxVertex), 2, GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_CELL);
        cur.attr_off = ring_off;
    }
    rsxInvalidateVertexCache(ctx);
    rsxDrawVertexArray(ctx, prim == GFX_TRIS ? GCM_TYPE_TRIANGLES : prim == GFX_LINES ? GCM_TYPE_LINES : GCM_TYPE_POINTS,
                       (off - ring_off) / (u32)sizeof(GfxVertex), n);
    pending = 1;
    draws++;
    { uint64_t d = tb_now() - p0; draw_us += d; draw_tb_total += d; }
}

/* Debug read-back: when USER/shot exists, the frame on screen is saved as USER/shot.bmp (24-bit,
 * half size, or full size when the file says "full"), read from the display buffer the TV gets, and
 * the trigger removed (tools/ps3/console.py gameshot fetches both away). "full@N" waits for race
 * frame N (rt_race_frame: counted from the autopilot's start), so runs of two builds with the fixed
 * clock capture the same frame (tools/ps3/bench.py --shot-frame). */
#define SHOT_DIR "/dev_hdd0/game/NFS300001/USRDIR/USER/"
static void maybe_shot(void) {
    static uint32_t checked, want_frame, want_step;
    struct stat st;
    uint32_t w, h, row, x, y, now = plat_ticks_ms(), step = 2;
    uint8_t hdr[54], *line;
    FILE *f;
    if (want_frame) {                   /* a request for one race frame: checked every frame */
        if (rt_race_frame() != want_frame) return;
        step = want_step; want_frame = 0;
    } else {
        char req[32] = {0};
        if (now - checked < 500) return;
        checked = now;
        if (stat(SHOT_DIR "shot", &st) != 0) return;
        if (st.st_size > 0 && (f = fopen(SHOT_DIR "shot", "r"))) {  /* "full": full resolution, else half size */
            if (!fgets(req, sizeof req, f)) req[0] = 0;
            fclose(f);
        }
        if (req[0] == 'f') step = 1;
        sysLv2FsUnlink(SHOT_DIR "shot");    /* newlib unlink() does nothing here */
        if (strchr(req, '@')) {
            want_frame = (uint32_t)atoi(strchr(req, '@') + 1);
            want_step = step;
            if (want_frame) { rt_log("gfx: will save race frame %u", want_frame); return; }
        }
    }
    w = disp_w / step; h = disp_h / step; row = (w * 3 + 3) & ~3u;
    wait_label();
    f = fopen(SHOT_DIR "shot.bmp", "wb");
    if (!f) return;
    memset(hdr, 0, sizeof hdr);
    hdr[0] = 'B'; hdr[1] = 'M';
#define P32(o, v) do { uint32_t v_ = (v); hdr[o] = (uint8_t)v_; hdr[o + 1] = (uint8_t)(v_ >> 8); hdr[o + 2] = (uint8_t)(v_ >> 16); hdr[o + 3] = (uint8_t)(v_ >> 24); } while (0)
    P32(2, 54 + row * h); P32(10, 54); P32(14, 40); P32(18, w); P32(22, h);
    hdr[26] = 1; hdr[28] = 24; P32(34, row * h);
#undef P32
    fwrite(hdr, 1, 54, f);
    line = (uint8_t *)calloc(1, row);
    for (y = h; y-- > 0;) {
        const u32 *s = disp_mem[cur_fb ^ 1] + (y * step) * disp_w;   /* the buffer last shown, as the TV gets it */
        for (x = 0; x < w; x++) { u32 p = s[x * step]; line[x * 3] = (uint8_t)p; line[x * 3 + 1] = (uint8_t)(p >> 8); line[x * 3 + 2] = (uint8_t)(p >> 16); }
        fwrite(line, 1, row, f);
    }
    free(line);
    fclose(f);
    rt_log("gfx: frame %u (race frame %u) saved to USER/shot.bmp", frames, rt_race_frame());
}

static volatile int stop_req, stopped;

static void park(void) {               /* exiting: leave the RSX idle, then never draw again */
    gcmSetWaitFlip(ctx);
    rsxFinish(ctx, 1);
    stopped = 1;
    for (;;) usleep(100000);
}

/* the drawing thread itself is leaving (the game's ExitProcess): park it here instead */
void gfx_park(void) { stop_req = 1; park(); }

/* for the stall report (main_ps3.c): the frames shown so far, and where the RSX is in its commands */
uint32_t gfx_frames(void) { return frames; }
void gfx_stall_log(void) {
    gcmControlRegister volatile *r = gcmGetControlRegister();
    if (!ctx) return;
    rt_log("  RSX: put %08x get %08x ref %08x; label 254 %08x, 255 %08x (next %08x)", (unsigned)r->put, (unsigned)r->get, (unsigned)r->ref,
           (unsigned)*(vu32 *)gcmGetLabelAddress(254), (unsigned)*(vu32 *)gcmGetLabelAddress(255), (unsigned)label_val);
}

int gfx_stop(uint32_t ms) {
    uint32_t t0 = plat_ticks_ms();
    stop_req = 1;
    while (!stopped && plat_ticks_ms() - t0 < ms) usleep(5000);
    return stopped;
}

/* ---- SMT calibration (USER/smt_burn, one-shot): what the second PPU hardware thread gives ----
 * A host thread copies memory for 5 ms after every flip in alternate 30-frame stretches; the log
 * compares the game thread's work per frame with and without it. A driver thread beside the game
 * pays only if the game thread loses much less than it hands over. */
int gfx_smt_burn;
static volatile int burn_go;
static int burn_last;                   /* the burner ran after the previous flip */
static uint64_t burn_sum[2], burn_n[2];
static void burn_loop(void *arg) {
    static uint8_t a[1 << 18], b[1 << 18];
    (void)arg;
    for (;;) {
        uint64_t t;
        while (!burn_go) usleep(200);
        t = plat_ticks_us();
        while (plat_ticks_us() - t < 5000) { memcpy(a, b, sizeof a); memcpy(b, a, sizeof a); }
        burn_go = 0;
    }
}
static void burn_frame(uint64_t work_us) {
    static int started;
    static uint32_t n;
    int on = burn_last;
    if (!gfx_smt_burn) return;
    if (!started) { sys_ppu_thread_t t; started = 1; sysThreadCreate(&t, burn_loop, NULL, 1000, 0x4000, 0, (char *)"smt_burn"); }
    if (n) { burn_sum[on] += work_us; burn_n[on]++; }
    if (++n % 300u == 0 && burn_n[0] && burn_n[1]) {
        rt_log("smt burn: game work %.2f ms a frame with the burner, %.2f ms without",
               burn_sum[1] / 1000.0 / burn_n[1], burn_sum[0] / 1000.0 / burn_n[0]);
        burn_sum[0] = burn_sum[1] = burn_n[0] = burn_n[1] = 0;
    }
}

void gfx_present(int vsync) {
    uint32_t t0 = plat_ticks_ms();
    uint64_t p_start = plat_ticks_us(), w_us = 0, gpu_us = 0;
    static uint64_t draw_tb_last;
    {
        uint64_t now = p_start;
        u32 vb = flip_vb_shown;
        flip_vb_shown = 0;
        if (present_end_us) { rt_frame_stat(now - present_end_us, vb); burn_frame(now - present_end_us); }
    }
    rt_det_frame();                     /* deterministic mode (USER/det): the frame's line in the log */
    if (thrash_vjob) thrash_vertex_sync();   /* the frame's vertices written before the flush */
    if (stop_req) park();
    maybe_shot();
    u32 half = ring_base ? 1 : 0;
    (void)vsync;
    /* the RSX copies the frame into the back buffer, flips at vsync and waits for the flip before
     * anything after it (so the next copy never lands in the buffer on screen), then marks this
     * frame's ring half as read. The PPU goes on with the next frame in the other half, once the
     * RSX has finished the frame before this one. */
    ts_stamp(ts_index(frames, 1));      /* the frame's draws are done */
    if (small) present_scaled(cur_fb);
    else if (aa_on) scale_rows(GCM_TRANSFER_LOCAL_TO_LOCAL, aa_off, aa_pitch, aa_sx, aa_sy, color_off[cur_fb], pitch, 1, 1, disp_w, 0, disp_h);
    else copy_rows(GCM_TRANSFER_LOCAL_TO_LOCAL, color_off[cur_fb], rt_off, 0, disp_h);
    gcmSetFlip(ctx, cur_fb);
    gcmSetWaitFlip(ctx);
    ts_stamp(ts_index(frames, 2));      /* the frame is on screen */
    set_surface();
    scissor(sx0, sy0, sx1, sy1);
    fence[half] = label_val++;
    rsxSetWriteBackendLabel(ctx, 254, fence[half]);
    ts_stamp(ts_index(frames + 1u, 0)); /* the next frame's first command */
    ts_handover[frames % TS_RING] = sysGetSystemTime() * 1000ull;
    rsxFlushBuffer(ctx);
    half ^= 1;
    if (fence[half]) { uint64_t w0 = plat_ticks_us(); wait_fence(fence[half]); w_us = plat_ticks_us() - w0; }
    if (frames >= 2) {                  /* the frame before this one has passed its fence: its stamps are in */
        uint32_t f = frames - 1u;
        uint64_t s0 = gcmGetTimeStamp(ts_index(f, 0)), s1 = gcmGetTimeStamp(ts_index(f, 1)), s2 = gcmGetTimeStamp(ts_index(f, 2));
        uint64_t ho = ts_handover[f % TS_RING];
        if (frames == 200) rt_log("gfx: RSX timestamps of frame %u: first command %llu, draws done %llu, flipped %llu; PPU hand-over %llu (ns)",
                                  f, (unsigned long long)s0, (unsigned long long)s1, (unsigned long long)s2, (unsigned long long)ho);
        /* The RSX clock and the PPU time base do not share a base (console: 1.56 s apart), so only
         * differences between RSX stamps are used: scene = first command to last draw (includes any
         * wait for the PPU to hand over more commands), to flip = last draw to on screen. The
         * hand-over time is kept for the log line at frame 200 only. */
        (void)ho;
        if (s1 >= s0 && s2 >= s1 && s1 - s0 < 1000000000ull && s2 - s1 < 1000000000ull) {
            ts_scene += s1 - s0;
            ts_toflip += s2 - s1;
            ts_n++;
            gpu_us = (s1 - s0) / 1000u;
        } else ts_bad++;
    }
    ring_base = half * HALF;
    ring_pos = 0;
    cur_fb ^= 1;
    present_ms += plat_ticks_ms() - t0;
    if (++frames % 100 == 0) {
        uint32_t now = plat_ticks_ms();
        rt_log("gfx: %u frames presented, %u draws; last 100 in %u ms, %u ms presenting, %u ms drawing (%u copying %u vertices), %u uploads %u ms", frames, draws,
               now - frames_t0, present_ms, (unsigned)(draw_us / (sysGetTimebaseFrequency() / 1000u)), (unsigned)(copy_us / (sysGetTimebaseFrequency() / 1000u)), (unsigned)verts, ups, (unsigned)(up_us / 1000));
        rt_log("gfx: RSX a frame: scene %.2f ms (first command to last draw, an upper bound of drawing), last draw to on screen %.2f ms; %u frames timed, %u unusable; %u draws waited for the vertex ring",
               ts_n ? ts_scene / 1e6 / ts_n : 0.0, ts_n ? ts_toflip / 1e6 / ts_n : 0.0, ts_n, ts_bad, ring_waits);
        ts_scene = ts_backlog = ts_toflip = 0; ts_n = ts_bad = 0; ring_waits = 0;
        sched_stats();
        ps3_vjob_stats();
        if (thrash_vjob) rt_log("gfx: %u command-buffer callbacks, %u us waiting for the SPUs there", (unsigned)cb_syncs, (unsigned)(cb_sync_us / (sysGetTimebaseFrequency() / 1000000u)));
        cb_syncs = cb_sync_us = 0;
        draw_us = up_us = copy_us = verts = 0; ups = 0;
        frames_t0 = now; present_ms = 0;
    }
    {   /* the frame's record: time in this present, the part of it waiting for the fence, the previous
         * frame's RSX scene time, and this frame's time in gfx_draw (time-base ticks to us) */
        uint64_t tb = draw_tb_total, d = (tb - draw_tb_last) * 1000000ull / sysGetTimebaseFrequency();
        draw_tb_last = tb;
        rt_frame_record(plat_ticks_us() - p_start, w_us, gpu_us, 1, d);
    }
    present_end_us = plat_ticks_us();  /* the log lines above are not frame work */
    burn_last = gfx_smt_burn && (frames / 30u) & 1u;
    if (burn_last) burn_go = 1;
}

/* ---- textures --------------------------------------------------------------------- */
/* byte offset of a swizzled texture's level (levels follow each other unpadded) */
static u32 level_offset(const Tex *t, u32 level) {
    u32 l, o = 0, w = t->w, h = t->h;
    for (l = 0; l < level; l++) { o += w * h * 4u; w = w > 1 ? w >> 1 : 1; h = h > 1 ? h >> 1 : 1; }
    return o;
}

int gfx_tex_new(uint32_t w, uint32_t h, uint32_t levels) {
    int i;
    u32 n = (levels & GFX_TEX_AUTOMIP) && !(w & (w - 1)) && !(h & (h - 1)) ? levels & 0xFFu : 1;
    if (n > 13) n = 13;
    for (i = 1; i < MAX_TEX; i++)
        if (!tex[i].mem) {
            u32 p = n > 1 ? w * 4u : (w * 4u + 63u) & ~63u, bytes;
            void *m;
            tex[i].w = w; tex[i].h = h; tex[i].levels = n;
            bytes = n > 1 ? level_offset(&tex[i], n) : p * h;
            m = rsxMemalign(128, bytes);
            if (!m) { rt_resource("PS3: out of RSX memory for a texture (it will be missing)", w, h); memset(&tex[i], 0, sizeof tex[i]); return 0; }
            tex[i].mem = m; tex[i].pitch = p;
            rsxAddressToOffset(m, &tex[i].off);
            return i;
        }
    return 0;
}

void gfx_tex_upload(int id, uint32_t level, uint32_t w, uint32_t h, const uint32_t *argb) {
    Tex *t;
    uint32_t y;
    uint64_t p0 = plat_ticks_us();
    if (id <= 0 || id >= MAX_TEX || !tex[id].mem || level >= tex[id].levels) return;
    t = &tex[id];
    if (pending) wait_label();          /* queued draws may still read the old contents */
    if (t->levels > 1) {                /* swizzled: the low bits of x and y interleaved (x in the even
                                           bits), then the high bits of the longer side; built in cached
                                           memory, then copied (the PPU maps RSX memory uncached) */
        u32 lw = t->w, lh = t->h, l, x, sh = 0, *buf, *sx, *sy;
        for (l = 0; l < level; l++) { lw = lw > 1 ? lw >> 1 : 1; lh = lh > 1 ? lh >> 1 : 1; }
        if (w != lw || h != lh) return;
        while ((1u << sh) < lw && (1u << sh) < lh) sh++;
        buf = (u32 *)malloc((size_t)lw * lh * 4u); sx = (u32 *)malloc(lw * 4u); sy = (u32 *)malloc(lh * 4u);
        for (x = 0; x < lw; x++) { u32 b, v = (x >> sh) << (2 * sh); for (b = 0; b < sh; b++) v |= ((x >> b) & 1u) << (2 * b); sx[x] = v; }
        for (y = 0; y < lh; y++) { u32 b, v = (y >> sh) << (2 * sh); for (b = 0; b < sh; b++) v |= ((y >> b) & 1u) << (2 * b + 1); sy[y] = v; }
        for (y = 0; y < lh; y++) for (x = 0; x < lw; x++) buf[sx[x] | sy[y]] = argb[y * lw + x];
        memcpy((uint8_t *)t->mem + level_offset(t, level), buf, (size_t)lw * lh * 4u);
        free(buf); free(sx); free(sy);
    } else {
        if (w > t->w) w = t->w;
        if (h > t->h) h = t->h;
        for (y = 0; y < h; y++) memcpy((uint8_t *)t->mem + y * t->pitch, argb + y * w, w * 4u);
    }
    rsxInvalidateTextureCache(ctx, GCM_INVALIDATE_TEXTURE);
    up_us += plat_ticks_us() - p0; ups++;
}

void gfx_tex_free(int id) {
    if (id <= 0 || id >= MAX_TEX || !tex[id].mem) return;
    if (pending) wait_label();
    rsxFree(tex[id].mem);
    memset(&tex[id], 0, sizeof tex[id]);
    if (cur.tex == id) cur.valid = 0;
}

/* ---- frame locks ------------------------------------------------------------------ */
void gfx_read(uint32_t *argb) {
    uint32_t y;
    if (aa_on) {                        /* the samples averaged into the plain target, then copied out */
        scale_rows(GCM_TRANSFER_LOCAL_TO_LOCAL, aa_off, aa_pitch, aa_sx, aa_sy, rt_off, pitch, 1, 1, tw, 0, th);
        rsxSetTransferImage(ctx, GCM_TRANSFER_LOCAL_TO_MAIN, img_off, pitch, 0, 0, rt_off, pitch, 0, 0, tw, th, 4);
        set_surface();
        scissor(sx0, sy0, sx1, sy1);
        wait_label();
        for (y = 0; y < th; y++) memcpy(argb + y * tw, (uint8_t *)img + y * pitch, tw * 4);
        return;
    }
    copy_rows(GCM_TRANSFER_LOCAL_TO_MAIN, img_off, t_off, 0, th);
    wait_label();
    for (y = 0; y < th; y++) memcpy(argb + y * tw, (uint8_t *)img + y * t_pitch, tw * 4);
}

void gfx_write_rows(const uint32_t *argb, uint32_t y0, uint32_t y1) {
    uint32_t y;
    if (y1 > th) y1 = th;
    if (y0 >= y1) return;
    if (pending) wait_label();          /* an earlier copy out of the image may still be queued */
    if (aa_on) {                        /* every sample of a pixel takes the written colour */
        for (y = y0; y < y1; y++) memcpy((uint8_t *)img + y * pitch, argb + (y - y0) * tw, tw * 4);
        scale_rows(GCM_TRANSFER_MAIN_TO_LOCAL, img_off, pitch, 1, 1, aa_off, aa_pitch, aa_sx, aa_sy, tw, y0, y1);
        set_surface();
        scissor(sx0, sy0, sx1, sy1);
        pending = 1;
        return;
    }
    for (y = y0; y < y1; y++) memcpy((uint8_t *)img + y * t_pitch, argb + (y - y0) * tw, tw * 4);
    copy_rows(GCM_TRANSFER_MAIN_TO_LOCAL, t_off, img_off, y0, y1 - y0);
    pending = 1;
}

void gfx_write(const uint32_t *argb) { gfx_write_rows(argb, 0, th); }
