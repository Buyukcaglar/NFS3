/* PS Vita graphics: the GXM renderer behind the native thrash driver (gfx.h), at the screen's own
 * 960x544.
 *
 * The game draws into a persistent render target in CDRAM (colour A8R8G8B8, which is the
 * 0xAARRGGBB words of gfx.h in memory order, plus an S8D24 depth buffer). gfx_present draws that
 * target as one textured quad into the next display buffer and queues the flip. Frame locks
 * (gfx_read / gfx_write_rows) end the open scene, wait for the GPU and move rows between the target
 * and the CPU directly; the next scene then loads the colour (GXM always does) and the depth (forced
 * load) back, so drawing goes on where it stopped.
 *
 * Drawing follows the PS3 renderer: one vertex program maps the pre-transformed vertices to clip
 * space with w = 1/rhw; one fragment program does the texture stage, specular and fog, with the
 * per-draw state as uniforms. GXM has no fixed-function alpha test, so a second fragment program
 * with a discard serves draws that use it. Blending and the colour mask are baked into the patched
 * fragment programs (made on first use).
 *
 * The programs are Cg, compiled by the system's shader compiler (libshacccg.suprx, which homebrew
 * users extract into ur0:data) on the first start and cached as GXP files in ux0:data/NFS3/shaders.
 * A build can carry those files instead (tools/vita/build_vita.py embeds the .gxp files of _work/vita/shaders),
 * so players do not need the compiler.
 *
 * Textures the driver made mipmaps for (GFX_TEX_AUTOMIP) keep their levels after each other, each
 * with its rows on 8-texel strides, and are filtered trilinearly when the game filters linearly
 * (GXM has no anisotropic filtering). Anti-aliasing (USER/port.txt antialias = 4): every render
 * target is 4x multisampled and its colour surfaces downscale on store, so the memory the CPU sees
 * (frame locks, the present quad's texture) keeps one texel a pixel; the depth buffers hold the samples.
 *
 * After each present the CPU waits for the GPU (sceGxmFinish), so per-frame memory (vertices,
 * replaced textures) is free again for the next frame. Textures being replaced while a frame still
 * uses them get new memory; the old block is freed after the wait. */
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include <sys/stat.h>

#include <psp2/display.h>
#include <psp2/gxm.h>
#include <psp2/common_dialog.h>
#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/shacccg.h>

#include "gfx.h"

int input_osk_running(void);             /* input_vita.c */
#include "plat.h"
#include "rt.h"

#define W 960
#define H 544
#define NDISP 3
#define VPOOL (24u * 1024u * 1024u)      /* vertices: two halves, one per frame in flight */
#define VHALF (VPOOL / 2u)
#define TEXPOOL (72u * 1024u * 1024u)    /* textures (CDRAM) */
#define MAX_TEX 4096
#define MAX_IDX 63000u                   /* 16-bit indices must stay below 64000; a multiple of 6 */
#define SHADER_DIR "ux0:data/NFS3/shaders"
#define USER_DIR "ux0:data/NFS3/USER/"

static SceGxmContext *ctx;
static SceGxmShaderPatcher *patcher;
static SceGxmRenderTarget *rtgt;
static void *disp_mem[NDISP];
static SceGxmColorSurface disp_surf[NDISP];
static SceGxmSyncObject *disp_sync[NDISP];
static int back, front;
static uint32_t *rt_mem;                 /* the game's render target, W x H words */
static SceGxmColorSurface rt_surf;
static SceGxmTexture rt_tex;
static SceGxmDepthStencilSurface ds_first, ds_cont, ds_none;
/* T2.V2 candidate: ds_first without the depth store. A race frame is one scene and nothing reads its
 * depth after the present, so storing it (4x: 8 MB a frame) is wasted. But a scene that is ended in
 * the middle of a frame (gpu_idle: a lock, a full vertex pool) needs its depth stored for the next
 * scene. The store can only be chosen when a scene begins, so: no store only after 8 frames in a row
 * without a split; a frame that splits after a scene without the store is counted (depth_lost, logged
 * as a resource event) and the following 8 frames store again. Default since 2026-12-04: byte-identical
 * deterministic-mode capture, no frame lost depth; the graphics A/B's OLD half (USER/ab) stores. */
static SceGxmDepthStencilSurface ds_nostore;
static uint32_t frames_unsplit, depth_lost, depth_skipped;
static int scene_nostore;
/* gfx_target: the surface drawn to, TW x TH. The render target above, or for a mode smaller than the
 * display (the 640x480 menus) a surface of its own (sm_*), which each present draws scaled into the
 * display buffer at (out_x, out_y, out_w, out_h) with bilinear filtering. */
static uint32_t TW = W, TH = H;
static int small;
static SceGxmRenderTarget *sm_rtgt;
static uint32_t *sm_mem, sm_w, sm_h;
static SceGxmColorSurface sm_surf;
static SceGxmTexture sm_tex;
static SceGxmDepthStencilSurface sm_first, sm_cont;
static void *dmem;
static float out_x, out_y, out_w, out_h;
static float view_w = W, view_h = H;     /* the size of the surface the open scene draws to */
static uint16_t *indices;
static uint8_t *vpool;
static uint32_t vpos;
static int scene_open, frame_split;
static uint32_t scenes;
static uint32_t draws_noat;              /* draws whose alpha test could not fail, drawn without it */                  /* scenes begun since the last stats line (more than 1 a frame: splits) */
/* Frames overlap: the GPU draws frame n while the game computes frame n+1. epoch is the frame being
 * built; done the last one the GPU has finished (each present's last scene writes its number to a
 * notification). A texture bound in a frame after done may still be read; vertex pool halves and
 * freed texture blocks come back when their frame is done. */
static uint32_t epoch = 1, done;
static SceGxmNotification note;
static uint32_t vbase;                   /* the pool half of this frame */

/* ---- GPU memory ---------------------------------------------------------------------- */
static void *gpu_alloc(SceKernelMemBlockType type, uint32_t size, int attr) {
    void *base = NULL;
    SceUID b;
    size = type == SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW ? (size + 0x3FFFFu) & ~0x3FFFFu : (size + 0xFFFu) & ~0xFFFu;
    b = sceKernelAllocMemBlock("nfs3_gpu", type, size, NULL);
    if (b < 0) { rt_log("gfx: no %s memory for %u KB (%08x)", type == SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW ? "CDRAM" : "LPDDR", size >> 10, (unsigned)b); return NULL; }
    sceKernelGetMemBlockBase(b, &base);
    if (attr && sceGxmMapMemory(base, size, (SceGxmMemoryAttribFlags)attr) < 0) { rt_log("gfx: memory not mapped for the GPU"); return NULL; }
    return base;
}

static void *usse_alloc(uint32_t size, unsigned *off, int frag) {
    void *base = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, size, 0);
    size = (size + 0xFFFu) & ~0xFFFu;
    if (!base) return NULL;
    if ((frag ? sceGxmMapFragmentUsseMemory(base, size, off) : sceGxmMapVertexUsseMemory(base, size, off)) < 0) return NULL;
    return base;
}

/* Textures: a first-fit allocator over one CDRAM block; blocks are kept sorted by offset. */
typedef struct { uint32_t off, size; int used; } Blk;
static uint8_t *tpool;
static Blk blk[MAX_TEX * 2 + 8];
static int nblk;

static uint32_t tp_alloc(uint32_t size) {
    int i;
    size = (size + 255u) & ~255u;
    for (i = 0; i < nblk; i++)
        if (!blk[i].used && blk[i].size >= size) {
            if (blk[i].size > size && nblk < (int)(sizeof blk / sizeof blk[0])) {
                memmove(&blk[i + 2], &blk[i + 1], sizeof(Blk) * (size_t)(nblk - i - 1));
                blk[i + 1].off = blk[i].off + size; blk[i + 1].size = blk[i].size - size; blk[i + 1].used = 0;
                blk[i].size = size;
                nblk++;
            }
            blk[i].used = 1;
            return blk[i].off;
        }
    return 0xFFFFFFFFu;
}

static void tp_free(uint32_t off) {
    int i;
    for (i = 0; i < nblk && blk[i].off != off; i++) {}
    if (i == nblk) return;
    blk[i].used = 0;
    if (i + 1 < nblk && !blk[i + 1].used) {
        blk[i].size += blk[i + 1].size;
        memmove(&blk[i + 1], &blk[i + 2], sizeof(Blk) * (size_t)(nblk - i - 2));
        nblk--;
    }
    if (i > 0 && !blk[i - 1].used) {
        blk[i - 1].size += blk[i].size;
        memmove(&blk[i], &blk[i + 1], sizeof(Blk) * (size_t)(nblk - i - 1));
        nblk--;
    }
}

typedef struct { uint32_t off, w, h, stride, used; SceGxmTexture t; int live; uint32_t amin, levels; } Tex;   /* amin: lowest alpha in it */
static SceGxmMultisampleMode msaa = SCE_GXM_MULTISAMPLE_NONE;
/* bytes of a texture's levels up to (not including) level n, rows on 8-texel strides */
static uint32_t tex_level_off(uint32_t w, uint32_t h, uint32_t n) {
    uint32_t l, o = 0;
    for (l = 0; l < n; l++) { o += ((w + 7u) & ~7u) * h * 4u; w = w > 1 ? w >> 1 : 1; h = h > 1 ? h >> 1 : 1; }
    return o;
}
static Tex tex[MAX_TEX];
static uint32_t white_off;
static SceGxmTexture white_tex;
static uint32_t deferred[MAX_TEX], deferred_ep[MAX_TEX];   /* texture blocks to free once their frame is done */
static int ndeferred;

static void free_done(void) {
    int i, k = 0;
    for (i = 0; i < ndeferred; i++)
        if (deferred_ep[i] <= done) tp_free(deferred[i]);
        else { deferred[k] = deferred[i]; deferred_ep[k++] = deferred_ep[i]; }
    ndeferred = k;
}
static void defer_free(uint32_t off) {
    if (ndeferred < MAX_TEX) { deferred[ndeferred] = off; deferred_ep[ndeferred++] = epoch; }
    else rt_resource("Vita: deferred texture frees full, a texture block is not returned to the pool", off, ndeferred);
}

