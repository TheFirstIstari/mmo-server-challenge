// Game tests: crews, ore, harvest, siphon, stake, sonar, atlas, feed, flags.
#include "game.h"
#include "util.h"

static int fails = 0;
#define CHECK(cond, ...) do { \
    if (!(cond)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); \
        printf(__VA_ARGS__); printf("\n"); fails++; } \
} while (0)

static session_t sess[8];
static sim_t g;
static uint16_t P[8];

static void setup(int n) {
    game_init();
    sim_init(&g, 42, 7);
    for (int i = 0; i < n; i++) {
        memset(&sess[i], 0, sizeof sess[i]);
        sess[i].send_next = 1;
        atomic_init(&sess[i].recv_next, 1);
        atomic_init(&sess[i].dead, false);
        atomic_init(&sess[i].kill_req, false);
        sess[i].slot = SLOT_NONE;
        buf_init(&sess[i].stage);
        float x, y; uint32_t id;
        char nm[16];
        snprintf(nm, sizeof nm, "p%d", i);
        P[i] = sim_add(&g, &sess[i], nm, &x, &y, &id);
        game_on_join(&g, P[i], 0);
        sess[i].stage.len = 0; // drop join frames
    }
}
static void teardown(int n) {
    for (int i = 0; i < n; i++) buf_free(&sess[i].stage);
    sim_free(&g);
}
// count frames with op in stage; also enforces REL_MAX invariant
static int stage_ops(session_t *s, uint8_t op) {
    int n = 0;
    size_t p = 0;
    uint8_t *b = s->stage.p;
    while (p + 2 <= s->stage.len) {
        size_t fl = rd16le(b + p);
        if (fl > REL_MAX) CHECK(0, "frame %zu over REL_MAX", fl);
        if (b[p + 2] == op) n++;
        p += 2 + fl;
    }
    return n;
}
static void mkvis(uint16_t v, uint16_t q) { // white-box: q visible to v
    size_t li = VISP(v, vis_phase(g.ids[q]));
    if (g.vis_n[li] == g.vis_cap[li]) {
        uint32_t nc = g.vis_cap[li] ? (uint32_t)g.vis_cap[li] * 2 : 16;
        g.vis[li] = realloc(g.vis[li], (size_t)nc * sizeof *g.vis[li]);
        g.vis_cap[li] = (uint16_t)nc;
    }
    g.vis[li][g.vis_n[li]].slot = q;
    g.vis[li][g.vis_n[li]].id = g.ids[q];
    g.vis_n[li]++;
}

