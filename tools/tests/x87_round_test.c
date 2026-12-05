/* Host test of the x87 rounding helpers (src/x86/x86.h fast paths, src/x86/x86.c reference paths).
 *
 *   gcc -O2 -std=gnu11 -Isrc/x86 -o x87_round_test tools/tests/x87_round_test.c src/x86/x86.c -lm
 *   (CMake target x87_round_test; `ctest` in the PC build folder runs it)
 *
 * 1. x87_selftest: the boundary corpus the runtime also runs at every start (PC, PS3, Vita).
 * 2. Fast against reference over a few million random doubles of every magnitude, plus values packed
 *    around the fast paths' limits, in all four guest rounding modes: any difference fails.
 * 3. The reference against the C library (fesetround + nearbyint, an independent implementation).
 *    Differences in value fail. A difference only in the sign of a zero result is counted and
 *    reported, not failed: x87_round gives +0 for inputs in [-0.5, -0) in round-to-nearest where the
 *    x87 gives -0 (frndint only; fist cannot tell). That is how the helper has always behaved and the
 *    deterministic reference was recorded with it; it is listed as an open item in
 *    docs/perf/ps3-vita-progress.md, not changed here.
 * Built with optimisation on purpose: the helpers must not be folded away or contracted. */
#include <fenv.h>
#include <float.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include "x86.h"

uint8_t *x86_mem;
void x86_trap(Cpu *c, uint32_t a, const char *s) { (void)c; (void)a; (void)s; }

static uint64_t rng_s = 0x9E3779B97F4A7C15ull;
static uint64_t rng(void) { rng_s ^= rng_s << 13; rng_s ^= rng_s >> 7; rng_s ^= rng_s << 17; return rng_s; }
static uint64_t bits(double v) { uint64_t u; memcpy(&u, &v, 8); return u; }
static double from_bits(uint64_t u) { double v; memcpy(&v, &u, 8); return v; }
static int same(double a, double b) { return (a != a && b != b) || bits(a) == bits(b); }

static unsigned long long n_cases, n_fast_bad, n_lib_bad, n_zero_sign, n_zero_other;

static void check(unsigned mode, double vin) {
    static const int FE[4] = {FE_TONEAREST, FE_DOWNWARD, FE_UPWARD, FE_TOWARDZERO};
    volatile double v = vin;
    Cpu c;
    double fast, slow, lib;
    int b;
    memset(&c, 0, sizeof c);
    c.fcw = (uint16_t)(0x037f | (mode << 10));
    fast = x87_round_i(&c, v); slow = x87_round(&c, v);
    n_cases++;
    if (!same(fast, slow)) {
        if (n_fast_bad++ < 10) printf("FAST != REFERENCE round mode %u input %.17g (%016" PRIx64 "): fast %.17g reference %.17g\n", mode, vin, bits(vin), fast, slow);
    }
    if (!same(x87_trunc_i(v), x87_trunc(v))) {
        if (n_fast_bad++ < 10) printf("FAST != REFERENCE trunc input %.17g: fast %.17g reference %.17g\n", vin, x87_trunc_i(v), x87_trunc(v));
    }
    for (b = 16; b <= 64; b *= 2)
        if (x87_toint_i(&c, v, b) != x87_toint(&c, v, b)) {
            if (n_fast_bad++ < 10) printf("FAST != REFERENCE toint%d mode %u input %.17g: fast %" PRId64 " reference %" PRId64 "\n", b, mode, vin,
                                          x87_toint_i(&c, v, b), x87_toint(&c, v, b));
        }
    fesetround(FE[mode]);
    lib = nearbyint(v);
    fesetround(FE_TONEAREST);
    if (!same(slow, lib)) {
        if (slow == 0.0 && lib == 0.0) { n_zero_sign++; if (mode != 0 || !(vin < 0.0 && vin >= -0.5)) n_zero_other++; }
        else if (n_lib_bad++ < 10) printf("REFERENCE != LIBRARY round mode %u input %.17g: reference %.17g library %.17g\n", mode, vin, slow, lib);
    }
    {   /* fist against the library: out-of-range and NaN give the x87's "integer indefinite" */
        double r = lib;
        for (b = 16; b <= 64; b *= 2) {
            int64_t want, got = x87_toint(&c, v, b);
            double lo = b == 16 ? -32768.0 : b == 32 ? -2147483648.0 : -9223372036854775808.0;
            double hi = b == 16 ? 32767.0 : b == 32 ? 2147483647.0 : 9223372036854774784.0;
            want = (r != r || r < lo || r > hi) ? (b == 16 ? -32768 : b == 32 ? -2147483647 - 1 : INT64_MIN) : (int64_t)r;
            if (got != want && n_lib_bad++ < 10) printf("REFERENCE != LIBRARY fist%d mode %u input %.17g: reference %" PRId64 " library %" PRId64 "\n", b, mode, vin, got, want);
        }
    }
}

int main(void) {
    static const double edge[] = {0.0, 0.5, 1.5, 2.5, 32767.5, 32768.0, 2147483647.5, 2147483648.0, 1125899906842624.0,
                                  2251799813685248.0, 4.0e15, 4503599627370496.0, 9007199254740992.0, 9223372036854775808.0};
    unsigned mode, i, st_n = 0, st_bad;
    uint64_t first = 0;
    long k;
    printf("host rounding mode %d (FE_TONEAREST %d), FLT_EVAL_METHOD %d\n", fegetround(), FE_TONEAREST, (int)FLT_EVAL_METHOD);
    st_bad = x87_selftest(&st_n, &first);
    printf("x87_selftest: %u cases, %u mismatches%s\n", st_n, st_bad, st_bad ? " (FAIL)" : "");
    if (st_bad) printf("  first failing input bits %016" PRIx64 " = %.17g\n", first, from_bits(first));
    for (mode = 0; mode < 4; mode++) {
        for (i = 0; i < sizeof edge / sizeof edge[0]; i++) {
            uint64_t u = bits(edge[i]);
            for (k = -3000; k <= 3000; k++) {           /* every double near the edge, both signs */
                uint64_t w = u + (uint64_t)k;
                if (edge[i] == 0.0 && k < 0) continue;
                check(mode, from_bits(w)); check(mode, -from_bits(w));
            }
            for (k = -2000; k <= 2000; k++) { check(mode, edge[i] + k * 0.25); check(mode, -(edge[i] + k * 0.25)); }
        }
        for (k = 0; k < 1500000; k++) check(mode, from_bits(rng()));              /* any bit pattern: NaNs, infinities, denormals */
        for (k = 0; k < 1500000; k++) {                                           /* magnitudes 2^-4 .. 2^66, where rounding acts */
            uint64_t r = rng();
            uint64_t e = 1019u + (r >> 52) % 71u;
            check(mode, from_bits((r & 0x800FFFFFFFFFFFFFull) | (e << 52)));
        }
    }
    printf("%llu inputs: fast/reference mismatches %llu, reference/library value mismatches %llu, zero-sign-only differences %llu\n",
           n_cases, n_fast_bad, n_lib_bad, n_zero_sign);
    if (n_zero_other) printf("%llu zero-sign differences outside round-to-nearest [-0.5, -0): unexpected\n", n_zero_other);
    if (st_bad || n_fast_bad || n_lib_bad || n_zero_other) { printf("FAIL\n"); return 1; }
    printf("PASS\n");
    return 0;
}