/* ---- shaders ------------------------------------------------------------------------- */
static const char VP_SRC[] =
    "void main(float4 pos, float4 col, float4 spec, float2 uv, uniform float4 scale,\n"
    "  out float4 opos : POSITION, out float2 ouv : TEXCOORD0, out float4 ocol : TEXCOORD1, out float4 ospec : TEXCOORD2)\n"
    "{\n"
    "  float w = 1.0 / pos.w;\n"                          /* rhw <= 0 is replaced by 1 on the CPU */
    "  float z = clamp(pos.z, scale.z, scale.w);\n"       /* menus draw at exactly 0 and 1: keep them inside */
    "  opos = float4((pos.x * scale.x - 1.0) * w, (1.0 - pos.y * scale.y) * w, z * w, w);\n"
    "  ouv = uv;\n"
    "  ocol = col.zyxw;\n"                                /* bytes B, G, R, A of 0xAARRGGBB words */
    "  ospec = spec.zyxw;\n"                              /* specular rgb, fog factor */
    "}\n";

/* Half precision (measured on the Vita: a fifth less GPU time than float; the output is 8-bit, so
 * at most the last bit changes). op holds the (modulate, decal, add) weights, so the combine folds
 * to rgb = t * (op.x * c + op.y + op.z) + op.z * c; fl.y is 0 or 1, so the fog factor is
 * 1 + fl.y * (spec.a - 1). ATEST: at holds the reference 0..255 and pass-when less / equal / greater. */
static const char FP_SRC[] =
    "half4 main(half2 uv : TEXCOORD0, half4 col : TEXCOORD1, half4 spec : TEXCOORD2,\n"
    "  uniform sampler2D tex : TEXUNIT0, uniform half4 op, uniform half4 fl, uniform half4 fogcol, uniform half4 at) : COLOR\n"
    "{\n"
    "  half4 t = (half4)tex2D(tex, uv);\n"
    "  half3 rgb = t.rgb * (op.x * col.rgb + (op.y + op.z)) + op.z * col.rgb;\n"
    "  half a = t.a * (col.a + op.y * (1.0h - col.a));\n"
    "  half f = 1.0h + fl.y * (spec.a - 1.0h);\n"
    "  rgb = lerp(fogcol.rgb, rgb + spec.rgb * fl.x, f);\n"
    "  half4 r = saturate(half4(rgb, a));\n"
    "#ifdef ATEST\n"
    "  half d = floor(r.a * 255.0h + 0.5h) - at.x;\n"
    "  half keep = d < 0.0h ? at.y : (d > 0.0h ? at.w : at.z);\n"
    "  if (keep < 0.5h) discard;\n"
    "#endif\n"
    "  return r;\n"
    "}\n";


typedef struct { const char *name; const unsigned char *data; unsigned size; } GxpFile;
extern const GxpFile gxp_embedded[];     /* _work/vita/gxp_embed.c, made by the build */

static const char *g_src;
static SceShaccCgSourceFile g_file;
static SceShaccCgSourceFile *open_cb(const char *name, const SceShaccCgSourceLocation *from, const SceShaccCgCompileOptions *o, const char **err) {
    (void)from; (void)o; (void)err;
    g_file.fileName = name; g_file.text = g_src; g_file.size = (SceUInt32)strlen(g_src);
    return &g_file;
}
static void release_cb(const SceShaccCgSourceFile *f, const SceShaccCgCompileOptions *o) { (void)f; (void)o; }
static void *shacc_malloc(unsigned int n) { return malloc(n); }

static uint32_t shacc_size;              /* the compiler module's file size: its identity in the log */
static int shacc_load(void) {
    static int state;                    /* 0 not tried, 1 loaded, -1 missing */
    static const char *paths[] = {"ur0:data/libshacccg.suprx", "ur0:data/external/libshacccg.suprx"};
    unsigned i;
    if (state) return state > 0;
    state = -1;
    for (i = 0; i < sizeof paths / sizeof paths[0]; i++) {
        int st = 0;
        if (sceKernelLoadStartModule(paths[i], 0, NULL, 0, NULL, &st) >= 0) {
            struct stat fs;
            sceShaccCgSetDefaultAllocator(shacc_malloc, free);
            if (stat(paths[i], &fs) == 0) shacc_size = (uint32_t)fs.st_size;
            rt_log("gfx: shader compiler loaded from %s (%u bytes)", paths[i], (unsigned)shacc_size);
            state = 1;
            break;
        }
    }
    if (state < 0) rt_log("gfx: no shader compiler (libshacccg.suprx) and no compiled shaders");
    return state > 0;
}

/* The compile options are part of a program's identity: they go into its cache key (program below)
 * with the source and the macro, so changing one never picks up a GXP compiled with the other. */
#define SHACC_FX 1
#define SHACC_OPT 3
#define SHACC_FASTMATH 1
#define SHACC_FASTINT 1
#define SHACC_STR_(x) #x
#define SHACC_STR(x) SHACC_STR_(x)
#define SHACC_KEY "|shacccg fx" SHACC_STR(SHACC_FX) " O" SHACC_STR(SHACC_OPT) " fastmath" SHACC_STR(SHACC_FASTMATH) " fastint" SHACC_STR(SHACC_FASTINT)
static void *compile(const char *src, int frag, const char *macro, unsigned *size) {
    SceShaccCgCompileOptions o;
    SceShaccCgCallbackList cb;
    const SceShaccCgCompileOutput *r;
    void *out = NULL;
    int i;
    if (!shacc_load()) return NULL;
    g_src = src;
    sceShaccCgInitializeCompileOptions(&o);
    o.mainSourceFile = "nfs3.cg";
    o.targetProfile = frag ? SCE_SHACCCG_PROFILE_FP : SCE_SHACCCG_PROFILE_VP;
    o.entryFunctionName = "main";
    o.macroDefinitionCount = macro ? 1 : 0;
    o.macroDefinitions = macro ? &macro : NULL;
    o.locale = SCE_SHACCCG_ENGLISH;
    o.useFx = SHACC_FX;
    o.optimizationLevel = SHACC_OPT;
    o.useFastmath = SHACC_FASTMATH;
    o.useFastint = SHACC_FASTINT;
    o.warningLevel = 1;
    sceShaccCgInitializeCallbackList(&cb, SCE_SHACCCG_TRIVIAL);
    cb.openFile = open_cb;
    cb.releaseFile = release_cb;
    r = sceShaccCgCompileProgram(&o, &cb, 0);
    if (!r) { rt_log("gfx: shader compiler gave no result"); return NULL; }
    for (i = 0; i < r->diagnosticCount; i++)
        rt_log("gfx: shader %s line %u: %s", frag ? "fp" : "vp", r->diagnostics[i].location ? r->diagnostics[i].location->lineNumber : 0,
               r->diagnostics[i].message);
    if (r->programData && r->programSize) {
        out = malloc(r->programSize);
        memcpy(out, r->programData, r->programSize);
        *size = r->programSize;
    }
    sceShaccCgDestroyCompileOutput(r);
    return out;
}

