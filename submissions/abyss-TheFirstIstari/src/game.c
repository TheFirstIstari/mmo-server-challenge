// ABYSS game systems. Tick-thread only; static per-slot state, zero allocs.
#include "game.h"
#include "util.h"

#define ORE_CELL 50u
#define ORE_EPOCH_TICKS 120u // 6 s
#define STAKE_CELLS 64u
#define STAKE_COST 100u
#define GRAB_CD 100u   // 5 s victim cooldown
#define STUN_TICKS 100u
#define HP_REGEN 600u // 30 s
#define CHAT_CD 40u   // 2 s
#define FEED_CD 100u  // 5 s global throttle
#define ATLAS_CD 20u  // 1 s (O(n) scan: unthrottled spam stalls the tick)

static uint64_t g_ore[MAX_PLAYERS];
static uint8_t g_hp[MAX_PLAYERS];
static uint8_t g_tier[MAX_PLAYERS]; // cached ore/500 clamp 7 (sync on mutate)
static uint32_t g_stun[MAX_PLAYERS];    // stunned while tick < this
static uint32_t g_grabbed[MAX_PLAYERS]; // last victim tick
static uint32_t g_hp_tick[MAX_PLAYERS]; // last HP change tick
static uint64_t g_mined[MAX_PLAYERS][8]; // recent (cell,epoch) keys
static uint8_t g_mined_i[MAX_PLAYERS];
static uint32_t g_chat[MAX_PLAYERS];
static uint32_t g_atlas[MAX_PLAYERS]; // last ATLAS tick (O(n) scan throttle)
static uint8_t g_stake[STAKE_CELLS * STAKE_CELLS]; // crew or 0xFF
static uint8_t g_runs[4096 * 3]; // cached RLE runs (team, count LE)
static uint16_t g_nruns;
static uint64_t g_runs_gen, g_stake_gen;
static uint32_t g_feed_tick;

static void stake_rebuild(void) {
    uint8_t run_t = g_stake[0];
    uint32_t run_n = 1, w = 0;
    for (int i = 1; i <= 64 * 64; i++) {
        int last = (i == 64 * 64);
        uint8_t t = last ? (uint8_t)(run_t ^ 1) : g_stake[i];
        if (!last && t == run_t && run_n < 0xFFFF) { run_n++; continue; }
        g_runs[w++] = run_t;
        g_runs[w++] = (uint8_t)(run_n & 0xFF);
        g_runs[w++] = (uint8_t)(run_n >> 8);
        run_t = t; run_n = 1;
    }
    g_nruns = (uint16_t)(w / 3);
    g_runs_gen = g_stake_gen;
}

void game_init(void) {
    memset(g_ore, 0, sizeof g_ore);
    memset(g_tier, 0, sizeof g_tier);
    memset(g_stun, 0, sizeof g_stun);
    memset(g_grabbed, 0, sizeof g_grabbed);
    memset(g_hp_tick, 0, sizeof g_hp_tick);
    memset(g_mined, 0, sizeof g_mined);
    memset(g_mined_i, 0, sizeof g_mined_i);
    memset(g_chat, 0, sizeof g_chat);
    memset(g_atlas, 0, sizeof g_atlas);
    memset(g_stake, 0xFF, sizeof g_stake);
    g_runs_gen = 0; g_stake_gen = 1; g_nruns = 0; // force rebuild
    for (int i = 0; i < MAX_PLAYERS; i++) g_hp[i] = 3;
    g_feed_tick = 0;
}
uint64_t game_ore(uint16_t slot) { return g_ore[slot]; }
static inline void tier_sync(uint16_t q) {
    uint32_t t = (uint32_t)(g_ore[q] / 500);
    g_tier[q] = (uint8_t)(t > 7 ? 7 : t);
}
int ore_at(float x, float y, uint32_t tick, uint32_t *value) {
    uint32_t cx = (uint32_t)(x / ORE_CELL), cy = (uint32_t)(y / ORE_CELL);
    uint32_t ep = tick / ORE_EPOCH_TICKS;
    uint8_t key[12];
    wr32le(key, cx); wr32le(key + 4, cy); wr32le(key + 8, ep);
    uint32_t h = xxh32(key, sizeof key, 0x0E5);
    if (h % 100 >= 30) return 0;
    *value = 10 + h % 91; // 10..100
    return 1;
}
static uint64_t mine_key(float x, float y, uint32_t tick) {
    uint32_t cx = (uint32_t)(x / ORE_CELL), cy = (uint32_t)(y / ORE_CELL);
    return ((uint64_t)cx << 40) | ((uint64_t)cy << 32) | (tick / ORE_EPOCH_TICKS);
}
static int in_motherlode(sim_t *s, uint16_t slot, uint32_t tick) {
    float hx, hy;
    sim_hotspot(s, tick, &hx, &hy);
    float dx = s->xs[slot] - hx, dy = s->ys[slot] - hy;
    return dx * dx + dy * dy <= HOTSPOT_RADIUS * HOTSPOT_RADIUS;
}
static int stake_cell(float x, float y) {
    int c = (int)(x / (10000.0f / STAKE_CELLS));
    int r = (int)(y / (10000.0f / STAKE_CELLS));
    if (c < 0) { c = 0; } if (c > 63) { c = 63; }
    if (r < 0) { r = 0; } if (r > 63) { r = 63; }
    return r * 64 + c;
}
static uint8_t crew_of(sim_t *s, uint16_t slot) { return s->flags[slot] & 3; }

