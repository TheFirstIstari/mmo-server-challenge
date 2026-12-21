// Fan-out: counting-sort grid (tick) + port shards (workers pack TxBlocks).
#include "fanout.h"
#include "tx.h"
#include "util.h"
#include <errno.h>
#include <math.h>
#include <string.h>
#include <netinet/in.h>
#include <sched.h>

#define GRID 400
#define CELL 25.0f
#define NCELL (GRID * GRID)
#define AOI 150.0f
#define KEEP 150.0f // enter = leave (Snow-style; no 155 hysteresis band)
#define NEAR 50.0f
#define REL_SNAP_CAP (64 << 10)
#define ENTER_CAP 64 // max INFO/enters per viewer per full (storms defer)
#define DGRAM_SLOTS 64

static uint32_t g_start[NCELL * 4 + 1]; // buckets: (cell*4 + id_phase)
static uint32_t g_cur[NCELL * 4 + 1];
static uint16_t *g_items;
static float *g_x, *g_y;
static uint32_t *g_id;
static uint8_t *g_fl;
static uint32_t g_n;
static _Atomic uint32_t g_next_slot; // steal-mode viewer claim counter (reset in fan_build)
static _Atomic int g_workers_done; // steal-inline drain termination (reset in fan_build)
static uint8_t *g_rec; // 13-byte STATE records in grid order (prev4 emit spans)
static float *g_h4x, *g_h4y; // tick-4 positions in grid order (streaming tau tests)
static uint32_t *g_h4id;
static uint16_t g_died_slots[MAX_PLAYERS]; // slots that died within the last 4 ticks
static uint32_t g_died_n;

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
    g_rec = malloc((size_t)MAX_PLAYERS * 13);
    g_h4x = malloc(MAX_PLAYERS * sizeof *g_h4x);
    g_h4y = malloc(MAX_PLAYERS * sizeof *g_h4y);
    g_h4id = malloc(MAX_PLAYERS * sizeof *g_h4id);
    if (!g_h4x || !g_h4y || !g_h4id) die("fan h4 oom\n");
    if (!g_rec) die("fan rec oom\n");
    if (!g_items || !g_x || !g_y || !g_id || !g_fl) die("fan grid oom\n");
}
void fan_build(sim_t *s, uint32_t tick) {
    sim_refresh_hot(s); // tick-fresh positions/flags for STATE + grid
    atomic_store_explicit(&g_next_slot, 0, memory_order_relaxed);
    atomic_store_explicit(&g_workers_done, 0, memory_order_relaxed);
    sim_refresh_hist(s, tick); // prev4 history ring for stateless visibility
    memset(g_start, 0, sizeof g_start);
    for (uint32_t i = 0; i < s->n; i++) {
        if (!s->alive[i]) continue;
        g_start[(cell_of(s->ys[i]) * GRID + cell_of(s->xs[i])) * 4 + (s->ids[i] & 3)]++;
    }
    uint32_t sum = 0;
    for (uint32_t c = 0; c < NCELL * 4; c++) {
        uint32_t t = g_start[c];
        g_start[c] = sum;
        sum += t;
    }
    g_start[NCELL * 4] = sum;
    memcpy(g_cur, g_start, sizeof g_start);
    for (uint32_t i = 0; i < s->n; i++) {
        if (!s->alive[i]) continue;
        uint32_t j = g_cur[(cell_of(s->ys[i]) * GRID + cell_of(s->xs[i])) * 4 + (s->ids[i] & 3)]++;
        g_items[j] = (uint16_t)i;
        g_x[j] = s->xs[i]; g_y[j] = s->ys[i];
        g_id[j] = s->ids[i]; g_fl[j] = s->flags[i];
        memcpy(g_rec + (size_t)j * 13, &s->hot[i], 13); // grid-order record table
        if (tick >= 4) { // tick-4 snapshot in grid order for streaming tau tests
            const histent_t *he = &s->hist[(size_t)((tick - 4) % 5) * MAX_PLAYERS + i];
            if (he->id == s->ids[i]) {
                g_h4x[j] = he->x; g_h4y[j] = he->y; g_h4id[j] = he->id;
            } else g_h4id[j] = 0;
        } else g_h4id[j] = 0;
    }
    g_n = sum;
    g_died_n = 0;
    for (uint32_t i = 0; i < s->n && g_died_n < MAX_PLAYERS; i++) {
        uint32_t dt = s->died_tick[i];
        if (dt != 0xFFFFFFFFu && dt <= tick && tick - dt < 4)
            g_died_slots[g_died_n++] = (uint16_t)i;
    }
}
uint32_t fan_count(void) { return g_n; }

