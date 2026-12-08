// ABYSS server entry.
#include "net.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int env_int(const char *k, int dflt) {
    const char *v = getenv(k);
    return v ? atoi(v) : dflt;
}

int main(int argc, char **argv) {
    cfg_t cfg = {.port_base = 7000, .seed = 1, .rng_seed = 0, .n_rx = 2, .n_fan = 8, .stats = 0};
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--port") && i + 1 < argc) {
            cfg.port_base = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--seed") && i + 1 < argc) {
            cfg.seed = strtoull(argv[++i], NULL, 10);
        } else {
            fprintf(stderr, "usage: %s --port N --seed S\n", argv[0]);
            return 2;
        }
    }
    cfg.n_rx = env_int("N_RX", 2);
    cfg.n_fan = env_int("N_FAN", 8);
    cfg.stats = env_int("STATS", 0);
    const char *es = getenv("SEED");
    if (es) {
        cfg.rng_seed = strtoull(es, NULL, 10);
    } else {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        cfg.rng_seed = (uint64_t)ts.tv_nsec ^ ((uint64_t)getpid() << 32);
    }
    if (cfg.n_rx < 1 || cfg.n_rx > 16 || 16 % cfg.n_rx) {
        fprintf(stderr, "N_RX must divide 16\n");
        return 2;
    }
    if (cfg.n_fan < 1 || cfg.n_fan > 16 || 16 % cfg.n_fan) {
        fprintf(stderr, "N_FAN must divide 16\n");
        return 2;
    }
    fprintf(stderr, "abyss: ports %d-%d seed %llu rx=%d fan=%d\n",
            cfg.port_base, cfg.port_base + 15, (unsigned long long)cfg.seed,
            cfg.n_rx, cfg.n_fan);
    return net_run(&cfg);
}
