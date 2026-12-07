// SPSC ring, RX -> tick. Power-of-2, no locks.
#pragma once
#include "proto.h"
#include <stdatomic.h>
#include <stdlib.h>

enum { EV_CONN = 1, EV_MSG, EV_EXT, EV_ACK, EV_CLOSE };

typedef struct session session_t;

typedef struct {
    uint32_t kind, aux; // ACK: aux=ack seq; EXT: aux=opcode
    session_t *s;
    union {
        cmsg_t m;                            // EV_MSG
        struct { uint8_t *p; uint32_t n; } ext; // EV_EXT (malloc'd, tick frees)
    };
} ev_t;

typedef struct {
    ev_t *buf;
    uint32_t mask;
    _Atomic uint32_t head, tail; // head: producer; tail: consumer
} ring_t;

static inline int ring_init(ring_t *r, uint32_t bits) {
    r->buf = calloc(1u << bits, sizeof(ev_t));
    if (!r->buf) return -1;
    r->mask = (1u << bits) - 1;
    atomic_init(&r->head, 0);
    atomic_init(&r->tail, 0);
    return 0;
}
static inline int ring_push(ring_t *r, const ev_t *e) {
    uint32_t h = atomic_load_explicit(&r->head, memory_order_relaxed);
    if (h - atomic_load_explicit(&r->tail, memory_order_acquire) > r->mask)
        return 0; // full
    r->buf[h & r->mask] = *e;
    atomic_store_explicit(&r->head, h + 1, memory_order_release);
    return 1;
}
static inline int ring_pop(ring_t *r, ev_t *e) {
    uint32_t t = atomic_load_explicit(&r->tail, memory_order_relaxed);
    if (t == atomic_load_explicit(&r->head, memory_order_acquire)) return 0;
    *e = r->buf[t & r->mask];
    atomic_store_explicit(&r->tail, t + 1, memory_order_release);
    return 1;
}
