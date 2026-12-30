// What was in the picture a moment ago, so that nothing of it disappears. Included by vk_backend.c; SKIP_ANY only.
//
// A draw may go without its pipeline while that is made (draw_can_miss). That is right for what is new in the picture and a
// hole where something was: games change the program of a thing on the screen from one frame to the next (it is caught or
// gets dirty, a scene's light changes, a cutscene begins). Each object's draw leaves its mesh here (where its indices are)
// and its pipeline, for this present and the two before. A draw that lacks its pipeline looks its mesh up, and
//  1. is drawn with one it had, if that is there and reads nothing the new one does not (seen_instead);
//  2. else waits for the new one if it was in the picture, SEEN_WAIT in all within a second (seen_wait);
//  3. else is left out. The depth of a thing whose colours are left out is left out too: it would be a black shape.
#define SEEN_DRAWS 8192u      // of a present; the rest are not looked after
#define SEEN_HEADS 4096u
#define SEEN_WAIT 40000000ull // ns: two to three frames once, not a stutter while a hundred are made
#define SEEN_DEPTH 1ull       // in .mesh: the draw writes no colour
#define SEEN_OUT 2ull         // it was left out
typedef struct {
    uint64_t mesh;
    GPipe *had, *want;        // what it was last drawn with; what it waits for when it was left out
} Seen;
typedef struct {
    uint64_t at;              // the present
    uint32_t n, hashed, out;  // the first `hashed` of its n are in the table; `out` of them were left out
    uint16_t head[SEEN_HEADS], next[SEEN_DRAWS];
    Seen v[SEEN_DRAWS];
} SeenPresent;
static SeenPresent *seen;     // [3]; NULL: nothing is looked after

static int seen_start(void) {
    if (pb.skip == SKIP_ANY && ff_cfg_on("gfx_seen", 1)) seen = plat_alloc_pages(3 * sizeof *seen);
    return seen != NULL;
}
static SeenPresent *seen_present(uint64_t at) {
    SeenPresent *s = &seen[at % 3];
    if (s->at == at) return s;
    if (at != st.presents + 1) return NULL;
    if (s->hashed) memset(s->head, 0, sizeof s->head);
    s->at = at, s->n = s->hashed = s->out = 0;
    return s;
}
static uint64_t seen_mesh(uint64_t ibuf, int count, int base_vertex) {
    uint64_t h = (ibuf ^ (uint64_t)(uint32_t)count << 40 ^ (uint64_t)(uint32_t)base_vertex << 17) * 0x9E3779B97F4A7C15ull;
    const uint32_t written = S.ncolor > 0 ? S.chmask.mask & (uint32_t)((1ull << 4 * S.ncolor) - 1) : 0;
    return ((h ^ h >> 29) & ~(SEEN_DEPTH | SEEN_OUT)) | (written ? 0 : SEEN_DEPTH);
}
static void seen_note(uint64_t mesh, GPipe *had, GPipe *want) {
    SeenPresent *s = seen_present(st.presents + 1);
    if (s->n == SEEN_DRAWS) return;
    s->out += (mesh & SEEN_OUT) != 0;
    s->v[s->n++] = (Seen){mesh, had, want};
}
// The draws of a mesh in the presents from `back` ago to `to` ago; of those with the same pipeline and fate one
static int seen_find(uint64_t mesh, Seen *found, int most, int back, int to) {
    int n = 0;
    for (; back <= to; back++) {
        SeenPresent *s = seen_present(st.presents + 1 - (uint64_t)back);
        if (!s) continue;
        for (; s->hashed < s->n; s->hashed++) {
            uint16_t *head = &s->head[(s->v[s->hashed].mesh >> 2) % SEEN_HEADS];
            s->next[s->hashed] = *head, *head = (uint16_t)(s->hashed + 1);
        }
        for (uint32_t i = s->head[(mesh >> 2) % SEEN_HEADS]; i && n < most; i = s->next[i - 1]) {
            const Seen *e = &s->v[i - 1];
            int j = 0;
            if ((e->mesh & ~SEEN_OUT) != mesh) continue;
            while (j < n && (found[j].had != e->had || found[j].mesh != e->mesh)) j++;
            if (j == n) found[n++] = *e;
        }
    }
    return n;
}
static int seen_there(uint64_t mesh) {   // drawn in the last presents
    Seen e[8];
    for (int i = 0, n = seen_find(mesh, e, 8, 0, 2); i < n; i++) if (!(e[i].mesh & SEEN_OUT)) return 1;
    return 0;
}

