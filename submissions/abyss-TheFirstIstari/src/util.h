// Shared bits: LE codec, RNGs, hashes, time. Portable C11.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define likely(x) __builtin_expect(!!(x), 1)
#define unlikely(x) __builtin_expect(!!(x), 0)
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))

#define die(...) do { fprintf(stderr, "abyss: " __VA_ARGS__); exit(1); } while (0)

// ---- little-endian (memcpy: alignment-safe, folds to single loads) ----
static inline void wr16le(uint8_t *p, uint16_t v) { memcpy(p, &v, 2); }
static inline void wr32le(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static inline void wr64le(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static inline void wrf32le(uint8_t *p, float v) { memcpy(p, &v, 4); }
static inline void wrf64le(uint8_t *p, double v) { memcpy(p, &v, 8); }
static inline uint16_t rd16le(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static inline uint32_t rd32le(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static inline uint64_t rd64le(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static inline float rdf32le(const uint8_t *p) { float v; memcpy(&v, p, 4); return v; }
static inline double rdf64le(const uint8_t *p) { double v; memcpy(&v, p, 8); return v; }

// ---- splitmix64 (hotspot stream, spawns, USE rolls) ----
typedef struct { uint64_t s; } rng_t;
static inline uint64_t rng_next(rng_t *r) {
    uint64_t z = (r->s += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}
static inline double rng_f64(rng_t *r) { // uniform [0,1), the hotspot draw()
    return (rng_next(r) >> 11) * (1.0 / 9007199254740992.0);
}
static inline uint32_t rng_below(rng_t *r, uint32_t n) { // Lemire multiply-high
    return (uint32_t)(((unsigned __int128)rng_next(r) * n) >> 64);
}
// ---- xxh32 (ore lattice, hues, cookies; must match the JS port) ----
uint32_t xxh32(const void *data, size_t len, uint32_t seed);

// ---- time ----
static inline uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}