struct fan_w {
    uint64_t *stamp;
    uint32_t stamp_cap;
    uint64_t tag;
    uint16_t *recs;
    uint32_t recs_cap;
    uint16_t *infos;
    uint32_t infos_cap;
    uint32_t *leaves;
    uint32_t leaves_cap;
    uint64_t bytes, dgrams, viewers, t_scan, t_pack, content, grows;
    uint64_t rel_big, rel_max; // snapshots with rel_bytes > 16KB; max rel_bytes
    uint64_t t_pack2; // pieces+plan+emit (t_pack is now framing+queue only)
#ifdef FAN_INSTR
    uint64_t t_filt, t_emit, t_due, t_ret, n_cand, n_due, n_duehit;
#endif
};

fan_w_t *fan_w_new(void) {
    fan_w_t *w = calloc(1, sizeof *w);
    if (!w) die("fan_w oom\n");
    w->recs = malloc(1024 * sizeof *w->recs);
    w->infos = malloc(1024 * sizeof *w->infos);
    w->leaves = malloc(1024 * sizeof *w->leaves);
    if (!w->recs || !w->infos || !w->leaves) die("fan_w oom\n");
    w->recs_cap = w->infos_cap = w->leaves_cap = 1024;
    w->tag = 1;
    return w;
}
void fan_w_free(fan_w_t *w) {
    free(w->stamp);
    free(w->recs); free(w->infos); free(w->leaves);
    free(w);
}
uint64_t fan_w_bytes(fan_w_t *w) { return w->bytes; }
uint64_t fan_w_dgrams(fan_w_t *w) { return w->dgrams; }
uint64_t fan_w_viewers(fan_w_t *w) { return w->viewers; }
uint64_t fan_w_tscan(fan_w_t *w) { return w->t_scan; }
uint64_t fan_w_tpack(fan_w_t *w) { return w->t_pack; }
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
    int prev4; // 1 = stateless prev4 visibility (no stamps/vis lists)
    int p4far; // prev4: 0 = near pass, 1 = due-far/leave pass
    float scan_r; // prev4 scan radius override (0 = legacy full/near radii)
    uint32_t nleave; // prev4 LEAVE count (stamp path uses a local instead)
    uint32_t ninfo_far; // prev4 far INFOs this tick (ENTER_CAP budget, excl. near)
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
        PUSH(w->recs, w->recs_cap, c->nrec, (uint16_t)k); // grid index (emit spans g_rec)
    } else {
        float dx = g_x[k] - c->vx, dy = g_y[k] - c->vy;
        if (dx * dx + dy * dy > AOI * AOI) return;
        PUSH(w->recs, w->recs_cap, c->nrec, (uint16_t)k);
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
        PUSH(w->recs, w->recs_cap, c->nrec, (uint16_t)k);
        PUSH(w->infos, w->infos_cap, c->ninfo, q);
        vis_add(c->w, c->s, c->v, q);
        return;
    }
    PUSH(c->w->recs, c->w->recs_cap, c->nrec, (uint16_t)k);
}
// Skip mode: no prestamp, no membership test, no enters. Sound because with
// no joins in 4+ ticks every viewer full'd after every occupant's join, and
// physics (10 u/tick) keeps near players inside the set (leaves need d > 155
// at a check; returns from there take 10+ ticks). Due-walk below still
// handles leaves and far records; the next join re-arms prestamping.
static inline void scan_emit_skip(scan_ctx_t *c, uint32_t k) {
    uint16_t q = g_items[k];
    if (q == c->v) return;
    PUSH(c->w->recs, c->w->recs_cap, c->nrec, (uint16_t)k);
}

