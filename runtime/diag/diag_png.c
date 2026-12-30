// PNG files (diag_png.h). Each row is stored as its difference to the pixel on the left or to the row above, whichever is
// less. In the deflate stream, bytes that repeat become matches of distance 1 and everything gets Huffman codes made for
// its block; other matches are not looked for, as pictures hardly have any after the filter (zlib's Z_RLE does the same).
#include "diag_png.h"

#include <stdlib.h>
#include <string.h>

#define TOKENS 32768        // a block's literals and matches: one table of codes
#define SYMBOLS 286         // 0-255 a byte, 256 the block's end, 257-285 the length of a match

static uint32_t crc32_of(const uint8_t *p, uint64_t n) {
    static uint32_t table[256];
    if (!__atomic_load_n(&table[255], __ATOMIC_ACQUIRE))   // (two threads would write the same)
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            __atomic_store_n(&table[i], c, __ATOMIC_RELEASE);
        }
    uint32_t c = ~0u;
    for (uint64_t i = 0; i < n; i++) c = table[(c ^ p[i]) & 0xff] ^ (c >> 8);
    return ~c;
}
static uint8_t *be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24), p[1] = (uint8_t)(v >> 16), p[2] = (uint8_t)(v >> 8), p[3] = (uint8_t)v;
    return p + 4;
}
static uint8_t *chunk_end(uint8_t *chunk, uint8_t *p) {   // the length in front of the tag, the checksum behind the data
    be32(chunk, (uint32_t)(p - chunk - 8));
    return be32(p, crc32_of(chunk + 4, (uint64_t)(p - chunk - 4)));
}

typedef struct {
    uint8_t *p;
    uint64_t bits;
    int n;                  // bits in `bits`, first one lowest
    uint16_t tok[TOKENS];   // < 256: a byte; else a match of tok - 253 bytes, 3 to 258
    uint32_t ntok;
} Deflate;

static void put(Deflate *d, uint32_t v, int n) {
    d->bits |= (uint64_t)v << d->n;
    d->n += n;
    while (d->n >= 8) *d->p++ = (uint8_t)d->bits, d->bits >>= 8, d->n -= 8;
}

static uint32_t length_symbol(uint32_t len, int *extra, uint32_t *rest) {   // RFC 1951, 3.2.5
    if (len == 258) return *extra = 0, *rest = 0, 285;
    uint32_t x = len - 3;
    int e = x < 8 ? 0 : 29 - __builtin_clz(x);
    *extra = e, *rest = x & ((1u << e) - 1);
    return e ? 257 + (uint32_t)e * 4 + (x >> e) : 257 + x;
}

typedef struct { uint32_t f; uint16_t s; } Freq;
static int by_freq(const void *a, const void *b) {
    const Freq *x = a, *y = b;
    return x->f != y->f ? (x->f < y->f ? -1 : 1) : (int)x->s - (int)y->s;
}
// Code lengths of at most 15 bits: a Huffman tree, made again from flatter counts while it is deeper
static void code_lengths(uint32_t f[SYMBOLS], uint8_t len[SYMBOLS]) {
    for (;;) {
        Freq q[SYMBOLS];
        uint32_t sum[2 * SYMBOLS], up[2 * SYMBOLS], n = 0, deepest = 0;
        for (uint32_t s = 0; s < SYMBOLS; s++)
            if (f[s]) q[n++] = (Freq){f[s], (uint16_t)s};
        qsort(q, n, sizeof *q, by_freq);
        for (uint32_t i = 0; i < n; i++) sum[i] = q[i].f;
        uint32_t leaf = 0, node = n, made = n;   // the two lightest of the leaves and the nodes made so far, both sorted
        for (; made < 2 * n - 1; made++) {
            uint32_t two[2];
            for (int k = 0; k < 2; k++) two[k] = leaf < n && (node == made || sum[leaf] <= sum[node]) ? leaf++ : node++;
            sum[made] = sum[two[0]] + sum[two[1]];
            up[two[0]] = up[two[1]] = made;
        }
        memset(len, 0, SYMBOLS);
        uint8_t depth[2 * SYMBOLS];
        depth[2 * n - 2] = 0;
        for (uint32_t i = 2 * n - 2; i-- > 0;) {
            uint32_t v = depth[up[i]] + 1u;
            depth[i] = (uint8_t)(v < 255 ? v : 255);
            if (v > deepest) deepest = v;
            if (i < n) len[q[i].s] = depth[i];
        }
        if (deepest <= 15) return;
        for (uint32_t s = 0; s < SYMBOLS; s++)
            if (f[s]) f[s] = f[s] / 4 + 1;
    }
}

