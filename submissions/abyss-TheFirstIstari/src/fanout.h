// Fan-out: counting-sort grid + viewer-sharded visibility, packing, send.
// Tick thread builds the grid; workers run shards. Send path is #ifdef'd:
// Linux sendmmsg+GSO, elsewhere plain sendmsg (same bytes, for tests).
#pragma once
#include "sim.h"

void fan_init(void);          // allocate grid arrays (call once)
void fan_build(sim_t *s);     // tick thread: grid from alive players
uint32_t fan_count(void);     // players in grid

typedef struct fan_w fan_w_t;
fan_w_t *fan_w_new(void);
void fan_w_free(fan_w_t *w);
// Shard viewers (slot%nshards==shard), build snapshots, batch+send per port.
// fds[16]: one datagram socket per port. Stats accumulate in w.
void fan_shard(fan_w_t *w, sim_t *s, uint32_t tick, int shard, int nshards,
               const int *fds);
uint64_t fan_w_bytes(fan_w_t *w);
uint64_t fan_w_dgrams(fan_w_t *w);
uint64_t fan_w_viewers(fan_w_t *w);
uint64_t fan_w_drops(fan_w_t *w);
uint64_t fan_w_ncalls(fan_w_t *w);
uint64_t fan_w_callbytes(fan_w_t *w);
uint64_t fan_w_callmax(fan_w_t *w);
uint64_t fan_w_tscan(fan_w_t *w);
uint64_t fan_w_tpack(fan_w_t *w);
uint64_t fan_w_tsend(fan_w_t *w);
uint64_t fan_w_content(fan_w_t *w);
uint64_t fan_w_grows(fan_w_t *w);
uint64_t fan_w_relbig(fan_w_t *w);
uint64_t fan_w_relmax(fan_w_t *w);
uint64_t fan_w_tpack2(fan_w_t *w);
#ifdef FAN_INSTR
typedef struct { uint64_t filt, emit, due, ret, cand, dscan, dhit; } fan_instr_t;
fan_instr_t fan_w_instr(fan_w_t *w);
#endif
