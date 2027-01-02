// Native versions of SDK functions that leave some cases to the lift (hle_file.h). Those that take every case are kinds
// of hle_kinds.h, in hle_native.c.
#include "hle_file.h"

void ff_hle_memmove(Cpu *c);

// memcpy(x0 dst, x1 src, x2 n), which copies upwards: not as if through a buffer when dst lies inside the source
HLE_NATIVE(memcpy, "26174fc01e7ef1788c7c52047c6eda4a", 214) {
    if (c->x[0] - c->x[1] < c->x[2]) return 0;
    ff_hle_memmove(c);
    return 1;
}

// those of an SDK of 2017, for cached and for any memory: what they do with areas that overlap is theirs
static inline int copy_apart(Cpu *c) {
    if (c->x[0] - c->x[1] < c->x[2] || c->x[1] - c->x[0] < c->x[2]) return 0;
    ff_hle_memmove(c);
    return 1;
}
HLE_NATIVE(memcpy_2017, "8110cf999c2a869e213b41451a5b1d41", 243) { return copy_apart(c); }
HLE_NATIVE(memcpy_fast_2017, "d18f1e1bf8afd76d4e12c1bdfa9f1056", 45) { return copy_apart(c); }

static void a_copy(HleCase *t) {
    uint64_t r = t->rnd(), n = t->rnd() % (r % 4 ? 300 : 20000), room = t->size - n;
    uint64_t dst = t->rnd() % 8 ? t->rnd() % (room + 1) : room, src = t->rnd() % 8 ? t->rnd() % (room + 1) : room;
    if (r >> 8 & 1) src = dst + t->rnd() % 600 - 300;        // near it
    if (src > room) src = room;
    for (uint64_t i = 0; i < n; i++) t->area[src + i] = (uint8_t)t->rnd();
    t->c->x[0] = (uint64_t)t->area + dst, t->c->x[1] = (uint64_t)t->area + src, t->c->x[2] = n;
    t->result = HLE_X0;
}
HLE_CASE(memcpy) { a_copy(t); }
HLE_CASE(memcpy_2017) { a_copy(t); }
HLE_CASE(memcpy_fast_2017) { a_copy(t); }

// nn::os::detail::InternalCriticalSectionImplByHorizon: x0 a word with the owner's handle, 0 for none, and bit 30 when
// another thread waits. A thread's own handle lies in its ThreadType, which its thread-local storage points to. Every
// nn::os::Mutex goes through here; whoever has to wait or to wake another goes through the original.
// Where the handle lies in the ThreadType depends on the SDK.
#define HANDLE 0x1B0
#define HANDLE_2017 0x1B8
static inline uint32_t own_handle(const Cpu *c, int at) { return LD32(LD64(c->tpidrro + 0x1F8) + at); }
static inline int section_enter(Cpu *c, int at) {
    uint32_t none = 0;
    return __atomic_compare_exchange_n((uint32_t *)c->x[0], &none, own_handle(c, at), 0, __ATOMIC_SEQ_CST,
                                       __ATOMIC_RELAXED);
}
static inline int section_leave(Cpu *c, int at) {
    uint32_t own = own_handle(c, at);
    return !(own >> 30 & 1) &&
           __atomic_compare_exchange_n((uint32_t *)c->x[0], &own, 0, 0, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED);
}

HLE_NATIVE(critical_section_enter, "10fbf264c75478c113bd7bbf17c326e2", 48) { return section_enter(c, HANDLE); }
HLE_NATIVE(critical_section_leave, "915e46294c7d5198ba785504e4c07139", 36) { return section_leave(c, HANDLE); }
HLE_NATIVE(critical_section_enter_2017, "d80604cbe1e4af84633a95e2593b967f", 29) { return section_enter(c, HANDLE_2017); }
HLE_NATIVE(critical_section_leave_2017, "dbb88713ea5c0cdcab7c3b57b71c626a", 15) { return section_leave(c, HANDLE_2017); }

static uint32_t *a_section(HleCase *t, int at) {
    uint32_t *word = (uint32_t *)(t->area + 4 * (t->rnd() % 64)), own = (uint32_t)t->rnd() & 0x3FFFFFFF;
    t->c->tpidrro = (uint64_t)t->area + 0x1000;
    ST64(t->c->tpidrro + 0x1F8, (uint64_t)t->area + 0x2000);
    ST32((uint64_t)t->area + 0x2000 + at, own);
    t->c->x[0] = (uint64_t)word;
    t->result = HLE_NOTHING;
    *word = own;
    return word;
}
static void a_leave(HleCase *t, int at) {
    uint32_t *word = a_section(t, at);
    if (t->rnd() % 4 == 0) *word = (uint32_t)t->rnd() & 0x3FFFFFFF;       // not its own
}
HLE_CASE(critical_section_enter) { *a_section(t, HANDLE) = 0; }
HLE_CASE(critical_section_enter_2017) { *a_section(t, HANDLE_2017) = 0; }
HLE_CASE(critical_section_leave) { a_leave(t, HANDLE); }
HLE_CASE(critical_section_leave_2017) { a_leave(t, HANDLE_2017); }
