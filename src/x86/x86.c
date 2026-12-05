/* Out-of-line helpers for lifted x86 code. */
#include "x86.h"

#include <math.h>

const uint8_t x86_parity[256] = {
#define P2(n) n, n ^ 1, n ^ 1, n
#define P4(n) P2(n), P2(n ^ 1), P2(n ^ 1), P2(n)
#define P6(n) P4(n), P4(n ^ 1), P4(n ^ 1), P4(n)
    P6(1), P6(0), P6(0), P6(1)
};

static void set_szp(Cpu *c, uint32_t r, uint32_t bits) {
    uint32_t mask = bits == 32 ? 0xFFFFFFFFu : ((1u << bits) - 1);
    r &= mask;
    ZF = r == 0;
    SF = (r >> (bits - 1)) & 1;
    PF = PAR(r);
}

uint32_t x86_rcl(Cpu *c, uint32_t v, uint32_t n, uint32_t bits) {
    uint32_t mask = bits == 32 ? 0xFFFFFFFFu : ((1u << bits) - 1);
    n = (n & 31) % (bits + 1);
    v &= mask;
    while (n--) {
        uint32_t out = (v >> (bits - 1)) & 1;
        v = ((v << 1) | CF) & mask;
        CF = (uint8_t)out;
    }
    OF = (uint8_t)(((v >> (bits - 1)) & 1) ^ CF);
    return v;
}

uint32_t x86_rcr(Cpu *c, uint32_t v, uint32_t n, uint32_t bits) {
    uint32_t mask = bits == 32 ? 0xFFFFFFFFu : ((1u << bits) - 1);
    n = (n & 31) % (bits + 1);
    v &= mask;
    OF = (uint8_t)(((v >> (bits - 1)) & 1) ^ CF);
    while (n--) {
        uint32_t out = v & 1;
        v = (v >> 1) | ((uint32_t)CF << (bits - 1));
        CF = (uint8_t)out;
    }
    return v;
}

uint32_t x86_shld(Cpu *c, uint32_t a, uint32_t b, uint32_t n, uint32_t bits) {
    uint32_t r;
    n &= 31;
    if (!n) return a;
    if (bits == 32) {
        r = (a << n) | (b >> (32 - n));
        CF = (a >> (32 - n)) & 1;
    } else {
        uint32_t t = (a << 16) | (b & 0xFFFF);
        r = n <= 16 ? ((t << n) >> 16) & 0xFFFF : 0;
        CF = n <= 16 ? (a >> (16 - n)) & 1 : 0;
    }
    OF = (uint8_t)(((r ^ a) >> (bits - 1)) & 1);
    set_szp(c, r, bits);
    return r;
}

uint32_t x86_shrd(Cpu *c, uint32_t a, uint32_t b, uint32_t n, uint32_t bits) {
    uint32_t r;
    n &= 31;
    if (!n) return a;
    if (bits == 32) {
        r = (a >> n) | (b << (32 - n));
        CF = (a >> (n - 1)) & 1;
    } else {
        uint32_t t = ((b & 0xFFFF) << 16) | (a & 0xFFFF);
        r = n <= 16 ? (t >> n) & 0xFFFF : 0;
        CF = n <= 16 ? (a >> (n - 1)) & 1 : 0;
    }
    OF = (uint8_t)(((r ^ a) >> (bits - 1)) & 1);
    set_szp(c, r, bits);
    return r;
}

/* ---- string instructions --------------------------------------------------------- */
static uint32_t ld(uint32_t a, uint32_t size) {
    return size == 1 ? LD8(a) : size == 2 ? LD16(a) : LD32(a);
}
static void st(uint32_t a, uint32_t size, uint32_t v) {
    if (size == 1) ST8(a, (uint8_t)v); else if (size == 2) ST16(a, (uint16_t)v); else ST32(a, v);
}
static void sub_flags(Cpu *c, uint32_t a, uint32_t b, uint32_t size) {
    uint32_t bits = size * 8;
    uint32_t mask = bits == 32 ? 0xFFFFFFFFu : ((1u << bits) - 1);
    uint32_t r = (a - b) & mask;
    CF = a < b;
    OF = (uint8_t)((((a ^ b) & (a ^ r)) >> (bits - 1)) & 1);
    AF = (uint8_t)(((a ^ b ^ r) >> 4) & 1);
    set_szp(c, r, bits);
}

