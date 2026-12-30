// The lane operations simd.h's sl_gen does in one go, against its loop over the lanes, for every size, shift and half on
// random registers and on the edges, the result in another register or in an operand's: XTN, SSHLL and USHLL first, then
// what sl_vec has.
//   clang -march=btver2 -I runtime library/test_lanes.c -o test_lanes && ./test_lanes
#include "cpu.h"

#include <stdio.h>

static uint64_t state = 0x9e3779b97f4a7c15ull;
static uint64_t rnd(void) { return state ^= state << 13, state ^= state >> 7, state ^= state << 17; }
static uint64_t val(void) {      // edges as often as anything
    static const uint16_t e[] = {0, 1, 0x7f, 0x80, 0xff, 0x100, 0x7fff, 0x8000, 0x8001, 0xffff, 0xff80, 0xfffe, 0x4000, 0xc000};
    switch (rnd() % 4) {
    case 0: return rnd();
    case 1: { uint64_t r = 0; for (int i = 0; i < 4; ++i) r = r << 16 | e[rnd() % 14]; return r; }
    case 2: { uint64_t r = 0; for (int i = 0; i < 8; ++i) r = r << 8 | (uint8_t)e[rnd() % 14]; return r; }
    default: { static const uint64_t q[] = {0x8000000080000000ull, 0x7fffffff7fffffffull, 0x8000000000000000ull, 0x7fffffffffffffffull, ~0ull, 0, 0x4000000040000000ull, 0xffffffff80000000ull}; return q[rnd() % 8]; }
    }
}
static _Alignas(32) Cpu a, b; static long bad, total;
#define N 1
#define M 2
static void run(int op, int sz, int ne, int d, int szd, int offd, int keep, int szn, int offn, int m, int szm, int offm, int bidx, uint64_t bimm) {
    for (int i = 0; i < 4; ++i) { uint64_t v[2] = {val(), val()}; memcpy(&a.v[i], v, 16); memcpy(&b.v[i], v, 16); }
    sl_gen(&a, op, sz, ne, d, szd, offd, keep, N, szn, offn, m, szm, offm, bidx, bimm);
    sl_loop(&b, op, sz, ne, d, szd, offd, keep, N, szn, offn, m, szm, offm, bidx, bimm);
    ++total;
    if (memcmp(a.v, b.v, sizeof a.v) && bad++ < 20) printf("MISMATCH op %d u %d sz %d ne %d d %d offd %d offn %d offm %d bidx %d imm %d: %016lx%016lx, not %016lx%016lx\n", op & 255, op >> 8, sz, ne, d, offd, offn, offm, bidx, (int)bimm,
        (uint64_t)(a.v[d] >> 64), (uint64_t)a.v[d], (uint64_t)(b.v[d] >> 64), (uint64_t)b.v[d]);
}
static long conversions(void) {
    static _Alignas(32) Cpu a, b;
    long bad = 0, total = 0;
    for (int round = 0; round < 20000; ++round)
        for (int sz = 0; sz < 3; ++sz)
            for (int half = 0; half < 2; ++half)
                for (int d = 0; d < 2; ++d) {   // register 1 is the operand
                    for (int i = 0; i < 2; ++i) {
                        uint64_t lo = rnd(), hi = rnd();
                        memcpy(&a.v[i], &(uint64_t[2]){lo, hi}, 16), memcpy(&b.v[i], &(uint64_t[2]){lo, hi}, 16);
                    }
                    int ne = 8 >> sz, op = round % 3 ? LOP_SHLLI | (round % 3 == 1 ? LOP_U : 0) : LOP_XTN;
                    int shift = (int)(rnd() % (8u << sz));
                    if (op == LOP_XTN) {
                        sl_gen(&a, op, sz, ne, d, sz, half * ne, half, 1, sz + 1, 0, -1, 0, 0, -1, 0);
                        sl_loop(&b, op, sz, ne, d, sz, half * ne, half, 1, sz + 1, 0, -1, 0, 0, -1, 0);
                    } else {
                        sl_gen(&a, op, sz, ne, d, sz + 1, 0, 0, 1, sz, half * ne, -1, 0, 0, -1, (uint64_t)shift);
                        sl_loop(&b, op, sz, ne, d, sz + 1, 0, 0, 1, sz, half * ne, -1, 0, 0, -1, (uint64_t)shift);
                    }
                    ++total;
                    if (!memcmp(a.v, b.v, sizeof a.v)) continue;
                    if (bad++ < 10) printf("MISMATCH op %#x size %d half %d shift %d register %d\n", op, sz, half, shift, d);
                }
    printf("lane conversions: %ld cases, %ld differ\n", total, bad);
    return bad;
}