/* a program by name: built in, cached from an earlier start, or compiled now (and cached) */
static const SceGxmProgram *program(const char *name, const char *src, int frag, const char *macro) {
    char path[256], file[64];
    uint32_t h = 2166136261u;
    const char *p;
    unsigned size = 0, i;
    void *data = NULL;
    FILE *f;
    for (p = src; *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
    for (p = macro ? macro : ""; *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
    for (p = SHACC_KEY; *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;     /* the compile options */
    snprintf(file, sizeof file, "%s-%08x.gxp", name, (unsigned)h);
    for (i = 0; gxp_embedded[i].name; i++)
        if (!strcmp(gxp_embedded[i].name, file)) { rt_log("gfx: %s built in (%u bytes)", file, gxp_embedded[i].size); return (const SceGxmProgram *)gxp_embedded[i].data; }
    {   /* a built-in program of this name with another key was made from other sources or options */
        size_t nl = strlen(name);
        for (i = 0; gxp_embedded[i].name; i++)
            if (!strncmp(gxp_embedded[i].name, name, nl) && gxp_embedded[i].name[nl] == '-')
                rt_log("gfx: built-in %s does not match this build's source and options (%s): not used", gxp_embedded[i].name, file);
    }
    snprintf(path, sizeof path, SHADER_DIR "/%s", file);
    if ((f = fopen(path, "rb")) != NULL) {
        fseek(f, 0, SEEK_END);
        size = (unsigned)ftell(f);
        fseek(f, 0, SEEK_SET);
        data = memalign(16, size);
        if (fread(data, 1, size, f) != size) { free(data); data = NULL; }
        fclose(f);
        if (data && sceGxmProgramCheck((const SceGxmProgram *)data) == 0) { rt_log("gfx: %s from the cache (%u bytes)", file, size); return (const SceGxmProgram *)data; }
        free(data);
        data = NULL;
    }
    data = compile(src, frag, macro, &size);
    if (!data) return NULL;
    if (sceGxmProgramCheck((const SceGxmProgram *)data) != 0) { rt_log("gfx: %s: not a valid program", file); return NULL; }
    mkdir(SHADER_DIR, 0777);
    if ((f = fopen(path, "wb")) != NULL) { fwrite(data, 1, size, f); fclose(f); }
    rt_log("gfx: %s compiled (%u bytes; options%s; compiler %u bytes) and cached", file, size, SHACC_KEY, (unsigned)shacc_size);
    return (const SceGxmProgram *)data;
}

/* fragment programs: [alpha test] */
static const SceGxmProgram *vp_gxp, *f_gxp[2];
static SceGxmShaderPatcherId vp_id, f_id[2];
static SceGxmVertexProgram *vprog;
static SceGxmFragmentProgram *fprogs[2][5][2];   /* [alpha test][blend: 0 off, else 1 + GFX_BLEND_*][colour mask] */
static const SceGxmProgramParameter *u_scale, *u_op[2], *u_fl[2], *u_fog[2], *u_at[2];

static SceGxmFragmentProgram *fprog(int atest, int blend, int mask) {
    SceGxmFragmentProgram **pp = &fprogs[atest][blend][mask];
    SceGxmBlendInfo bi;
    if (*pp) return *pp;
    memset(&bi, 0, sizeof bi);
    bi.colorMask = mask ? SCE_GXM_COLOR_MASK_ALL : SCE_GXM_COLOR_MASK_NONE;
    if (blend) {
        static const SceGxmBlendFactor SRC[4] = {SCE_GXM_BLEND_FACTOR_SRC_ALPHA, SCE_GXM_BLEND_FACTOR_SRC_ALPHA,
                                                 SCE_GXM_BLEND_FACTOR_ZERO, SCE_GXM_BLEND_FACTOR_DST_COLOR};
        static const SceGxmBlendFactor DST[4] = {SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, SCE_GXM_BLEND_FACTOR_ONE,
                                                 SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, SCE_GXM_BLEND_FACTOR_ZERO};
        bi.colorFunc = bi.alphaFunc = SCE_GXM_BLEND_FUNC_ADD;
        bi.colorSrc = bi.alphaSrc = SRC[(blend - 1) & 3];
        bi.colorDst = bi.alphaDst = DST[(blend - 1) & 3];
    } else {
        bi.colorFunc = bi.alphaFunc = SCE_GXM_BLEND_FUNC_NONE;
        bi.colorSrc = bi.alphaSrc = SCE_GXM_BLEND_FACTOR_ONE;
        bi.colorDst = bi.alphaDst = SCE_GXM_BLEND_FACTOR_ZERO;
    }
    if (sceGxmShaderPatcherCreateFragmentProgram(patcher, f_id[atest], SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4,
                                                 msaa, &bi, vp_gxp, pp) < 0) {
        rt_log("gfx: fragment program %d/%d/%d not made", atest, blend, mask);
        *pp = NULL;
    }
    return *pp;
}

/* ---- display --------------------------------------------------------------------------- */
/* The display queue calls disp_cb for each frame in order, once the GPU has finished drawing into its
 * buffer; the callback then waits for the vertical blank. Two things are measured here, on the queue's
 * own thread, and read by the game thread (one writer, one reader; an entry is complete before the count
 * that publishes it moves):
 *   the time the callback was entered: the frame was finished by then (no later; it can have been
 *   finished earlier and held behind the previous frame's vertical blank);
 *   the vertical blank count at which the frame went on screen (rt_flip_event: the display's cadence). */
typedef struct { void *addr; uint32_t id; } DispData;
#define CBQ 16u
static struct { uint32_t id; uint64_t us; } cb_q[CBQ];
static volatile uint32_t cb_w;
static void disp_cb(const void *data) {
    const DispData *d = (const DispData *)data;
    SceDisplayFrameBuf fb;
    uint32_t w = cb_w;
    cb_q[w % CBQ].id = d->id; cb_q[w % CBQ].us = plat_ticks_us();
    __sync_synchronize();
    cb_w = w + 1u;
    memset(&fb, 0, sizeof fb);
    fb.size = sizeof fb;
    fb.base = d->addr;
    fb.pitch = W;
    fb.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    fb.width = W;
    fb.height = H;
    sceDisplaySetFrameBuf(&fb, SCE_DISPLAY_SETBUF_NEXTFRAME);
    sceDisplayWaitVblankStart();
    rt_flip_event((uint32_t)sceDisplayGetVcount(), plat_ticks_us());
}

static void *patcher_host_alloc(void *user, SceSize n) { (void)user; return malloc(n); }
static void patcher_host_free(void *user, void *m) { (void)user; free(m); }

/* ---- scenes ------------------------------------------------------------------------------ */
static struct {
    int valid, fp_a, fp_b, fp_m, tex, linear, addr, dfunc, dwrite, light;
    SceGxmFragmentProgram *fp;
    /* T1.1 candidate (uniform reuse, see put): the uniform values now in the reserved default buffers */
    int vu_ok, fu_ok;
    SceGxmFragmentProgram *fu_fp;
    float vu[4], fu[16];
} cur;
static uint32_t uni_set, uni_kept;       /* uniform buffers reserved and written / kept, per log line */
static int vx0, vy0, vx1, vy1;           /* the game's viewport, as the renderer has it */
static int gvx0, gvy0, gvx1, gvy1;       /* the same as the game thread set it (gfx_viewport_note) */
static int clip_none;                    /* the viewport is empty: draw nothing */

static void region(int x0, int y0, int x1, int y1) {
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (int)view_w) x1 = (int)view_w;
    if (y1 > (int)view_h) y1 = (int)view_h;
    clip_none = x1 <= x0 || y1 <= y0;
    if (!clip_none) sceGxmSetRegionClip(ctx, SCE_GXM_REGION_CLIP_OUTSIDE, (unsigned)x0, (unsigned)y0, (unsigned)x1 - 1, (unsigned)y1 - 1);
}

static void scene_state(float w, float h) {
    view_w = w; view_h = h;
    sceGxmSetViewport(ctx, w * 0.5f, w * 0.5f, h * 0.5f, -h * 0.5f, 0.0f, 1.0f);
    sceGxmSetCullMode(ctx, SCE_GXM_CULL_NONE);
    sceGxmSetTwoSidedEnable(ctx, SCE_GXM_TWO_SIDED_DISABLED);
    sceGxmSetVertexProgram(ctx, vprog);
    memset(&cur, 0, sizeof cur);
}

static void begin_rt(void) {
    if (scene_open) return;
    scenes++;
    if (small) sceGxmBeginScene(ctx, 0, sm_rtgt, NULL, NULL, NULL, &sm_surf, frame_split ? &sm_cont : &sm_first);
    else {
        scene_nostore = !frame_split && !rt_ab_old && frames_unsplit >= 8;
        sceGxmBeginScene(ctx, 0, rtgt, NULL, NULL, NULL, &rt_surf, frame_split ? &ds_cont : scene_nostore ? &ds_nostore : &ds_first);
        if (scene_nostore) depth_skipped++;
    }
    scene_open = 1;
    scene_state((float)TW, (float)TH);
    region(vx0, vy0, vx1, vy1);
}

static void gpu_idle(void) {             /* end the open scene and wait for all GPU work */
    if (scene_open) {
        sceGxmEndScene(ctx, NULL, NULL); scene_open = 0; frame_split = 1;
        if (scene_nostore) { depth_lost++; rt_resource("Vita: a frame split after a scene that did not store its depth (A/B candidate)", depth_lost, 0); }
        scene_nostore = 0;
    }
    frames_unsplit = 0;
    sceGxmFinish(ctx);
    done = epoch;
    epoch++;                             /* what is bound from here on is newer than done */
    vpos = 0;
    free_done();
}

static void *vtx(uint32_t bytes) {
    void *p;
    if (vpos + bytes > VHALF) { gpu_idle(); begin_rt(); }
    p = vpool + vbase + vpos;
    vpos = (vpos + bytes + 15u) & ~15u;
    return p;
}

/* ---- set-up --------------------------------------------------------------------------- */
static uint32_t frames, draws, frames_t0, present_ms;
static uint64_t wait_us;                 /* presenting time spent waiting for the GPU */

/* GPU time after hand-over. Every presented frame has an id (pres_id, one per present; the epoch
 * counter is not one: gpu_idle advances it inside a frame) and the time its last scene was handed to
 * the GPU. When it was finished comes from one of two sources:
 *   the display queue (always, free): the entry of the frame's display callback, an upper bound;
 *   the GPU probe (USER/gpuprobe, kept until removed): a low-priority thread that polls the frame
 *   notification every 200 us and stamps each change. Finer, but it wakes 5,000 times a second, so it
 *   is a measuring aid and not part of normal play.
 * Either way the figure is "hand-over (or the previous frame's completion, when later) to completion":
 * the fragment work, the bulk of it on this tile-based GPU. Vertex work the GPU did during the frame is
 * not in it, so it is not the whole GPU time. Frames whose completion was not observed are counted. */
#define PROBE 16u
static struct { uint32_t epoch; uint64_t sub; } pres[PROBE];   /* by pres_id % PROBE */
static uint32_t pres_id = 1, gpu_next = 1;                    /* next id to present; next id to account */
static uint64_t gpu_prev_done;
static uint64_t probe_done[PROBE];      /* by epoch % PROBE; an entry is written before probe_seen reaches it */
static volatile uint32_t probe_seen;
static int probe_on;
static uint64_t gpu_us; static uint32_t gpu_n, gpu_missed, cb_r;
static uint64_t cb_done[PROBE];          /* by pres_id % PROBE: the display callback's entry */
static uint32_t cb_done_id[PROBE];
static int probe_loop(SceSize args, void *argp) {
    (void)args; (void)argp;
    for (;;) {
        uint32_t v = *note.address, s = probe_seen;
        if (s != v) {
            uint64_t now = plat_ticks_us();
            while (s != v) { s++; probe_done[s % PROBE] = now; }
            __sync_synchronize();
            probe_seen = v;
        }
        sceKernelDelayThread(200);
    }
    return 0;
}
/* the frames finished since last time (game thread, once a present) */
static void gpu_account(void) {
    uint32_t w = cb_w, seen = probe_seen;
    if (w - cb_r > CBQ) cb_r = w - CBQ;             /* overrun: the older entries are gone (their frames count as missed) */
    for (; cb_r != w; cb_r++) {
        uint32_t id = cb_q[cb_r % CBQ].id;
        cb_done[id % PROBE] = cb_q[cb_r % CBQ].us; cb_done_id[id % PROBE] = id;
    }
    while (gpu_next < pres_id) {
        uint32_t f = gpu_next, ep = pres[f % PROBE].epoch;
        uint64_t start = pres[f % PROBE].sub, end;
        if (pres_id - f >= PROBE) { gpu_missed++; gpu_next++; gpu_prev_done = 0; continue; }   /* its entry was reused */
        if (probe_on) {
            if ((int32_t)(seen - ep) < 0) break;    /* not finished yet */
            if (seen - ep >= PROBE) { gpu_missed++; gpu_next++; gpu_prev_done = 0; continue; }
            end = probe_done[ep % PROBE];
        } else {
            if (cb_done_id[f % PROBE] != f) {
                if (cb_r && (int32_t)(cb_q[(cb_r - 1u) % CBQ].id - f) > 0) { gpu_missed++; gpu_next++; gpu_prev_done = 0; continue; }
                break;                              /* its callback has not run yet */
            }
            end = cb_done[f % PROBE];
        }
        if (gpu_prev_done > start) start = gpu_prev_done;
        gpu_prev_done = end;
        if (end > start && end - start < 500000u) { gpu_us += end - start; gpu_n++; rt_frame_gpu(pres_id - 1u - f, end - start); }
        gpu_next++;
    }
}
static int draw_time_off;                /* USER/nodrawtime: see gfx_draw */
static uint64_t draw_us, up_us, draw_all;    /* draw_all: gfx_draw's time since start (per-frame records) */
static uint32_t ups;
static void self_test(void);

void gfx_open(uint32_t *width, uint32_t *height) {
    SceGxmInitializeParams ip;
    SceGxmContextParams cp;
    SceGxmShaderPatcherParams pp;
    SceGxmRenderTargetParams rp;
    unsigned off_c, off_v, off_f;
    int i, r;
    *width = W;
    *height = H;
    memset(&ip, 0, sizeof ip);
    ip.displayQueueMaxPendingCount = NDISP - 1;
    ip.displayQueueCallback = disp_cb;
    ip.displayQueueCallbackDataSize = sizeof(DispData);
    ip.parameterBufferSize = SCE_GXM_DEFAULT_PARAMETER_BUFFER_SIZE;
    if ((r = sceGxmInitialize(&ip)) < 0) { rt_log("gfx: sceGxmInitialize failed (%08x)", (unsigned)r); return; }

    memset(&cp, 0, sizeof cp);
    cp.hostMem = malloc(SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE);
    cp.hostMemSize = SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE;
    cp.vdmRingBufferMem = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, SCE_GXM_DEFAULT_VDM_RING_BUFFER_SIZE, SCE_GXM_MEMORY_ATTRIB_READ);
    cp.vdmRingBufferMemSize = SCE_GXM_DEFAULT_VDM_RING_BUFFER_SIZE;
    cp.vertexRingBufferMem = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, 4 * SCE_GXM_DEFAULT_VERTEX_RING_BUFFER_SIZE, SCE_GXM_MEMORY_ATTRIB_READ);
    cp.vertexRingBufferMemSize = 4 * SCE_GXM_DEFAULT_VERTEX_RING_BUFFER_SIZE;
    cp.fragmentRingBufferMem = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, 4 * SCE_GXM_DEFAULT_FRAGMENT_RING_BUFFER_SIZE, SCE_GXM_MEMORY_ATTRIB_READ);
    cp.fragmentRingBufferMemSize = 4 * SCE_GXM_DEFAULT_FRAGMENT_RING_BUFFER_SIZE;
    cp.fragmentUsseRingBufferMem = usse_alloc(SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE, &off_c, 1);
    cp.fragmentUsseRingBufferMemSize = SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE;
    cp.fragmentUsseRingBufferOffset = off_c;
    if ((r = sceGxmCreateContext(&cp, &ctx)) < 0) { rt_log("gfx: no GXM context (%08x)", (unsigned)r); return; }

    if (rt_cfg_int("antialias", 4) >= 2) msaa = SCE_GXM_MULTISAMPLE_4X;
    rt_log("gfx: anti-aliasing %dx", msaa == SCE_GXM_MULTISAMPLE_4X ? 4 : 1);
    rt_log("quality: display %ux%u; antialias requested %d, effective %dx; mipmaps %d (trilinear); anisotropy not available on this GPU",
           W, H, rt_cfg_int("antialias", 4), msaa == SCE_GXM_MULTISAMPLE_4X ? 4 : 1, rt_cfg_int("mipmaps", 1));
    memset(&rp, 0, sizeof rp);
    rp.width = W; rp.height = H; rp.scenesPerFrame = 4;
    rp.multisampleMode = msaa;
    rp.driverMemBlock = -1;
    if ((r = sceGxmCreateRenderTarget(&rp, &rtgt)) < 0) { rt_log("gfx: no render target (%08x)", (unsigned)r); return; }

    for (i = 0; i < NDISP; i++) {
        disp_mem[i] = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, W * H * 4, SCE_GXM_MEMORY_ATTRIB_RW);
        memset(disp_mem[i], 0, W * H * 4);
        sceGxmColorSurfaceInit(&disp_surf[i], SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR,
                               msaa ? SCE_GXM_COLOR_SURFACE_SCALE_MSAA_DOWNSCALE : SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                               SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, W, H, W, disp_mem[i]);
        sceGxmSyncObjectCreate(&disp_sync[i]);
    }
    rt_mem = (uint32_t *)gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, W * H * 4, SCE_GXM_MEMORY_ATTRIB_RW);
    memset(rt_mem, 0, W * H * 4);
    sceGxmColorSurfaceInit(&rt_surf, SCE_GXM_COLOR_FORMAT_A8R8G8B8, SCE_GXM_COLOR_SURFACE_LINEAR,
                           msaa ? SCE_GXM_COLOR_SURFACE_SCALE_MSAA_DOWNSCALE : SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                           SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, W, H, W, rt_mem);
    sceGxmTextureInitLinear(&rt_tex, rt_mem, SCE_GXM_TEXTURE_FORMAT_A8R8G8B8, W, H, 0);
    sceGxmTextureSetMinFilter(&rt_tex, SCE_GXM_TEXTURE_FILTER_POINT);
    sceGxmTextureSetMagFilter(&rt_tex, SCE_GXM_TEXTURE_FILTER_POINT);
    /* 4x: two samples across and two down per pixel */
    dmem = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, W * H * 4 * (msaa ? 4 : 1), SCE_GXM_MEMORY_ATTRIB_RW);
    sceGxmDepthStencilSurfaceInit(&ds_first, SCE_GXM_DEPTH_STENCIL_FORMAT_S8D24, SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, W * (msaa ? 2 : 1), dmem, NULL);
    sceGxmDepthStencilSurfaceSetBackgroundDepth(&ds_first, 1.0f);
    ds_cont = ds_none = ds_first;
    /* the frame's first scene starts from a cleared depth buffer; later ones (after a frame lock)
       load it back. Each stores it, as a later scene of the same frame may need it. */
    sceGxmDepthStencilSurfaceSetForceStoreMode(&ds_first, SCE_GXM_DEPTH_STENCIL_FORCE_STORE_ENABLED);
    sceGxmDepthStencilSurfaceSetForceStoreMode(&ds_cont, SCE_GXM_DEPTH_STENCIL_FORCE_STORE_ENABLED);
    sceGxmDepthStencilSurfaceSetForceLoadMode(&ds_cont, SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_ENABLED);
    ds_nostore = ds_first;
    sceGxmDepthStencilSurfaceSetForceStoreMode(&ds_nostore, SCE_GXM_DEPTH_STENCIL_FORCE_STORE_DISABLED);

    indices = (uint16_t *)gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, MAX_IDX * 2, SCE_GXM_MEMORY_ATTRIB_READ);
    for (i = 0; i < (int)MAX_IDX; i++) indices[i] = (uint16_t)i;
    vpool = (uint8_t *)gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, VPOOL, SCE_GXM_MEMORY_ATTRIB_READ);
    note.address = sceGxmGetNotificationRegion();
    note.value = 0;
    *note.address = 0;
    {   /* the polling GPU probe only when asked for (USER/gpuprobe): see gpu_account */
        struct stat pst;
        if (stat(USER_DIR "gpuprobe", &pst) == 0) {
            SceUID t = sceKernelCreateThread("nfs3_gpuprobe", probe_loop, 0x10000100 + 30, 0x1000, 0, SCE_KERNEL_CPU_MASK_USER_1, NULL);
            if (t >= 0 && sceKernelStartThread(t, 0, NULL) >= 0) probe_on = 1;
        }
        draw_time_off = stat(USER_DIR "nodrawtime", &pst) == 0;
        if (draw_time_off) rt_log("gfx: per-draw timing off (USER/nodrawtime)");
        rt_log("gfx: GPU completion times from %s", probe_on ? "the polling probe (USER/gpuprobe: 200 us)" : "the display queue (no polling)");
    }
    tpool = (uint8_t *)gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, TEXPOOL, SCE_GXM_MEMORY_ATTRIB_READ);
    nblk = 1; blk[0].off = 0; blk[0].size = TEXPOOL; blk[0].used = 0;
    white_off = tp_alloc(8 * 4);
    memset(tpool + white_off, 0xFF, 8 * 4);
    sceGxmTextureInitLinear(&white_tex, tpool + white_off, SCE_GXM_TEXTURE_FORMAT_A8R8G8B8, 1, 1, 0);

    memset(&pp, 0, sizeof pp);
    pp.hostAllocCallback = patcher_host_alloc;
    pp.hostFreeCallback = patcher_host_free;
    pp.bufferMemSize = 64 * 1024;
    pp.bufferMem = gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, pp.bufferMemSize, SCE_GXM_MEMORY_ATTRIB_RW);
    pp.vertexUsseMemSize = 64 * 1024;
    pp.vertexUsseMem = usse_alloc(pp.vertexUsseMemSize, &off_v, 0);
    pp.vertexUsseOffset = off_v;
    pp.fragmentUsseMemSize = 64 * 1024;
    pp.fragmentUsseMem = usse_alloc(pp.fragmentUsseMemSize, &off_f, 1);
    pp.fragmentUsseOffset = off_f;
    if ((r = sceGxmShaderPatcherCreate(&pp, &patcher)) < 0) { rt_log("gfx: no shader patcher (%08x)", (unsigned)r); return; }

    vp_gxp = program("vp", VP_SRC, 0, NULL);
    f_gxp[0] = program("fp", FP_SRC, 1, NULL);
    f_gxp[1] = program("fpa", FP_SRC, 1, "ATEST");
    if (!vp_gxp || !f_gxp[0] || !f_gxp[1]) { rt_log("gfx: shaders missing: nothing will be drawn"); ctx = NULL; return; }
    sceGxmShaderPatcherRegisterProgram(patcher, vp_gxp, &vp_id);
    for (i = 0; i < 2; i++) sceGxmShaderPatcherRegisterProgram(patcher, f_gxp[i], &f_id[i]);
    {
        static const char *names[4] = {"pos", "col", "spec", "uv"};
        static const uint8_t fmt[4] = {SCE_GXM_ATTRIBUTE_FORMAT_F32, SCE_GXM_ATTRIBUTE_FORMAT_U8N, SCE_GXM_ATTRIBUTE_FORMAT_U8N, SCE_GXM_ATTRIBUTE_FORMAT_F32};
        static const uint8_t cnt[4] = {4, 4, 4, 2};
        static const uint16_t ofs[4] = {0, 16, 20, 24};
        SceGxmVertexAttribute a[4];
        SceGxmVertexStream s;
        for (i = 0; i < 4; i++) {
            const SceGxmProgramParameter *p = sceGxmProgramFindParameterByName(vp_gxp, names[i]);
            a[i].streamIndex = 0; a[i].offset = ofs[i]; a[i].format = fmt[i]; a[i].componentCount = cnt[i];
            a[i].regIndex = p ? (uint16_t)sceGxmProgramParameterGetResourceIndex(p) : 0;
            if (!p) rt_log("gfx: vertex input %s missing", names[i]);
        }
        s.stride = sizeof(GfxVertex);
        s.indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT;
        if ((r = sceGxmShaderPatcherCreateVertexProgram(patcher, vp_id, a, 4, &s, 1, &vprog)) < 0) {
            rt_log("gfx: vertex program not made (%08x)", (unsigned)r); ctx = NULL; return;
        }
    }
    u_scale = sceGxmProgramFindParameterByName(vp_gxp, "scale");
    for (i = 0; i < 2; i++) {
        const SceGxmProgram *g = f_gxp[i];
        u_op[i] = sceGxmProgramFindParameterByName(g, "op");
        u_fl[i] = sceGxmProgramFindParameterByName(g, "fl");
        u_fog[i] = sceGxmProgramFindParameterByName(g, "fogcol");
        u_at[i] = i ? sceGxmProgramFindParameterByName(g, "at") : NULL;
    }

    vx0 = vy0 = 0; vx1 = W; vy1 = H;
    back = 1; front = 0;
    self_test();
    rt_log("gfx: GXM display %ux%u, textures %u MB, vertices %u MB", W, H, TEXPOOL >> 20, VPOOL >> 20);
}