void x86_movs(Cpu *c, uint32_t size, int rep) {
    uint32_t step = DF ? (uint32_t)-(int32_t)size : size;
    if (!rep) { st(EDI, size, ld(ESI, size)); ESI += step; EDI += step; return; }
    if (!DF && size == 1) {
        /* ascending byte copy: overlap must behave like the instruction, not like memmove */
        uint8_t *d = X86_PTR(EDI), *s = X86_PTR(ESI);
        uint32_t n = ECX;
        if (d + n <= s || s + n <= d) memcpy(d, s, n); else while (n--) *d++ = *s++;
        ESI += ECX; EDI += ECX; ECX = 0;
        return;
    }
    if (!DF && size == 4) {
        uint8_t *d = X86_PTR(EDI), *s = X86_PTR(ESI);
        uint32_t n = ECX * 4u;
        if (d + n <= s || s + n <= d) { memcpy(d, s, n); ESI += n; EDI += n; ECX = 0; return; }
    }
    while (ECX) { st(EDI, size, ld(ESI, size)); ESI += step; EDI += step; ECX--; }
}

void x86_stos(Cpu *c, uint32_t size, int rep) {
    uint32_t step = DF ? (uint32_t)-(int32_t)size : size;
    if (!rep) { st(EDI, size, EAX); EDI += step; return; }
    while (ECX) { st(EDI, size, EAX); EDI += step; ECX--; }
}

void x86_lods(Cpu *c, uint32_t size, int rep) {
    uint32_t step = DF ? (uint32_t)-(int32_t)size : size;
    do {
        uint32_t v;
        if (rep && !ECX) break;
        v = ld(ESI, size);
        if (size == 1) EAX = (EAX & ~0xFFu) | v; else if (size == 2) EAX = (EAX & ~0xFFFFu) | v; else EAX = v;
        ESI += step;
        if (rep) ECX--;
    } while (rep);
}

void x86_scas(Cpu *c, uint32_t size, int rep) {
    uint32_t step = DF ? (uint32_t)-(int32_t)size : size;
    uint32_t mask = size == 4 ? 0xFFFFFFFFu : ((1u << (size * 8)) - 1);
    uint32_t a = EAX & mask;
    if (!rep) { sub_flags(c, a, ld(EDI, size), size); EDI += step; return; }
    while (ECX) {
        sub_flags(c, a, ld(EDI, size), size);
        EDI += step; ECX--;
        if (rep == 1 ? !ZF : ZF) break;
    }
}

void x86_cmps(Cpu *c, uint32_t size, int rep) {
    uint32_t step = DF ? (uint32_t)-(int32_t)size : size;
    if (!rep) { sub_flags(c, ld(ESI, size), ld(EDI, size), size); ESI += step; EDI += step; return; }
    while (ECX) {
        sub_flags(c, ld(ESI, size), ld(EDI, size), size);
        ESI += step; EDI += step; ECX--;
        if (rep == 1 ? !ZF : ZF) break;
    }
}