void game_on_join(sim_t *s, uint16_t slot, uint32_t tick) {
    g_ore[slot] = 0; g_hp[slot] = 3; g_stun[slot] = 0; g_tier[slot] = 0;
    g_grabbed[slot] = 0; g_hp_tick[slot] = 0; g_chat[slot] = 0;
    g_atlas[slot] = tick - ATLAS_CD; // first ATLAS always allowed
    g_mined_i[slot] = 0;
    uint8_t crew = (uint8_t)((s->join_ctr - 1) & 3); // join_ctr already bumped
    s->flags[slot] = (uint8_t)(crew | (3 << 2));
    if (g_runs_gen != g_stake_gen) stake_rebuild();
    // G_CREW frames from cached runs (<=1200 B each: fan-out packs whole
    // frames into <=1300 B messages, so no single frame may exceed REL_MAX).
    buf_t *b = &s->sess[slot]->stage;
    for (uint16_t r = 0; r < g_nruns;) {
        uint16_t m = g_nruns - r > 400 ? 400 : g_nruns - r;
        size_t at = frame_begin(b, G_CREW);
        put_u8(b, crew);
        put_u16(b, m);
        put_bytes(b, g_runs + (size_t)r * 3, (size_t)m * 3);
        frame_end(b, at);
        r += m;
    }
}

void game_on_harvest(sim_t *s, uint16_t slot, uint32_t tick, uint32_t use_seq,
                     uint16_t outcome) {
    uint32_t gained = 0;
    uint32_t v;
    if (ore_at(s->xs[slot], s->ys[slot], tick, &v)) {
        uint64_t key = mine_key(s->xs[slot], s->ys[slot], tick);
        int dup = 0;
        for (int i = 0; i < 8; i++)
            if (g_mined[slot][i] == key) dup = 1;
        if (!dup) {
            g_mined[slot][g_mined_i[slot]++ & 7] = key;
            gained = v;
            if (in_motherlode(s, slot, tick)) gained *= 3;
            if (g_stake[stake_cell(s->xs[slot], s->ys[slot])] == crew_of(s, slot))
                gained *= 2;
            g_ore[slot] += gained; tier_sync(slot);
        }
    }
    buf_t *b = &s->sess[slot]->stage;
    size_t at = frame_begin(b, G_HARVEST);
    put_u32(b, use_seq); put_u32(b, gained); put_u64(b, g_ore[slot]);
    frame_end(b, at);
    if (outcome == 5 && tick - g_feed_tick >= FEED_CD) { // mythic feed, throttled
        g_feed_tick = tick;
        const char *nm = s->names + (size_t)slot * 17;
        for (uint32_t i = 0; i < s->n; i++) {
            if (!s->alive[i]) continue;
            buf_t *tb = &s->sess[i]->stage;
            size_t fa = frame_begin(tb, G_FEED);
            put_u8(tb, G_FEED_MYTHIC); put_u32(tb, s->ids[slot]);
            put_str(tb, nm, strlen(nm));
            frame_end(tb, fa);
        }
    }
}

// Nearest visible opponent within 50u. SLOT_NONE if none actionable.
static uint16_t grab_target(sim_t *s, uint16_t slot, uint32_t tick) {
    if (tick < g_stun[slot]) return SLOT_NONE;
    float vx = s->xs[slot], vy = s->ys[slot];
    uint8_t crew = crew_of(s, slot);
    uint16_t best = SLOT_NONE;
    float best2 = 50.0f * 50.0f;
    for (int p = 0; p < 4; p++) {
        size_t li = VISP(slot, p);
        for (uint32_t i = 0; i < s->vis_n[li]; i++) {
            uint16_t q = s->vis[li][i].slot;
            if (!s->alive[q] || s->ids[q] != s->vis[li][i].id) continue;
            if (crew_of(s, q) == crew) continue;
            if (tick - g_grabbed[q] < GRAB_CD) continue;
            float dx = s->xs[q] - vx, dy = s->ys[q] - vy;
            float d2 = dx * dx + dy * dy;
            if (d2 <= 50.0f * 50.0f && (best == SLOT_NONE || d2 < best2)) {
                best = q;
                best2 = d2;
            }
        }
    }
    return best;
}

static void send_siphon(sim_t *s, uint16_t to, uint32_t other, uint32_t stolen) {
    buf_t *b = &s->sess[to]->stage;
    size_t at = frame_begin(b, G_SIPHON);
    put_u32(b, other); put_u32(b, stolen); put_u64(b, g_ore[to]);
    frame_end(b, at);
}