void gfx_close(void) {}
int gfx_stop(uint32_t ms) { (void)ms; return 1; }

/* ---- drawing --------------------------------------------------------------------------- */
static const SceGxmDepthFunc DFUNC[8] = {
    SCE_GXM_DEPTH_FUNC_NEVER, SCE_GXM_DEPTH_FUNC_LESS, SCE_GXM_DEPTH_FUNC_EQUAL, SCE_GXM_DEPTH_FUNC_LESS_EQUAL,
    SCE_GXM_DEPTH_FUNC_GREATER, SCE_GXM_DEPTH_FUNC_NOT_EQUAL, SCE_GXM_DEPTH_FUNC_GREATER_EQUAL, SCE_GXM_DEPTH_FUNC_ALWAYS};

static void put(int atest, int blend, int mask, int id, const GfxState *s, int dfunc, int dwrite, const float *op, float zmax,
                SceGxmPrimitiveType prim, const void *verts, uint32_t n) {
    int pi = atest;
    SceGxmFragmentProgram *fp = fprog(pi, blend, mask);
    void *ub;
    float sc[4] = {2.0f / view_w, 2.0f / view_h, 0.0001f, zmax};
    float fl[4], fog[4], at[4];
    uint32_t i;
    if (!fp) return;
    if (cur.fp != fp) { sceGxmSetFragmentProgram(ctx, fp); cur.fp = fp; }
    if (!cur.valid || cur.dfunc != dfunc) sceGxmSetFrontDepthFunc(ctx, DFUNC[dfunc & 7]);
    if (!cur.valid || cur.dwrite != dwrite) sceGxmSetFrontDepthWriteEnable(ctx, dwrite ? SCE_GXM_DEPTH_WRITE_ENABLED : SCE_GXM_DEPTH_WRITE_DISABLED);
    {   /* the game's lights on surfaces: a depth offset towards the viewer (gfx.h) */
        int light = s && gfx_light_pass(s);
        if (!cur.valid || cur.light != light) { sceGxmSetFrontDepthBias(ctx, light ? -GFX_LIGHT_DEPTH_SLOPE : 0, light ? -GFX_LIGHT_DEPTH_OFFSET : 0); cur.light = light; }
    }
    {
        int linear;
        linear = id && s->linear;
        int addr = id <= 0 ? 0 : s->address == GFX_ADDR_WRAP ? 1 : s->address == GFX_ADDR_MIRROR ? 2 : 0;
        if (!cur.valid || cur.tex != id || cur.linear != linear || cur.addr != addr) {
            SceGxmTexture t = id > 0 ? tex[id].t : id < 0 ? (small ? sm_tex : rt_tex) : white_tex;   /* -1: the surface drawn to */
            SceGxmTextureAddrMode am = addr == 1 ? SCE_GXM_TEXTURE_ADDR_REPEAT : addr == 2 ? SCE_GXM_TEXTURE_ADDR_MIRROR : SCE_GXM_TEXTURE_ADDR_CLAMP;
            sceGxmTextureSetMinFilter(&t, linear ? SCE_GXM_TEXTURE_FILTER_LINEAR : SCE_GXM_TEXTURE_FILTER_POINT);
            sceGxmTextureSetMagFilter(&t, linear ? SCE_GXM_TEXTURE_FILTER_LINEAR : SCE_GXM_TEXTURE_FILTER_POINT);
            if (id > 0 && tex[id].levels > 1)   /* trilinear when linear; point keeps level 0's look up close */
                sceGxmTextureSetMipFilter(&t, linear ? SCE_GXM_TEXTURE_MIP_FILTER_ENABLED : SCE_GXM_TEXTURE_MIP_FILTER_DISABLED);
            sceGxmTextureSetUAddrMode(&t, am);
            sceGxmTextureSetVAddrMode(&t, am);
            sceGxmSetFragmentTexture(ctx, 0, &t);
            cur.tex = id; cur.linear = linear; cur.addr = addr;
        }
        if (id > 0) tex[id].used = epoch;
    }
    cur.dfunc = dfunc; cur.dwrite = dwrite; cur.valid = 1;
    /* Uniforms. Every draw used to reserve both default uniform buffers and write them again, though
     * runs of draws share the same values (the scale only changes with the viewport; operator, flags,
     * fog and alpha test change with the material). T1.1 candidate: keep the reserved buffers while
     * the values and the fragment program are the same; a scene start (scene_state) forgets them.
     * Default since 2026-12-04 (byte-identical deterministic-mode capture on the Vita); off in the
     * graphics A/B's OLD half (USER/ab), for measuring. */
    {
        int reuse = !rt_ab_old;
        float key[16];
        fl[0] = s && s->specular ? 1.0f : 0.0f; fl[1] = s && s->fog ? 1.0f : 0.0f; fl[2] = fl[3] = 0;
        if (s) { fog[0] = ((s->fog_color >> 16) & 255) / 255.0f; fog[1] = ((s->fog_color >> 8) & 255) / 255.0f; fog[2] = (s->fog_color & 255) / 255.0f; }
        else fog[0] = fog[1] = fog[2] = 0;
        fog[3] = 1;
        at[0] = at[1] = at[2] = at[3] = 0;
        if (atest && u_at[pi]) {
            unsigned f = s->alpha_func & 7u;
            at[0] = (float)s->alpha_ref; at[1] = (f & 1) ? 1.0f : 0.0f; at[2] = (f & 2) ? 1.0f : 0.0f; at[3] = (f & 4) ? 1.0f : 0.0f;
        }
        memcpy(key, op, 16); memcpy(key + 4, fl, 16); memcpy(key + 8, fog, 16); memcpy(key + 12, at, 16);
        if (reuse && cur.vu_ok && !memcmp(cur.vu, sc, 16)) uni_kept++;
        else {
            sceGxmReserveVertexDefaultUniformBuffer(ctx, &ub);
            sceGxmSetUniformDataF(ub, u_scale, 0, 4, sc);
            memcpy(cur.vu, sc, 16); cur.vu_ok = 1; uni_set++;
        }
        if (reuse && cur.fu_ok && cur.fu_fp == fp && !memcmp(cur.fu, key, 64)) uni_kept++;
        else {
            sceGxmReserveFragmentDefaultUniformBuffer(ctx, &ub);
            if (u_op[pi]) sceGxmSetUniformDataF(ub, u_op[pi], 0, 4, op);
            if (u_fl[pi]) sceGxmSetUniformDataF(ub, u_fl[pi], 0, 4, fl);
            if (u_fog[pi]) sceGxmSetUniformDataF(ub, u_fog[pi], 0, 4, fog);
            if (atest && u_at[pi]) sceGxmSetUniformDataF(ub, u_at[pi], 0, 4, at);
            memcpy(cur.fu, key, 64); cur.fu_fp = fp; cur.fu_ok = 1; uni_set++;
        }
    }
    for (i = 0; i < n; i += MAX_IDX) {
        uint32_t k = n - i < MAX_IDX ? n - i : MAX_IDX;
        sceGxmSetVertexStream(ctx, 0, (const GfxVertex *)verts + i);
        sceGxmDraw(ctx, prim, SCE_GXM_INDEX_FORMAT_U16, indices, k);
    }
}