/* ---- division -------------------------------------------------------------------- */
void x86_div8(Cpu *c, uint32_t d) {
    uint32_t n = EAX & 0xFFFF;
    d &= 0xFF;
    if (!d) { x86_trap(c, 0, "divide by zero"); return; }
    EAX = (EAX & ~0xFFFFu) | ((n / d) & 0xFF) | (((n % d) & 0xFF) << 8);
}
void x86_div16(Cpu *c, uint32_t d) {
    uint32_t n = ((EDX & 0xFFFF) << 16) | (EAX & 0xFFFF);
    d &= 0xFFFF;
    if (!d) { x86_trap(c, 0, "divide by zero"); return; }
    EAX = (EAX & ~0xFFFFu) | ((n / d) & 0xFFFF);
    EDX = (EDX & ~0xFFFFu) | ((n % d) & 0xFFFF);
}
void x86_div32(Cpu *c, uint32_t d) {
    uint64_t n = ((uint64_t)EDX << 32) | EAX;
    if (!d) { x86_trap(c, 0, "divide by zero"); return; }
    EAX = (uint32_t)(n / d);
    EDX = (uint32_t)(n % d);
}
void x86_idiv8(Cpu *c, uint32_t d) {
    int32_t n = (int16_t)EAX, s = (int8_t)d;
    if (!s) { x86_trap(c, 0, "divide by zero"); return; }
    EAX = (EAX & ~0xFFFFu) | ((uint32_t)(n / s) & 0xFF) | (((uint32_t)(n % s) & 0xFF) << 8);
}
void x86_idiv16(Cpu *c, uint32_t d) {
    int32_t n = (int32_t)(((EDX & 0xFFFF) << 16) | (EAX & 0xFFFF)), s = (int16_t)d;
    if (!s) { x86_trap(c, 0, "divide by zero"); return; }
    EAX = (EAX & ~0xFFFFu) | ((uint32_t)(n / s) & 0xFFFF);
    EDX = (EDX & ~0xFFFFu) | ((uint32_t)(n % s) & 0xFFFF);
}
void x86_idiv32(Cpu *c, uint32_t d) {
    int64_t n = (int64_t)(((uint64_t)EDX << 32) | EAX);
    int32_t s = (int32_t)d;
    if (!s) { x86_trap(c, 0, "divide by zero"); return; }
    if (s == -1) { EAX = (uint32_t)(0 - (uint64_t)n); EDX = 0; return; }
    EAX = (uint32_t)(n / s);
    EDX = (uint32_t)(n % s);
}

/* ---- x87 ------------------------------------------------------------------------- */
/* floor and ceil with the sign of a zero result fixed by IEEE 754 (it is the argument's: floor(-0) and
 * ceil(-0.3) are -0), whatever the platform's C library does. On the PS3 the start-up self-test found
 * the inline truncation and x87_trunc apart in 21 inputs per mode, the count of the corpus's inputs in
 * (-1, -0]; the inline path's PPU code was read and is right, which leaves the library's floor/ceil
 * returning +0 there (to be confirmed by the self-test's detail line on the console). On the PC this
 * changes no result. */
static double zfloor(double v) { double r = floor(v); return r == 0.0 ? v * 0.0 : r; }
static double zceil(double v) { double r = ceil(v); return r == 0.0 ? v * 0.0 : r; }

double x87_round(Cpu *c, double v) {
    switch ((c->fcw >> 10) & 3) {
    case 0: {
        /* round half to even, independent of the host rounding mode */
        double f = zfloor(v), d = v - f;
        if (d > 0.5) return f + 1.0;
        if (d < 0.5) return f;
        return fmod(f, 2.0) == 0.0 ? f : f + 1.0;
    }
    case 1: return zfloor(v);
    case 2: return zceil(v);
    default: return v < 0 ? zceil(v) : zfloor(v);
    }
}

double x87_trunc(double v) { return v < 0 ? zceil(v) : zfloor(v); }

int64_t x87_toint(Cpu *c, double v, int bits) {
    double r;
    if (v != v) return bits == 16 ? (int64_t)(int16_t)0x8000 : bits == 32 ? (int64_t)(int32_t)0x80000000u : INT64_MIN;
    r = x87_round(c, v);
    if (bits == 16) return (r < -32768.0 || r > 32767.0) ? (int64_t)(int16_t)0x8000 : (int64_t)r;
    if (bits == 32) return (r < -2147483648.0 || r > 2147483647.0) ? (int64_t)(int32_t)0x80000000u : (int64_t)r;
    if (r < -9223372036854775808.0 || r >= 9223372036854775808.0) return INT64_MIN;
    return (int64_t)r;
}

/* The inline fast paths (x86.h) against the slow ones above, on values where they could part: around
 * zero, the ties, the integer limits of fist, 2^51..2^53 (where the magic-constant rounding stops
 * working), huge values, denormals, infinities and NaN, in all four rounding modes. volatile keeps
 * the compiler from folding the comparisons at build time: what is checked is this host's arithmetic
 * and rounding mode. */
