// Async send pipeline: fan packs TxBlocks, sender threads sendmmsg them.
// Hides send (kernel) behind pack (userspace) within the tick; also paces
// ENA microbursts (large infrequent flushes instead of 1000+ small ones).
#pragma once
#include <stdint.h>

enum { TX_CLIENTS = 128, TX_DEPTH_MAX = 16, TX_GSO_PARTS = 46, TX_MAX_SEGS = 255 };

typedef struct { uint16_t size; uint8_t *bytes; } tx_seg_t;

// One viewer's snapshot: peer + indexes into the block's segment/payload store.
typedef struct { uint64_t peer; int first, count; } tx_delivery_t;

typedef struct tx_block {
    int port, count, cursor, bytes;
    uint64_t scheduled_ns, final_ready_ns;
    struct tx_block *next;
    tx_delivery_t clients[TX_CLIENTS];
    tx_seg_t parts[256];
    uint8_t payload[256 * 1400];
} tx_block_t;

void tx_init(const int *fds);            // once: sockets + sender threads (lazy at 512+ online)
void tx_tick_begin(int online);          // per tick: publish port jobs
tx_seg_t *tx_reserve(int port, int rows, int pending); // space for snapshot segs
void tx_commit(int port, uint64_t peer, tx_seg_t *parts, int count); // queue snapshot
void tx_flush_port(int port);            // hand current block to its sender
uint64_t tx_now(void);
// Cumulative sender stats (diagnostic, STATS=1): calls, drops, max queued
// blocks, total send_block ns, call bytes, max call bytes. Bytes/dgrams stay
// on the fan workers.
void tx_stats(uint64_t *calls, uint64_t *drops, uint64_t *qmax, uint64_t *send_ns,
              uint64_t *cbytes, uint64_t *cmax);
// Per-window sender diagnostics (reset on read): max outstanding blocks in
// window, fan wait ns in tx_reserve, ready->flush lag ns (sum over blocks).
void tx_stats_window(uint64_t *qmaxw, uint64_t *wait_ns, uint64_t *lag_ns,
                     uint64_t *nblocks);
int tx_nsenders(void); // 0 until started (sync fallback); else sender count
