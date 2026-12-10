// Fan-out: counting-sort grid (tick) + viewer shards (workers).
#include "fanout.h"
#include "util.h"
#include <errno.h>
#include <math.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/mman.h>
#include <sys/uio.h>
#ifdef __linux__
#include <netinet/udp.h> // UDP_SEGMENT
#endif

#define GRID 400
#define CELL 25.0f
#define NCELL (GRID * GRID)
#define AOI 150.0f
#define KEEP 155.0f
#define NEAR 50.0f
#define REL_SNAP_CAP (64 << 10)
#define ENTER_CAP 64 // max INFO/enters per viewer per full (storms defer)
#define ARENA_SIZE (64 << 20) // storm snapshots must not force mid-shard resets
#define BATCH 16 // small spread flushes (ENA microburst shaping punishes big calls)
#define DGRAM_SLOTS 64
#define CHUNK_SEGS 42 // 42 * 1400 = 58800 < 65507 (max UDP message)

// Layout-identical to struct mmsghdr everywhere (macOS SDKs vary).
typedef struct { struct msghdr h; unsigned int l; } fan_mmsg;
static uint32_t g_start[NCELL + 1];
static uint32_t g_cur[NCELL + 1];
static uint16_t *g_items;
static float *g_x, *g_y;
static uint32_t *g_id;
static uint8_t *g_fl;
static uint32_t g_n;

static inline int cell_of(float v) {
    int c = (int)(v / CELL);
    if ((unsigned)c >= GRID) c = c < 0 ? 0 : GRID - 1;
    return c;
}

void fan_init(void) {
    g_items = malloc(MAX_PLAYERS * sizeof *g_items);
    g_x = malloc(MAX_PLAYERS * sizeof *g_x);
    g_y = malloc(MAX_PLAYERS * sizeof *g_y);
    g_id = malloc(MAX_PLAYERS * sizeof *g_id);
    g_fl = malloc(MAX_PLAYERS * sizeof *g_fl);
    if (!g_items || !g_x || !g_y || !g_id || !g_fl) die("fan grid oom\n");
}
void fan_build(sim_t *s) {
    sim_refresh_hot(s); // tick-fresh positions/flags for STATE + grid
    memset(g_start, 0, sizeof g_start);
    for (uint32_t i = 0; i < s->n; i++) {
        if (!s->alive[i]) continue;
        g_start[cell_of(s->ys[i]) * GRID + cell_of(s->xs[i])]++;
    }
    uint32_t sum = 0;
    for (uint32_t c = 0; c < NCELL; c++) {
        uint32_t t = g_start[c];
        g_start[c] = sum;
        sum += t;
    }
    g_start[NCELL] = sum;
    memcpy(g_cur, g_start, sizeof g_start);
    for (uint32_t i = 0; i < s->n; i++) {
        if (!s->alive[i]) continue;
        uint32_t j = g_cur[cell_of(s->ys[i]) * GRID + cell_of(s->xs[i])]++;
        g_items[j] = (uint16_t)i;
        g_x[j] = s->xs[i]; g_y[j] = s->ys[i];
        g_id[j] = s->ids[i]; g_fl[j] = s->flags[i];
    }
    g_n = sum;
}
uint32_t fan_count(void) { return g_n; }

struct fan_w {
    uint64_t *stamp;
    uint32_t stamp_cap;
    uint64_t tag;
    uint8_t *arena;
    size_t arena_n;
    uint16_t *recs;
    uint32_t recs_cap;
    uint16_t *infos;
    uint32_t infos_cap;
    uint32_t *leaves;
    uint32_t leaves_cap;
    struct {
        fan_mmsg m[BATCH];
        struct iovec v[BATCH];
        uint16_t seg0[BATCH]; // first-segment size (GSO / split send)
        uint8_t nseg[BATCH];
        int n;
    } b[16];
    uint64_t bytes, dgrams, viewers, drops, t_scan, t_pack, t_send, content, grows;
    uint64_t ncalls, callbytes, callmax; // sendmmsg calls, bytes, max bytes/call
    uint64_t rel_big, rel_max; // snapshots with rel_bytes > 16KB; max rel_bytes
    uint64_t t_pack2; // pieces+plan+emit (t_pack is now framing+queue only)
#ifdef FAN_INSTR
    uint64_t t_filt, t_emit, t_due, t_ret, n_cand, n_due, n_duehit;
#endif
};