void game_on_ext(sim_t *s, uint16_t slot, uint32_t tick, uint8_t op,
                 const uint8_t *pl, size_t n) {
    switch (op) {
    case C_SIPHON: {
        if (n != 0) break;
        uint16_t q = grab_target(s, slot, tick);
        if (q == SLOT_NONE) break;
        uint32_t stolen = (uint32_t)(g_ore[q] / 10);
        g_ore[q] -= stolen; tier_sync(q);
        g_ore[slot] += stolen; tier_sync(slot);
        g_grabbed[q] = tick;
        if (g_hp[q] > 0) g_hp[q]--;
        g_hp_tick[q] = tick;
        if (g_hp[q] == 0) { // knocked out: drop half, 5 s stun, HP restored
            uint32_t drop = (uint32_t)(g_ore[q] / 2);
            g_ore[q] -= drop; tier_sync(q);
            g_ore[slot] += drop; tier_sync(slot);
            stolen += drop;
            g_stun[q] = tick + STUN_TICKS;
            g_hp[q] = 3;
        }
        send_siphon(s, slot, s->ids[q], stolen);
        send_siphon(s, q, s->ids[slot], stolen);
        break;
    }
    case C_STAKE: {
        if (n != 0) break;
        int cell = stake_cell(s->xs[slot], s->ys[slot]);
        uint8_t crew = crew_of(s, slot);
        if (g_stake[cell] != crew && g_ore[slot] >= STAKE_COST) {
            g_ore[slot] -= STAKE_COST; tier_sync(slot);
            g_stake[cell] = crew;
            g_stake_gen++;
            for (int p = 0; p < 4; p++) {
                size_t li = VISP(slot, p);
                for (uint32_t i = 0; i < s->vis_n[li]; i++) {
                    uint16_t q = s->vis[li][i].slot;
                    if (!s->alive[q] || s->ids[q] != s->vis[li][i].id) continue;
                    buf_t *b = &s->sess[q]->stage;
                    size_t at = frame_begin(b, G_STAKE);
                    put_u16(b, (uint16_t)cell); put_u8(b, crew);
                    frame_end(b, at);
                }
            }
        }
        buf_t *b = &s->sess[slot]->stage; // idempotent confirm (current state)
        size_t at = frame_begin(b, G_STAKE);
        put_u16(b, (uint16_t)cell); put_u8(b, g_stake[cell]);
        frame_end(b, at);
        break;
    }
    case C_ATLAS: {
        if (n != 0) break;
        if (tick - g_atlas[slot] < ATLAS_CD) break;
        g_atlas[slot] = tick;
        uint16_t top[10];
        int nt = 0;
        for (uint32_t i = 0; i < s->n; i++) {
            if (!s->alive[i]) continue;
            int at = nt;
            while (at > 0 && g_ore[i] > g_ore[top[at - 1]]) at--;
            if (at < 10) {
                if (nt < 10) nt++;
                for (int j = nt - 1; j > at; j--) top[j] = top[j - 1];
                top[at] = (uint16_t)i;
            }
        }
        buf_t *b = &s->sess[slot]->stage;
        size_t a0 = frame_begin(b, G_ATLAS);
        put_u8(b, (uint8_t)nt);
        for (int i = 0; i < nt; i++) {
            const char *nm = s->names + (size_t)top[i] * 17;
            put_u32(b, s->ids[top[i]]); put_u64(b, g_ore[top[i]]);
            put_str(b, nm, strlen(nm));
        }
        frame_end(b, a0);
        break;
    }
    case C_SONAR: {
        rd_t r = {pl, n, 0};
        const uint8_t *t; size_t m;
        if (!rd_str(&r, &t, &m) || !rd_done(&r) || m == 0 || m > 120) break;
        for (size_t i = 0; i < m; i++)
            if (t[i] < 0x20) return; // no control chars
        if (tick - g_chat[slot] < CHAT_CD) break;
        g_chat[slot] = tick;
        for (int p = 0; p < 4; p++) {
            size_t li = VISP(slot, p);
            for (uint32_t i = 0; i < s->vis_n[li]; i++) {
                uint16_t q = s->vis[li][i].slot;
                if (!s->alive[q] || s->ids[q] != s->vis[li][i].id) continue;
                buf_t *b = &s->sess[q]->stage;
                size_t at = frame_begin(b, G_SONAR);
                put_u32(b, s->ids[slot]);
                put_str(b, (const char *)t, m);
                frame_end(b, at);
            }
        }
        break;
    }
    default:
        break;
    }
}

void game_tick(sim_t *s, uint32_t tick) {
    for (uint32_t i = 0; i < s->n; i++) {
        if (!s->alive[i]) continue;
        if (g_hp[i] < 3 && tick - g_hp_tick[i] >= HP_REGEN && tick >= g_stun[i]) {
            g_hp[i]++;
            g_hp_tick[i] = tick;
        }
        uint32_t tier = g_tier[i];
        s->flags[i] = (uint8_t)((s->flags[i] & 3) | (g_hp[i] << 2) |
                                ((tick < g_stun[i] ? 1 : 0) << 4) | (tier << 5));
    }
}
