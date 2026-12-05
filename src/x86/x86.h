/* Support definitions for lifted x86 code. Host-neutral: little- and big-endian,
 * 32- and 64-bit hosts. Guest memory is a flat arena; guest addresses are 32-bit
 * offsets into it and are never stored as host pointers. */
#ifndef X86_H
#define X86_H

#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Guest memory is always little-endian; big-endian hosts swap on every access.
 * The PS3 compiler (GCC 4.5) predates __BYTE_ORDER__, hence the extra macros.
 * Never test _BIG_ENDIAN/BIG_ENDIAN: newlib and glibc define them as constants (4321) on every
 * host, so a file that includes system headers first would silently swap (Vita crash, 2026-11-29).
 * Only compiler-predefined macros are used, so every file sees the same answer whatever it includes. */
#if defined(__BYTE_ORDER__)
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define X86_HOST_BIG_ENDIAN 1
#else
#define X86_HOST_BIG_ENDIAN 0
#endif
#elif defined(__BIG_ENDIAN__) || defined(__PPU__) || defined(__powerpc64__)
#define X86_HOST_BIG_ENDIAN 1
#else
#define X86_HOST_BIG_ENDIAN 0
#endif

typedef struct Cpu {
    uint32_t r[8];              /* eax ecx edx ebx esp ebp esi edi */
    uint8_t cf, pf, af, zf, sf, of, df, idf;   /* idf: EFLAGS bit 21 (ID), which the CPUID test toggles */
    uint32_t fs_base;
    uint32_t ftop;
    uint16_t fcw, fsw;
    double st[8];
    int64_t sti[8];             /* exact value of an integer loaded by fild m64 */
    uint8_t stiv[8];
    uint64_t mm[8];
    uint32_t stack_lo, stack_hi;
    uint32_t thread_id;
    void *host;                 /* runtime-private per-thread data */
} Cpu;

typedef void (*X86Fn)(Cpu *c);

/* Lifted functions take their Cpu as a restrict pointer: guest memory (a separate arena) is written
 * through byte pointers, which may alias anything, so without it the compiler reloads every guest
 * register after every guest store. The Cpu is only reached through this pointer (or ones the
 * function hands on) while the function runs. Matters most on the PS3's in-order PPU, where a
 * store followed by a load of the same address stalls. */
#if defined(__GNUC__)
#define X86_RESTRICT __restrict
#else
#define X86_RESTRICT
#endif

extern uint8_t *x86_mem;        /* host address of guest address 0 */
extern volatile int x86_prof_on;    /* the profiler runs: returns pop its call stack */
void x86_prof_ret(struct Cpu *c);

/* provided by the runtime */
void x86_icall(Cpu *c, uint32_t target);
void x86_trap(Cpu *c, uint32_t addr, const char *what);
extern X86Fn *x86_imports;      /* resolved import table, indexed as generated */
void x86_rdtsc(Cpu *c);
void x86_cpuid(Cpu *c);

/* Deterministic mode (PC reference build, NFS3_DET=1): every guest call site ticks a virtual clock
 * and is a scheduling point, so a run depends only on what the game does, not on host speed or on
 * how the lifter translated it. Old and new lifter output must then reach identical guest states.
 * Consoles compile it away. */
#ifdef X86_DET_TICKS
extern int x86_det;
void x86_det_tick(Cpu *c);
#define X86_TICK() do { if (x86_det) x86_det_tick(c); } while (0)
#else
#define X86_TICK() ((void)0)
#endif

#define EAX (c->r[0])
#define ECX (c->r[1])
#define EDX (c->r[2])
#define EBX (c->r[3])
#define ESP (c->r[4])
#define EBP (c->r[5])
#define ESI (c->r[6])
#define EDI (c->r[7])
#define CF (c->cf)
#define PF (c->pf)
#define AF (c->af)
#define ZF (c->zf)
#define SF (c->sf)
#define OF (c->of)
#define DF (c->df)

#define TRAP(addr, what) do { x86_trap(c, (addr), (what)); return; } while (0)
#ifndef X86_ENTER
#define X86_ENTER(addr)
#endif