fan_w_t *fan_w_new(void) {
    fan_w_t *w = calloc(1, sizeof *w);
    if (!w) die("fan_w oom\n");
    w->arena = malloc(ARENA_SIZE);
    w->recs = malloc(1024 * sizeof *w->recs);
    w->infos = malloc(1024 * sizeof *w->infos);
    w->leaves = malloc(1024 * sizeof *w->leaves);
    if (!w->arena || !w->recs || !w->infos || !w->leaves) die("fan_w oom\n");
#ifdef __linux__
    madvise(w->arena, ARENA_SIZE, MADV_NOHUGEPAGE); // THP collapse stalls tail ticks on shared hosts
#endif
    w->recs_cap = w->infos_cap = w->leaves_cap = 1024;
    w->tag = 1;
    return w;
}
void fan_w_free(fan_w_t *w) {
    free(w->stamp); free(w->arena);
    free(w->recs); free(w->infos); free(w->leaves);
    free(w);
}
uint64_t fan_w_bytes(fan_w_t *w) { return w->bytes; }
uint64_t fan_w_dgrams(fan_w_t *w) { return w->dgrams; }
uint64_t fan_w_viewers(fan_w_t *w) { return w->viewers; }
uint64_t fan_w_drops(fan_w_t *w) { return w->drops; }
uint64_t fan_w_ncalls(fan_w_t *w) { return w->ncalls; }
uint64_t fan_w_callbytes(fan_w_t *w) { return w->callbytes; }
uint64_t fan_w_callmax(fan_w_t *w) { return w->callmax; }
uint64_t fan_w_tscan(fan_w_t *w) { return w->t_scan; }
uint64_t fan_w_tpack(fan_w_t *w) { return w->t_pack; }
uint64_t fan_w_tsend(fan_w_t *w) { return w->t_send; }
uint64_t fan_w_content(fan_w_t *w) { return w->content; }
uint64_t fan_w_grows(fan_w_t *w) { return w->grows; }
uint64_t fan_w_relbig(fan_w_t *w) { return w->rel_big; }
uint64_t fan_w_relmax(fan_w_t *w) { return w->rel_max; }
uint64_t fan_w_tpack2(fan_w_t *w) { return w->t_pack2; }
#ifdef FAN_INSTR
fan_instr_t fan_w_instr(fan_w_t *w) {
    return (fan_instr_t){w->t_filt, w->t_emit, w->t_due, w->t_ret, w->n_cand,
                         w->n_due, w->n_duehit};
}
#endif
static int stats_on(void) {
    static int st = -1;
    if (st < 0) {
        const char *v = getenv("STATS");
        st = (v && v[0] != '0') ? 1 : 0;
    }
    return st;
}

#define PUSH(arr, cap, n, v) do { \
    if ((n) == (cap)) { \
        uint32_t nc = (cap) ? (cap) * 2 : 16; \
        void *p = realloc((arr), (size_t)nc * sizeof *(arr)); \
        if (!p) die("fan list oom\n"); \
        (arr) = p; (cap) = nc; \
    } \
    (arr)[(n)++] = (v); \
} while (0)

// Append one enter to the visible set (realloc-rare).
static void vis_add(fan_w_t *w, sim_t *s, uint16_t v, uint16_t q) {
    size_t li = VISP(v, vis_phase(s->ids[q]));
    if (s->vis_n[li] == 65535) return; // unreachable: distinct slots < N
    if (s->vis_n[li] == s->vis_cap[li]) {
        uint32_t nc = s->vis_cap[li] ? (uint32_t)s->vis_cap[li] * 2 : 16;
        if (nc > 65535) nc = 65535;
        visent_t *p = realloc(s->vis[li], (size_t)nc * sizeof *p);
        w->grows++;
        if (!p) die("vis oom\n");
        s->vis[li] = p;
        s->vis_cap[li] = (uint16_t)nc;
    }
    s->vis[li][s->vis_n[li]].slot = q;
    s->vis[li][s->vis_n[li]].id = s->ids[q];
    s->vis_n[li]++;
}