// ---- Stateless prev4 visibility (Snow-style): no per-viewer state. ----
// Membership just before tick t is derived from the 5-tick history ring:
// established iff within VIEW at the target's last due tick tau <= hi, or
// within NEAR at any tick in (tau, hi], counting only ticks since the viewer
// joined and while the target occupant (unique id) was alive. hi = t-1 for
// live targets, died_tick-1 for departed ones.
#define VIEW2F 22500.002f // nextafter(150^2): matches the bots' sqrt<=150 boundary
#define NEAR2F 2500.0f
static int vis_prev4_mode(void) {
    // Default: stamp visibility (fastest measured on this hardware in both
    // local holds and the official 19k bench). Stateless prev4 is retained
    // behind VIS=prev4 (conformant; ~1.5x fan cost locally, see README).
    static int m = -1;
    if (m < 0) {
        const char *e = getenv("VIS");
        m = (e && !strcmp(e, "prev4")) ? 1 : 0;
    }
    return m;
}
static inline int was_at(sim_t *s, uint16_t v, uint16_t q, uint32_t qid,
                         uint32_t vid, int64_t u, float lim) {
    const histent_t *hv = &s->hist[(size_t)(u % 5) * MAX_PLAYERS + v];
    const histent_t *hq = &s->hist[(size_t)(u % 5) * MAX_PLAYERS + q];
    if (hv->id != vid || hq->id != qid) return 0;
    float dx = hq->x - hv->x, dy = hq->y - hv->y;
    return dx * dx + dy * dy <= lim;
}
static int pair_was(sim_t *s, uint16_t v, uint16_t q, uint32_t qid,
                    uint32_t t, int64_t hi) {
    if (hi < 0) return 0;
    int64_t lo = (int64_t)s->joined[v];
    if (lo < (int64_t)t - 4) lo = (int64_t)t - 4;
    int ph = (int)((4 - (qid & 3)) & 3); // due ticks: u%4 == ph
    int64_t tau = hi - (((hi - ph) % 4) + 4) % 4;
    uint32_t vid = s->ids[v];
    // Established pairs almost always match at tau (view) or hi (near):
    // test those first, then the middle ticks.
    if (tau >= lo && was_at(s, v, q, qid, vid, tau, VIEW2F)) return 1;
    if (hi != tau && hi >= lo && was_at(s, v, q, qid, vid, hi, NEAR2F)) return 1;
    int64_t u0 = tau + 1 > lo ? tau + 1 : lo;
    for (int64_t u = u0; u < hi; u++)
        if (was_at(s, v, q, qid, vid, u, NEAR2F)) return 1;
    return 0;
}
// Fast established test: tick-4 streaming snapshot (grid order). For due
// targets tau == t-4 exactly; for near targets physics bounds d(t-4) <= 90
// whenever both occupants existed then. Falls back to pair_was otherwise.
static inline int pair_was_fast(scan_ctx_t *c, uint32_t k, uint16_t q, uint32_t qid) {
    sim_t *s = c->s;
    uint32_t t = c->tick;
    if (t >= 4) {
        const histent_t *hv = &s->hist[(size_t)((t - 4) % 5) * MAX_PLAYERS + c->v];
        if (hv->id == s->ids[c->v] && g_h4id[k] == qid) {
            float dx = g_h4x[k] - hv->x, dy = g_h4y[k] - hv->y;
            if (dx * dx + dy * dy <= VIEW2F) return 1;
        }
    }
    return pair_was(s, c->v, q, qid, t, (int64_t)t - 1);
}
// Near pass (d2 <= 50 guaranteed by filter/whole-cell): record every tick,
// INFO first iff not established.
static inline void scan_emit_p4_near(scan_ctx_t *c, uint32_t k) {
    uint16_t q = g_items[k];
    if (q == c->v) return;
    if (!pair_was_fast(c, k, q, g_id[k])) {
        if (c->ninfo < 512)
            PUSH(c->w->infos, c->w->infos_cap, c->ninfo, q);
    }
    PUSH(c->w->recs, c->w->recs_cap, c->nrec, (uint16_t)k); // grid index (prev4 emit spans g_rec)
}
// Due-far/leave pass (radius 190 scan): only targets due this tick
// ((tick+id)%4==0) act — record if in view, LEAVE if established but out.
static inline void scan_emit_p4_far(scan_ctx_t *c, uint32_t k) {
    uint16_t q = g_items[k];
    if (q == c->v) return;
    uint32_t qid = g_id[k];
    if (((c->tick + qid) & 3) != 0) return;
    float dx = g_x[k] - c->vx, dy = g_y[k] - c->vy;
    float d2 = dx * dx + dy * dy;
    if (d2 <= NEAR2F) return; // near pass owns it
    int was = pair_was_fast(c, k, q, qid);
    if (d2 <= VIEW2F) {
        if (!was && c->ninfo_far >= ENTER_CAP) return; // defer record+INFO to next due tick
        if (!was) { PUSH(c->w->infos, c->w->infos_cap, c->ninfo, q); c->ninfo_far++; }
        PUSH(c->w->recs, c->w->recs_cap, c->nrec, (uint16_t)k); // grid index
    } else if (was) {
        PUSH(c->w->leaves, c->w->leaves_cap, c->nleave, qid);
    }
}

