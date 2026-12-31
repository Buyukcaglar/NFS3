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
/* PC: a hook as one tick's input goes out (0x48fa10; dinput.c, an H-shifter's shifts, #24). It is here
 * and not in the lifted code, which the Vita's profile must match (build_vita.py --release). The address
 * is a constant at each entry, so only that one function has the call. The same for the dashboard's
 * steering wheel (0x488470, its argument the car) and the turn of a point it is drawn with (0x496bf0; #29). */
#if !defined(__PPU__) && !defined(__vita__)
void rt_input_tick(void);
void rt_wheel_car(struct Cpu *c);
void rt_wheel_turn(struct Cpu *c);
#define X86_ENTER_HOOK(a) do {                                                             \
        if (__builtin_constant_p(a) && (a) == 0x48fa10u) rt_input_tick();                  \
        if (__builtin_constant_p(a) && (a) == 0x488470u) rt_wheel_car(c);                  \
        if (__builtin_constant_p(a) && (a) == 0x496bf0u) rt_wheel_turn(c);                 \
    } while (0)
#else
#define X86_ENTER_HOOK(a) ((void)0)
#endif
#define X86_ENTER(a) do {                                                                  \
        unsigned int p_ = ++x86_trace_pos;                                                 \
        x86_trace_ring[p_ & (X86_TRACE_N - 1u)] = (a);                                     \
        if (__builtin_expect(x86_enter_all | !(p_ & 63u), 0)) x86_enter_slow(c, (a));      \
        X86_ENTER_HOOK(a);                                                                 \
    } while (0)
#endif
