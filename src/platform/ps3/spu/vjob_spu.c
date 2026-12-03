/* SPU program: the driver's vertex jobs (src/thrash/vjob.h), run by every SPU thread of the group
 * src/platform/ps3/spu_vjob.c starts. The protocol is in vjob_ps3.h.
 *
 * Each thread sleeps on the control line (one 128-byte lock line) until the PPU publishes a job
 * (its head moves), takes the next job with getllar/putllc on the same line, fetches the job and
 * its rooms (and the fog tables it names, cached by address and generation), runs vjob_run on
 * them in local store, writes the rooms back and counts the job finished.
 *
 * Exactness: the SPU's single precision rounds towards zero and has no denormals, so each float
 * operation of vjob_run is done in double precision and rounded to single (round to nearest): for
 * +, - and * that is the IEEE single result, as the PPU computes it. */
#include <spu_intrinsics.h>
#include <spu_mfcio.h>
#include <stdint.h>

static inline float vj_round(double v) { return (float)v; }
#define VJ_ADD(a, b) vj_round((double)(a) + (double)(b))
#define VJ_SUB(a, b) vj_round((double)(a) - (double)(b))
#define VJ_MUL(a, b) vj_round((double)(a) * (double)(b))
#include "vjob.h"
#include "vjob_ps3.h"

void spu_thread_exit(int status);

static VJCtl ctl __attribute__((aligned(128)));
static VJob job __attribute__((aligned(128)));
static uint8_t rooms[VJOB_MAX * 192] __attribute__((aligned(128)));
#define NTAB 4
static uint8_t tabs[NTAB][VJ_TABLE] __attribute__((aligned(128)));
static uint64_t tab_ea[NTAB];
static uint32_t tab_gen[NTAB], tab_use[NTAB], tab_clock;

enum { TAG = 1 };

static void wait_tag(void) {
    mfc_write_tag_mask(1u << TAG);
    mfc_read_tag_status_all();
}

static const uint8_t *table(uint64_t ea, uint32_t gen) {
    int i, best = 0;
    for (i = 0; i < NTAB; i++) {
        if (tab_ea[i] == ea && tab_gen[i] == gen) { tab_use[i] = ++tab_clock; return tabs[i]; }
        if (tab_use[i] < tab_use[best]) best = i;
    }
    mfc_get(tabs[best], ea, 16384, TAG, 0, 0);
    mfc_get(tabs[best] + 16384, ea + 16384, 16384, TAG, 0, 0);
    wait_tag();
    tab_ea[best] = ea; tab_gen[best] = gen; tab_use[best] = ++tab_clock;
    return tabs[best];
}

/* one job taken: its index, or -1 when quitting */
static int take(uint64_t ctl_ea) {
    for (;;) {
        spu_writech(SPU_WrEventMask, MFC_LLR_LOST_EVENT);
        for (;;) {
            if (spu_readchcnt(SPU_RdEventStat)) spu_writech(SPU_WrEventAck, spu_readch(SPU_RdEventStat));
            mfc_getllar(&ctl, ctl_ea, 0, 0);
            mfc_read_atomic_status();
            if (ctl.quit) { spu_writech(SPU_WrEventMask, 0); return -1; }
            if (ctl.next != ctl.head) {
                uint32_t n = ctl.next;
                ctl.next = n + 1;
                mfc_putllc(&ctl, ctl_ea, 0, 0);
                if (mfc_read_atomic_status() & MFC_PUTLLC_STATUS) continue;   /* lost: look again */
                spu_writech(SPU_WrEventMask, 0);
                if (spu_readchcnt(SPU_RdEventStat)) spu_writech(SPU_WrEventAck, spu_readch(SPU_RdEventStat));
                return (int)n;
            }
            /* nothing to do: sleep until the line changes (the reservation is lost) */
            spu_writech(SPU_WrEventAck, spu_readch(SPU_RdEventStat));
        }
    }
}

static void finished(uint64_t ctl_ea) {
    do {
        mfc_getllar(&ctl, ctl_ea, 0, 0);
        mfc_read_atomic_status();
        ctl.finished++;
        mfc_putllc(&ctl, ctl_ea, 0, 0);
    } while (mfc_read_atomic_status() & MFC_PUTLLC_STATUS);
}

int main(uint64_t ctl_ea, uint64_t index, uint64_t unused2, uint64_t unused3) {
    (void)index; (void)unused2; (void)unused3;
    spu_writech(MFC_WrTagMask, 0);
    for (;;) {
        int n = take(ctl_ea);
        const uint8_t *fz = 0, *fr = 0;
        if (n < 0) break;
        mfc_get(&job, ctl.jobs_ea + (uint64_t)((uint32_t)n % VJ_JOBS) * sizeof(VJob), sizeof(VJob), TAG, 0, 0);
        wait_tag();
        if (job.bytes && job.bytes <= sizeof rooms) {
            mfc_get(rooms, job.ea, job.bytes, TAG, 0, 0);
            if (job.flags & VJ_FOG_Z) fz = table(job.fz_ea, job.tgen);
            if (job.flags & VJ_FOG_RHW) fr = table(job.fr_ea, job.tgen);
            wait_tag();
            vjob_run(&job, rooms, fz, fr);
            mfc_put(rooms, job.ea, job.bytes, TAG, 0, 0);
            wait_tag();
        }
        finished(ctl_ea);
    }
    spu_thread_exit(0);
    return 0;
}