/* ---- byte order ---------------------------------------------------------------- */
static inline uint16_t x86_bs16(uint16_t v) { return (uint16_t)((v >> 8) | (v << 8)); }
static inline uint32_t x86_bs32(uint32_t v) {
#if defined(__GNUC__)
    return __builtin_bswap32(v);
#else
    return (v >> 24) | ((v >> 8) & 0xFF00u) | ((v << 8) & 0xFF0000u) | (v << 24);
#endif
}
static inline uint64_t x86_bs64(uint64_t v) {
    return ((uint64_t)x86_bs32((uint32_t)v) << 32) | x86_bs32((uint32_t)(v >> 32));
}
#if X86_HOST_BIG_ENDIAN
#define X86_LE16(v) x86_bs16(v)
#define X86_LE32(v) x86_bs32(v)
#define X86_LE64(v) x86_bs64(v)
#else
#define X86_LE16(v) (v)
#define X86_LE32(v) (v)
#define X86_LE64(v) (v)
#endif

/* ---- guest memory -------------------------------------------------------------- */
/* The accessors take the arena base as X86_MEMB, expanded where they are used: the global here, a
 * per-function copy in lifted code (X86_LOAD). Guest stores go through byte pointers, which may alias
 * anything, so with the global the compiler reloaded x86_mem after every guest store. */
#define X86_MEMB x86_mem
#define X86_PTR(a) (X86_MEMB + (uint32_t)(a))

static inline uint8_t x86_ld8_(const uint8_t *m, uint32_t a) { return m[a]; }
static inline uint16_t x86_ld16_(const uint8_t *m, uint32_t a) { uint16_t v; memcpy(&v, m + a, 2); return X86_LE16(v); }
static inline uint32_t x86_ld32_(const uint8_t *m, uint32_t a) { uint32_t v; memcpy(&v, m + a, 4); return X86_LE32(v); }
static inline uint64_t x86_ld64_(const uint8_t *m, uint32_t a) { uint64_t v; memcpy(&v, m + a, 8); return X86_LE64(v); }
static inline void x86_st8_(uint8_t *m, uint32_t a, uint8_t v) { m[a] = v; }
static inline void x86_st16_(uint8_t *m, uint32_t a, uint16_t v) { v = X86_LE16(v); memcpy(m + a, &v, 2); }
static inline void x86_st32_(uint8_t *m, uint32_t a, uint32_t v) { v = X86_LE32(v); memcpy(m + a, &v, 4); }
static inline void x86_st64_(uint8_t *m, uint32_t a, uint64_t v) { v = X86_LE64(v); memcpy(m + a, &v, 8); }
static inline float x86_ldf32_(const uint8_t *m, uint32_t a) { uint32_t u = x86_ld32_(m, a); float f; memcpy(&f, &u, 4); return f; }
static inline double x86_ldf64_(const uint8_t *m, uint32_t a) { uint64_t u = x86_ld64_(m, a); double f; memcpy(&f, &u, 8); return f; }
static inline void x86_stf32_(uint8_t *m, uint32_t a, float f) { uint32_t u; memcpy(&u, &f, 4); x86_st32_(m, a, u); }
static inline void x86_stf64_(uint8_t *m, uint32_t a, double f) { uint64_t u; memcpy(&u, &f, 8); x86_st64_(m, a, u); }
/* n bytes from guest address s to d (bytes keep their guest order, so no swapping; ranges must not overlap) */
static inline void x86_copy_(uint8_t *m, uint32_t d, uint32_t s, uint32_t n) { memcpy(m + d, m + s, n); }
#define LD8(a) x86_ld8_(X86_MEMB, (uint32_t)(a))
#define LD16(a) x86_ld16_(X86_MEMB, (uint32_t)(a))
#define LD32(a) x86_ld32_(X86_MEMB, (uint32_t)(a))
#define LD64(a) x86_ld64_(X86_MEMB, (uint32_t)(a))
#define ST8(a, v) x86_st8_(X86_MEMB, (uint32_t)(a), (uint8_t)(v))
#define ST16(a, v) x86_st16_(X86_MEMB, (uint32_t)(a), (uint16_t)(v))
#define ST32(a, v) x86_st32_(X86_MEMB, (uint32_t)(a), (uint32_t)(v))
#define ST64(a, v) x86_st64_(X86_MEMB, (uint32_t)(a), (uint64_t)(v))
#define LDF32(a) x86_ldf32_(X86_MEMB, (uint32_t)(a))
/* A run of float loads issued together (the lifter's float_load_batches): FQ_LD puts guest word a
 * in slot k of the run's array, FQ reads it back as a float. On the PPU a value goes from an integer
 * to a float register only through memory, and GCC converts every value through one stack slot,
 * so each load stalled on the store just before it (load-hit-store); here each value has its own
 * slot and all of a run's stores come before its first float load. */
