// Simulation: players, f32-exact movement, USE rolls, hotspot path, spawns.
// Open map: no terrain. Tick-thread only (fan-out reads positions/ids).
#pragma once
#include "udp.h"
#include "util.h"

#define WORLD_SIZE 10000.0f
#define USE_COOLDOWN 20
#define HOTSPOT_EVERY 1200
#define HOTSPOT_RADIUS 200.0f
#define MAX_PLAYERS 65535

// Visible-set entry: slot + id at enter time (detects slot reuse).
typedef struct { uint16_t slot; uint16_t _pad; uint32_t id; } visent_t;

// Tick-fresh STATE source: first 13 bytes ARE the wire record (id,x,y,flags).
// id == 0 iff the slot is dead: the fan-out recheck reads hot[] only, so one
// cache line per visible entry instead of four (alive/ids/xs/ys).
typedef struct { uint32_t id; float x, y; uint8_t flags, _p[3]; } phot_t;
// prev4 history entry (packed: one cache line per (tick,slot) lookup).
typedef struct { float x, y; uint32_t id; } histent_t;
typedef struct {
    // hot SoA, indexed by slot
    uint8_t *alive;
    uint32_t *ids;
    float *xs, *ys, *dxs, *dys;
    uint32_t *move_seq;
    uint8_t *flags, *layers, *unlocked; // unlocked: layer bitmask (starts at free)
    int32_t *use_last;   // tick of last accepted USE
    uint64_t *use_total; // USE-only ledger
    char *names;         // 17 bytes each
    uint8_t *nlen;       // strlen per slot (set at join, avoids per-INFO strlen)
    phot_t *hot;         // refreshed per tick post-movement (fan-out reads)
    uint32_t *joined;      // tick this occupant joined (0 = epoch/unknown)
    // prev4 history ring: [5 * MAX_PLAYERS], index (tick%5)*MAX_PLAYERS+slot.
    // Written by fan_build (tick thread); id validates slot reuse (ids unique).
    // Packed entry: one cache line per (tick,slot) lookup in pair_was.
    // (histent_t defined above)
    histent_t *hist;
    uint16_t *occ; // [100*100] coarse (100u) occupancy, rebuilt in sim_refresh_hot
    // last death per slot (for stateless LEAVE of departed targets)
    uint32_t *died_tick, *died_id;
    float *died_x, *died_y;
    session_t **sess;
    // visible sets (fan-out owned, allocated here), split by due phase:
    // entries live in the list matching their due tick (tick%4), so the
    // partial due-walk touches one list instead of gating the whole set.
    visent_t **vis;      // [cap*4], index VISP(v,p)
    uint16_t *vis_n, *vis_cap; // [cap*4]
#define VISP(v, p) ((size_t)(v) * 4 + (p))
    // slots
    uint16_t *free;
    uint16_t n, cap, nfree, freecap;
    uint32_t next_id;
    uint32_t join_ctr;
    uint32_t last_join_tick; // tick of the last join (net.c sets it; the
    // partial fan-out skips prestamping when no one joined in 4+ ticks)
    // rng + hotspot
    rng_t rng;
    rng_t hrng;
    double hx, hy;
    uint64_t hk; // current period, -1 = uninit
    uint64_t seed;
} sim_t;
// Due phase of an entry: due on ticks with tick%4 == vis_phase(eid).
static inline uint32_t vis_phase(uint32_t eid) { return (4 - (eid & 3)) & 3; }

void sim_init(sim_t *s, uint64_t seed, uint64_t rng_seed);
void sim_free(sim_t *s);
// Add player; name = cleaned ("" = pick "Player<id>"). Outputs spawn + id.
uint16_t sim_add(sim_t *s, session_t *sess, const char *name, float *x, float *y,
                 uint32_t *id);
void sim_remove(sim_t *s, uint16_t slot, uint32_t tick);
// Tick-fresh position history ring write (called by fan_build each tick).
void sim_refresh_hist(sim_t *s, uint32_t tick);
void sim_move(sim_t *s, uint16_t slot, uint32_t seq, float dx, float dy);
// 1 = answered (outcome, balance), 0 = too soon (REJECT 15).
int sim_use(sim_t *s, uint16_t slot, uint32_t tick, uint16_t *outcome,
            uint64_t *balance);
void sim_step(sim_t *s); // move everyone exactly 5u/tick
void sim_refresh_hot(sim_t *s); // rebuild hot[] for fan-out
// Hotspot for tick (advances path as needed). x/y f32 for the wire.
void sim_hotspot(sim_t *s, uint32_t tick, float *x, float *y);
void sim_hotspot_d(sim_t *s, uint32_t tick, double *x, double *y); // exact