typedef struct {
    fan_w_t *w;
    sim_t *s;
    uint16_t v;
    float vx, vy;
    uint32_t tick;
    uint32_t nrec, ninfo;
    uint64_t was, kept; // full turns: set mark / keep mark (id in low 32)
    int full; // 1 = recompute (KEEP radius, was/kept + enters), 0 = near records
    int skip; // 1 = no joins in 4+ ticks: every found q is already in vis
} scan_ctx_t;
// Vector distance filter: candidate indices with d2 <= lim2. AVX-512
// (16-wide compare + compressstore), AVX2 (8-wide + bit drain), or scalar.
// Separate mul+add everywhere (bit-identical; no FMA contraction surprises).
#if defined(__x86_64__) && defined(__AVX512F__)
#include <immintrin.h>
static uint32_t scan_filter(const float *px, const float *py, uint32_t b, uint32_t e,
                            float vx, float vy, float lim2, uint32_t *cand) {
    __m512 vx16 = _mm512_set1_ps(vx), vy16 = _mm512_set1_ps(vy);
    __m512 l2 = _mm512_set1_ps(lim2);
    __m512i idx = _mm512_add_epi32(_mm512_set1_epi32((int)b),
                                   _mm512_set_epi32(15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0));
    const __m512i step = _mm512_set1_epi32(16);
    uint32_t n = 0, j = b, e16 = b + ((e - b) & ~15u);
    for (; j < e16; j += 16) {
        __m512 dx = _mm512_sub_ps(_mm512_loadu_ps(px + j), vx16);
        __m512 dy = _mm512_sub_ps(_mm512_loadu_ps(py + j), vy16);
        __m512 d2 = _mm512_add_ps(_mm512_mul_ps(dx, dx), _mm512_mul_ps(dy, dy));
        __mmask16 m = _mm512_cmp_ps_mask(d2, l2, _CMP_LE_OQ);
        _mm512_mask_compressstoreu_epi32(cand + n, m, idx);
        n += (uint32_t)__builtin_popcount((unsigned)m);
        idx = _mm512_add_epi32(idx, step);
    }
    for (; j < e; j++) {
        float ddx = px[j] - vx, ddy = py[j] - vy;
        if (ddx * ddx + ddy * ddy <= lim2) cand[n++] = j;
    }
    return n;
}
#elif defined(__x86_64__) && defined(__AVX2__)
#include <immintrin.h>
static uint32_t scan_filter(const float *px, const float *py, uint32_t b, uint32_t e,
                            float vx, float vy, float lim2, uint32_t *cand) {
    __m256 vx8 = _mm256_set1_ps(vx), vy8 = _mm256_set1_ps(vy);
    __m256 l2 = _mm256_set1_ps(lim2);
    uint32_t n = 0, j = b, e8 = b + ((e - b) & ~7u);
    for (; j < e8; j += 8) {
        __m256 dx = _mm256_sub_ps(_mm256_loadu_ps(px + j), vx8);
        __m256 dy = _mm256_sub_ps(_mm256_loadu_ps(py + j), vy8);
        __m256 d2 = _mm256_add_ps(_mm256_mul_ps(dx, dx), _mm256_mul_ps(dy, dy));
        unsigned mask = (unsigned)_mm256_movemask_ps(_mm256_cmp_ps(d2, l2, _CMP_LE_OQ));
        while (mask) {
            unsigned bit = __builtin_ctz(mask);
            mask &= mask - 1;
            cand[n++] = j + bit;
        }
    }
    for (; j < e; j++) {
        float ddx = px[j] - vx, ddy = py[j] - vy;
        if (ddx * ddx + ddy * ddy <= lim2) cand[n++] = j;
    }
    return n;
}
#else
static uint32_t scan_filter(const float *px, const float *py, uint32_t b, uint32_t e,
                            float vx, float vy, float lim2, uint32_t *cand) {
    uint32_t n = 0;
    for (uint32_t j = b; j < e; j++) {
        float ddx = px[j] - vx, ddy = py[j] - vy;
        if (ddx * ddx + ddy * ddy <= lim2) cand[n++] = j;
    }
    return n;
}
#endif
// Full turn: was/kept membership (id packed in low 32 detects slot reuse),
// near-or-due records, AOI enters. k = grid index (ids/coords stream too).
static inline void scan_emit_full(scan_ctx_t *c, uint32_t k) {
    fan_w_t *w = c->w;
    uint16_t q = g_items[k];
    if (q == c->v) return;
    uint32_t id = g_id[k];
    if (w->stamp[q] == (c->was | id)) {
        w->stamp[q] = c->kept | id;
        float dx = g_x[k] - c->vx, dy = g_y[k] - c->vy;
        if (dx * dx + dy * dy <= NEAR * NEAR || ((c->tick + id) & 3) == 0)
            PUSH(w->recs, w->recs_cap, c->nrec, q);
    } else {
        float dx = g_x[k] - c->vx, dy = g_y[k] - c->vy;
        if (dx * dx + dy * dy > AOI * AOI) return;
        PUSH(w->recs, w->recs_cap, c->nrec, q);
        // Cap enters per full: storm overflow defers (records still flow;
        // the next full re-detects). Flattens INFO storms ~4x; far records
        // for deferred players still arrive every full (the 5 Hz floor).
        if (c->ninfo >= ENTER_CAP) return;
        w->stamp[q] = c->kept | id;
        PUSH(w->infos, w->infos_cap, c->ninfo, q);
        vis_add(c->w, c->s, c->v, q);
    }
}
// Partial turn: near records for all found; new near players get INFO +
// vis_add immediately (INFO-before-first-position holds). The stamp array is
// shared across viewers, so the partial prestamps its own set with a fresh
// tag first (like the full) — persisting tags across viewers reads back
// other viewers' marks and duplicates the visible set without bound.
static inline void scan_emit_near(scan_ctx_t *c, uint32_t k) {
    fan_w_t *w = c->w;
    uint16_t q = g_items[k];
    if (q == c->v) return;
    uint32_t id = g_id[k];
    if (w->stamp[q] != (c->kept | id)) {
        w->stamp[q] = c->kept | id;
        PUSH(w->recs, w->recs_cap, c->nrec, q);
        PUSH(w->infos, w->infos_cap, c->ninfo, q);
        vis_add(c->w, c->s, c->v, q);
        return;
    }
    PUSH(c->w->recs, c->w->recs_cap, c->nrec, q);
}
// Skip mode: no prestamp, no membership test, no enters. Sound because with
// no joins in 4+ ticks every viewer full'd after every occupant's join, and
// physics (10 u/tick) keeps near players inside the set (leaves need d > 155
// at a check; returns from there take 10+ ticks). Due-walk below still
// handles leaves and far records; the next join re-arms prestamping.
static inline void scan_emit_skip(scan_ctx_t *c, uint32_t k) {
    uint16_t q = g_items[k];
    if (q == c->v) return;
    PUSH(c->w->recs, c->w->recs_cap, c->nrec, q);
}

