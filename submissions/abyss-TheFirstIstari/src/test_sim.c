// Sim tests: movement exactness, USE rules + odds, hotspot vectors, slots.
#include "sim.h"
#include "util.h"
#include <math.h>

static int fails = 0;
#define CHECK(cond, ...) do { \
    if (!(cond)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); \
        printf(__VA_ARGS__); printf("\n"); fails++; } \
} while (0)

static session_t fake;

int main(void) {
    // movement exactness
    {
        sim_t s;
        sim_init(&s, 42, 7);
        float x, y; uint32_t id;
        uint16_t p = sim_add(&s, &fake, "M", &x, &y, &id);
        s.xs[p] = 5000; s.ys[p] = 5000;
        sim_move(&s, p, 1, 1, 0);
        for (int i = 0; i < 20; i++) sim_step(&s);
        CHECK(s.xs[p] == 5100.0f && s.ys[p] == 5000.0f, "east 20 (%f,%f)", s.xs[p], s.ys[p]);
        CHECK(s.move_seq[p] == 1, "seq kept");
        // clamp east edge
        s.xs[p] = 9998;
        for (int i = 0; i < 5; i++) sim_step(&s);
        CHECK(s.xs[p] == 10000.0f, "clamp east %f", s.xs[p]);
        // clamp west/south corner
        sim_move(&s, p, 2, -1, -1);
        s.xs[p] = 2; s.ys[p] = 2;
        for (int i = 0; i < 5; i++) sim_step(&s);
        CHECK(s.xs[p] == 0 && s.ys[p] == 0, "clamp corner");
        // stop: zero, tiny, NaN, inf
        s.xs[p] = 100; s.ys[p] = 100;
        sim_move(&s, p, 3, 0, 0); sim_step(&s);
        CHECK(s.xs[p] == 100 && s.ys[p] == 100, "zero stops");
        sim_move(&s, p, 4, 1e-9f, 0); sim_step(&s);
        CHECK(s.xs[p] == 100 && s.dxs[p] == 0, "tiny stops");
        sim_move(&s, p, 5, 0.0f / 0.0f, 0); sim_step(&s);
        CHECK(s.xs[p] == 100, "nan stops");
        sim_move(&s, p, 6, 1e30f, 0); sim_step(&s);
        CHECK(s.xs[p] == 100, "inf stops");
        // diagonal moves exactly 5
        s.xs[p] = 1000; s.ys[p] = 1000;
        sim_move(&s, p, 7, 3, 4); sim_step(&s);
        double moved = sqrt((s.xs[p] - 1000) * (s.xs[p] - 1000) +
                            (s.ys[p] - 1000) * (s.ys[p] - 1000));
        CHECK(fabs(moved - 5.0) < 1e-4, "diag 5 (%f)", moved);
        sim_free(&s);
    }
    // USE cooldown + ledger exactness
    {
        sim_t s;
        sim_init(&s, 1, 2);
        float x, y; uint32_t id;
        uint16_t p = sim_add(&s, &fake, "U", &x, &y, &id);
        uint16_t o; uint64_t b;
        CHECK(sim_use(&s, p, 0, &o, &b) == 1, "use t0");
        for (uint32_t t = 1; t < 20; t++)
            if (sim_use(&s, p, t, &o, &b) != 0) { CHECK(0, "cooldown t=%u", t); break; }
        CHECK(sim_use(&s, p, 20, &o, &b) == 1, "use t20");
        CHECK(b == s.use_total[p], "ledger");
        sim_free(&s);
    }
    // USE odds within 5 sigma (mirrors the bot test), deterministic seed
    {
        sim_t s;
        sim_init(&s, 9, 1234);
        float x, y; uint32_t id;
        uint16_t p = sim_add(&s, &fake, "O", &x, &y, &id);
        static const double W[6] = {600, 250, 100, 40, 9, 1};
        static const uint64_t R[6] = {1, 5, 25, 100, 1000, 10000};
        long cnt[6] = {0};
        uint64_t expect = 0;
        uint32_t tick = 0;
        uint16_t o; uint64_t b;
        for (int i = 0; i < 200000; i++, tick += 20) {
            CHECK(sim_use(&s, p, tick, &o, &b) == 1, "odds use");
            cnt[o]++;
            expect += R[o];
        }
        CHECK(b == expect && expect == s.use_total[p], "ledger sum");
        for (int i = 0; i < 6; i++) {
            double pr = W[i] / 1000.0, e = 200000 * pr;
            double z = (cnt[i] - e) / sqrt(e * (1 - pr));
            if (fabs(z) > 5.0) CHECK(0, "outcome %d z=%.2f", i, z);
        }
        sim_free(&s);
    }
    // hotspot vectors (independent Python splitmix+f64 reference)
    {
        static const struct { uint64_t seed; double x[4], y[4]; } V[] = {
            {1, {5599.0541765505277, 8549.3991963786611, 5730.8711930164918, 2912.9539223536904},
                {7212.0358153643101, 6668.4695691943271, 7696.0394667016753, 8725.2830023628467}},
            {42, {7174.0839089464098, 6637.8623675712124, 4964.2507909950127, 7879.0114490045707},
                 {1939.193535892281, 4890.8822827904369, 7380.6662675469715, 8090.7157774543375}},
        };
        for (size_t v = 0; v < 2; v++) {
            sim_t s;
            sim_init(&s, V[v].seed, 0);
            for (int k = 0; k < 4; k++) {
                double x, y;
                sim_hotspot_d(&s, (uint32_t)k * 1200, &x, &y);
                if (fabs(x - V[v].x[k]) > 1e-9 || fabs(y - V[v].y[k]) > 1e-9)
                    CHECK(0, "hotspot seed %llu k=%d (%g,%g)", (unsigned long long)V[v].seed, k, x, y);
            }
            // same-tick repeat + mid-period stability
            double x1, y1, x2, y2;
            sim_hotspot_d(&s, 3 * 1200 + 500, &x1, &y1);
            sim_hotspot_d(&s, 3 * 1200 + 1199, &x2, &y2);
            CHECK(x1 == x2 && y1 == y2, "period stable");
            sim_free(&s);
        }
    }
    // spawns, names, slots
    {
        sim_t s;
        sim_init(&s, 5, 6);
        uint32_t ids[600];
        for (int i = 0; i < 600; i++) {
            float x, y; uint32_t id;
            char nm[16];
            snprintf(nm, sizeof nm, "n%d", i);
            uint16_t p = sim_add(&s, &fake, i == 7 ? "" : nm, &x, &y, &id);
            CHECK(p != SLOT_NONE && x >= 0 && x <= 10000 && y >= 0 && y <= 10000, "spawn %d", i);
            ids[i] = id;
            if (i == 7) CHECK(!strcmp(s.names + (size_t)p * 17, "Player8"), "default name %s", s.names + (size_t)p * 17);
        }
        for (int i = 0; i < 600; i++)
            for (int j = i + 1; j < 600; j++)
                if (ids[i] == ids[j]) { CHECK(0, "dup id"); goto done_ids; }
    done_ids:;
        // remove all, re-add reuses slots with fresh cooldowns
        for (int i = 0; i < 600; i++) sim_remove(&s, (uint16_t)i, 0);
        CHECK(s.nfree == 600, "free stack");
        float x, y; uint32_t id;
        uint16_t p = sim_add(&s, &fake, "R", &x, &y, &id);
        CHECK(p < 600 && id == 601, "slot reuse id=%u", id);
        uint16_t o; uint64_t b;
        CHECK(sim_use(&s, p, 5, &o, &b) == 1, "fresh cooldown");
        sim_free(&s);
    }
    if (!fails) printf("test_sim: all ok\n");
    return fails != 0;
}
