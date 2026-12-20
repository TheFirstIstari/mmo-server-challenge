// Simulation core.
#include "sim.h"
#include "terrain.h"
#include "util.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static const uint64_t R_[6] = {1, 5, 25, 100, 1000, 10000};
static const uint32_t C_[6] = {600, 850, 950, 990, 999, 1000};

void sim_init(sim_t *s, uint64_t seed, uint64_t rng_seed) {
    memset(s, 0, sizeof *s);
    s->seed = seed;
    s->rng.s = rng_seed;
    s->hrng.s = seed;
    s->hk = (uint64_t)-1;
    s->next_id = 1;
    s->hist = calloc((size_t)5 * MAX_PLAYERS, sizeof(histent_t));
    s->occ = calloc(10000, sizeof(uint16_t));
    if (!s->hist || !s->occ) die("sim hist oom\n");
}
void sim_free(sim_t *s) {
    for (uint32_t i = 0; i < (uint32_t)s->cap * 4; i++) free(s->vis[i]);
    free(s->alive); free(s->ids); free(s->xs); free(s->ys);
    free(s->dxs); free(s->dys); free(s->move_seq); free(s->flags);
    free(s->layers); free(s->unlocked); free(s->use_last); free(s->use_total); free(s->names);
    free(s->nlen); free(s->hot);
    free(s->joined); free(s->died_tick); free(s->died_id);
    free(s->died_x); free(s->died_y);
    free(s->hist); free(s->occ);
    free(s->sess); free(s->vis); free(s->vis_n); free(s->vis_cap);
    free(s->free);
    memset(s, 0, sizeof *s);
}
static int sim_grow(sim_t *s) {
    uint32_t ncap = s->cap ? (uint32_t)s->cap * 2 : 256;
    if (ncap > MAX_PLAYERS) ncap = MAX_PLAYERS;
    uint16_t cap = (uint16_t)ncap;
#define G(f, t) do { t *p = realloc(s->f, (size_t)cap * sizeof *p); \
    if (!p) { return 0; } s->f = p; } while (0)
    G(alive, uint8_t); G(ids, uint32_t);
    G(xs, float); G(ys, float); G(dxs, float); G(dys, float);
    G(move_seq, uint32_t); G(flags, uint8_t); G(layers, uint8_t); G(unlocked, uint8_t);
    G(use_last, int32_t); G(use_total, uint64_t);
    { char *p = realloc(s->names, (size_t)cap * 17); if (!p) { return 0; } s->names = p; }
    G(nlen, uint8_t); G(hot, phot_t);
    G(joined, uint32_t); G(died_tick, uint32_t); G(died_id, uint32_t);
    G(died_x, float); G(died_y, float);
    G(sess, session_t *);
    { visent_t **p = realloc(s->vis, (size_t)cap * 4 * sizeof *p); if (!p) { return 0; } s->vis = p; }
    { uint16_t *p = realloc(s->vis_n, (size_t)cap * 4 * sizeof *p); if (!p) { return 0; } s->vis_n = p; }
    { uint16_t *p = realloc(s->vis_cap, (size_t)cap * 4 * sizeof *p); if (!p) { return 0; } s->vis_cap = p; }