// Two passes per row-span (cells in a row are contiguous in the grid):
// 1. streaming d2 filter (autovectorized) 2. scalar stamp/enter on survivors.
static void scan_circle(scan_ctx_t *c) {
    float R = c->full ? KEEP : NEAR;
    int cy0 = (int)((c->vy - R) / CELL), cy1 = (int)((c->vy + R) / CELL);
    if (cy0 < 0) cy0 = 0;
    if (cy1 > GRID - 1) cy1 = GRID - 1;
    float lim2 = R * R, R2 = R * R;
    float vx = c->vx, vy = c->vy;
    const float *px = g_x, *py = g_y;
    uint32_t cand[1024];
    for (int cy = cy0; cy <= cy1; cy++) {
        float ry0 = cy * CELL, ry1 = ry0 + CELL;
        float dy = vy < ry0 ? ry0 - vy : vy > ry1 ? vy - ry1 : 0;
        if (dy > R) continue;
        float dx = sqrtf(R2 - dy * dy);
        int cx0 = (int)((vx - dx) / CELL), cx1 = (int)((vx + dx) / CELL);
        if (cx0 < 0) cx0 = 0;
        if (cx1 > GRID - 1) cx1 = GRID - 1;
        uint32_t b = g_start[cy * GRID + cx0], e = g_start[cy * GRID + cx1 + 1];
        for (uint32_t s = b; s < e; s += 1024) {
            uint32_t m = s + 1024 < e ? s + 1024 : e;
#ifdef FAN_INSTR
            uint64_t f0 = now_ns();
#endif
            uint32_t n = scan_filter(px, py, s, m, vx, vy, lim2, cand);
#ifdef FAN_INSTR
            uint64_t f1 = now_ns();
            c->w->t_filt += f1 - f0; c->w->n_cand += n;
#endif
            if (c->full)
                for (uint32_t k = 0; k < n; k++) scan_emit_full(c, cand[k]);
            else if (c->skip)
                for (uint32_t k = 0; k < n; k++) scan_emit_skip(c, cand[k]);
            else
                for (uint32_t k = 0; k < n; k++) scan_emit_near(c, cand[k]);
#ifdef FAN_INSTR
            c->w->t_emit += now_ns() - f1;
#endif
        }
    }
}

static void batch_flush(fan_w_t *w, int port, const int *fds);