static void block_end(Deflate *d, int last) {
    uint32_t f[SYMBOLS] = {0}, code[SYMBOLS], next[16] = {0}, count[16] = {0}, rest;
    uint8_t len[SYMBOLS];
    int extra;
    for (uint32_t i = 0; i < d->ntok; i++) f[d->tok[i] < 256 ? d->tok[i] : length_symbol(d->tok[i] - 253u, &extra, &rest)]++;
    f[256] = 1;
    if (!d->ntok) f[0] = 1;   // (a code needs two symbols)
    code_lengths(f, len);
    for (uint32_t s = 0; s < SYMBOLS; s++) count[len[s]]++;
    count[0] = 0;
    for (int b = 1; b < 16; b++) next[b] = (next[b - 1] + count[b - 1]) << 1;
    for (uint32_t s = 0; s < SYMBOLS; s++) {
        uint32_t c = len[s] ? next[len[s]]++ : 0, r = 0;
        for (int b = 0; b < len[s]; b++) r = r << 1 | (c >> b & 1);   // (a code goes out highest bit first)
        code[s] = r;
    }
    static const uint8_t mirror[16] = {0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15};
    put(d, (uint32_t)last | 2u << 1, 3);
    put(d, SYMBOLS - 257, 5), put(d, 0, 5), put(d, 15, 4);   // every length symbol, one distance, the 19 lengths of lengths:
    for (int i = 0; i < 19; i++) put(d, i < 3 ? 0 : 4, 3);   // 16-18 (repeats) unused, 0-15 as four bits each
    for (uint32_t s = 0; s < SYMBOLS; s++) put(d, mirror[len[s]], 4);
    put(d, mirror[1], 4);                                    // (distance 1 has the one code of one bit)
    for (uint32_t i = 0; i < d->ntok; i++) {
        uint32_t t = d->tok[i];
        if (t < 256) { put(d, code[t], len[t]); continue; }
        uint32_t s = length_symbol(t - 253, &extra, &rest);
        put(d, code[s], len[s]), put(d, rest, extra), put(d, 0, 1);
    }
    put(d, code[256], len[256]);
    d->ntok = 0;
}

static void deflate_row(Deflate *d, const uint8_t *b, uint32_t n) {
    for (uint32_t i = 0; i < n;) {
        uint32_t run = 0;
        if (i)
            while (run < 258 && i + run < n && b[i + run] == b[i - 1]) run++;
        if (d->ntok == TOKENS) block_end(d, 0);
        if (run >= 3) d->tok[d->ntok++] = (uint16_t)(run + 253), i += run;
        else d->tok[d->ntok++] = b[i++];
    }
}

uint8_t *png_make(const uint8_t *px, uint32_t w, uint32_t h, uint64_t stride, uint64_t *size) {
    uint32_t row = 3 * w;
    // (deflate's fixed codes would take at most 9 bits a byte, and the ones made for a block do no worse)
    uint64_t raw = (uint64_t)h * (row + 1), most = raw + raw / 4 + (raw / TOKENS + 2) * 256 + 1024;
    uint8_t *f = malloc(most), *lines = calloc(4, row + 1);
    Deflate *d = malloc(sizeof *d);
    if (!f || !lines || !d) {
        free(f), free(lines), free(d);
        return NULL;
    }
    uint8_t *above = lines, *now = lines + row + 1, *left = now + row + 1, *up = left + row + 1;   // (a filter byte first)
    left[0] = 1, up[0] = 2;
    memcpy(f, "\x89PNG\r\n\x1a\n", 8);
    uint8_t *c = f + 8;
    memcpy(c + 4, "IHDR", 4), be32(c + 8, w), be32(c + 12, h), memcpy(c + 16, "\x08\x02\0\0\0", 5);
    c = chunk_end(c, c + 21);
    memcpy(c + 4, "IDAT\x78\x01", 6);
    d->p = c + 10, d->bits = 0, d->n = 0, d->ntok = 0;
    uint32_t a = 1, b = 0;   // (adler32)
    for (uint32_t y = 0; y < h; y++) {
        const uint8_t *s = px + y * stride;
        for (uint32_t x = 0; x < w; x++) now[1 + 3 * x] = s[4 * x], now[2 + 3 * x] = s[4 * x + 1], now[3 + 3 * x] = s[4 * x + 2];
        uint32_t cost_left = 0, cost_up = 0;
        for (uint32_t i = 1; i <= row; i++) {
            int8_t l = (int8_t)(now[i] - (i > 3 ? now[i - 3] : 0)), u = (int8_t)(now[i] - above[i]);
            left[i] = (uint8_t)l, up[i] = (uint8_t)u;
            cost_left += (uint32_t)(l < 0 ? -l : l), cost_up += (uint32_t)(u < 0 ? -u : u);
        }
        const uint8_t *best = cost_up <= cost_left ? up : left;
        for (uint32_t i = 0; i <= row;) {
            for (uint32_t end = i + 5552 < row + 1 ? i + 5552 : row + 1; i < end; i++) a += best[i], b += a;
            a %= 65521, b %= 65521;
        }
        deflate_row(d, best, row + 1);
        uint8_t *t = above;
        above = now, now = t;
    }
    block_end(d, 1);
    if (d->n) put(d, 0, 8 - d->n);
    c = chunk_end(c, be32(d->p, b << 16 | a));
    memcpy(c + 4, "IEND", 4);
    c = chunk_end(c, c + 8);
    *size = (uint64_t)(c - f);
    free(lines), free(d);
    return f;
}