#ifdef __PPU__
#define FQ_LD(q, k, a) __asm__("stw %1,%0" : "=m"((q)[k]) : "r"(x86_ld32_(X86_MEMB, (uint32_t)(a))))
#define FQ_END(q) __asm__ volatile("" : "+m"(q))   /* the scheduler would pair each store with its load again */
#else
#define FQ_END(q) ((void)0)
#define FQ_LD(q, k, a) ((q)[k] = x86_ld32_(X86_MEMB, (uint32_t)(a)))
#endif
static inline float x86_fq_(const uint32_t *q) { float f; memcpy(&f, q, 4); return f; }
#define FQ(q, k) x86_fq_(&(q)[k])
/* a stack slot kept in a C local (the lifter's frame_slots) */
#define SL_LD(s) (s)
#define SL_ST(s, v) ((s) = (uint32_t)(v))
#define SLF_LD(s) (s)
#define SLF_ST(s, v) ((s) = (float)(v))
#define LDF64(a) x86_ldf64_(X86_MEMB, (uint32_t)(a))
#define STF32(a, f) x86_stf32_(X86_MEMB, (uint32_t)(a), (float)(f))
#define STF64(a, f) x86_stf64_(X86_MEMB, (uint32_t)(a), (double)(f))

static inline void PUSH32(Cpu *c, uint32_t v) { ESP -= 4; ST32(ESP, v); }
static inline uint32_t POP32(Cpu *c) { uint32_t v = LD32(ESP); ESP += 4; return v; }

/* ---- flags --------------------------------------------------------------------- */
extern const uint8_t x86_parity[256];
#define PAR(r) (x86_parity[(uint8_t)(r)])

static inline uint32_t x86_get_eflags(Cpu *c) {
    return (uint32_t)(CF | 2u | (PF << 2) | (AF << 4) | (ZF << 6) | (SF << 7) | 0x200u | (DF << 10) | (OF << 11)) |
           (uint32_t)c->idf << 21;
}
static inline void x86_set_eflags(Cpu *c, uint32_t f) {
    CF = f & 1; PF = (f >> 2) & 1; AF = (f >> 4) & 1; ZF = (f >> 6) & 1; SF = (f >> 7) & 1;
    DF = (f >> 10) & 1; OF = (f >> 11) & 1; c->idf = (f >> 21) & 1;
}

/* rotates through carry, double shifts: rare, so always compute their flags */
uint32_t x86_rcl(Cpu *c, uint32_t v, uint32_t n, uint32_t bits);
uint32_t x86_rcr(Cpu *c, uint32_t v, uint32_t n, uint32_t bits);
uint32_t x86_shld(Cpu *c, uint32_t a, uint32_t b, uint32_t n, uint32_t bits);
uint32_t x86_shrd(Cpu *c, uint32_t a, uint32_t b, uint32_t n, uint32_t bits);

/* string instructions; rep: 0 none, 1 rep/repe, 2 repne */
void x86_movs(Cpu *c, uint32_t size, int rep);
void x86_stos(Cpu *c, uint32_t size, int rep);
void x86_lods(Cpu *c, uint32_t size, int rep);
void x86_scas(Cpu *c, uint32_t size, int rep);
void x86_cmps(Cpu *c, uint32_t size, int rep);

void x86_div8(Cpu *c, uint32_t d);
void x86_div16(Cpu *c, uint32_t d);
void x86_div32(Cpu *c, uint32_t d);
void x86_idiv8(Cpu *c, uint32_t d);
void x86_idiv16(Cpu *c, uint32_t d);
void x86_idiv32(Cpu *c, uint32_t d);