static void build_viewer(fan_w_t *w, sim_t *s, uint16_t v, uint32_t tick, const int *fds) {
    session_t *sess = s->sess[v];
    if (!sess || atomic_load(&sess->dead)) return;
    uint64_t tv0 = stats_on() ? now_ns() : 0;
    if (s->cap > w->stamp_cap) {
        uint64_t *p = realloc(w->stamp, (size_t)s->cap * sizeof *p);
        if (!p) die("stamp oom\n");
        memset(p + w->stamp_cap, 0, ((size_t)s->cap - w->stamp_cap) * sizeof *p);
        w->stamp = p;
        w->stamp_cap = s->cap;
    }
    float vx = s->xs[v], vy = s->ys[v];
    int is_full = ((tick + s->ids[v]) & 3) == 0;
    scan_ctx_t c = {w, s, v, vx, vy, tick, 0, 0, 0, 0, is_full, 0};
    uint32_t nleave = 0;
    if (is_full) {
        // 1. recompute: stamp the set, scan KEEP (kept + enters), retain.
        w->tag += 2;
        if (w->tag < 2) {
            memset(w->stamp, 0, (size_t)w->stamp_cap * sizeof *w->stamp);
            w->tag = 2;
        }
        c.was = w->tag << 32;
        c.kept = (w->tag + 1) << 32;
        for (int p = 0; p < 4; p++) {
            visent_t *vis = s->vis[VISP(v, p)];
            uint32_t vn = s->vis_n[VISP(v, p)];
            for (uint32_t i = 0; i < vn; i++)
                w->stamp[vis[i].slot] = c.was | vis[i].id;
        }
        scan_circle(&c);
#ifdef FAN_INSTR
        uint64_t r0 = now_ns();
#endif
        for (int p = 0; p < 4; p++) {
            size_t li = VISP(v, p);
            visent_t *vis = s->vis[li]; // vis_add may have reallocated
            uint32_t vn = s->vis_n[li]; // enters stamped kept above: retained
            for (uint32_t i = 0; i < vn;) {
                if (w->stamp[vis[i].slot] == (c.kept | vis[i].id)) { i++; continue; }
                PUSH(w->leaves, w->leaves_cap, nleave, vis[i].id);
                vis[i] = vis[--vn];
            }
            s->vis_n[li] = (uint16_t)vn;
        }
#ifdef FAN_INSTR
        w->t_ret += now_ns() - r0;
#endif
    } else {
        // Steady state (no joins in 4+ ticks): no enters are possible (see
        // scan_emit_skip), so skip the tag + prestamp; otherwise prestamp
        // first (the stamp array is shared across viewers).
        if (tick - s->last_join_tick < 4) {
            w->tag += 2; // += 2 like the full: the full's kept (= tag+1)
            // also consumes a value, so += 1 could reuse a live tag.
            if (w->tag < 2) {
                memset(w->stamp, 0, (size_t)w->stamp_cap * sizeof *w->stamp);
                w->tag = 2;
            }
            c.kept = w->tag << 32;
            for (int p = 0; p < 4; p++) {
                visent_t *vis0 = s->vis[VISP(v, p)];
                uint32_t vn0 = s->vis_n[VISP(v, p)];
                for (uint32_t i = 0; i < vn0; i++)
                    w->stamp[vis0[i].slot] = c.kept | vis0[i].id;
            }
        } else {
            c.skip = 1;
        }
        scan_circle(&c);
        size_t li = VISP(v, tick & 3); // this tick's due list: no gate needed
        visent_t *vis = s->vis[li]; // vis_add may have reallocated
        uint32_t vn = s->vis_n[li];
#ifdef FAN_INSTR
        uint64_t d0 = now_ns();
        w->n_due += vn;
#endif
        for (uint32_t i = 0; i < vn;) {
            uint32_t eid = vis[i].id;
#ifdef FAN_INSTR
            w->n_duehit++;
#endif
            uint16_t q = vis[i].slot; // entered id: sequential, no hot load
            const phot_t *h = &s->hot[q];
            uint32_t id = h->id;
            if (!id || id != eid) { // gone or slot reused: LEAVE (no enter:
                PUSH(w->leaves, w->leaves_cap, nleave, eid); // the full enters)
                w->stamp[q] = 0; // invalidate: re-enters must re-INFO
                vis[i] = vis[--vn];
                continue;
            }
            float dx = h->x - vx, dy = h->y - vy;
            float d2 = dx * dx + dy * dy;
            if (d2 > KEEP * KEEP) {
                PUSH(w->leaves, w->leaves_cap, nleave, eid);
                w->stamp[q] = 0; // invalidate: re-enters must re-INFO
                vis[i] = vis[--vn];
                continue;
            }
            if (d2 > NEAR * NEAR) // near came from the scan
                PUSH(w->recs, w->recs_cap, c.nrec, q);
            i++;
        }
#ifdef FAN_INSTR
        w->t_due += now_ns() - d0;
#endif
        s->vis_n[li] = (uint16_t)vn;
    }
    uint64_t tv1 = tv0 ? now_ns() : 0;

    // 4. INFO + LEAVE frames into stage (after tick's frames: WELCOME first)
    s_info_many(&sess->stage, s->ids, s->names, s->nlen, w->infos, c.ninfo);
    s_leave_many(&sess->stage, tick, w->leaves, nleave);

    // 5. pack stage frames into <=1300 B messages (whole frames each).
    // Stage frames are contiguous, so queue slices directly (one copy).
    {
        uint8_t *sp = sess->stage.p;
        size_t sl = sess->stage.len, off = 0, start = 0;
        while (off < sl) {
            size_t fl = 2 + rd16le(sp + off);
            if (off > start && off - start + fl > REL_MAX) {
                if (sess_queue_rel(sess, sp + start, off - start, (uint32_t)-1))
                    goto backlog;
                start = off;
            }
            off += fl;
        }
        if (off > start &&
            sess_queue_rel(sess, sp + start, off - start, (uint32_t)-1))
            goto backlog;
        sess->stage.len = 0;
        goto packed;
    backlog:
        atomic_store(&sess->kill_req, true); // sweep reaps; keep serving meanwhile
        sess->stage.len = 0;
    }
packed:;
    uint64_t tvA = tv0 ? now_ns() : 0;
    // 6. collect reliable pieces (in seq order, <=64 KB/snapshot)
    struct { uint8_t *p; uint16_t len; uint32_t seq; } pieces[64];
    int npiece = 0;
    size_t rel_bytes = 0;
    uint32_t rel_next_out = sess->send_next; // everything below was sent >= once
    for (size_t i = 0; i < sess->uq_len; i++) {
        size_t at = (sess->uq_head + i) % sess->uq_cap;
        uint32_t st = sess->uq[at].sent_tick;
        if (st != (uint32_t)-1 && tick - st < RESEND_TICKS) continue;
        if (npiece == 64 || rel_bytes + sess->uq[at].len > REL_SNAP_CAP) {
            if (st == (uint32_t)-1 && sess->uq[at].seq < rel_next_out)
                rel_next_out = sess->uq[at].seq;
            continue;
        }
        sess->uq[at].sent_tick = tick;
        pieces[npiece].p = sess->uq[at].p;
        pieces[npiece].len = sess->uq[at].len;
        pieces[npiece].seq = sess->uq[at].seq;
        rel_bytes += sess->uq[at].len;
        npiece++;
    }
    if (rel_bytes > 16384) w->rel_big++;
    if (rel_bytes > w->rel_max) w->rel_max = rel_bytes;
    // 7. plan segments (lengths only): rel pieces, STATE frames (100-rec
    // splits, deterministic from the rec index), TICK_END. DGRAM_SLOTS
    // bounds any snapshot; overflow degrades to delayed resends and dropped
    // records, but TICK_END is always emitted (nd >= 1 below, always).
    struct { uint16_t rs, rn, nrel; uint32_t fs, fn; uint16_t len; uint8_t te; } segs[DGRAM_SLOTS];
    int nd = 0, full = 0;
    size_t dl = 0;
    uint16_t srs = 0, srn = 0, snrel = 0; // open segment: rel start/count
    uint32_t sfs = 0, sfn = 0;            // open segment: STATE-frame start/count
    int ste = 0;                          // open segment has TICK_END
#define FLUSH_PLAN() do { \
        segs[nd].rs = srs; segs[nd].rn = srn; segs[nd].nrel = snrel; \
        segs[nd].fs = sfs; segs[nd].fn = sfn; \
        segs[nd].len = (uint16_t)(DATA_HDR + dl); segs[nd].te = (uint8_t)ste; \
        if (++nd == DGRAM_SLOTS) full = 1; \
        else { dl = 0; srs = srn = snrel = 0; sfs = sfn = 0; ste = 0; } \
    } while (0)