static int same_bits(double a, double b) {
    uint64_t x, y;
    if (a != a && b != b) return 1;
    memcpy(&x, &a, 8); memcpy(&y, &b, 8);
    return x == y;
}
unsigned x87_selftest_bad[3];            /* differences by helper: round, trunc, toint */
uint64_t x87_selftest_got[2];           /* the first trunc difference: fast result, reference result (bits) */
unsigned x87_selftest(unsigned *cases, uint64_t *first) {
    static const double base[] = {
        0.0, 0.25, 0.5, 0.75, 1.0, 1.5, 2.0, 2.5, 3.5, 1e-300, 4.9406564584124654e-324, 2.2250738585072014e-308,
        32766.5, 32767.0, 32767.5, 32768.0, 32768.5, 65535.5,
        2147483646.5, 2147483647.0, 2147483647.5, 2147483648.0, 2147483648.5, 4294967295.5,
        1125899906842623.5, 1125899906842624.0,                         /* 2^50 */
        2251799813685247.0, 2251799813685247.5, 2251799813685248.0, 2251799813685248.5, 2251799813685249.0,   /* 2^51 */
        3999999999999999.0, 4000000000000000.0, 4000000000000001.0,
        4503599627370495.0, 4503599627370495.5, 4503599627370496.0, 4503599627370497.0,                       /* 2^52 */
        9007199254740991.0, 9007199254740992.0, 9007199254740994.0,                                           /* 2^53 */
        9223372036854774784.0, 9223372036854775808.0, 18446744073709551616.0, 1e300, 1.7976931348623157e308 };
    volatile double in;
    unsigned mode, i, s, k, n = 0, bad = 0;
    Cpu cpu;
    memset(&cpu, 0, sizeof cpu);
    for (mode = 0; mode < 4; mode++) {
        cpu.fcw = (uint16_t)(0x037f | (mode << 10));
        for (i = 0; i < sizeof base / sizeof base[0] + 2; i++)
            for (s = 0; s < 2; s++)
                for (k = 0; k < 3; k++) {       /* the value, and its neighbours one step down and up */
                    double v = i < sizeof base / sizeof base[0] ? base[i] : i == sizeof base / sizeof base[0] ? INFINITY : NAN;
                    int b, ok;
                    if (k && v == v && v != INFINITY) {
                        uint64_t u;
                        memcpy(&u, &v, 8);
                        if (k == 1) { if (!u) continue; u--; } else u++;
                        memcpy(&v, &u, 8);
                    } else if (k) continue;
                    in = s ? -v : v;
                    ok = 1;
                    if (!same_bits(x87_round_i(&cpu, in), x87_round(&cpu, in))) { ok = 0; x87_selftest_bad[0]++; }
                    if (!same_bits(x87_trunc_i(in), x87_trunc(in))) {
                        if (ok && !x87_selftest_bad[1]) { double a = x87_trunc_i(in), r = x87_trunc(in); memcpy(&x87_selftest_got[0], &a, 8); memcpy(&x87_selftest_got[1], &r, 8); }
                        ok = 0; x87_selftest_bad[1]++;
                    }
                    for (b = 16; b <= 64; b *= 2) if (x87_toint_i(&cpu, in, b) != x87_toint(&cpu, in, b)) { ok = 0; x87_selftest_bad[2]++; }
                    n++;
                    if (!ok && !bad++ && first) { double t = in; memcpy(first, &t, 8); }
                }
    }
    if (cases) *cases = n;
    return bad;
}

void x87_fild64(Cpu *c, uint32_t a) {
    int64_t v = (int64_t)LD64(a);
    FPUSH(c, (double)v);
    c->sti[c->ftop] = v;
    c->stiv[c->ftop] = 1;
}

void x87_fistp64(Cpu *c, uint32_t a) {
    uint32_t t = c->ftop & 7;
    /* the compiler copies 64-bit values with fild/fistp pairs; keep those exact */
    if (c->stiv[t] && c->st[t] == (double)c->sti[t]) ST64(a, (uint64_t)c->sti[t]);
    else ST64(a, (uint64_t)x87_toint(c, c->st[t], 64));
}

double x87_ld80(uint32_t a) {
    uint64_t m = LD64(a);
    uint32_t se = LD16(a + 8);
    int e = (int)(se & 0x7FFF);
    double v;
    if (e == 0 && m == 0) v = 0.0;
    else if (e == 0x7FFF) v = (m << 1) ? NAN : INFINITY;
    else v = ldexp((double)m, e - 16383 - 63);
    return (se & 0x8000) ? -v : v;
}