static int seen_ready(const GPipe *gp) { return gp && __atomic_load_n(&gp->b.state, __ATOMIC_ACQUIRE) == PB_READY; }
static int seen_reads(const GfxShader *a, const GfxShader *b) {   // whether b has everything bound that a reads
    for (int kind = 0; a && kind < GFX_RES_KINDS; kind++) {
        const GfxShaderRes *x, *y;
        const int nx = gfx_shader_resources(a, kind, &x), ny = b ? gfx_shader_resources(b, kind, &y) : 0;
        for (int i = 0; i < nx; i++) {
            int j = 0;
            while (j < ny && (y[j].slot != x[i].slot || y[j].type != x[i].type || y[j].cbuf_slot != x[i].cbuf_slot ||
                              y[j].samp_slot != x[i].samp_slot || y[j].count != x[i].count)) j++;
            if (j == ny) return 0;
        }
    }
    return 1;
}
// A pipeline that stands in for the missing one of key k (NULL: its shaders are still read, so nothing tells what they
// ask for). It is made of the shaders the mesh had and what the draw has now; the key of a stand-in is always its own.
static GPipe *seen_instead(uint64_t mesh, const GKey *k, int cls, const GfxShader **vs, const GfxShader **fs) {
    Seen e[8];
    for (int i = 0, n = mesh ? seen_find(mesh, e, 8, 0, 2) : 0; i < n; i++) {
        GPipe *gp = e[i].had;
        GKey f;
        if (!gp || (k && gp->k.vs == k->vs && gp->k.fs == k->fs)) continue;
        key_form(&f, gp->k.vs, gp->k.fs, cls, S.dt && S.dt->tf.depth, S.dt && S.dt->tf.stencil);
        if (f.nattr != gp->k.nattr || memcmp(f.attr, gp->k.attr, sizeof f.attr)) continue;
        if (k && !(seen_reads(f.vs, k->vs) && seen_reads(f.fs, k->fs))) continue;
        if (memcmp(&f, &gp->k, sizeof f)) gp = gpipe_find(&f, gkey_hash(&f));
        if (!seen_ready(gp)) continue;
        *vs = f.vs, *fs = f.fs;
        return gp;
    }
    return NULL;
}

// Waiting for what was in the picture: it has SEEN_WAIT, which fill again in a second
static uint64_t seen_waited_at, seen_left;
static uint64_t seen_patience(uint64_t now) {
    seen_left += (now - seen_waited_at) / (1000000000ull / SEEN_WAIT);
    if (seen_left > SEEN_WAIT) seen_left = SEEN_WAIT;
    seen_waited_at = now;
    return seen_left > SEEN_WAIT / 16 ? seen_left : 0;
}
static void seen_spent(uint64_t start, int in_time) {
    const uint64_t ns = plat_now_ns() - start;
    seen_left -= ns < seen_left ? ns : seen_left;
    seen_waited_at = start + ns;
    pb.held++, pb.held_ns += ns, pb.held_vain += !in_time;
}
static int seen_wait(PipeBuild *b) {
    const uint64_t start = plat_now_ns(), left = seen_patience(start);
    if (!left) return 0;
    const int was = part_to(PART_PIPES);
    plat_mutex_lock(&pb.m);
    if (b->state == PB_QUEUED) pq_remove(b), b->state = PB_PREPARING;
    if (b->state == PB_PREPARING) pq_push(b, PQ_MUST), plat_cond_signal(&pb.work);
    for (int i = 0; i < pb.threads; i++) plat_thread_urgent(pb.thread[i], 1);   // (the frame's others are made meanwhile)
    while (b->state != PB_READY && b->state != PB_FAILED && plat_now_ns() < start + left)
        plat_cond_wait_until(&pb.done, &pb.m, start + left);
    for (int i = 0; i < pb.threads; i++) plat_thread_urgent(pb.thread[i], 0);
    const int there = b->state == PB_READY;
    plat_mutex_unlock(&pb.m);
    part_to(was);
    seen_spent(start, there);
    return there;
}