static inline uint32_t x86_bsf(uint32_t v) {
#if defined(__GNUC__)
    return (uint32_t)__builtin_ctz(v);
#else
    uint32_t n = 0; while (!(v & 1)) { v >>= 1; n++; } return n;
#endif
}
static inline uint32_t x86_bsr(uint32_t v) {
#if defined(__GNUC__)
    return 31u - (uint32_t)__builtin_clz(v);
#else
    uint32_t n = 31; while (!(v & 0x80000000u)) { v <<= 1; n--; } return n;
#endif
}

/* ---- x87 ----------------------------------------------------------------------- */
#define ST(i) (c->st[(c->ftop + (i)) & 7])
static inline void FPUSH(Cpu *c, double v) { c->ftop = (c->ftop - 1) & 7; c->st[c->ftop] = v; c->stiv[c->ftop] = 0; }
static inline void FPOP(Cpu *c) { c->ftop = (c->ftop + 1) & 7; }

static inline uint16_t x87_cmp(double a, double b) {
    if (a > b) return 0x0000;
    if (a < b) return 0x0100;
    if (a == b) return 0x4000;
    return 0x4500;              /* unordered */
}
static inline uint16_t x87_sw(Cpu *c) { return (uint16_t)((c->fsw & 0x4700) | (c->ftop << 11)); }
static inline void x87_fxch(Cpu *c, uint32_t i) {
    uint32_t a = c->ftop & 7, b = (c->ftop + i) & 7;
    double t = c->st[a]; int64_t ti = c->sti[a]; uint8_t tv = c->stiv[a];
    c->st[a] = c->st[b]; c->sti[a] = c->sti[b]; c->stiv[a] = c->stiv[b];
    c->st[b] = t; c->sti[b] = ti; c->stiv[b] = tv;
}
double x87_round(Cpu *c, double v);                 /* round to integer per control word */
int64_t x87_toint(Cpu *c, double v, int bits);      /* fist/fistp conversion */
double x87_trunc(double v);                         /* round toward zero, as x87_round in mode 3 */
/* Start-up check of the inline fast paths below against the slow ones on this host (boundaries, ties,
 * signed zeros, infinities, NaN, every rounding mode): returns the number of mismatches, *cases the
 * number of comparisons, and *first the first failing input (bits) when there is one. */
unsigned x87_selftest(unsigned *cases, uint64_t *first);
extern unsigned x87_selftest_bad[3];
extern uint64_t x87_selftest_got[2];

/* Inline fast paths of the above for the usual cases: round to nearest (the game's mode) and toward
 * zero, values well inside the range. Adding and taking away 1.5 * 2^52 rounds a double to an
 * integer in the host's rounding mode, which is round to nearest even on every host here (the
 * default; nothing changes it; x87_selftest checks it at start).
 * The trick holds only for |v| < 2^51: then v + magic lies in (2^52, 2^53), where doubles are exactly
 * the integers, so the sum is v rounded to an integer and taking the constant away is exact. From 2^51
 * up the sum reaches 2^53 and beyond (spacing 2: odd integers were lost), and at -2^51 and below it
 * drops under 2^52 (spacing 1/2: halves were kept). Those values take the slow path, as do NaN,
 * infinities and the other rounding modes. Inside the range the results match the slow paths exactly,
 * signed zeros included. */
#define X87_RND_MAGIC 6755399441055744.0
#define X87_RND_LIM 2251799813685248.0      /* 2^51 */
static inline double x87_trunc_i(double v) {
    if (__builtin_expect(v > -4.0e15 && v < 4.0e15, 1)) {      /* the int64 conversion is exact far beyond this */
        double r = (double)(int64_t)v;
        return r != 0.0 ? r : v * 0.0;          /* (-1, 0) and -0 give -0, as ceil / floor do */
    }
    return x87_trunc(v);
}
static inline double x87_round_i(Cpu *c, double v) {
    if (__builtin_expect(v > -X87_RND_LIM && v < X87_RND_LIM, 1)) {
        uint32_t m = (c->fcw >> 10) & 3u;
        if (m == 0) return v == 0.0 ? v : (v + X87_RND_MAGIC) - X87_RND_MAGIC;
        if (m == 3) return x87_trunc_i(v);
    }
    return x87_round(c, v);
}
static inline int64_t x87_toint_i(Cpu *c, double v, int bits) {
    double lim = bits == 16 ? 32767.0 : 2147483647.0;
    if (__builtin_expect(bits != 64 && v > -lim - 1.0 && v < lim, 1)) {
        uint32_t m = (c->fcw >> 10) & 3u;
        if (m == 0) return (int64_t)((v + X87_RND_MAGIC) - X87_RND_MAGIC);
        if (m == 3) return (int64_t)v;
    }
    return x87_toint(c, v, bits);
}
void x87_fild64(Cpu *c, uint32_t a);
void x87_fistp64(Cpu *c, uint32_t a);               /* stores, does not pop */
double x87_ld80(uint32_t a);
void x87_st80(uint32_t a, double v);
void x87_fnsave(Cpu *c, uint32_t a);
void x87_frstor(Cpu *c, uint32_t a);
void x87_fninit(Cpu *c);
double x87_fprem(Cpu *c, double a, double b);
double x87_sin(double v);
double x87_cos(double v);
double x87_tan(double v);
double x87_atan2(double y, double x);
double x87_sqrt(double v);
double x87_f2xm1(double v);
double x87_scale(double v, double e);
double x87_yl2x(double x, double y);
double x87_abs(double v);