void x87_st80(uint32_t a, double v) {
    uint64_t m = 0;
    uint32_t se = 0;
    if (v != v) { m = 0xC000000000000000ull; se = 0x7FFF; }
    else {
        if (signbit(v)) { se = 0x8000; v = -v; }
        if (v == INFINITY) { m = 0x8000000000000000ull; se |= 0x7FFF; }
        else if (v != 0.0) {
            int e;
            double f = frexp(v, &e);        /* v = f * 2^e, 0.5 <= f < 1 */
            m = (uint64_t)ldexp(f, 64);
            se |= (uint32_t)(e - 1 + 16383) & 0x7FFF;
        }
    }
    ST64(a, m);
    ST16(a + 8, (uint16_t)se);
}

void x87_fninit(Cpu *c) {
    c->ftop = 0;
    c->fcw = 0x037F;
    c->fsw = 0;
    memset(c->stiv, 0, sizeof c->stiv);
}

void x87_fnsave(Cpu *c, uint32_t a) {
    int i;
    ST32(a, c->fcw);
    ST32(a + 4, x87_sw(c));
    ST32(a + 8, 0);
    ST32(a + 12, 0); ST32(a + 16, 0); ST32(a + 20, 0); ST32(a + 24, 0);
    for (i = 0; i < 8; i++) x87_st80(a + 28 + i * 10, ST(i));
    x87_fninit(c);
}

void x87_frstor(Cpu *c, uint32_t a) {
    int i;
    uint32_t sw = LD32(a + 4);
    c->fcw = (uint16_t)LD32(a);
    c->fsw = (uint16_t)(sw & 0x4700);
    c->ftop = (sw >> 11) & 7;
    for (i = 0; i < 8; i++) { ST(i) = x87_ld80(a + 28 + i * 10); c->stiv[(c->ftop + i) & 7] = 0; }
}

double x87_fprem(Cpu *c, double a, double b) {
    c->fsw &= (uint16_t)~0x0400;    /* C2 clear: reduction complete */
    return fmod(a, b);
}
double x87_sin(double v) { return sin(v); }
double x87_cos(double v) { return cos(v); }
double x87_tan(double v) { return tan(v); }
double x87_atan2(double y, double x) { return atan2(y, x); }
double x87_sqrt(double v) { return sqrt(v); }
double x87_f2xm1(double v) { return expm1(v * 0.69314718055994530942); }
double x87_scale(double v, double e) { return ldexp(v, (int)(e < 0 ? ceil(e) : floor(e))); }
double x87_yl2x(double x, double y) { return y * log2(x); }
double x87_abs(double v) { return fabs(v); }

/* ---- MMX ------------------------------------------------------------------------- */
#define W(v, i) ((uint16_t)((v) >> ((i) * 16)))
#define D(v, i) ((uint32_t)((v) >> ((i) * 32)))
#define B(v, i) ((uint8_t)((v) >> ((i) * 8)))

static uint64_t pack4(uint16_t w0, uint16_t w1, uint16_t w2, uint16_t w3) {
    return (uint64_t)w0 | ((uint64_t)w1 << 16) | ((uint64_t)w2 << 32) | ((uint64_t)w3 << 48);
}
static int16_t sat16(int32_t v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : (int16_t)v; }
static uint8_t satu8(int16_t v) { return v > 255 ? 255 : v < 0 ? 0 : (uint8_t)v; }
static int8_t sat8(int16_t v) { return v > 127 ? 127 : v < -128 ? -128 : (int8_t)v; }

