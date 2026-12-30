// Hashes of what the floating-point operations of lifted code (simd.h, simd_fp.h) give on random and edge operands with
// the default FPCR. RT_FPCR_DEFAULT ([lift] fpcr) must not change them: check_fma.sh builds this with and without it
// and compares the output.
#include "cpu.h"

#include <stdio.h>
#include <stdlib.h>

static uint64_t state = 0x9e3779b97f4a7c15ull;
static uint64_t rnd(void) { return state ^= state << 13, state ^= state >> 7, state ^= state << 17; }
static uint64_t hash;
static void mix(uint64_t v) { hash = (hash ^ v) * 0x9e3779b97f4a7c15ull, hash ^= hash >> 29; }

static uint32_t operand32(void) {
    static const uint32_t edges[] = {0, 1, 0x7fffff, 0x800000, 0x800001, 0x3f800000, 0x3f000000, 0x4b800000, 0x4f000000,
                                     0x7f7fffff, 0x7f800000, 0x7f800001, 0x7fc00000, 0x7fc12345};
    uint64_t r = rnd();
    if (r % 8 == 0) return edges[(r >> 8) % 14] | (uint32_t)(r >> 63) << 31;
    if (r % 8 == 1) return (uint32_t)(r >> 32);
    return (uint32_t)(r >> 40) | (uint32_t)(100 + (r >> 8) % 50) << 23 | (uint32_t)(r >> 63) << 31;
}
static uint64_t operand64(void) {
    static const uint64_t edges[] = {0, 1, 0xfffffffffffff, 0x10000000000000, 0x10000000000001, 0x3ff0000000000000,
                                     0x3fe0000000000000, 0x41e0000000000000, 0x43e0000000000000, 0x7fefffffffffffff,
                                     0x7ff0000000000000, 0x7ff0000000000001, 0x7ff8000000000000, 0x7ff8000012345678};
    uint64_t r = rnd(), m = rnd() >> 12;
    if (r % 8 == 0) return edges[(r >> 8) % 14] | r >> 63 << 63;
    if (r % 8 == 1) return rnd();
    return m | (1000 + (r >> 8) % 60) << 52 | r >> 63 << 63;
}

static Cpu cpu __attribute__((aligned(32)));

// One op, a constant as in lifted code, on vectors and on their first lanes.
#define OP(op)                                                                                                        \
    static void do_##op(Cpu *c) {                                                                                     \
        uint32_t s[3][4];                                                                                             \
        uint64_t d[3][2], h[4];                                                                                       \
        for (int k = 0; k < 12; k++) s[k / 4][k % 4] = operand32(), d[k / 2 % 3][k % 2] = operand64();                \
        vf32 a[3], r;                                                                                                 \
        vf64 b[3], w;                                                                                                 \
        memcpy(a, s, sizeof a), memcpy(b, d, sizeof b);                                                               \
        r = vop_s(c, op, a[0], a[1], a[2]), w = vop_d(c, op, b[0], b[1], b[2]);                                       \
        memcpy(h, &r, 16), memcpy(h + 2, &w, 16);                                                                     \
        for (int k = 0; k < 4; k++) mix(h[k]);                                                                        \
        mix(fb_s(op_s(c, op, a[0][0], a[1][0], a[2][0]))), mix(fb_d(op_d(c, op, b[0][0], b[1][0], b[2][0])));         \
    }
#define EACH_OP(X)                                                                                                    \
    X(FOP_ADD) X(FOP_SUB) X(FOP_MUL) X(FOP_MULX) X(FOP_NMUL) X(FOP_DIV) X(FOP_ABD) X(FOP_SQRT) X(FOP_MADD) X(FOP_RECPS) \
    X(FOP_RSQRTS) X(FOP_MAX) X(FOP_MIN) X(FOP_MAXNM) X(FOP_MINNM)
EACH_OP(OP)

static void do_convert(Cpu *c) {
    uint32_t s = operand32();
    uint64_t d = operand64();
    mix(fb_d(simd_s2d(c, fv_s(s)))), mix(fb_s(simd_d2s(c, fv_d(d))));
    for (int rm = 0; rm < 6; rm++) mix(fb_s(frint_s(c, fv_s(s), rm))), mix(fb_d(frint_d(c, fv_d(d), rm)));
    for (int k = 0; k < 8; k++) {
        int bits = k & 1 ? 64 : 32, rm = k >> 1 & 3, uns = k >> 2;
        mix(toint_s(c, fv_s(s), rm, (int)(d % 32), bits, uns)), mix(toint_d(c, fv_d(d), rm, 0, bits, uns));
        mix(fb_s(fromint_s(c, d, bits, uns, (int)(s % 32)))), mix(fb_d(fromint_d(c, d, bits, uns, 0)));
    }
    mix(fb_s(recpe_s(c, fv_s(s)))), mix(fb_d(recpe_d(c, fv_d(d))));
    mix(fb_s(rsqrte_s(c, fv_s(s)))), mix(fb_d(rsqrte_d(c, fv_d(d))));
}

int main(int argc, char **argv) {
    static const struct { const char *name; void (*run)(Cpu *c); } GROUPS[] = {
#define ENTRY(op) {#op, do_##op},
        EACH_OP(ENTRY) {"convert", do_convert},
    };
    long n = argc > 1 ? atol(argv[1]) : 1000000;
    rt_fpcr_sync(&cpu);
    for (size_t g = 0; g < sizeof GROUPS / sizeof *GROUPS; g++) {
        hash = 0;
        for (long i = 0; i < n; i++) GROUPS[g].run(&cpu);
        printf("%-10s %016llx\n", GROUPS[g].name, (unsigned long long)hash);
    }
    return 0;
}