#define SEG_OPEN_EMPTY() (!srn && !sfn && !ste)
    for (int i = 0; i < npiece && !full; i++) {
        size_t need = 6 + pieces[i].len;
        if (dl + need > DGRAM_MAX - DATA_HDR) FLUSH_PLAN();
        if (full) break; // stamped pieces resend in 5 ticks, in order
        if (SEG_OPEN_EMPTY()) srs = (uint16_t)i;
        srn++; snrel++; dl += need;
    }
    for (uint32_t f = 0, r = 0; r < c.nrec && !full; f++) {
        uint16_t m = (uint16_t)((c.nrec - r > STATE_MAX_PER_FRAME) ? STATE_MAX_PER_FRAME : c.nrec - r);
        size_t need = 2 + 1 + 4 + 2 + (size_t)m * STATE_RECORD;
        if (dl + need > DGRAM_MAX - DATA_HDR) FLUSH_PLAN();
        if (full) break;
        if (SEG_OPEN_EMPTY()) sfs = f;
        sfn++; dl += need; r += m;
    }
    { // TICK_END (always, even at the cost of the last segment)
        size_t need = 21;
        if (full) {
            nd--; // evict last seg for room (rel inside resends in 5 ticks)
            dl = 0; srs = srn = snrel = 0; sfs = sfn = 0; ste = 0;
        } else if (dl + need > DGRAM_MAX - DATA_HDR) {
            FLUSH_PLAN();
            if (full) {
                nd--;
                dl = 0; srs = srn = snrel = 0; sfs = sfn = 0; ste = 0;
            }
        }
        ste = 1; dl += need;
    }
    FLUSH_PLAN();