uint64_t mmx_paddw(uint64_t a, uint64_t b) {
    return pack4(W(a, 0) + W(b, 0), W(a, 1) + W(b, 1), W(a, 2) + W(b, 2), W(a, 3) + W(b, 3));
}
uint64_t mmx_paddd(uint64_t a, uint64_t b) {
    return (uint64_t)(uint32_t)(D(a, 0) + D(b, 0)) | ((uint64_t)(uint32_t)(D(a, 1) + D(b, 1)) << 32);
}
uint64_t mmx_paddsw(uint64_t a, uint64_t b) {
    uint16_t w[4]; int i;
    for (i = 0; i < 4; i++) w[i] = (uint16_t)sat16((int16_t)W(a, i) + (int16_t)W(b, i));
    return pack4(w[0], w[1], w[2], w[3]);
}
uint64_t mmx_pmulhw(uint64_t a, uint64_t b) {
    uint16_t w[4]; int i;
    for (i = 0; i < 4; i++) w[i] = (uint16_t)(((int32_t)(int16_t)W(a, i) * (int16_t)W(b, i)) >> 16);
    return pack4(w[0], w[1], w[2], w[3]);
}
uint64_t mmx_pmaddwd(uint64_t a, uint64_t b) {
    uint32_t lo = (uint32_t)((int32_t)(int16_t)W(a, 0) * (int16_t)W(b, 0)) + (uint32_t)((int32_t)(int16_t)W(a, 1) * (int16_t)W(b, 1));
    uint32_t hi = (uint32_t)((int32_t)(int16_t)W(a, 2) * (int16_t)W(b, 2)) + (uint32_t)((int32_t)(int16_t)W(a, 3) * (int16_t)W(b, 3));
    return (uint64_t)lo | ((uint64_t)hi << 32);
}
uint64_t mmx_psrlw(uint64_t a, uint32_t n) {
    if (n > 15) return 0;
    return pack4(W(a, 0) >> n, W(a, 1) >> n, W(a, 2) >> n, W(a, 3) >> n);
}
uint64_t mmx_psrld(uint64_t a, uint32_t n) {
    if (n > 31) return 0;
    return (uint64_t)(D(a, 0) >> n) | ((uint64_t)(D(a, 1) >> n) << 32);
}
uint64_t mmx_psrad(uint64_t a, uint32_t n) {
    if (n > 31) n = 31;
    return (uint64_t)(uint32_t)((int32_t)D(a, 0) >> n) | ((uint64_t)(uint32_t)((int32_t)D(a, 1) >> n) << 32);
}
uint64_t mmx_pslld(uint64_t a, uint32_t n) {
    if (n > 31) return 0;
    return (uint64_t)(uint32_t)(D(a, 0) << n) | ((uint64_t)(uint32_t)(D(a, 1) << n) << 32);
}
uint64_t mmx_packuswb(uint64_t a, uint64_t b) {
    uint64_t r = 0; int i;
    for (i = 0; i < 4; i++) r |= (uint64_t)satu8((int16_t)W(a, i)) << (i * 8);
    for (i = 0; i < 4; i++) r |= (uint64_t)satu8((int16_t)W(b, i)) << (32 + i * 8);
    return r;
}
uint64_t mmx_packsswb(uint64_t a, uint64_t b) {
    uint64_t r = 0; int i;
    for (i = 0; i < 4; i++) r |= (uint64_t)(uint8_t)sat8((int16_t)W(a, i)) << (i * 8);
    for (i = 0; i < 4; i++) r |= (uint64_t)(uint8_t)sat8((int16_t)W(b, i)) << (32 + i * 8);
    return r;
}
uint64_t mmx_packssdw(uint64_t a, uint64_t b) {
    return pack4((uint16_t)sat16((int32_t)D(a, 0)), (uint16_t)sat16((int32_t)D(a, 1)),
                 (uint16_t)sat16((int32_t)D(b, 0)), (uint16_t)sat16((int32_t)D(b, 1)));
}
uint64_t mmx_punpcklbw(uint64_t a, uint64_t b) {
    uint64_t r = 0; int i;
    for (i = 0; i < 4; i++) r |= ((uint64_t)B(a, i) << (i * 16)) | ((uint64_t)B(b, i) << (i * 16 + 8));
    return r;
}
uint64_t mmx_punpckhbw(uint64_t a, uint64_t b) {
    uint64_t r = 0; int i;
    for (i = 0; i < 4; i++) r |= ((uint64_t)B(a, i + 4) << (i * 16)) | ((uint64_t)B(b, i + 4) << (i * 16 + 8));
    return r;
}
uint64_t mmx_punpcklwd(uint64_t a, uint64_t b) { return pack4(W(a, 0), W(b, 0), W(a, 1), W(b, 1)); }
uint64_t mmx_punpckhwd(uint64_t a, uint64_t b) { return pack4(W(a, 2), W(b, 2), W(a, 3), W(b, 3)); }
