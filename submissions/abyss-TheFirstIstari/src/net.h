// Network + threads: sockets, RX threads, tick loop, fan-out workers.
#pragma once
#include "sim.h"
#include <pthread.h>

typedef struct {
    int port_base;
    uint64_t seed;
    uint64_t rng_seed;
    int n_rx, n_fan;
    int stats;
} cfg_t;

// Blocks until SIGINT/SIGTERM. Returns 0.
int net_run(cfg_t *cfg);
