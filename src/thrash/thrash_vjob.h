/* Vertex jobs (vjob.h): how the driver hands them to the platform. A platform that runs them
 * elsewhere (the PS3's SPUs) sets thrash_vjob before the driver starts; NULL keeps the vertices on
 * the game thread. */
#ifndef THRASH_VJOB_H
#define THRASH_VJOB_H

#include "vjob.h"

typedef struct VJobOps {
    VJob *(*get)(void);                 /* an empty job to fill (never NULL) */
    void (*submit)(VJob *j);            /* filled: run it (its rooms are written; later ones may be) */
    void (*sync)(void);                 /* every submitted job finished */
} VJobOps;
extern const VJobOps *thrash_vjob;
extern const VJobOps thrash_vjob_cpu;  /* the jobs run at once on the calling thread (testing) */

/* The batch's largest positive finite rhw word plus 1, set by the driver before each gfx_draw when
 * the batch came through vertex jobs (0: not known; the renderer finds it itself). The PS3 renderer
 * then does not read the vertices back (the SPUs may still be writing them). */
extern uint32_t gfx_rhw_hint;

/* every vertex job submitted and finished: the PS3 renderer calls it before the RSX may read vertices */
void thrash_vertex_sync(void);

#endif