/* ---- MMX ----------------------------------------------------------------------- */
uint64_t mmx_paddw(uint64_t a, uint64_t b);
uint64_t mmx_paddd(uint64_t a, uint64_t b);
uint64_t mmx_paddsw(uint64_t a, uint64_t b);
uint64_t mmx_pmulhw(uint64_t a, uint64_t b);
uint64_t mmx_pmaddwd(uint64_t a, uint64_t b);
uint64_t mmx_psrlw(uint64_t a, uint32_t n);
uint64_t mmx_psrld(uint64_t a, uint32_t n);
uint64_t mmx_psrad(uint64_t a, uint32_t n);
uint64_t mmx_pslld(uint64_t a, uint32_t n);
uint64_t mmx_packuswb(uint64_t a, uint64_t b);
uint64_t mmx_packsswb(uint64_t a, uint64_t b);
uint64_t mmx_packssdw(uint64_t a, uint64_t b);
uint64_t mmx_punpcklbw(uint64_t a, uint64_t b);
uint64_t mmx_punpckhbw(uint64_t a, uint64_t b);
uint64_t mmx_punpcklwd(uint64_t a, uint64_t b);
uint64_t mmx_punpckhwd(uint64_t a, uint64_t b);
static inline uint64_t mmx_punpckldq(uint64_t a, uint64_t b) { return (a & 0xFFFFFFFFull) | (b << 32); }
static inline uint64_t mmx_punpckhdq(uint64_t a, uint64_t b) { return (a >> 32) | (b & 0xFFFFFFFF00000000ull); }
static inline uint64_t mmx_psrlq(uint64_t a, uint32_t n) { return n > 63 ? 0 : a >> n; }
static inline uint64_t mmx_psllq(uint64_t a, uint32_t n) { return n > 63 ? 0 : a << n; }

/* ---- registers in locals (lifted code) ------------------------------------------------
 * Lifted files define X86_LOCAL_REGS: each function copies the guest registers and flags into
 * locals on entry (X86_LOAD) and writes them back only where other code can see them, around
 * calls that take the Cpu (X86_CALL; X86_FLAGCALL for the helpers that only use the flags) and
 * before returns (X86_RET, TRAP). See localize() in tools/lifter/emit.py. The x87 and MMX state
 * stays in the Cpu. */
#ifdef X86_LOCAL_REGS
#undef EAX
#undef ECX
#undef EDX
#undef EBX
#undef ESP
#undef EBP
#undef ESI
#undef EDI
#undef CF
#undef PF
#undef AF
#undef ZF
#undef SF
#undef OF
#define EAX r_eax
#define ECX r_ecx
#define EDX r_edx
#define EBX r_ebx
#define ESP r_esp
#define EBP r_ebp
#define ESI r_esi
#define EDI r_edi
#define CF f_cf
#define PF f_pf
#define AF f_af
#define ZF f_zf
#define SF f_sf
#define OF f_of
#undef X86_MEMB
#define X86_MEMB x86_m
/* Flags travel only where the flag liveness of tools/lifter/emit.py says they are read: a function
 * loads the flags it reads before writing (mask m: CF 1, PF 2, AF 4, ZF 8, SF 16, OF 32), a lifted
 * call passes the callee's inputs and takes back those read after it, a return leaves the ones its
 * callers read. Flags outside a mask stay as they are in the Cpu. DF lives in the Cpu (cld/std are
 * rare; the string helpers read it there). */
