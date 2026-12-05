/* The small set of host services the runtime needs. One implementation per platform. */
#ifndef PLAT_H
#define PLAT_H

#include <stdint.h>

void *plat_alloc_arena(uint32_t size);   /* zero-filled */
uint32_t plat_ticks_ms(void);
uint64_t plat_ticks_us(void);         /* for profiling */
void plat_sleep_ms(uint32_t ms);
int plat_mkdir(const char *path);
int plat_rmdir(const char *path);
int plat_is_dir(const char *path);      /* 1 dir, 0 file, -1 missing */

typedef struct PlatDir PlatDir;
PlatDir *plat_opendir(const char *path);
/* returns 0 at end; fills name, size, is_dir */
int plat_readdir(PlatDir *d, char *name, uint32_t namesz, uint32_t *size, int *is_dir);
void plat_closedir(PlatDir *d);

/* Host threads. Guest threads each run on their own host thread, but the scheduler (sched.c)
 * lets only one of them execute at a time, so these need no more than a counting semaphore. */
typedef struct PlatSem PlatSem;
PlatSem *plat_sem_new(void);            /* count starts at 0 */
void plat_sem_wait(PlatSem *s);
void plat_sem_post(PlatSem *s);
int plat_thread_start(void (*fn)(void *), void *arg, uint32_t stack_size);   /* 0 on success */
void plat_thread_exit(void);            /* ends the calling host thread */
/* a host thread that never runs guest code (the driver worker): kept out of the guest threads'
 * core pinning, on a core of its own where the platform has one */
int plat_worker_start(void (*fn)(void *), void *arg, uint32_t stack_size);   /* 0 on success */
/* a thread on a core of its own for split native loops (native.c); -1 where there is none (PC, PS3) */
int plat_helper_start(void (*fn)(void *), void *arg, uint32_t stack_size);

#endif