#undef FLUSH_PLAN
#undef SEG_OPEN_EMPTY
    // 8. emit in BUILD order (reliable, STATE, TICK_END last — the client
    // closes the tick at TICK_END, so sorting by size would turn records
    // into misses). GSO pads all-but-last to the max instead. Snapshots
    // over CHUNK_SEGS datagrams split into several GSO messages (one UDP
    // message can never exceed 64 KB); chunking is send-side only, seg
    // indices on the wire stay global.
    size_t content = 0;
    for (int i = 0; i < nd; i++) content += segs[i].len;
    w->content += content;
    if (w->arena_n + (size_t)nd * DGRAM_MAX + 64 * 2 > ARENA_SIZE) {
        for (int p = 0; p < 16; p++)
            if (w->b[p].n) batch_flush(w, p, fds);
        w->arena_n = 0;
    }
    uint8_t *base = w->arena + w->arena_n;
    size_t off = 0;
    uint32_t ack = atomic_load_explicit(&sess->recv_next, memory_order_relaxed);
    int port = sess->port;
    size_t coff[2]; // chunk byte offsets (nd <= 64 -> <= 2 chunks)
    uint16_t cfirst[2]; // per-chunk GSO segsize
    uint8_t cns[2]; // per-chunk datagram count
    int nch = 0;
    for (int cs = 0; cs < nd; cs += CHUNK_SEGS) {
        int ce = cs + CHUNK_SEGS < nd ? cs + CHUNK_SEGS : nd;
        uint16_t first = 0;
        for (int i = cs; i < ce; i++)
            if (segs[i].len > first) first = segs[i].len;
        coff[nch] = off; cfirst[nch] = first; cns[nch] = (uint8_t)(ce - cs);
        nch++;
        for (int i = cs; i < ce; i++) {
            size_t L = (i < ce - 1) ? first : segs[i].len;
            uint8_t *dst = base + off;
            size_t p = DATA_HDR;
            for (uint16_t k = 0; k < segs[i].rn; k++) {
                wr32le(dst + p, pieces[segs[i].rs + k].seq);
                wr16le(dst + p + 4, pieces[segs[i].rs + k].len);
                memcpy(dst + p + 6, pieces[segs[i].rs + k].p, pieces[segs[i].rs + k].len);
                p += 6 + pieces[segs[i].rs + k].len;
            }
            for (uint32_t f = 0; f < segs[i].fn; f++) {
                uint32_t r0 = (segs[i].fs + f) * STATE_MAX_PER_FRAME;
                uint32_t left = c.nrec - r0;
                uint16_t m = (uint16_t)(left > STATE_MAX_PER_FRAME ? STATE_MAX_PER_FRAME : left);
                wr16le(dst + p, (uint16_t)(1 + 4 + 2 + m * STATE_RECORD));
                dst[p + 2] = S_STATE;
                wr32le(dst + p + 3, tick);
                wr16le(dst + p + 7, m);
                size_t rp = p + 9;
                for (uint16_t k = 0; k < m; k++) {
                    memcpy(dst + rp, &s->hot[w->recs[r0 + k]], STATE_RECORD);
                    rp += STATE_RECORD;
                }
                p = rp;
            }
            if (segs[i].te) {
                wr16le(dst + p, 19);
                dst[p + 2] = S_TICK_END;
                wr32le(dst + p + 3, tick);
                wr32le(dst + p + 7, s->move_seq[v]);
                wrf32le(dst + p + 11, vx);
                wrf32le(dst + p + 15, vy);
                dst[p + 19] = s->flags[v];
                dst[p + 20] = s->layers[v];
                p += 21;
            }
            if (L > segs[i].len) memset(dst + segs[i].len, 0, L - segs[i].len);
            data_hdr(dst, sess->id, ack, tick, rel_next_out, (uint8_t)i, (uint8_t)nd);
            wr16le(dst + 19, segs[i].nrel);
            off += L;
        }
    }
    w->arena_n += off;
    for (int c = 0; c < nch; c++) {
        size_t clen = (c + 1 < nch ? coff[c + 1] : off) - coff[c];
        if (w->b[port].n == BATCH) batch_flush(w, port, fds);
        int bi = w->b[port].n++;
        w->b[port].v[bi].iov_base = base + coff[c];
        w->b[port].v[bi].iov_len = clen;
        w->b[port].seg0[bi] = (uint16_t)(cns[c] > 1 ? cfirst[c] : 0);
        w->b[port].nseg[bi] = cns[c];
        fan_mmsg *m = &w->b[port].m[bi];
        memset(m, 0, sizeof *m);
        m->h.msg_name = &sess->addr;
        m->h.msg_namelen = sess->alen;
        m->h.msg_iov = &w->b[port].v[bi];
        m->h.msg_iovlen = 1;
#ifdef __linux__
        if (cns[c] > 1) { // GSO: equal segments of chunk first, last short
            w->arena_n = (w->arena_n + 7) & ~(size_t)7;
            uint8_t *cb = w->arena + w->arena_n;
            w->arena_n += CMSG_SPACE(sizeof(uint16_t));
            m->h.msg_control = cb;
            m->h.msg_controllen = CMSG_SPACE(sizeof(uint16_t));
            struct cmsghdr *ch = CMSG_FIRSTHDR(&m->h);
            ch->cmsg_level = SOL_UDP;
            ch->cmsg_type = UDP_SEGMENT;
            ch->cmsg_len = CMSG_LEN(sizeof(uint16_t));
            memcpy(CMSG_DATA(ch), &cfirst[c], sizeof cfirst[c]);
        }
#endif
    }
    w->bytes += off;
    w->dgrams += (uint64_t)nd;
    w->viewers++;
    if (tv0) { uint64_t tv2 = now_ns(); w->t_scan += tv1 - tv0; w->t_pack += tvA - tv1; w->t_pack2 += tv2 - tvA; }
}