// Emit one grid-index range for a scan: filtered (d2 test) or whole-cell
// (every member is provably inside the circle, so no distance test).
static inline void scan_range(scan_ctx_t *c, uint32_t b, uint32_t e, int filtered,
                              float vx, float vy, float lim2) {
    const float *px = g_x, *py = g_y;
    if (!filtered) {
        for (uint32_t k = b; k < e; k++) {
            if (k + 8 < e) {
                uint16_t qs = g_items[k + 8];
                __builtin_prefetch(&c->w->stamp[qs], 1, 0);
            }
            if (c->prev4) {
                if (c->p4far) scan_emit_p4_far(c, k);
                else scan_emit_p4_near(c, k);
            } else if (c->full) scan_emit_full(c, k);
            else if (c->skip) scan_emit_skip(c, k);
            else scan_emit_near(c, k);
        }
        return;
    }
    uint32_t cand[1024];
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
        for (uint32_t k = 0; k < n; k++) {
            if (k + 8 < n) {
                uint16_t qs = g_items[cand[k + 8]];
                __builtin_prefetch(&c->w->stamp[qs], 1, 0);
            }
            if (c->prev4) {
                if (c->p4far) scan_emit_p4_far(c, cand[k]);
                else scan_emit_p4_near(c, cand[k]);
            } else if (c->full) scan_emit_full(c, cand[k]);
            else if (c->skip) scan_emit_skip(c, cand[k]);
            else scan_emit_near(c, cand[k]);
        }
#ifdef FAN_INSTR
        c->w->t_emit += now_ns() - f1;
#endif
    }
}

// Two passes per row-span (cells in a row are contiguous in the grid):
// cells fully inside the circle are taken whole; rim cells go through the
// streaming d2 filter, then scalar stamp/enter on survivors.
static void scan_circle(scan_ctx_t *c) {
    float R = c->scan_r > 0 ? c->scan_r : (c->full ? KEEP : NEAR);
    int cy0 = (int)((c->vy - R) / CELL), cy1 = (int)((c->vy + R) / CELL);
    if (cy0 < 0) cy0 = 0;
    if (cy1 > GRID - 1) cy1 = GRID - 1;
    float lim2 = R * R, R2 = R * R;
    float vx = c->vx, vy = c->vy;
    for (int cy = cy0; cy <= cy1; cy++) {
        float ry0 = cy * CELL, ry1 = ry0 + CELL;
        float dy = vy < ry0 ? ry0 - vy : vy > ry1 ? vy - ry1 : 0;
        if (dy > R) continue;
        float dx = sqrtf(R2 - dy * dy);
        int cx0 = (int)((vx - dx) / CELL), cx1 = (int)((vx + dx) / CELL);
        if (cx0 < 0) cx0 = 0;
        if (cx1 > GRID - 1) cx1 = GRID - 1;
        // Fully-inside columns: farthest row edge dy_far leaves dxlim of
        // slack; a cell is whole when its x-interval fits in [vx-dxlim, vx+dxlim].
        float dy_far = vy - ry0 > ry1 - vy ? vy - ry0 : ry1 - vy;
        int in0 = cx1 + 1, in1 = cx0 - 1; // empty by default
        if (dy_far < R) {
            float dxlim = sqrtf(R2 - dy_far * dy_far);
            float xlo = vx - dxlim, xhi = vx + dxlim;
            in0 = (int)(xlo / CELL);
            while (in0 > 0 && (in0 - 1) * CELL >= xlo) in0--; // widen down to first fully-in
            while (in0 < GRID && in0 * CELL < xlo) in0++;
            in1 = (int)(xhi / CELL);
            while (in1 < GRID - 1 && (in1 + 1) * CELL <= xhi) in1++;
            while (in1 >= 0 && (in1 + 1) * CELL > xhi) in1--;
            if (in0 < cx0) in0 = cx0;
            if (in1 > cx1) in1 = cx1;
        }
        uint32_t rowbase = (uint32_t)cy * GRID * 4;
        if (in0 <= in1) {
            scan_range(c, g_start[rowbase + cx0 * 4], g_start[rowbase + in0 * 4], 1, vx, vy, lim2);
            scan_range(c, g_start[rowbase + in0 * 4], g_start[rowbase + in1 * 4 + 4], 0, vx, vy, lim2);
            scan_range(c, g_start[rowbase + in1 * 4 + 4], g_start[rowbase + cx1 * 4 + 4], 1, vx, vy, lim2);
        } else {
            scan_range(c, g_start[rowbase + cx0 * 4], g_start[rowbase + cx1 * 4 + 4], 1, vx, vy, lim2);
        }
    }
}
// Prev4 far/leave pass: only the due phase's buckets (radius 190 covers the
// leave band; emit classifies near/far/out per due target).
static void scan_circle_phase(scan_ctx_t *c) {
    const float R = 190.0f, R2 = R * R, lim2 = R * R;
    int ph = (int)((4 - (c->tick & 3)) & 3); // bucket phase due this tick
    int cy0 = (int)((c->vy - R) / CELL), cy1 = (int)((c->vy + R) / CELL);
    if (cy0 < 0) cy0 = 0;
    if (cy1 > GRID - 1) cy1 = GRID - 1;
    float vx = c->vx, vy = c->vy;
    for (int cy = cy0; cy <= cy1; cy++) {
        float ry0 = cy * CELL, ry1 = ry0 + CELL;
        float dy = vy < ry0 ? ry0 - vy : vy > ry1 ? vy - ry1 : 0;
        if (dy > R) continue;
        float dx = sqrtf(R2 - dy * dy);
        int cx0 = (int)((vx - dx) / CELL), cx1 = (int)((vx + dx) / CELL);
        if (cx0 < 0) cx0 = 0;
        if (cx1 > GRID - 1) cx1 = GRID - 1;
        float dy_far = vy - ry0 > ry1 - vy ? vy - ry0 : ry1 - vy;
        float dxlim = dy_far < R ? sqrtf(R2 - dy_far * dy_far) : -1.0f;
        for (int cx = cx0; cx <= cx1; cx++) {
            uint32_t b = g_start[((uint32_t)cy * GRID + cx) * 4 + ph];
            uint32_t e = g_start[((uint32_t)cy * GRID + cx) * 4 + ph + 1];
            if (b == e) continue;
            int whole = dxlim >= 0 && cx * CELL >= vx - dxlim && (cx + 1) * CELL <= vx + dxlim;
            scan_range(c, b, e, !whole, vx, vy, lim2);
        }
    }
}


