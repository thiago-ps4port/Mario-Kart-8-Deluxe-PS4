// Native versions of functions in the libraries of this engine's games (library/hle/hle_file.h).
#include "hle_file.h"

// sead::PtrArrayImpl's sort: x0 {s32 count; s32 max; void **pointers}, x1 the comparator. It swaps neighbours, up and
// down in turns, until a pass swaps nothing. A list that hardly changes from frame to frame takes it a pass or two, but
// every step is a call through a pointer. A comparator that subtracts two u16 needs no call; others stay with the lift.
HLE_NATIVE(ptr_array_sort, "102aa6333c2da097a76880881a8b2968", 64) {
    int count = (int)LD32(c->x[0]);
    if (count < 2) return 1;
    const uint64_t (*by)[2] = ff_hle_by_u16;
    while ((*by)[0] && (*by)[0] != c->x[1]) by++;
    if (!(*by)[0]) return 0;
    uint64_t key = (*by)[1];
    u64u *at = (u64u *)LD64(c->x[0] + 8);
    uint32_t last = LD16(at[0] + key);
    for (int i = 1; i < count; i++) {        // equal keys keep their order in the original too: there is one result
        uint64_t p = at[i];
        uint32_t k = LD16(p + key);
        if (k >= last) {
            last = k;
            continue;
        }
        int j = i;
        do at[j] = at[j - 1], j--; while (j && k < LD16(at[j - 1] + key));
        at[j] = p;
    }
    return 1;
}

static void by_u16_at_0x12(Cpu *c) { c->x[0] = (uint32_t)(LD16(c->x[0] + 0x12) - LD16(c->x[1] + 0x12)); }

HLE_CASE(ptr_array_sort) {
    int known = 0;
    while (ff_hle_by_u16[known][0]) known++;
    uint64_t base = (uint64_t)t->area, list = base + 64, at = base + 256, compare = base, key = 0x12;
    t->callee = by_u16_at_0x12;                          // one the scanner has not listed
    if (known && t->rnd() % 8) {
        const uint64_t *by = ff_hle_by_u16[t->rnd() % known];
        compare = by[0], key = by[1];
    }
    int count = (int)(t->rnd() % (t->rnd() % 4 ? 12 : 400)), swaps = (int)(t->rnd() % 4 ? t->rnd() % 4 : count);
    uint32_t keys = t->rnd() % 3 ? 65536 : 5;
    ST32(list, t->rnd() % 50 ? count : -1), ST64(list + 8, at);
    for (int i = 0; i < count; i++) {
        uint64_t object = base + 8192 + 32 * i;
        ST64(at + 8 * i, object), ST16(object + key, keys * i / count);
    }
    for (int i = 0; i < swaps && count; i++) {
        uint64_t a = at + 8 * (t->rnd() % count), b = at + 8 * (t->rnd() % count), v = LD64(a);
        ST64(a, LD64(b)), ST64(b, v);
    }
    t->c->x[0] = list, t->c->x[1] = compare;
}

// ---- sead::SZSDecompressor: Yaz0, which the original decodes byte by byte
// After 16 bytes of header (the size at 4, big-endian) come groups of 8: a byte with a bit for each, then a byte to copy
// (1), or what to repeat (0): 4 bits of its length - 2 and 12 of its distance - 1; at length 0 a third byte has it, - 18.
static inline void copy(uint8_t *to, const uint8_t *from, uint32_t n) {       // apart from each other
    if (n >= 16) {
        for (uint32_t i = 0; i + 16 < n; i += 16)
            _mm_storeu_si128((__m128i *)(to + i), _mm_loadu_si128((const __m128i *)(from + i)));
        _mm_storeu_si128((__m128i *)(to + n - 16), _mm_loadu_si128((const __m128i *)(from + n - 16)));
    } else if (n >= 8) {
        uint64_t first = *(const u64u *)from, last = *(const u64u *)(from + n - 8);
        *(u64u *)to = first, *(u64u *)(to + n - 8) = last;
    } else if (n >= 4) {
        uint32_t first = *(const u32u *)from, last = *(const u32u *)(from + n - 4);
        *(u32u *)to = first, *(u32u *)(to + n - 4) = last;
    } else if (n) {
        uint8_t first = from[0], middle = from[n >> 1], last = from[n - 1];
        to[0] = first, to[n >> 1] = middle, to[n - 1] = last;
    }
}
static inline void repeat(uint8_t *to, uint32_t back, uint32_t n) {
    if (!back) return;
    for (; n > back; back *= 2) copy(to, to - back, back), to += back, n -= back;
    copy(to, to - back, n);
}
// A group that only copies: its 8 bytes at once, unless writing one changes another before it is read.
static inline int copy_group(uint8_t *to, const uint8_t *from) {
    if ((uint64_t)(from - to) + 7 < 15) return 0;
    *(u64u *)to = *(const u64u *)from;
    return 1;
}