int main(void) {
    // crews round-robin + G_CREW RLE covers the map
    setup(4);
    for (int i = 0; i < 4; i++)
        CHECK((g.flags[P[i]] & 3) == i, "crew %d", i);
    {
        session_t s;
        memset(&s, 0, sizeof s);
        buf_init(&s.stage);
        float x, y; uint32_t id;
        uint16_t p = sim_add(&g, &s, "rle", &x, &y, &id);
        game_on_join(&g, p, 0);
        size_t q = 0, cells = 0;
        int frames = 0;
        while (q + 2 <= s.stage.len) {
            size_t fl = rd16le(s.stage.p + q);
            CHECK(fl <= REL_MAX, "crew frame %zu", fl);
            CHECK(s.stage.p[q + 2] == G_CREW, "crew op");
            rd_t r = {s.stage.p + q + 3, fl - 1, 0};
            uint8_t team; uint16_t runs;
            rd_u8(&r, &team); rd_u16(&r, &runs);
            CHECK(team == 4 % 4, "crew team");
            for (int i = 0; i < runs; i++) {
                uint8_t t; uint16_t c;
                rd_u8(&r, &t); rd_u16(&r, &c);
                cells += c;
            }
            frames++;
            q += 2 + fl;
        }
        CHECK(cells == 4096 && frames >= 1, "rle cells=%zu f=%d", cells, frames);
        sim_remove(&g, p, 0);
        buf_free(&s.stage);
    }
    // ore determinism + harvest + ring cooldown
    {
        uint32_t v1, v2;
        int r1 = ore_at(100, 100, 0, &v1), r2 = ore_at(100, 100, 0, &v2);
        CHECK(r1 == r2 && (!r1 || v1 == v2), "ore det");
        int any_node = 0, any_barren = 0;
        for (int i = 0; i < 100; i++) {
            uint32_t v;
            if (ore_at((float)(i * 50), 0, 0, &v)) any_node = 1;
            else any_barren = 1;
        }
        CHECK(any_node && any_barren, "ore mix");
        // find a node cell, stand on it
        float nx = 0;
        uint32_t nv = 0;
        for (int i = 0; i < 200 && !nv; i++)
            if (ore_at((float)(i * 50 + 25), 25, 0, &nv)) nx = (float)(i * 50 + 25);
        CHECK(nv > 0, "node found");
        g.xs[P[0]] = nx; g.ys[P[0]] = 25;
        uint16_t o; uint64_t b;
        CHECK(sim_use(&g, P[0], 0, &o, &b) == 1, "use ok");
        game_on_harvest(&g, P[0], 0, 7, o);
        CHECK(game_ore(P[0]) == nv, "harvest %llu vs %u", (unsigned long long)game_ore(P[0]), nv);
        CHECK(stage_ops(&sess[0], G_HARVEST) == 1, "harvest frame");
        game_on_harvest(&g, P[0], 1, 8, 0); // same cell+epoch: dup
        CHECK(game_ore(P[0]) == nv, "ring dup");
        game_on_harvest(&g, P[0], 120, 9, 0); // new epoch: credit
        CHECK(game_ore(P[0]) > nv, "new epoch");
    }
    // motherlode x3 (node cell inside the vent radius)
    {
        float hx, hy;
        sim_hotspot(&g, 0, &hx, &hy);
        float nx = -1;
        uint32_t nv = 0;
        for (int ix = -3; ix <= 3 && !nv; ix++)
            for (int iy = -3; iy <= 3 && !nv; iy++) {
                float x = hx + ix * 50, y = hy + iy * 50;
                float dx = x - hx, dy = y - hy;
                if (dx * dx + dy * dy > 200 * 200) continue;
                if (ore_at(x, y, 0, &nv)) nx = x;
            }
        CHECK(nv > 0, "vent node");
        if (nv > 0) {
            g.xs[P[1]] = nx; g.ys[P[1]] = hy;
            // hy may not be node row; re-scan exact cell: use ore value at pos
            uint32_t base = 0;
            if (!ore_at(nx, hy, 0, &base)) { // nudge to the found cell row
                for (int iy = -3; iy <= 3 && !base; iy++)
                    if (ore_at(nx, hy + iy * 50, 0, &base)) g.ys[P[1]] = hy + iy * 50;
            }
            uint64_t before = game_ore(P[1]);
            game_on_harvest(&g, P[1], 0, 10, 0);
            uint32_t got = (uint32_t)(game_ore(P[1]) - before);
            CHECK(got == base * 3, "motherlode %u vs %u", got, base * 3);
        }
    }
    // siphon: steal, HP, cooldown, knockout, guards
    teardown(4);
    setup(4);
    g.xs[P[0]] = 5000; g.ys[P[0]] = 5000;   // crew 0 attacker
    g.xs[P[1]] = 5020; g.ys[P[1]] = 5020;   // crew 1 victim (d=28)
    mkvis(P[0], P[1]);
    // fund victim: harvest across epochs on its node
    {
        float nx = 0; uint32_t nv = 0;
        for (int i = 0; i < 200 && !nv; i++)
            if (ore_at((float)(i * 50 + 25), 25, (uint32_t)(i * 0), &nv)) nx = (float)(i * 50 + 25);
        g.xs[P[1]] = nx; g.ys[P[1]] = 25;
        // NOTE: victim moved off the 5020 spot; move back after funding
        for (int e = 0; e < 3; e++)
            game_on_harvest(&g, P[1], (uint32_t)(e * 120), 20 + e, 0);
        CHECK(game_ore(P[1]) >= 30, "funded %llu", (unsigned long long)game_ore(P[1]));
        g.xs[P[1]] = 5020; g.ys[P[1]] = 5020;
    }
    {
        uint64_t vb = game_ore(P[1]);
        game_on_ext(&g, P[0], 500, C_SIPHON, NULL, 0);
        uint32_t stolen = (uint32_t)(vb / 10);
        CHECK(game_ore(P[1]) == vb - stolen && game_ore(P[0]) == stolen, "steal");
        CHECK(stage_ops(&sess[0], G_SIPHON) == 1 && stage_ops(&sess[1], G_SIPHON) == 1, "siphon frames");
        size_t l0 = sess[0].stage.len, l1 = sess[1].stage.len;
        game_on_ext(&g, P[0], 501, C_SIPHON, NULL, 0); // victim cooldown
        CHECK(sess[0].stage.len == l0 && sess[1].stage.len == l1, "grab cd");
        game_on_ext(&g, P[0], 700, C_SIPHON, NULL, 0); // hp 2->1
        game_on_ext(&g, P[0], 900, C_SIPHON, NULL, 0); // hp 1->0 knockout
        game_tick(&g, 900);
        CHECK(g.flags[P[1]] & FL_STUN, "stun bit");
        CHECK((g.flags[P[1]] >> 2 & 3) == 3, "hp restored");
        // same crew: no-op (P[2] is crew 2... use fresh same-crew pair)
        g.xs[P[2]] = 5005; g.ys[P[2]] = 5005;
        mkvis(P[2], P[0]);
        // P[2] crew 2 vs P[0] crew 0: different crews, would work; instead far test:
        g.xs[P[3]] = 9000; g.ys[P[3]] = 9000;
        mkvis(P[3], P[0]); // stale vis entry, actually far
        size_t l3 = sess[3].stage.len;
        game_on_ext(&g, P[3], 1000, C_SIPHON, NULL, 0);
        CHECK(sess[3].stage.len == l3, "far no-op");
    }
    // stake: claim, cost, broadcast, idempotent confirm
    {
        // fund attacker richly
        for (int e = 0; e < 8; e++)
            game_on_harvest(&g, P[0], 2000 + (uint32_t)(e * 120), 40 + e, 0);
        g.xs[P[0]] = 5000; g.ys[P[0]] = 5000;
        mkvis(P[0], P[1]);
        // P[1] crew 1 at 5020: same stake cell as P[0]? force same cell:
        g.xs[P[1]] = 5010; g.ys[P[1]] = 5010;
        uint64_t before = game_ore(P[0]);
        CHECK(before >= 100, "stake funds %llu", (unsigned long long)before);
        size_t lb = sess[1].stage.len;
        game_on_ext(&g, P[0], 3000, C_STAKE, NULL, 0);
        CHECK(game_ore(P[0]) == before - 100, "stake cost");
        CHECK(stage_ops(&sess[0], G_STAKE) >= 1, "stake confirm");
        CHECK(sess[1].stage.len > lb, "stake broadcast");
        size_t lb2 = sess[1].stage.len;
        game_on_ext(&g, P[0], 3001, C_STAKE, NULL, 0); // re-stake: confirm only
        CHECK(sess[1].stage.len == lb2, "no rebroadcast");
    }
    // sonar: delivery, rate, validation
    {
        uint8_t msg[4] = {2, 'h', 'i', 0};
        msg[0] = 2;
        size_t lb = sess[1].stage.len;
        game_on_ext(&g, P[0], 4000, C_SONAR, msg, 3);
        CHECK(sess[1].stage.len > lb && stage_ops(&sess[1], G_SONAR) >= 1, "sonar");
        lb = sess[1].stage.len;
        game_on_ext(&g, P[0], 4001, C_SONAR, msg, 3); // rate
        CHECK(sess[1].stage.len == lb, "sonar rate");
        uint8_t bad[3] = {1, 0x07, 0};
        game_on_ext(&g, P[0], 4100, C_SONAR, bad, 2); // control char
        CHECK(sess[1].stage.len == lb, "sonar validation");
    }
    // atlas ordering + mythic feed throttle
    {
        game_on_ext(&g, P[0], 5000, C_ATLAS, NULL, 0);
        CHECK(stage_ops(&sess[0], G_ATLAS) == 1, "atlas frame");
        game_on_ext(&g, P[0], 5005, C_ATLAS, NULL, 0); // throttled
        CHECK(stage_ops(&sess[0], G_ATLAS) == 1, "atlas rate");
        game_on_ext(&g, P[0], 5021, C_ATLAS, NULL, 0); // cooldown over
        CHECK(stage_ops(&sess[0], G_ATLAS) == 2, "atlas again");
        // richest first: parse
        uint8_t *b = sess[0].stage.p;
        size_t p = 0;
        uint32_t first = 0;
        while (p + 2 <= sess[0].stage.len) {
            size_t fl = rd16le(b + p);
            if (b[p + 2] == G_ATLAS) {
                rd_t r = {b + p + 3, fl - 1, 0};
                uint8_t n; rd_u8(&r, &n);
                uint32_t id; uint64_t o; const uint8_t *t; size_t m;
                rd_u32(&r, &id); rd_u64(&r, &o); rd_str(&r, &t, &m);
                first = id;
            }
            p += 2 + fl;
        }
        uint32_t richest = 0;
        uint64_t most = 0;
        for (int i = 0; i < 4; i++)
            if (game_ore(P[i]) > most) { most = game_ore(P[i]); richest = g.ids[P[i]]; }
        CHECK(first == richest, "atlas order");
        size_t lens[4];
        for (int i = 0; i < 4; i++) lens[i] = sess[i].stage.len;
        game_on_harvest(&g, P[0], 6000, 99, 5); // mythic
        for (int i = 0; i < 4; i++)
            CHECK(sess[i].stage.len > lens[i], "mythic feed %d", i);
        for (int i = 0; i < 4; i++) lens[i] = sess[i].stage.len;
        game_on_harvest(&g, P[1], 6050, 100, 5); // throttled
        for (int i = 0; i < 4; i++)
            CHECK(stage_ops(&sess[i], G_FEED) == (i == 0 ? 1 : 1), "feed count %d", i);
    }
    // global frame-size invariant over all stages
    for (int i = 0; i < 8; i++) stage_ops(&sess[i], 0xFF);
    teardown(8);
    if (!fails) printf("test_game: all ok\n");
    return fails != 0;
}