static const float OPS[5][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {2, 0, 0, 0}, {4, 0, 0, 0}};

/* ---- guard-band clip --------------------------------------------------------------------
 * The game sends pre-transformed triangles that may reach far outside the screen (the road
 * under the car, everything in the small rear-view mirror) and relies on the rasteriser's
 * guard band. GXM drops such triangles instead (sky showed through the road on the Vita), so
 * triangles that leave the viewport by more than GUARD pixels are cut to it on the CPU first.
 * Attributes are interpolated perspective-correctly (through rhw), z linearly in screen space. */
#define GUARD 64.0f
static int guard_off;                    /* the start-up probe measures the GPU without the clip */
static GfxVertex *cbuf;
static uint32_t ccap;

static uint32_t mixc(uint32_t a, uint32_t b, float wa, float wb) {
    uint32_t r = 0;
    int s;
    for (s = 0; s < 32; s += 8) {
        float c = ((a >> s) & 255) * wa + ((b >> s) & 255) * wb + 0.5f;
        r |= (uint32_t)(c < 0 ? 0 : c > 255 ? 255 : (int)c) << s;
    }
    return r;
}

static GfxVertex lerpv(const GfxVertex *a, const GfxVertex *b, float t) {
    GfxVertex r;
    float wa = 1.0f - t, wb = t;
    r.x = a->x + (b->x - a->x) * t;
    r.y = a->y + (b->y - a->y) * t;
    r.z = a->z + (b->z - a->z) * t;
    r.rhw = a->rhw + (b->rhw - a->rhw) * t;
    if (a->rhw > 0.0f && b->rhw > 0.0f) { wa = wa * a->rhw / r.rhw; wb = wb * b->rhw / r.rhw; }
    r.u = a->u * wa + b->u * wb;
    r.v = a->v * wa + b->v * wb;
    r.color = mixc(a->color, b->color, wa, wb);
    r.spec = mixc(a->spec, b->spec, wa, wb);
    return r;
}

/* Clips the polygon p (k vertices) against one edge: keep where sign * (coord - lim) <= 0. */
static int clip_edge(GfxVertex *out, const GfxVertex *p, int k, int axis, float lim, float sign) {
    int i, m = 0;
    for (i = 0; i < k; i++) {
        const GfxVertex *a = &p[i], *b = &p[(i + 1) % k];
        float da = sign * ((axis ? a->y : a->x) - lim), db = sign * ((axis ? b->y : b->x) - lim);
        if (da <= 0) out[m++] = *a;
        if ((da <= 0) != (db <= 0)) out[m++] = lerpv(a, b, da / (da - db));
    }
    return m;
}