// The log's word on each pipeline that was not there for a draw, once for each way it went; k NULL: its shaders are still
// being read, and only their code's place is known
enum { TOLD_INSTEAD = 1, TOLD_WAITED = 2, TOLD_VAIN = 4, TOLD_HOLE = 8, TOLD_NEW = 16, TOLD_THERE = 128 };
static const char *seen_name(char s[17], const GfxShader *shader) {
    if (!shader) return "-";
    const uint8_t *key = gfx_shader_key(shader);
    for (int i = 0; i < 8; i++) snprintf(s + 2 * i, 3, "%02x", key[i]);
    return s;
}
static void seen_tell(GPipe *gp, int how, const GPipe *had, uint64_t since) {
    static int lines;
    static struct { const void *code; int told; } reads[32];
    static unsigned next;
    char v[17], f[17], hv[17], hf[17], what[160], old[64] = "";
    if (gp) {
        if ((gp->b.told & how) || (how == TOLD_HOLE && (gp->b.told & TOLD_VAIN))) return;
        gp->b.told |= (uint8_t)how;
        snprintf(what, sizeof what, "vs %s fs %s (%u targets of format %d, blending %u)", seen_name(v, gp->k.vs),
                 seen_name(f, gp->k.fs), gp->k.ncolor, gp->k.ncolor ? (int)gp->k.cfmt[0] : 0, gp->k.cb[0].blendEnable);
    } else {
        const void *code = S.sh[S.sh[1].ctl ? 1 : 0].code;
        unsigned i = 0;
        while (i < 32 && reads[i].code != code) i++;
        if (i == 32) i = next++ % 32, reads[i].code = code, reads[i].told = 0;
        if (reads[i].told & how) return;
        reads[i].told |= how;
        snprintf(what, sizeof what, "of a shader still being read (code at %p)", code);
    }
    if (lines == 600 || ++lines == 600) return;
    if (had) snprintf(old, sizeof old, ", had vs %s fs %s", seen_name(hv, had->k.vs), seen_name(hf, had->k.fs));
    rt_log("vk: pipeline %s is not there for a thing %s: %s%s (present %llu, %.1f ms)", what,
           how == TOLD_NEW ? "new in the picture" : "that was in the picture",
           how == TOLD_INSTEAD ? "its former one stands in" : how == TOLD_WAITED ? "waited for" :
           how == TOLD_VAIN ? "waited for in vain, left out" : "left out", old, (unsigned long long)st.presents + 1,
           since ? (plat_now_ns() - since) / 1e6 : 0.0);
}
static void seen_told_there(GPipe *gp) {   // its first draw after all that
    if (gp->b.told & (TOLD_INSTEAD | TOLD_HOLE | TOLD_VAIN | TOLD_NEW)) {
        char v[17], f[17];
        rt_log("vk: pipeline vs %s fs %s is there now, %llu presents after its first draw", seen_name(v, gp->k.vs),
               seen_name(f, gp->k.fs), (unsigned long long)(st.presents + 1 - gp->b.missed_at));
    }
    gp->b.told |= TOLD_THERE;
}

// Leaves a draw out; want: its pipeline, NULL while its shaders are read
static int seen_leave(uint64_t mesh, GPipe *want) {
    if (mesh) {
        Seen e[8];
        GPipe *had = NULL;
        int there = 0;
        for (int i = 0, n = seen_find(mesh, e, 8, 0, 2); i < n; i++) {
            if (!had) had = e[i].had;
            there |= !(e[i].mesh & SEEN_OUT);
        }
        // (what is missing for longer than the first present counts as what it was then)
        const int hole = there || had;
        hole ? pb.holes++ : pb.holes_new++;
        seen_tell(want, hole ? TOLD_HOLE : TOLD_NEW, had, 0);
        seen_note(mesh | SEEN_OUT, had, want);
    }
    return draw_missed();
}
// Whether a mesh's colours are left out in these presents, so that its depth is to be left out as well
static int seen_is_out(uint64_t mesh) {
    const SeenPresent *now = seen_present(st.presents + 1), *last = seen_present(st.presents);
    if (!now->out && !(last && last->out)) return 0;
    Seen e[8];
    int n = seen_find(mesh & ~SEEN_DEPTH, e, 8, 0, 0);
    if (!n) n = seen_find(mesh & ~SEEN_DEPTH, e, 8, 1, 1);
    for (int i = 0; i < n; i++)
        if (!(e[i].mesh & SEEN_OUT) || seen_ready(e[i].want)) return 0;
    return n > 0;
}
