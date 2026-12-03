/* Vertex jobs on the SPUs: the control line the PPU (src/platform/ps3/spu_vjob.c) and the SPU
 * program (vjob_spu.c) share.
 *
 * Jobs go to a ring of VJ_JOBS slots. The PPU fills slot head % VJ_JOBS, then moves head; an SPU
 * takes job next (moving next with getllar/putllc), and after its rooms are written back counts
 * finished. Every job published is done when finished == head. The PPU reuses slots only after
 * such a full sync, so a slot is never rewritten while an SPU may still read it. */
#ifndef VJOB_PS3_H
#define VJOB_PS3_H

#include <stdint.h>

#define VJ_JOBS 1024u
#define VJ_THREADS 6u

typedef struct VJCtl {
    uint32_t head;                      /* jobs published (PPU) */
    uint32_t next;                      /* the next job to take (SPU atomic) */
    uint32_t finished;                  /* jobs done (SPU atomic) */
    uint32_t quit;
    uint64_t jobs_ea;                   /* VJob[VJ_JOBS] */
    uint8_t pad[128 - 24];
} __attribute__((aligned(128))) VJCtl;

#endif