/* Returns the triangle list to draw: v itself when nothing leaves the guard band. */
static const GfxVertex *guard_clip(const GfxVertex *v, uint32_t *n) {
    float x0 = vx0 - GUARD, y0 = vy0 - GUARD, x1 = vx1 + GUARD, y1 = vy1 + GUARD;
    uint32_t i, j, m = 0;
    if (guard_off) return v;             /* the GPU keeps such triangles (start-up probe): nothing to look for */
    for (i = 0; i < *n; i++)
        if (v[i].x < x0 || v[i].x > x1 || v[i].y < y0 || v[i].y > y1) break;
    if (i == *n) return v;
    if (ccap < *n * 5) {                 /* a triangle cut by four edges is a heptagon: 5 triangles */
        free(cbuf);
        ccap = *n * 5 < 4096 ? 4096 : *n * 5;
        cbuf = (GfxVertex *)malloc(ccap * sizeof(GfxVertex));
        if (!cbuf) { ccap = 0; rt_resource("Vita: no memory for the guard-band clip, triangles sent unclipped", *n, 0); return v; }
    }
    for (i = 0; i < *n; i += 3) {
        GfxVertex pa[8], pb[8];
        int k = 3;
        const GfxVertex *t = &v[i];
        if (t[0].x >= x0 && t[0].x <= x1 && t[0].y >= y0 && t[0].y <= y1 &&
            t[1].x >= x0 && t[1].x <= x1 && t[1].y >= y0 && t[1].y <= y1 &&
            t[2].x >= x0 && t[2].x <= x1 && t[2].y >= y0 && t[2].y <= y1) {
            cbuf[m++] = t[0]; cbuf[m++] = t[1]; cbuf[m++] = t[2];
            continue;
        }
        if ((t[0].x < x0 && t[1].x < x0 && t[2].x < x0) || (t[0].x > x1 && t[1].x > x1 && t[2].x > x1) ||
            (t[0].y < y0 && t[1].y < y0 && t[2].y < y0) || (t[0].y > y1 && t[1].y > y1 && t[2].y > y1))
            continue;                    /* wholly outside */
        pa[0] = t[0]; pa[1] = t[1]; pa[2] = t[2];
        k = clip_edge(pb, pa, k, 0, x0, -1.0f);
        k = clip_edge(pa, pb, k, 0, x1, 1.0f);
        k = clip_edge(pb, pa, k, 1, y0, -1.0f);
        k = clip_edge(pa, pb, k, 1, y1, 1.0f);
        for (j = 1; k >= 3 && j + 1 < (uint32_t)k; j++) {
            cbuf[m++] = pa[0]; cbuf[m++] = pa[j]; cbuf[m++] = pa[j + 1];
        }
    }
    *n = m;
    return cbuf;
}

GfxVertex *gfx_vertex_space(uint32_t n) { (void)n; return NULL; }   /* gfx.h: draws are copied */
void gfx_vertex_touch(GfxVertex *v, uint32_t n) { (void)v; (void)n; }

/* T1.2: gfx_draw reads the clock twice a draw (several hundred draws a frame) for the "drawing" and
 * submission figures. USER/nodrawtime (kept until removed) leaves the two reads out, to measure what
 * they cost; the submission column of the records is then 0. */
void gfx_draw(const GfxState *s, int prim, const GfxVertex *v, uint32_t n) {
    uint64_t p0 = draw_time_off ? 0 : plat_ticks_us();
    int id = s->tex > 0 && s->tex < MAX_TEX && tex[s->tex].live ? s->tex : 0;
    const float *op = OPS[id && s->texop < 5 ? s->texop : 0];
    GfxVertex *q;
    uint32_t i;
    float mx = 0.0f, k;
    uint32_t vmin = 255;
    int atest;
    if (!ctx || !n) return;
    if (n * sizeof(GfxVertex) > VHALF) { rt_resource("Vita: a draw larger than the vertex pool half was not drawn", n, VHALF / sizeof(GfxVertex)); return; }
    if (prim == GFX_TRIS) n -= n % 3;
    else if (prim == GFX_LINES) n &= ~1u;
    if (!n) return;
    if (prim == GFX_TRIS) {
        v = guard_clip(v, &n);
        if (!n) return;
        if (n * sizeof(GfxVertex) > VHALF) { rt_resource("Vita: a clipped draw larger than the vertex pool half was not drawn", n, VHALF / sizeof(GfxVertex)); return; }
    }
    begin_rt();
    if (clip_none) return;
    q = (GfxVertex *)vtx(n * (uint32_t)sizeof(GfxVertex));
    /* 2D comes with rhw = 0: draw it with w = 1. Scaling every rhw of a draw by the same factor does
       not change perspective-correct interpolation, and keeps w in a range the GPU handles (the menu
       backdrop comes with rhw = 1/65536). The factor is a power of two, so the scaling is exact and a
       vertex gets the same depth in every draw (the car screens draw reflections over the body as
       their own draw with depth test less-or-equal; with 1/max they failed on rounding at random
       pixels). Done while copying: the pool is uncached memory. */
    for (i = 0; i < n; i++) { if (v[i].rhw > mx) mx = v[i].rhw; if ((v[i].color >> 24) < vmin) vmin = v[i].color >> 24; }
    k = 1.0f;
    if (mx > 0.0f) { int e; frexpf(mx, &e); k = ldexpf(1.0f, -e); }   /* mx = m * 2^e, m in [0.5, 1) */
    for (i = 0; i < n; i++) {
        GfxVertex t = v[i];
        t.rhw = t.rhw > 0.0f ? t.rhw * k : 1.0f;
        q[i] = t;
    }
    /* The race draws everything with alpha test "greater than 16" and blending, and a shader that may
     * discard keeps this GPU from skipping hidden pixels (the test cost a third of its time). Where
     * no pixel can fail, the test goes: the fragment alpha is texture alpha times vertex alpha (the
     * texture's alone for decal; vertex alpha alone untextured), filtering stays between texel
     * values, and a margin of 1.5 covers rounding. The picture is the same. */
    atest = s->alpha_test != 0 && s->alpha_func != GFX_CMP_ALWAYS;
    if (atest && s->alpha_func == GFX_CMP_GREATER) {
        uint32_t ta = id ? tex[id].amin : 255;
        if (id && s->texop == GFX_TEX_DECAL) vmin = 255;
        if (ta * vmin >= ((uint32_t)s->alpha_ref + 2u) * 255u) { atest = 0; draws_noat++; }
    }
    put(atest, s->blend ? 1 + (s->blend_fn & 3) : 0, 1, id, s, s->depth_test ? s->depth_func : GFX_CMP_ALWAYS, s->depth_test && s->depth_write && !gfx_light_pass(s), op, 0.9999f,
        prim == GFX_TRIS ? SCE_GXM_PRIMITIVE_TRIANGLES : prim == GFX_LINES ? SCE_GXM_PRIMITIVE_LINES : SCE_GXM_PRIMITIVE_POINTS, q, n);
    draws++;
    if (!draw_time_off) { uint64_t d = plat_ticks_us() - p0; draw_us += d; draw_all += d; }
}

static void quad(GfxVertex *q, float x0, float y0, float x1, float y1, float z, uint32_t color) {
    static const int cx[6] = {0, 1, 1, 0, 1, 0}, cy[6] = {0, 0, 1, 0, 1, 1};
    int i;
    for (i = 0; i < 6; i++) {
        memset(&q[i], 0, sizeof q[i]);
        q[i].x = cx[i] ? x1 : x0; q[i].y = cy[i] ? y1 : y0; q[i].z = z; q[i].rhw = 1.0f;
        q[i].u = (float)cx[i]; q[i].v = (float)cy[i];
        q[i].color = color; q[i].spec = 0xFF000000u;
    }
}

void gfx_target(uint32_t w, uint32_t h, float scx, float sc, float ox, float oy) {
    if (!ctx) return;
    gpu_idle();
    if (w && w <= W && h <= H) {
        if (!sm_mem || w != sm_w || h != sm_h) {
            SceGxmRenderTargetParams rp;
            int r;
            if (sm_rtgt) { sceGxmDestroyRenderTarget(sm_rtgt); sm_rtgt = NULL; }
            memset(&rp, 0, sizeof rp);
            rp.width = w; rp.height = h; rp.scenesPerFrame = 4;
            rp.multisampleMode = msaa;
            rp.driverMemBlock = -1;
            if ((r = sceGxmCreateRenderTarget(&rp, &sm_rtgt)) < 0) { rt_log("gfx: no %ux%u render target (%08x)", w, h, (unsigned)r); sm_rtgt = NULL; }
            if (!sm_mem) sm_mem = (uint32_t *)gpu_alloc(SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, W * H * 4, SCE_GXM_MEMORY_ATTRIB_RW);
            if (!sm_rtgt || !sm_mem) { small = 0; return; }
            sm_w = w; sm_h = h;
            memset(sm_mem, 0, w * h * 4);
            sceGxmColorSurfaceInit(&sm_surf, SCE_GXM_COLOR_FORMAT_A8R8G8B8, SCE_GXM_COLOR_SURFACE_LINEAR,
                                   msaa ? SCE_GXM_COLOR_SURFACE_SCALE_MSAA_DOWNSCALE : SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                                   SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, w, h, w, sm_mem);
            sceGxmTextureInitLinear(&sm_tex, sm_mem, SCE_GXM_TEXTURE_FORMAT_A8R8G8B8, w, h, 0);
            /* the depth buffer is the display one's memory (big enough), at this surface's stride */
            sceGxmDepthStencilSurfaceInit(&sm_first, SCE_GXM_DEPTH_STENCIL_FORMAT_S8D24, SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, ((w + 31u) & ~31u) * (msaa ? 2u : 1u), dmem, NULL);
            sceGxmDepthStencilSurfaceSetBackgroundDepth(&sm_first, 1.0f);
            sm_cont = sm_first;
            sceGxmDepthStencilSurfaceSetForceStoreMode(&sm_first, SCE_GXM_DEPTH_STENCIL_FORCE_STORE_ENABLED);
            sceGxmDepthStencilSurfaceSetForceStoreMode(&sm_cont, SCE_GXM_DEPTH_STENCIL_FORCE_STORE_ENABLED);
            sceGxmDepthStencilSurfaceSetForceLoadMode(&sm_cont, SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_ENABLED);
        }
        small = 1; TW = w; TH = h;
        out_x = ox; out_y = oy; out_w = (float)w * scx; out_h = (float)h * sc;
    } else { small = 0; TW = W; TH = H; }
    frame_split = 0;
    vx0 = vy0 = 0; vx1 = (int)TW; vy1 = (int)TH;
    gvx0 = gvy0 = 0; gvx1 = (int)TW; gvy1 = (int)TH;
    cur.valid = 0;
    rt_log("gfx: drawing to %ux%u%s", TW, TH, small ? ", scaled to the display at present" : "");
}