static void batch_flush(fan_w_t *w, int port, const int *fds) {
    int n = w->b[port].n;
    if (!n) return;
    uint64_t ts0 = stats_on() ? now_ns() : 0;
    if (ts0) { // burst shape (ENA microburst shaping punishes big calls)
        size_t cb = 0;
        for (int i = 0; i < n; i++) cb += w->b[port].v[i].iov_len;
        w->ncalls++;
        w->callbytes += cb;
        if (cb > w->callmax) w->callmax = cb;
    }
#ifdef __linux__
    int rc = sendmmsg(fds[port], (struct mmsghdr *)w->b[port].m, (unsigned)n, 0);
    w->drops += (uint64_t)(rc < 0 ? n : n - rc); // reliability covers resends
#else
    for (int i = 0; i < n; i++) { // no GSO: split into datagrams
        uint8_t *base = w->b[port].v[i].iov_base;
        size_t off = w->b[port].v[i].iov_len;
        int nseg = w->b[port].nseg[i];
        uint16_t first = w->b[port].seg0[i];
        struct msghdr h = w->b[port].m[i].h;
        for (int k = 0; k < nseg; k++) {
            size_t ln = (k < nseg - 1) ? first : off - (size_t)first * (k);
            size_t at = (k < nseg - 1) ? (size_t)first * k : off - ln;
            struct iovec v = {base + at, ln};
            h.msg_iov = &v;
            sendmsg(fds[port], &h, 0);
        }
    }
#endif
    w->b[port].n = 0;
    if (ts0) w->t_send += now_ns() - ts0;
}

void fan_shard(fan_w_t *w, sim_t *s, uint32_t tick, int shard, int nshards, const int *fds) {
    for (uint32_t v = 0; v < s->n; v++) {
        if ((v % (uint32_t)nshards) != (uint32_t)shard) continue;
        if (!s->alive[v]) continue;
        build_viewer(w, s, (uint16_t)v, tick, fds);
    }
    for (int p = 0; p < 16; p++)
        if (w->b[p].n) batch_flush(w, p, fds);
    w->arena_n = 0;
}
