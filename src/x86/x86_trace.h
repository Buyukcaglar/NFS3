/* Force-included into all lifted code: every guest function entry records itself for crash
 * reports and is a scheduling point for guest threads (runtime/sched.c). Required, not optional.
 * The common case is inline: one store into the trace ring and one test. Every 64th entry, or
 * every entry while a debug aid needs them (profiler, NFS3_WATCH), goes to x86_enter_slow. */
#ifndef X86_TRACE_H
#define X86_TRACE_H
struct Cpu;
#define X86_TRACE_N 64u
extern unsigned int x86_trace_ring[X86_TRACE_N];
extern unsigned int x86_trace_pos;
extern volatile int x86_enter_all;
void x86_enter_slow(struct Cpu *c, unsigned int addr);
void x86_trace_enter(struct Cpu *c, unsigned int addr);   /* the same, as a function (natives) */
#define X86_ENTER(a) do {                                                                  \
        unsigned int p_ = ++x86_trace_pos;                                                 \
        x86_trace_ring[p_ & (X86_TRACE_N - 1u)] = (a);                                     \
        if (__builtin_expect(x86_enter_all | !(p_ & 63u), 0)) x86_enter_slow(c, (a));      \
    } while (0)
#endif