#define X86_LOADM(m, rm) \
    uint8_t *const x86_m = x86_mem; \
    uint32_t r_eax = ((rm) & 1) ? c->r[0] : 0, r_ecx = ((rm) & 2) ? c->r[1] : 0, \
             r_edx = ((rm) & 4) ? c->r[2] : 0, r_ebx = ((rm) & 8) ? c->r[3] : 0, \
             r_esp = c->r[4], r_ebp = ((rm) & 32) ? c->r[5] : 0, \
             r_esi = ((rm) & 64) ? c->r[6] : 0, r_edi = ((rm) & 128) ? c->r[7] : 0; \
    uint8_t f_cf = ((m) & 1) ? c->cf : 0, f_pf = ((m) & 2) ? c->pf : 0, f_af = ((m) & 4) ? c->af : 0, \
            f_zf = ((m) & 8) ? c->zf : 0, f_sf = ((m) & 16) ? c->sf : 0, f_of = ((m) & 32) ? c->of : 0; \
    X86_ENTRY_COPY()
#define X86_LOAD() X86_LOADM(63, 255)
#define X86_SPILLF(m) ((void)(((m) & 1) && (c->cf = f_cf, 1)), (void)(((m) & 2) && (c->pf = f_pf, 1)), \
                       (void)(((m) & 4) && (c->af = f_af, 1)), (void)(((m) & 8) && (c->zf = f_zf, 1)), \
                       (void)(((m) & 16) && (c->sf = f_sf, 1)), (void)(((m) & 32) && (c->of = f_of, 1)))
#define X86_RELOADF(m) ((void)(((m) & 1) && (f_cf = c->cf, 1)), (void)(((m) & 2) && (f_pf = c->pf, 1)), \
                        (void)(((m) & 4) && (f_af = c->af, 1)), (void)(((m) & 8) && (f_zf = c->zf, 1)), \
                        (void)(((m) & 16) && (f_sf = c->sf, 1)), (void)(((m) & 32) && (f_of = c->of, 1)))
#define X86_SPILL_FLAGS() X86_SPILLF(63)
#define X86_RELOAD_FLAGS() X86_RELOADF(63)
#define X86_SPILLR() (c->r[0] = r_eax, c->r[1] = r_ecx, c->r[2] = r_edx, c->r[3] = r_ebx, \
                      c->r[4] = r_esp, c->r[5] = r_ebp, c->r[6] = r_esi, c->r[7] = r_edi)
#define X86_RELOADR() (r_eax = c->r[0], r_ecx = c->r[1], r_edx = c->r[2], r_ebx = c->r[3], \
                       r_esp = c->r[4], r_ebp = c->r[5], r_esi = c->r[6], r_edi = c->r[7])
/* registers by mask (bit i = r[i]), as the flags */
#define X86_SPILLRM(m) ((void)(((m) & 1) && (c->r[0] = r_eax, 1)), (void)(((m) & 2) && (c->r[1] = r_ecx, 1)), \
                        (void)(((m) & 4) && (c->r[2] = r_edx, 1)), (void)(((m) & 8) && (c->r[3] = r_ebx, 1)), \
                        (void)(((m) & 16) && (c->r[4] = r_esp, 1)), (void)(((m) & 32) && (c->r[5] = r_ebp, 1)), \
                        (void)(((m) & 64) && (c->r[6] = r_esi, 1)), (void)(((m) & 128) && (c->r[7] = r_edi, 1)))
#define X86_RELOADRM(m) ((void)(((m) & 1) && (r_eax = c->r[0], 1)), (void)(((m) & 2) && (r_ecx = c->r[1], 1)), \
                         (void)(((m) & 4) && (r_edx = c->r[2], 1)), (void)(((m) & 8) && (r_ebx = c->r[3], 1)), \
                         (void)(((m) & 16) && (r_esp = c->r[4], 1)), (void)(((m) & 32) && (r_ebp = c->r[5], 1)), \
                         (void)(((m) & 64) && (r_esi = c->r[6], 1)), (void)(((m) & 128) && (r_edi = c->r[7], 1)))