#undef G
    memset(s->alive + s->cap, 0, cap - s->cap);
    memset(s->joined + s->cap, 0, ((size_t)cap - s->cap) * sizeof(uint32_t));
    memset(s->died_tick + s->cap, 0xFF, ((size_t)cap - s->cap) * sizeof(uint32_t));
    memset(s->died_id + s->cap, 0, ((size_t)cap - s->cap) * sizeof(uint32_t));
    memset(s->vis + (size_t)s->cap * 4, 0, ((size_t)cap - s->cap) * 4 * sizeof(visent_t *));
    memset(s->hot + s->cap, 0, (size_t)(cap - s->cap) * sizeof(phot_t)); // id 0 = dead
    s->cap = cap;
    return 1;
}
uint16_t sim_add(sim_t *s, session_t *sess, const char *name, float *x, float *y,
                 uint32_t *id) {
    uint16_t slot;
    if (s->nfree) {
        slot = s->free[--s->nfree];
    } else {
        if (s->n == s->cap && !sim_grow(s)) return SLOT_NONE;
        if (s->n == MAX_PLAYERS) return SLOT_NONE;
        slot = s->n++;
    }
    uint32_t nid = s->next_id++;
    if (nid == 0) nid = s->next_id++; // ids non-zero
    s->alive[slot] = 1;
    s->ids[slot] = nid;
    float sx = 0, sy = 0;
    { // Spawn rule: best of 8 layer-0 candidates by quietest 300u box, away
      // from the hotspot (SPAWN=uniform restores plain random for A/B).
        static int spread = -1;
        if (spread < 0) {
            const char *e = getenv("SPAWN");
            spread = !(e && !strcmp(e, "uniform"));
        }
        float bsx = 0, bsy = 0;
        uint32_t best = UINT32_MAX;
        int ncand = spread ? 8 : 1;
        for (int cnd = 0; cnd < ncand; cnd++) {
            float cx = (float)(rng_f64(&s->rng) * 10000.0);
            float cy = (float)(rng_f64(&s->rng) * 10000.0);
            if (terrain_loaded()) { // spawns must allow layer 0 (bots check every WELCOME)
                for (int t = 0; t < 100 && !(terrain_cell_f32(cx, cy) & 1); t++) {
                    cx = (float)(rng_f64(&s->rng) * 10000.0);
                    cy = (float)(rng_f64(&s->rng) * 10000.0);
                }
                if (!(terrain_cell_f32(cx, cy) & 1)) continue;
            }
            uint32_t score = 0;
            if (spread) {
                // quietest 300u box via the coarse occupancy grid (rebuilt
                // per tick in sim_refresh_hot; O(1) per candidate)
                int gx = (int)(cx / 100.0f), gy = (int)(cy / 100.0f);
                for (int yy = gy - 1; yy <= gy + 1; yy++) {
                    if (yy < 0 || yy > 99) continue;
                    for (int xx = gx - 1; xx <= gx + 1; xx++) {
                        if (xx < 0 || xx > 99) continue;
                        score += s->occ[yy * 100 + xx];
                    }
                }
                float hx = (float)s->hx - cx, hy = (float)s->hy - cy;
                if (hx * hx + hy * hy < 160000.0f) score += 1000000u; // <400u from hotspot
            }
            if (score < best) { best = score; bsx = cx; bsy = cy; }
        }
        if (best != UINT32_MAX) { sx = bsx; sy = bsy; }
    }
    s->xs[slot] = sx; s->ys[slot] = sy;
    s->dxs[slot] = s->dys[slot] = 0;
    s->move_seq[slot] = 0;
    s->flags[slot] = 0;
    s->layers[slot] = 0;
    s->unlocked[slot] = terrain_free();
    s->use_last[slot] = -1000000;
    s->use_total[slot] = 0;
    if (name && name[0])
        memcpy(s->names + (size_t)slot * 17, name, strlen(name) + 1);
    else
        snprintf(s->names + (size_t)slot * 17, 17, "Player%u", nid);
    s->nlen[slot] = (uint8_t)strlen(s->names + (size_t)slot * 17);
    s->sess[slot] = sess;
    for (int p = 0; p < 4; p++) // lazy lists (vis_add grows on demand)
        s->vis_n[VISP(slot, p)] = s->vis_cap[VISP(slot, p)] = 0;
    sess->slot = slot;
    s->join_ctr++;
    *x = s->xs[slot]; *y = s->ys[slot]; *id = nid;
    return slot;
}
void sim_remove(sim_t *s, uint16_t slot, uint32_t tick) {
    if (!s->alive[slot]) return;
    s->died_tick[slot] = tick;
    s->died_id[slot] = s->ids[slot];
    s->died_x[slot] = s->xs[slot];
    s->died_y[slot] = s->ys[slot];
    s->alive[slot] = 0;
    s->hot[slot].id = 0; // recheck reads hot only: id 0 = dead
    for (int p = 0; p < 4; p++) {
        free(s->vis[VISP(slot, p)]);
        s->vis[VISP(slot, p)] = NULL; s->vis_n[VISP(slot, p)] = s->vis_cap[VISP(slot, p)] = 0;
    }
    if (s->sess[slot]) s->sess[slot]->slot = SLOT_NONE;
    s->sess[slot] = NULL;
    if (s->nfree == s->freecap) {
        uint16_t cap = s->freecap ? s->freecap * 2 : 256;
        uint16_t *p = realloc(s->free, (size_t)cap * sizeof *p);
        if (!p) return; // leak slot; tick continues (OOM path)
        s->free = p; s->freecap = cap;
    }
    s->free[s->nfree++] = slot;
}
void sim_move(sim_t *s, uint16_t slot, uint32_t seq, float dx, float dy) {
    s->dxs[slot] = dx; s->dys[slot] = dy;
    s->move_seq[slot] = seq;
}
int sim_use(sim_t *s, uint16_t slot, uint32_t tick, uint16_t *outcome,
            uint64_t *balance) {
    if ((int32_t)(tick - (uint32_t)s->use_last[slot]) < USE_COOLDOWN) return 0;
    s->use_last[slot] = (int32_t)tick;
    uint32_t r = rng_below(&s->rng, 1000);
    uint16_t i = 0;
    while (r >= C_[i]) i++;
    s->use_total[slot] += R_[i];
    *outcome = i;
    *balance = s->use_total[slot];
    return 1;
}
void sim_step(sim_t *s) {
    for (uint32_t i = 0; i < s->n; i++) {
        if (!s->alive[i]) continue;
        float dx = s->dxs[i], dy = s->dys[i];
        if (dx == 0 && dy == 0) continue;
        float len = sqrtf(dx * dx + dy * dy);
        if (!isfinite(len) || !(len > 1e-6f)) { // stop: tiny or non-finite
            s->dxs[i] = s->dys[i] = 0;
            continue;
        }
        terrain_step(s->xs[i], s->ys[i], dx / len, dy / len, s->layers[i], &s->xs[i], &s->ys[i]);
    }
}
void sim_refresh_hot(sim_t *s) {
    memset(s->occ, 0, 10000 * sizeof(uint16_t));
    for (uint32_t i = 0; i < s->n; i++) {
        if (!s->alive[i]) continue;
        s->hot[i].id = s->ids[i];
        s->hot[i].x = s->xs[i];
        s->hot[i].y = s->ys[i];
        s->hot[i].flags = s->flags[i];
        int gx = (int)(s->xs[i] / 100.0f), gy = (int)(s->ys[i] / 100.0f);
        if ((unsigned)gx > 99) gx = gx < 0 ? 0 : 99;
        if ((unsigned)gy > 99) gy = gy < 0 ? 0 : 99;
        s->occ[gy * 100 + gx]++;
    }
}
void sim_refresh_hist(sim_t *s, uint32_t tick) {
    size_t base = (size_t)(tick % 5) * MAX_PLAYERS;
    for (uint32_t i = 0; i < s->n; i++) {
        if (!s->alive[i]) continue;
        s->hist[base + i].x = s->xs[i];
        s->hist[base + i].y = s->ys[i];
        s->hist[base + i].id = s->ids[i];
    }
}
// splitmix draw + reflection, f64 exactly per spec (+ terrain redraw/snap)
static double hdraw(rng_t *r) { return rng_f64(r); }
static double reflect(double c) {
    double t = fmod(c - 500.0, 18000.0);
    if (t < 0) t += 18000.0;
    if (t > 9000.0) t = 18000.0 - t;
    return 500.0 + t;
}
static void hotspot_advance(sim_t *s, uint64_t k) {
    if (s->hk == (uint64_t)-1) {
        double u = hdraw(&s->hrng), v = hdraw(&s->hrng);
        s->hx = 500.0 + 9000.0 * u;
        s->hy = 500.0 + 9000.0 * v;
        if (terrain_loaded()) {
            for (int t = 0; t < 999 && !terrain_hot_ok(s->hx, s->hy); t++) {
                u = hdraw(&s->hrng); v = hdraw(&s->hrng);
                s->hx = 500.0 + 9000.0 * u;
                s->hy = 500.0 + 9000.0 * v;
            }
            if (!terrain_hot_ok(s->hx, s->hy))
                terrain_snap_hotspot(s->hx, s->hy, &s->hx, &s->hy);
        }
        s->hk = 0;
    }
    while (s->hk < k) {
        double x0 = s->hx, y0 = s->hy;
        double a = 2.0 * 3.141592653589793 * hdraw(&s->hrng);
        s->hx = reflect(x0 + cos(a) * 3000.0);
        s->hy = reflect(y0 + sin(a) * 3000.0);
        if (terrain_loaded()) {
            for (int t = 0; t < 999 && !terrain_hot_ok(s->hx, s->hy); t++) {
                a = 2.0 * 3.141592653589793 * hdraw(&s->hrng);
                s->hx = reflect(x0 + cos(a) * 3000.0);
                s->hy = reflect(y0 + sin(a) * 3000.0);
            }
            if (!terrain_hot_ok(s->hx, s->hy))
                terrain_snap_hotspot(s->hx, s->hy, &s->hx, &s->hy);
        }
        s->hk++;
    }
}
void sim_hotspot(sim_t *s, uint32_t tick, float *x, float *y) {
    hotspot_advance(s, tick / HOTSPOT_EVERY);
    *x = (float)s->hx; *y = (float)s->hy;
}
void sim_hotspot_d(sim_t *s, uint32_t tick, double *x, double *y) {
    hotspot_advance(s, tick / HOTSPOT_EVERY);
    *x = s->hx; *y = s->hy;
}
