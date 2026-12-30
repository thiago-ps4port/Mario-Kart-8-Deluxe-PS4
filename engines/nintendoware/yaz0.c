// Yaz0, the compression of .szs files, for files.py: about 500 times faster than its Python.
#include <stddef.h>
#include <stdint.h>

// The bytes made (cap of them, when the stream has as many), -1 for a damaged stream. in: behind the 16-byte header
int64_t yaz0_decode(const uint8_t *in, size_t n, uint8_t *out, size_t cap) {
    size_t i = 0, o = 0;
    while (o < cap) {
        if (i >= n) return -1;
        unsigned kinds = in[i++];
        for (int bit = 7; bit >= 0 && o < cap; bit--) {
            if (kinds >> bit & 1) {
                if (i >= n) return -1;
                out[o++] = in[i++];
                continue;
            }
            if (n - i < 2) return -1;
            size_t back = ((in[i] & 15u) << 8 | in[i + 1]) + 1u, len = in[i] >> 4;
            i += 2;
            if (len) len += 2;
            else if (i < n) len = in[i++] + 18u;
            else return -1;
            if (back > o) return -1;
            for (; len && o < cap; len--, o++) out[o] = out[o - back];
        }
    }
    return (int64_t)o;
}

// A stream whose content changes in places. Its groups stay as they are wherever they still make the new content, also
// by copying from what changed; the others are written anew. So what is new is small, and lies between long runs of the
// old stream (nx2jaguar/buttons: the console has the old file already).
enum { NEAR = 4096, LONGEST = 273, CALM = 32, TRIES = 256 };
typedef struct { uint16_t back, len; } Item;   // back 0: a literal

// Items for now[from..to); chain: the last place of each hash and the one before each place, places counted from 1
static size_t items_for(const uint8_t *now, size_t from, size_t to, Item *it, uint32_t *last, uint32_t *before) {
    size_t n = 0, seen = from > NEAR ? from - NEAR : 0;
    for (size_t i = 0; i < 1u << 16; i++) last[i] = 0;
#define HASH(p) (((uint32_t)now[p] << 16 | (uint32_t)now[(p) + 1] << 8 | now[(p) + 2]) * 0x9e3779b1u >> 16)
    for (size_t o = from; o < to;) {
        size_t most = to - o < LONGEST ? to - o : LONGEST, len = 0, back = 0;
        if (most >= 3) {
            for (; seen < o; seen++) before[seen % NEAR] = last[HASH(seen)], last[HASH(seen)] = (uint32_t)seen + 1;
            uint32_t at = last[HASH(o)];
            for (int k = 0; at && o + 1 - at <= NEAR && k < TRIES && len < most; k++) {
                size_t p = at - 1, l = 0;
                while (l < most && now[p + l] == now[o + l]) l++;
                if (l > len) len = l, back = o - p;
                if (before[p % NEAR] >= at) break;
                at = before[p % NEAR];
            }
        }
        it[n++] = len >= 3 ? (Item){(uint16_t)back, (uint16_t)len} : (Item){0, 1};
        o += len >= 3 ? len : 1;
    }
#undef HASH
    return n;
}

// in: behind the 16-byte header; now: `size` bytes, as many as the stream makes. runs: triples of the bytes of `in`
// kept, from and to, and how many of `out` follow. Returns the triples, -1 for a damaged stream, -2 without room.
// work: 8 * size + 300000 bytes
int64_t yaz0_change(const uint8_t *in, size_t n, const uint8_t *now, size_t size, uint8_t *out, size_t cap,
                    uint64_t *runs, size_t max, void *work) {
    uint32_t *last = work, *before = last + (1u << 16);
    Item *it = (Item *)(before + NEAR);
    size_t i = 0, o = 0, made = 0, count = 0, kept = 0;
    size_t bad_i = 0, bad_o = 0, end_i = 0, end_o = 0;   // groups to write anew: where they begin and end
    size_t calm = 0, joins = 0, grow = 1;   // groups since the last of them; groups that join them, now and next time
    int bad = 0;
    for (;;) {
        if (bad && ((calm >= CALM && !joins) || o >= size)) {
            size_t k = items_for(now, bad_o, end_o, it, last, before);
            // whole groups: a copy becomes a literal and a copy one shorter; when none can, the groups behind join in
            for (size_t s = 0; end_o < size && k % 8 && s < k; s++)
                while (it[s].len > 3 && k % 8) {
                    for (size_t m = k++; m > s; m--) it[m] = it[m - 1];
                    it[s] = (Item){0, 1}, it[++s].len--;
                }
            if (end_o < size && k % 8) {
                i = end_i, o = end_o, joins = grow, grow *= 2;
            } else {
                if (count == max || cap - made < k * 3 + k / 8 + 1) return -2;
                size_t was = made, p = bad_o, flags = 0;
                for (size_t s = 0; s < k; s++) {
                    if (s % 8 == 0) flags = made, out[made++] = 0;
                    if (!it[s].back) out[flags] |= (uint8_t)(0x80 >> s % 8), out[made++] = now[p];
                    else {
                        unsigned b = it[s].back - 1u, l = it[s].len;
                        out[made++] = (uint8_t)((l < 18 ? (l - 2) << 4 : 0) | b >> 8);
                        out[made++] = (uint8_t)b;
                        if (l >= 18) out[made++] = (uint8_t)(l - 18);
                    }
                    p += it[s].len;
                }
                runs[count * 3] = kept, runs[count * 3 + 1] = bad_i, runs[count * 3 + 2] = made - was;
                count++, kept = end_i, bad = 0, grow = 1;
            }
        }
        if (o >= size) break;
        const size_t group_i = i, group_o = o;
        if (i >= n) return -1;
        int right = 1;
        unsigned kinds = in[i++];
        for (int bit = 7; bit >= 0 && o < size; bit--) {
            if (kinds >> bit & 1) {
                if (i >= n) return -1;
                right &= in[i++] == now[o++];
                continue;
            }
            if (n - i < 2) return -1;
            size_t back = ((in[i] & 15u) << 8 | in[i + 1]) + 1u, len = in[i] >> 4;
            i += 2;
            if (len) len += 2;
            else if (i < n) len = in[i++] + 18u;
            else return -1;
            if (back > o) return -1;
            for (; len && o < size; len--, o++) right &= now[o] == now[o - back];
        }
        if (!right && !bad) bad = 1, bad_i = group_i, bad_o = group_o;
        if (!right || joins) end_i = i, end_o = o;
        if (joins) joins--;
        calm = right ? calm + 1 : 0;
    }
    if (count == max) return -2;
    runs[count * 3] = kept, runs[count * 3 + 1] = n, runs[count * 3 + 2] = 0;
    return (int64_t)count + 1;
}