// x0 the room, x1 the whole file
HLE_NATIVE(yaz0_decode, "5799ab6e7a826e6924e8a9937b309b83", 39) {
    uint8_t *to = (uint8_t *)c->x[0];
    const uint8_t *from = (const uint8_t *)c->x[1] + 16;
    uint32_t size = __builtin_bswap32(LD32(c->x[1] + 4)), left = size, bits = 0, bit = 0;
    do {
        if (!(bit >>= 1)) {
            bits = *from++, bit = 0x80;
            while (bits == 0xFF && left > 8 && copy_group(to, from)) to += 8, from += 8, left -= 8, bits = *from++;
        }
        if (bits & bit) {
            *to++ = *from++, left--;
            continue;
        }
        uint32_t high = from[0], back = ((high & 15) << 8 | from[1]) + 1, n = high >> 4;
        from += 2, n = n ? n + 2 : *from++ + 18u;
        repeat(to, back, n);
        to += n, left -= n;                     // a broken file that says more than fits: on it goes, as the original
    } while (left);
    c->x[0] = size;
    return 1;
}

// x0 the state, x1 the next part of the file, w2 its size; returns how much is still missing, or an error below 0
typedef struct {
    uint8_t *to;
    int32_t left, forced;                       // forced: ends the file before its own size, 0: no
    uint8_t bit, bits, high;                    // high: the first byte of a repetition
    int32_t step;                               // 1: after it; 2: after the second
    uint16_t back;
    uint8_t header;                             // so many bytes of it are missing
} Yaz0Stream;

HLE_NATIVE(yaz0_stream, "6fd890061282d79894eaf0efe6909e92", 252) {
    Yaz0Stream *s = (Yaz0Stream *)c->x[0];
    const uint8_t *from = (const uint8_t *)c->x[1];
    uint32_t n = (uint32_t)c->x[2];
    if (s->header ? s->header != 16 || n < 16 || LD32((uint64_t)from) != 0x307A6159 : !n) return 0;     // "Yaz0"
    if (s->header) {
        s->left |= (int32_t)__builtin_bswap32(LD32((uint64_t)from + 4)), s->header = 0;
        if (s->forced > 0 && s->forced < s->left) s->left = s->forced;
        from += 16, n -= 16;
        if (!n) return c->x[0] = (uint32_t)s->left, 1;
    }
    uint8_t *to = s->to;
    int32_t left = s->left, step = s->step;
    uint32_t bit = s->bit, bits = s->bits, high = s->high, back = s->back, size;
    while (!step && n > 16 && left > 273 + 8) {             // neither ends here
        if (!bit) {
            bits = *from++, bit = 0x80, n--;
            if (bits == 0xFF && copy_group(to, from)) {
                to += 8, from += 8, left -= 8, n -= 8, bit = 0;
                continue;
            }
        }
        if (bits & bit) *to++ = *from++, left--, n--;
        else {
            high = from[0], back = ((high & 15) << 8 | from[1]) + 1, size = high >> 4, from += 2, n -= 2;
            if (size) size += 2;
            else size = *from++ + 18u, n--;
            repeat(to, back, size);
            to += size, left -= (int32_t)size;
        }
        bit >>= 1;
    }
    while (left > 0) {
        size = 0;
        if (step == 1) {
            back = ((high & 15) << 8 | *from++) + 1, size = high >> 4;
            if (size) size += 2;
            else step = 2;
        } else if (step == 2) size = *from++ + 18u;
        else {
            if (!bit) {
                bits = *from++, bit = 0x80;
                if (!--n) break;
            }
            if (bits & bit) *to++ = *from++, left--;
            else high = *from++, step = 1;
            bit >>= 1;
        }
        if (size) {
            if (size > (uint32_t)left) {
                if (!s->forced) return c->x[0] = (uint32_t)-2, 1;
                size = (uint32_t)left;
            }
            repeat(to, back, size);
            to += size, left -= (int32_t)size, step = 0;
        }
        if (!--n) break;
    }
    s->to = to, s->left = left, s->bit = (uint8_t)bit, s->bits = (uint8_t)bits, s->high = (uint8_t)high;
    s->step = step, s->back = (uint16_t)back;
    c->x[0] = !left && n > 32 && !s->forced ? (uint32_t)-1 : (uint32_t)left;
    return 1;
}

