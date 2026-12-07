// ABYSS game: crews, ore, siphon, stake, sonar, atlas. Tick-thread only.
// Zero benchmark cost by construction: everything is flags, deterministic
// hashes, personal replies, or gated on extension opcodes bots never send.
#pragma once
#include "sim.h"

// Client -> server (M1-tested ext passthrough carries these)
enum { C_SIPHON = 0xA0, C_STAKE = 0xA1, C_ATLAS = 0xA2, C_SONAR = 0xA3 };
// Server -> client
enum {
    G_HARVEST = 0xA0, // u32 use_seq, u32 gained, u64 total (personal)
    G_SIPHON = 0xA1,  // u32 other_id, u32 stolen, u64 total (both parties)
    G_STAKE = 0xA2,   // u16 cell, u8 team (claimer's visible set)
    G_SONAR = 0xA3,   // u32 from_id, str text (visible set)
    G_ATLAS = 0xA4,   // u8 n, n x (u32 id, u64 ore, str name) (personal)
    G_CREW = 0xA5,    // u8 team, stake map RLE (personal, on join)
    G_FEED = 0xA6,    // u8 type, u32 id, str name (global, throttled)
};
enum { G_FEED_MYTHIC = 1 };
// flags bits: 0-1 crew, 2-3 HP, 4 stun, 5-7 harvest tier
enum { FL_STUN = 0x10 };

void game_init(void);
void game_on_join(sim_t *s, uint16_t slot, uint32_t tick);
void game_on_harvest(sim_t *s, uint16_t slot, uint32_t tick, uint32_t use_seq,
                     uint16_t outcome);
void game_on_ext(sim_t *s, uint16_t slot, uint32_t tick, uint8_t op,
                 const uint8_t *pl, size_t n);
void game_tick(sim_t *s, uint32_t tick);
// Ore lattice: 1 = node present (value set), 0 = barren. Pure function of
// (x, y, tick); the JS client ports this exact formula with Math.imul:
//   cell 50u, epoch 6s; h = xxh32(cx, cy, epoch, seed); node if h%100 < 30.
int ore_at(float x, float y, uint32_t tick, uint32_t *value);
uint64_t game_ore(uint16_t slot); // tests