int main(void) {
    int rounds = 2000;
    long conv = conversions();
    static const int lng[] = {LOP_ADDL, LOP_SUBL, LOP_ABDL, LOP_ABAL, LOP_MLAL, LOP_MLSL, LOP_MULL};
    static const int same2[] = {LOP_HADD, LOP_RHADD, LOP_HSUB, LOP_SQDMULH, LOP_SQRDMULH};
    static const int nar[] = {LOP_SQXTN, LOP_UQXTN, LOP_SQXTUN};
    static const int nsh[] = {LOP_SHRN, LOP_RSHRN, LOP_QSHRN, LOP_QRSHRN, LOP_QSHRUN, LOP_QRSHRUN};
    static const int hn[] = {LOP_ADDHN, LOP_RADDHN, LOP_SUBHN, LOP_RSUBHN};
    for (int r = 0; r < rounds; ++r) for (int sz = 0; sz < 3; ++sz) for (int Q = 0; Q < 2; ++Q) for (int d = 0; d < 3; ++d) for (int U = 0; U < 2; ++U) {
        int h = 8 >> sz, off = Q * h, u = U ? LOP_U : 0;
        for (int i = 0; i < 7; ++i) {
            run(lng[i] | u, sz, h, d, sz + 1, 0, 0, sz, off, M, sz, off, -1, 0);
            if (sz && i >= 4) run(lng[i] | u, sz, h, d, sz + 1, 0, 0, sz, off, M, sz, 0, (int)(rnd() % (16 >> sz)), 0);
        }
        run(LOP_ADDW | u, sz, h, d, sz + 1, 0, 0, sz + 1, 0, M, sz, off, -1, 0);
        run(LOP_SUBW | u, sz, h, d, sz + 1, 0, 0, sz + 1, 0, M, sz, off, -1, 0);
        run(LOP_SHLL, sz, h, d, sz + 1, 0, 0, sz, off, -1, 0, 0, -1, 0);
        for (int i = 0; i < 5; ++i) if (i < 3 || (sz && !U)) {
            run(same2[i] | (i < 3 ? u : 0), sz, h << Q, d, sz, 0, 0, sz, 0, M, sz, 0, -1, 0);
            if (i >= 3) run(same2[i], sz, h << Q, d, sz, 0, 0, sz, 0, M, sz, 0, (int)(rnd() % (16 >> sz)), 0);
        }
        run(LOP_RSHRI | u, sz, h << Q, d, sz, 0, 0, sz, 0, -1, sz, 0, -1, 1 + rnd() % (8 << sz));
        run(LOP_RSRAI | u, sz, h << Q, d, sz, 0, 0, sz, 0, -1, sz, 0, -1, 1 + rnd() % (8 << sz));
        for (int i = 0; i < 3; ++i) run(nar[i], sz, h, d, sz, off, Q, sz + 1, 0, -1, 0, 0, -1, 0);
        for (int i = 0; i < 6; ++i) run(nsh[i] | (i == 2 || i == 3 ? u : 0), sz, h, d, sz, off, Q, sz + 1, 0, -1, 0, 0, -1, 1 + rnd() % (8 << sz));
        for (int i = 0; i < 4; ++i) run(hn[i], sz, h, d, sz, off, Q, sz + 1, 0, M, sz + 1, 0, -1, 0);
        if (!sz) run(LOP_CNT, 0, h << Q, d, 0, 0, 0, 0, 0, -1, 0, 0, -1, 0);
    }
    printf("lane operations: %ld cases, %ld differ\n", total, bad);
    return conv || bad;
}