/* native.c: may quads that cross the viewport go to the GPU unclipped? The region clip is exact on
 * 32-pixel tile edges (the start-up self-test cuts at x = 32); the race's full view (960x544) lies on
 * them, the rear-view mirror does not and keeps the game's clipper. */
/* It runs on the game thread, so it reads the game thread's copy of the viewport (gfx_viewport_note, in
 * the order the game set it), not the renderer's, which the driver worker may set later (thrash.c), and
 * clamps to the frame's target (the scene's size; view_w/view_h are the display's after a present). */
int gfx_clip_exact(void) {
    int x0 = gvx0 < 0 ? 0 : gvx0, y0 = gvy0 < 0 ? 0 : gvy0;
    int x1 = gvx1 > (int)TW ? (int)TW : gvx1, y1 = gvy1 > (int)TH ? (int)TH : gvy1;
    return !(x0 & 31) && !(y0 & 31) && (!(x1 & 31) || x1 == (int)TW) && (!(y1 & 31) || y1 == (int)TH);
}
void gfx_viewport_note(int x0, int y0, int x1, int y1) { gvx0 = x0; gvy0 = y0; gvx1 = x1; gvy1 = y1; }

void gfx_viewport(int x0, int y0, int x1, int y1) {
    vx0 = x0; vy0 = y0; vx1 = x1; vy1 = y1;
    if (scene_open) region(x0, y0, x1, y1);
}

void gfx_clear(int x0, int y0, int x1, int y1, uint32_t color, int clear_color, int clear_depth) {
    GfxState s;
    GfxVertex *q;
    if (!ctx || (!clear_color && !clear_depth)) return;
    begin_rt();
    region(x0, y0, x1, y1);
    if (!clip_none) {
        memset(&s, 0, sizeof s);
        q = (GfxVertex *)vtx(6 * sizeof(GfxVertex));
        quad(q, (float)x0, (float)y0, (float)x1, (float)y1, 1.0f, color | 0xFF000000u);
        put(0, 0, clear_color, 0, &s, GFX_CMP_ALWAYS, clear_depth, OPS[0], 1.0f, SCE_GXM_PRIMITIVE_TRIANGLES, q, 6);
    }
    region(vx0, vy0, vx1, vy1);
}

/* Debug read-back: when USER/shot exists, the next presented frame is saved as USER/shot.bmp
 * (24-bit) and the trigger removed. When the trigger lists seconds after start ("70,75,80": the
 * owner places it in VitaShell, then starts the game, whose FTP is off while it runs), frames are
 * saved at those times instead, as USER/shot_<s>.bmp. */
static void save_bmp(const char *name) {
    uint32_t w = TW, h = TH, row = w * 3, x, y;
    const uint32_t *src = small ? sm_mem : rt_mem;
    uint8_t hdr[54], *line;
    FILE *f = fopen(name, "wb");
    if (!f) return;
    memset(hdr, 0, sizeof hdr);
    hdr[0] = 'B'; hdr[1] = 'M';
#define P32(o, v) do { uint32_t v_ = (v); hdr[o] = (uint8_t)v_; hdr[o + 1] = (uint8_t)(v_ >> 8); hdr[o + 2] = (uint8_t)(v_ >> 16); hdr[o + 3] = (uint8_t)(v_ >> 24); } while (0)
    P32(2, 54 + row * h); P32(10, 54); P32(14, 40); P32(18, w); P32(22, h);
    hdr[26] = 1; hdr[28] = 24; P32(34, row * h);
#undef P32
    fwrite(hdr, 1, 54, f);
    line = (uint8_t *)malloc(row);
    for (y = h; y-- > 0;) {
        const uint32_t *s = src + y * w;
        for (x = 0; x < w; x++) { uint32_t p = s[x]; line[x * 3] = (uint8_t)p; line[x * 3 + 1] = (uint8_t)(p >> 8); line[x * 3 + 2] = (uint8_t)(p >> 16); }
        fwrite(line, 1, row, f);
    }
    free(line);
    fclose(f);
    rt_log("gfx: frame %u saved to %s", frames, name);
}

static void maybe_shot(void) {
    static uint32_t checked, t0, at[32], race_at;
    static int nat, next;
    struct stat st;
    uint32_t now = plat_ticks_ms();
    char name[96];
    if (!t0) t0 = now;
    if (race_at && rt_race_frame() == race_at) {   /* "race@N": race frame N (deterministic-mode captures) */
        snprintf(name, sizeof name, USER_DIR "shot_race%u.bmp", (unsigned)race_at);
        race_at = 0;
        gpu_idle();
        save_bmp(name);
        rt_log("gfx: race frame %u captured", (unsigned)rt_race_frame());
        return;
    }
    if (next < nat && now - t0 >= at[next] * 1000u) {
        snprintf(name, sizeof name, USER_DIR "shot_%u.bmp", (unsigned)at[next]);
        next++;
        gpu_idle();
        save_bmp(name);
        return;
    }
    if (now - checked < 500) return;
    checked = now;
    if (stat(USER_DIR "shot", &st) != 0) return;
    if (st.st_size > 0) {
        char buf[256], *e;
        FILE *f = fopen(USER_DIR "shot", "r");
        size_t n = f ? fread(buf, 1, sizeof buf - 1, f) : 0;
        if (f) fclose(f);
        remove(USER_DIR "shot");
        buf[n] = 0;
        if (!strncmp(buf, "race@", 5)) { race_at = (uint32_t)strtoul(buf + 5, NULL, 10); rt_log("gfx: capture of race frame %u", (unsigned)race_at); return; }
        nat = next = 0;
        for (e = buf; *e && nat < 32; ) {
            unsigned long v = strtoul(e, &e, 10);
            if (v) at[nat++] = (uint32_t)v;
            while (*e && (*e < '0' || *e > '9')) e++;
        }
        rt_log("gfx: %d timed frame captures", nat);
        return;
    }
    remove(USER_DIR "shot");
    gpu_idle();
    save_bmp(USER_DIR "shot.bmp");
}

void gfx_present(int vsync) {
    static uint64_t present_end_us, draw_all_last;
    uint64_t p_start = plat_ticks_us(), w_frame = 0;
    if (present_end_us) rt_frame_stat(p_start - present_end_us, 0);
    rt_det_frame();                     /* deterministic mode (USER/det): the frame's line in the log */

    uint32_t t0 = plat_ticks_ms();
    GfxVertex *q;
    GfxState s;
    DispData dd;
    (void)vsync;                         /* the display callback always waits for the vertical blank */
    if (!ctx) return;
    if (scene_open) { sceGxmEndScene(ctx, NULL, NULL); scene_open = 0; }
    if (vpos + 16 * sizeof(GfxVertex) > VHALF) gpu_idle();   /* the quads below must not flush mid-scene */
    /* the render target, as one quad, into the back display buffer */
    sceGxmBeginScene(ctx, 0, rtgt, NULL, NULL, disp_sync[back], &disp_surf[back], &ds_none);
    scene_state((float)W, (float)H);
    region(0, 0, W, H);
    memset(&s, 0, sizeof s);
    if (small) {                         /* black around the mode-sized surface, then it scaled, filtered */
        q = (GfxVertex *)vtx(6 * sizeof(GfxVertex));
        quad(q, 0, 0, W, H, 0.5f, 0xFF000000u);
        put(0, 0, 1, 0, &s, GFX_CMP_ALWAYS, 0, OPS[0], 0.9999f, SCE_GXM_PRIMITIVE_TRIANGLES, q, 6);
        s.linear = 1;
        q = (GfxVertex *)vtx(6 * sizeof(GfxVertex));
        quad(q, out_x, out_y, out_x + out_w, out_y + out_h, 0.5f, 0xFFFFFFFFu);
    } else {
        q = (GfxVertex *)vtx(6 * sizeof(GfxVertex));
        quad(q, 0, 0, W, H, 0.5f, 0xFFFFFFFFu);
    }
    put(0, 0, 1, -1, &s, GFX_CMP_ALWAYS, 0, OPS[0], 0.9999f, SCE_GXM_PRIMITIVE_TRIANGLES, q, 6);
    note.value = epoch;                  /* written when the GPU has finished this frame */
    sceGxmEndScene(ctx, NULL, &note);
    pres[pres_id % PROBE].epoch = epoch; pres[pres_id % PROBE].sub = plat_ticks_us();
    dd.id = pres_id++;
    gpu_account();
    if (input_osk_running()) {           /* the system keyboard draws itself over the frame */
        SceCommonDialogUpdateParam u;
        memset(&u, 0, sizeof u);
        u.renderTarget.colorFormat = SCE_GXM_COLOR_FORMAT_A8B8G8R8;
        u.renderTarget.surfaceType = SCE_GXM_COLOR_SURFACE_LINEAR;
        u.renderTarget.width = W;
        u.renderTarget.height = H;
        u.renderTarget.strideInPixels = W;
        u.renderTarget.colorSurfaceData = disp_mem[back];
        u.renderTarget.depthSurfaceData = dmem;
        u.displaySyncObject = disp_sync[back];
        sceCommonDialogUpdate(&u);
    }
    sceGxmPadHeartbeat(&disp_surf[back], disp_sync[back]);
    dd.addr = disp_mem[back];
    sceGxmDisplayQueueAddEntry(disp_sync[front], disp_sync[back], &dd);
    front = back;
    back = (back + 1) % NDISP;
    {   /* the next frame uses the other pool half: wait until the frame before this one is done */
        uint64_t w0 = plat_ticks_us();
        uint32_t need = epoch - 1;
        while ((int32_t)(*note.address - need) < 0 && done < need) sceKernelDelayThread(100);
        if (done < need) done = need;
        w_frame = plat_ticks_us() - w0;
        wait_us += w_frame;
        epoch++;
        vbase = (epoch & 1u) * VHALF;
        vpos = 0;
        free_done();
    }
    if (!frame_split) frames_unsplit++;
    frame_split = 0;
    scene_nostore = 0;
    maybe_shot();
    present_ms += plat_ticks_ms() - t0;
    if (++frames % 100 == 0) {
        uint32_t now = plat_ticks_ms();
        rt_log("gfx: %u frames presented, %u draws; last 100 in %u ms, %u ms presenting (%u waiting for the GPU), %u ms drawing, %u uploads %u ms; "
               "GPU %.1f ms a frame after hand-over (%u frames, %u not observed; %s), %u scenes, %u draws without their alpha test",
               frames, draws, now - frames_t0, present_ms, (unsigned)(wait_us / 1000), (unsigned)(draw_us / 1000), ups, (unsigned)(up_us / 1000),
               gpu_n ? gpu_us / 1000.0 / gpu_n : 0.0, gpu_n, gpu_missed, probe_on ? "probe" : "display queue, upper bound", scenes, draws_noat);
        rt_log("gfx: uniform buffers written %u, kept %u", uni_set, uni_kept);
        uni_set = uni_kept = 0;
        rt_log("gfx: depth stores skipped %u, frames that lost depth %u", depth_skipped, depth_lost);
        {   extern uint64_t native_split_calls, native_split_points, native_whole_points, native_split_back, native_split_busy;   /* native.c */
            rt_log("native split: %u calls, %u points on two cores, %u on one; helper parts taken back %u, helper busy %u (last 100 frames)",
                   (unsigned)native_split_calls, (unsigned)native_split_points, (unsigned)native_whole_points,
                   (unsigned)native_split_back, (unsigned)native_split_busy);
            native_split_calls = native_split_points = native_whole_points = native_split_back = native_split_busy = 0; }
        depth_skipped = 0;
        wait_us = 0; gpu_us = 0; gpu_n = 0; gpu_missed = 0; scenes = 0; draws_noat = 0;
        if (rt_ab == 1) {
            rt_ab_old = (int)((frames / 200) & 1);
            rt_log("gfx: A/B: %s from here", rt_ab_old ? "OLD (change off)" : "NEW (change on)");
        }
        sched_stats();
        draw_us = up_us = 0; ups = 0;
        frames_t0 = now; present_ms = 0;
    }
    rt_frame_record(plat_ticks_us() - p_start, w_frame, 0, 0, draw_all - draw_all_last);
#if defined(NFS3_PGO_GEN)
    {   void vita_pgo_dump(void);                   /* plat_vita.c: the instrumented build's profile */
        if (rt_race_frame() == 3000) vita_pgo_dump(); }
#endif
    draw_all_last = draw_all;
    present_end_us = plat_ticks_us();
}