static void build_viewer(fan_w_t *w, sim_t *s, uint16_t v, uint32_t tick, const int *fds) {
    (void)fds; // sends go through TxBlocks now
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
    scan_ctx_t c = {w, s, v, vx, vy, tick, 0, 0, 0, 0, is_full, 0, 0, 0, 0, 0, 0};
    uint32_t nleave = 0;
    if (vis_prev4_mode()) {
        // Stateless prev4: near records every tick; due far records and
        // LEAVEs (phase by target id) from a 190u scan; departed targets
        // LEAVE at their first due tick within 4 of death.
        c.prev4 = 1;
        c.p4far = 0; c.scan_r = NEAR;
        scan_circle(&c);
        c.p4far = 1;
        scan_circle_phase(&c);
        for (uint32_t di = 0; di < g_died_n; di++) {
            uint16_t q = g_died_slots[di];
            if (q == v) continue;
            uint32_t dt = s->died_tick[q], did = s->died_id[q];
            if (!did || tick < dt || tick >= dt + 4) continue;
            if (((tick + did) & 3) != 0) continue;
            float dy = s->died_y[q] - vy;
            if (dy > 190.0f || dy < -190.0f) continue;
            float dx = s->died_x[q] - vx;
            if (dx > 190.0f || dx < -190.0f) continue;
            if (pair_was(s, v, q, did, tick, (int64_t)dt - 1))
                PUSH(w->leaves, w->leaves_cap, c.nleave, did);
        }
        nleave = c.nleave;
    } else if (is_full) {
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
        // Viewer-stagger: far only on full (every 4th per viewer, 5Hz).
        // Leaves/gone/reuse detected on next full (retain), within 4 ticks.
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
    // 8. emit datagrams in BUILD order (reliable, STATE, TICK_END last — the
    // client closes the tick at TICK_END, so sorting by size would turn
    // records into misses) into this port's TxBlock; tx.c splits snapshots
    // over TX_GSO_PARTS datagrams into several GSO messages (one UDP message
    // can never exceed 64 KB). Chunking is send-side only, seg indices stay global.
    size_t content = 0;
    for (int i = 0; i < nd; i++) content += segs[i].len;
    w->content += content;
    uint32_t ack = atomic_load_explicit(&sess->recv_next, memory_order_relaxed);
    int port = sess->port;
    tx_seg_t *tsegs = tx_reserve(port, nd, (int)content);
    uint8_t *base = tsegs[0].bytes;
    size_t off = 0;
    for (int i = 0; i < nd; i++) {
        uint8_t *dst = base + off;
        tsegs[i].bytes = dst;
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
            { // recs are grid indices: copy contiguous g_rec spans
                uint16_t kk = 0;
                while (kk < m) {
                    uint32_t start = w->recs[r0 + kk];
                    uint32_t run = 1;
                    while (kk + run < m && w->recs[r0 + kk + run] == start + run) run++;
                    memcpy(dst + rp, g_rec + (size_t)start * 13, (size_t)run * 13);
                    rp += (size_t)run * 13;
                    kk = (uint16_t)(kk + run);
                }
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
        data_hdr(dst, sess->id, ack, tick, rel_next_out, (uint8_t)i, (uint8_t)nd);
        wr16le(dst + 19, segs[i].nrel);
        tsegs[i].size = segs[i].len;
        off += segs[i].len;
    }
    struct sockaddr_in *a4 = (struct sockaddr_in *)&sess->addr;
    uint64_t peer = ((uint64_t)a4->sin_addr.s_addr << 16) | a4->sin_port;
    tx_commit(port, peer, tsegs, nd);
    w->bytes += off;
    w->dgrams += (uint64_t)nd;
    w->viewers++;
    if (tv0) { uint64_t tv2 = now_ns(); w->t_scan += tv1 - tv0; w->t_pack += tvA - tv1; w->t_pack2 += tv2 - tvA; }
}

void fan_shard(fan_w_t *w, sim_t *s, uint32_t tick, int shard, int nshards, const int *fds) {
    (void)fds; // sends go through TxBlocks (tx_init fds), flushed below
    static int steal = -1;
    if (steal < 0) {
        const char *e = getenv("FAN_STEAL");
        steal = (e && e[0] != '0') ? 1 : 0;
    }
    if (steal) {
        // Work-stealing pack: claim viewer chunks atomically (any port);
        // per-port block locking lives in tx_reserve/tx_commit. Eliminates
        // the slowest-port-shard straggler at B2. In inline mode (no sender
        // threads) workers also drain the flush queue (tx_drain_one).
        for (;;) {
            uint32_t base = atomic_fetch_add_explicit(&g_next_slot, 32, memory_order_relaxed);
            if (base >= s->n) break;
            uint32_t end = base + 32 < s->n ? base + 32 : s->n;
            for (uint32_t v = base; v < end; v++) {
                if (!s->alive[v] || !s->sess[v]) continue;
                build_viewer(w, s, (uint16_t)v, tick, fds);
            }
            while (tx_drain_one()) { }
        }
        for (int p = 0; p < 16; p++) tx_flush_port(p);
        atomic_fetch_add_explicit(&g_workers_done, 1, memory_order_release);
        while (tx_flush_pending() ||
               atomic_load_explicit(&g_workers_done, memory_order_acquire) < nshards) {
            if (!tx_drain_one()) sched_yield();
        }
        return;
    }
    // Port sharding: each port is packed by exactly one worker per tick, so a
    // port's TxBlock needs no locking. Ports are bot-random, so full/partial
    // phases stay balanced across workers (like contiguous slot ranges did).
    uint32_t mine = 0;
    for (uint32_t v = 0; v < s->n; v++) {
        if (!s->alive[v]) continue;
        session_t *se = s->sess[v];
        if (!se || (se->port % (uint32_t)nshards) != (uint32_t)shard) continue;
        build_viewer(w, s, (uint16_t)v, tick, fds);
        if (tx_inline_flush() && ((++mine) & 63) == 0)
            while (tx_drain_one()) { }
    }
    for (int p = 0; p < 16; p++)
        if ((p % nshards) == shard) tx_flush_port(p);
    if (tx_inline_flush()) {
        atomic_fetch_add_explicit(&g_workers_done, 1, memory_order_release);
        while (tx_flush_pending() ||
               atomic_load_explicit(&g_workers_done, memory_order_acquire) < nshards) {
            if (!tx_drain_one()) sched_yield();
        }
    }
}