#define X86_SPILL() (X86_SPILLR(), X86_SPILL_FLAGS())
#define X86_RELOAD() (X86_RELOADR(), X86_RELOAD_FLAGS())
#define X86_CALL(e) do { X86_SPILL(); e; X86_RELOAD(); } while (0)
#define X86_CALLM(s, r, rs, rr, e) do { X86_SPILLRM(rs); X86_SPILLF(s); e; X86_RELOADRM(rr); X86_RELOADF(r); } while (0)
#define X86_TAILM(s, rs, e) do { X86_SPILLRM(rs); X86_SPILLF(s); e; if (x86_prof_on) x86_prof_ret(c); return; } while (0)
#define X86_FLAGCALL(e) ({ uint32_t x86_r_; X86_SPILL_FLAGS(); x86_r_ = (uint32_t)(e); X86_RELOAD_FLAGS(); x86_r_; })
#define X86_RET() do { X86_SPILL(); if (x86_prof_on) x86_prof_ret(c); return; } while (0)
/* p: the registers this function gives back unchanged (tools/lifter/preserve.py); callers keep
 * their own copies of those across the call. The PC check build (X86_CHECK_PRESERVE) verifies it. */
#ifdef X86_CHECK_PRESERVE
void x86_preserve_fail(Cpu *c, uint32_t mask);
#define X86_RETM(m, rm, p) do { uint32_t x86_bad_ = 0; \
    if (((p) & 1) && r_eax != x86_e[0]) x86_bad_ |= 1; if (((p) & 2) && r_ecx != x86_e[1]) x86_bad_ |= 2; \
    if (((p) & 4) && r_edx != x86_e[2]) x86_bad_ |= 4; if (((p) & 8) && r_ebx != x86_e[3]) x86_bad_ |= 8; \
    if (((p) & 32) && r_ebp != x86_e[5]) x86_bad_ |= 32; if (((p) & 64) && r_esi != x86_e[6]) x86_bad_ |= 64; \
    if (((p) & 128) && r_edi != x86_e[7]) x86_bad_ |= 128; \
    if (x86_bad_) x86_preserve_fail(c, x86_bad_); \
    X86_SPILLRM(rm); X86_SPILLF(m); if (x86_prof_on) x86_prof_ret(c); return; } while (0)
#define X86_ENTRY_COPY() const uint32_t x86_e[8] = { r_eax, r_ecx, r_edx, r_ebx, r_esp, r_ebp, r_esi, r_edi }
#else
#define X86_RETM(m, rm, p) do { X86_SPILLRM(rm); X86_SPILLF(m); if (x86_prof_on) x86_prof_ret(c); return; } while (0)
#define X86_ENTRY_COPY() (void)0
#endif
#undef TRAP
#define TRAP(addr, what) do { X86_SPILL(); x86_trap(c, (addr), (what)); return; } while (0)
#define PUSH32(c, v) do { uint32_t x86_v_ = (v); r_esp -= 4u; ST32(r_esp, x86_v_); } while (0)
#define POP32(c) (r_esp += 4u, LD32(r_esp - 4u))
#define X87_SW_AT(d) ((uint16_t)((c->fsw & 0x4700) | (((x87_b + (uint32_t)(d)) & 7u) << 11)))   /* fnstsw in a block (emit.py) */
/* bit 21 (ID) is kept in the Cpu: the game's "has CPUID" test flips it and reads it back */
#define x86_get_eflags(c) ((uint32_t)(f_cf | 2u | (f_pf << 2) | (f_af << 4) | (f_zf << 6) | (f_sf << 7) | 0x200u | ((c)->df << 10) | (f_of << 11)) | \
    (uint32_t)(c)->idf << 21)
#define x86_set_eflags(c, f) do { uint32_t x86_f_ = (f); f_cf = x86_f_ & 1; f_pf = (x86_f_ >> 2) & 1; f_af = (x86_f_ >> 4) & 1; \
    f_zf = (x86_f_ >> 6) & 1; f_sf = (x86_f_ >> 7) & 1; (c)->df = (x86_f_ >> 10) & 1; f_of = (x86_f_ >> 11) & 1; (c)->idf = (x86_f_ >> 21) & 1; } while (0)
#endif

#ifdef __cplusplus
}
#endif
#endif