/* ---- textures ------------------------------------------------------------------------ */
int gfx_tex_new(uint32_t w, uint32_t h, uint32_t levels) {
    int i;
    uint32_t n = (levels & GFX_TEX_AUTOMIP) && !(w & (w - 1)) && !(h & (h - 1)) ? levels & 0xFFu : 1;
    if (!ctx || !w || !h || w > 4096 || h > 4096) return 0;
    if (n > 13) n = 13;
    for (i = 1; i < MAX_TEX; i++)
        if (!tex[i].live) {
            uint32_t stride = (w + 7u) & ~7u, off = tp_alloc(tex_level_off(w, h, n));
            if (off == 0xFFFFFFFFu) { rt_resource("Vita: out of texture memory for a texture (it will be missing)", w, h); return 0; }
            tex[i].off = off; tex[i].w = w; tex[i].h = h; tex[i].stride = stride; tex[i].used = 0; tex[i].live = 1;
            tex[i].amin = 0;             /* not yet uploaded: unknown */
            tex[i].levels = n;
            sceGxmTextureInitLinear(&tex[i].t, tpool + off, SCE_GXM_TEXTURE_FORMAT_A8R8G8B8, w, h, n - 1);
            return i;
        }
    return 0;
}

void gfx_tex_upload(int id, uint32_t level, uint32_t w, uint32_t h, const uint32_t *argb) {
    Tex *t;
    uint32_t y;
    uint64_t p0 = plat_ticks_us();
    if (id <= 0 || id >= MAX_TEX || !tex[id].live || level >= tex[id].levels) return;
    t = &tex[id];
    if (level) {                         /* a smaller level the driver made, right after level 0 */
        uint32_t lw = t->w, lh = t->h, l;
        for (l = 0; l < level; l++) { lw = lw > 1 ? lw >> 1 : 1; lh = lh > 1 ? lh >> 1 : 1; }
        if (w != lw || h != lh) return;
        for (y = 0; y < h; y++)
            memcpy(tpool + t->off + tex_level_off(t->w, t->h, level) + y * ((w + 7u) & ~7u) * 4u, argb + y * w, w * 4u);
        up_us += plat_ticks_us() - p0;
        return;
    }
    if (w > t->w) w = t->w;
    if (h > t->h) h = t->h;
    if (t->used > done) {                /* a draw not yet finished may read it: new memory */
        uint32_t bytes = tex_level_off(t->w, t->h, t->levels), off = tp_alloc(bytes);
        if (off == 0xFFFFFFFFu) { gpu_idle(); begin_rt(); }
        else {
            defer_free(t->off);
            if (w < t->w || h < t->h || t->levels > 1) memcpy(tpool + off, tpool + t->off, bytes);
            t->off = off;
            sceGxmTextureInitLinear(&t->t, tpool + off, SCE_GXM_TEXTURE_FORMAT_A8R8G8B8, t->w, t->h, t->levels - 1);
            if (cur.tex == id) cur.valid = 0;
        }
        t->used = 0;
    }
    for (y = 0; y < h; y++) memcpy(tpool + t->off + y * t->stride * 4u, argb + y * w, w * 4u);
    {   /* lowest alpha: the whole texture when all of it was written, else no higher than before */
        uint32_t i, m = 255;
        for (i = 0; i < w * h && m; i++) { uint32_t a8 = argb[i] >> 24; if (a8 < m) m = a8; }
        t->amin = (w == t->w && h == t->h) ? m : (m < t->amin ? m : t->amin);
    }
    up_us += plat_ticks_us() - p0; ups++;
}

void gfx_tex_free(int id) {
    if (id <= 0 || id >= MAX_TEX || !tex[id].live) return;
    if (tex[id].used > done) defer_free(tex[id].off);
    else tp_free(tex[id].off);
    memset(&tex[id], 0, sizeof tex[id]);
    if (cur.tex == id) cur.valid = 0;
}

/* ---- frame locks ----------------------------------------------------------------------- */
void gfx_read(uint32_t *argb) {
    if (!ctx) return;
    gpu_idle();
    memcpy(argb, small ? sm_mem : rt_mem, TW * TH * 4);
}

void gfx_write_rows(const uint32_t *argb, uint32_t y0, uint32_t y1) {
    if (!ctx) return;
    if (y1 > TH) y1 = TH;
    if (y0 >= y1) return;
    gpu_idle();
    memcpy((small ? sm_mem : rt_mem) + y0 * TW, argb, (y1 - y0) * TW * 4);
}

void gfx_write(const uint32_t *argb) { gfx_write_rows(argb, 0, TH); }

/* Start-up check: a red square drawn into the target, the region clip, the colour load between
 * scenes and the depth clear, read back by the CPU. */
static void self_test(void) {
    GfxState s;
    GfxVertex v[6];
    uint32_t keep;
    memset(&s, 0, sizeof s);
    s.depth_func = GFX_CMP_ALWAYS; s.alpha_func = GFX_CMP_ALWAYS;
    rt_mem[40 * W + 40] = 0x12345678u;   /* written by the CPU before the scene: must survive it */
    quad(v, 10, 10, 20, 20, 0.5f, 0xFFFF0000u);
    gfx_draw(&s, GFX_TRIS, v, 6);
    gfx_viewport(32, 0, 64, 32);         /* a region that cuts the next square at x = 32 */
    quad(v, 25, 10, 40, 20, 0.5f, 0xFF0000FFu);
    gfx_draw(&s, GFX_TRIS, v, 6);
    gfx_viewport(0, 0, W, H);
    gfx_clear(100, 100, 120, 120, 0, 0, 1);   /* depth 1, then a draw at 0.9 with LESS must pass */
    s.depth_test = 1; s.depth_write = 1; s.depth_func = GFX_CMP_LESS;
    quad(v, 100, 100, 120, 120, 0.9f, 0xFF00FF00u);
    gfx_draw(&s, GFX_TRIS, v, 6);
    gpu_idle();
    keep = rt_mem[40 * W + 40];
    rt_log("gfx: self-test red %08x (expect ffff0000), outside %08x, clip x=30 %08x (expect 0) x=35 %08x (expect ff0000ff), "
           "CPU pixel kept %08x (expect 12345678), depth-clear + LESS %08x (expect ff00ff00)",
           rt_mem[15 * W + 15], rt_mem[5 * W + 5], rt_mem[15 * W + 30], rt_mem[15 * W + 35], keep, rt_mem[110 * W + 110]);
    memset(rt_mem, 0, W * H * 4);
    {   /* guard band probe, without the CPU clip: a triangle over pixel (200, 200) whose other corners
           lie e pixels off screen, flat (rhw 1) and in perspective (rhw 1 near, 0.01 far) */
        static const float ext[6] = {1e3f, 4e3f, 1.6e4f, 6.4e4f, 2.56e5f, 1e6f};
        char line[256];
        int i, p, len = 0;
        guard_off = 1;
        s.depth_test = 0; s.depth_func = GFX_CMP_ALWAYS;
        for (p = 0; p < 2; p++)
            for (i = 0; i < 6; i++) {
                quad(v, 0, 0, 1, 1, 0.5f, 0xFFFFFFFFu);
                v[0].x = 150; v[0].y = 150; v[0].rhw = 1;
                v[1].x = 150 + ext[i]; v[1].y = 150; v[1].rhw = p ? 0.01f : 1;
                v[2].x = 150; v[2].y = 150 + ext[i]; v[2].rhw = p ? 0.01f : 1;
                memset(rt_mem + 200 * W + 200, 0, 4);
                gfx_draw(&s, GFX_TRIS, v, 3);
                gpu_idle();
                len += snprintf(line + len, sizeof line - len, " %s%g:%s", i ? "" : p ? "| persp " : "flat ",
                                ext[i], rt_mem[200 * W + 200] ? "ok" : "LOST");
            }
        /* The console passes every distance (2026-11-29), so the clip stays off there; it is kept
           for a GPU that fails the probe. */
        guard_off = strstr(line, "LOST") == NULL;
        rt_log("gfx: guard band%s (%s)", line, guard_off ? "the GPU keeps them all: no CPU clip" : "the CPU clip cuts triangles beyond 64 px");
        memset(rt_mem, 0, W * H * 4);
    }
    frame_split = 0;
}