HLE_CASE(yaz0_stream) {                         // any bytes are a part of some file
    Yaz0Stream *s = (Yaz0Stream *)t->area;
    uint32_t n = (uint32_t)(1 + t->rnd() % (t->rnd() % 4 ? 200 : 5000)), copies = (uint32_t)(t->rnd() % 4 ? t->rnd() % 80 : 0);
    int whole = t->rnd() % 4 == 0;
    s->to = t->area + 8192, n += whole ? 16 : 0;
    uint8_t *part = t->rnd() % 8 ? t->area + t->size - n : s->to + t->rnd() % 40;
    for (int i = 0; i < 4096; i++) s->to[i - 4096] = (uint8_t)t->rnd();
    for (uint32_t i = 0; i < n; i++) part[i] = (uint8_t)(t->rnd() % 100 < copies ? 0xFF : t->rnd());
    s->left = (int32_t)(t->rnd() % (t->rnd() % 4 ? 60000 : 300)), s->forced = t->rnd() % 4 ? 0 : (int32_t)(t->rnd() % 3000);
    s->bit = (uint8_t)(0x80 >> t->rnd() % 9), s->bits = (uint8_t)t->rnd(), s->high = (uint8_t)t->rnd();
    s->step = t->rnd() % 4 ? 0 : (int32_t)(t->rnd() % 4), s->back = (uint16_t)(t->rnd() % 4097);
    if (whole) {
        s->header = (uint8_t)(t->rnd() % 4 ? 16 : t->rnd() % 17), s->left = 0;
        ST32((uint64_t)part, t->rnd() % 16 ? 0x307A6159 : 0), ST32((uint64_t)part + 4, (uint32_t)(t->rnd() % 256) << 16);
    }
    t->c->x[0] = (uint64_t)s, t->c->x[1] = (uint64_t)part, t->c->x[2] = n;
    t->result = HLE_X0;
}

HLE_CASE(yaz0_decode) {
    uint8_t *file = t->area + t->size / 2 + t->rnd() % 64, *from = file + 16;
    uint32_t size = (uint32_t)(1 + t->rnd() % (t->rnd() % 4 ? 600 : 20000)), at = 0;
    uint32_t literal = (uint32_t)(t->rnd() % 101), far = t->rnd() % 2 ? 4096 : 20;
    uint8_t *room = t->rnd() % 8 ? t->area + 4096 + t->rnd() % 64 : file - size;
    for (int i = 0; i < 4096; i++) room[i - 4096] = (uint8_t)t->rnd();    // what a distance before the start finds
    ST32((uint64_t)file + 4, __builtin_bswap32(size));
    while (at < size) {
        uint8_t *bits = from++;
        for (int i = 7; i >= 0 && at < size; i--) {
            uint32_t rest = size - at;
            if (rest < 3 || t->rnd() % 100 < literal) {
                *bits |= (uint8_t)(1 << i), *from++ = (uint8_t)t->rnd(), at++;
                continue;
            }
            uint32_t n = 3 + (uint32_t)(t->rnd() % (t->rnd() % 4 ? 20 : 271)), back = (uint32_t)(t->rnd() % far);
            if (n > rest) n = rest;
            at += n, *from++ = (uint8_t)((n < 18 ? n - 2 : 0) << 4 | back >> 8), *from++ = (uint8_t)back;
            if (n >= 18) *from++ = (uint8_t)(n - 18);
        }
    }
    t->c->x[0] = (uint64_t)room, t->c->x[1] = (uint64_t)file;
    t->result = HLE_X0;
}
