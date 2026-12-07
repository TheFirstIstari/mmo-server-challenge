// UDP transport: handshake, sessions, DATA parse, reliability queues.
// Syscall-free: operates on byte buffers + emits ring events. Sockets live in net.c.
#pragma once
#include "ring.h"
#include <netinet/in.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <sys/socket.h>

enum {
    K_HELLO = 1, K_CHALLENGE, K_CONNECT, K_ACCEPT, K_DATA, K_BYE,
    DGRAM_MAX = 1400, REL_MAX = 1300, DATA_HDR = 21, NSEG_AT = 18,
    HELLO_MIN = 32, TABLE_BITS = 13, OOO_CAP = 64,
    MAX_MSG_PER_TICK = 256,
    MAX_BYTES_PER_TICK = 256 << 10,
    MAX_BACKLOG = 512 << 10,
    RESEND_TICKS = 5,
};
#define SLOT_NONE 0xFFFF

struct session {
    uint32_t id;
    struct sockaddr_storage addr;
    socklen_t alen;
    uint64_t nonce;
    // RX-owned:
    uint64_t last_ns, born_ns;
    atomic_uint recv_next; // fan-out reads (relaxed) for the ack field
    struct { uint32_t seq; uint8_t *p; uint16_t len; } ooo[OOO_CAP];
    uint8_t ooo_n, hello;
    uint32_t win_tick, win_msgs;
    size_t win_bytes;
    // shared:
    atomic_bool dead;     // RX sets; tick/fan-out read
    atomic_bool kill_req; // tick/fan-out sets; RX sweep reads
    // TX-owned (tick frees on ACK; fan-out appends; barrier-separated):
    uint32_t send_next;
    struct {
        uint32_t seq, sent_tick;
        uint8_t *p;
        uint16_t len;
    } *uq;
    size_t uq_head, uq_len, uq_cap, uq_bytes;
    void *blobs; // freed-body stack (first word = next)
    uint8_t blobs_n;
    uint16_t slot;
    uint8_t port;  // port index (set by RX at CONNECT)
    buf_t stage;   // tick-appended frames, fan-out packs+clears per tick
};

typedef struct {
    uint8_t used;
    struct sockaddr_storage addr;
    socklen_t alen;
    session_t *s;
} tabent_t;

typedef struct {
    tabent_t *tab;
    uint32_t mask;
    uint32_t n_sess;
    ring_t *ring;
    uint8_t port_idx; // set by net.c after creation
    uint64_t secret, boot_ns;
    // stats (RX-thread only):
    uint64_t n_rx, n_hello, n_conn, n_data, n_kill, n_drop;
} udp_rx_t;

udp_rx_t *udp_rx_new(ring_t *ring, uint64_t secret, uint64_t boot_ns);
void udp_rx_free(udp_rx_t *u); // sessions must already be closed+freed by tick
// Process one datagram. Returns reply length in `reply` (0 = none).
// tick_no: current tick (rate windows); now_ns: clock. Emits ring events.
size_t udp_on_dgram(udp_rx_t *u, const uint8_t *d, size_t n,
                    const struct sockaddr *addr, socklen_t alen,
                    uint8_t *reply, uint32_t tick_no, uint64_t now_ns);
// Timeouts + kill_req + HELLO grace. bye(addr, alen, session_id, ctx) per kill.
void udp_sweep(udp_rx_t *u, uint32_t tick_no, uint64_t now_ns,
               void (*bye)(const struct sockaddr *, socklen_t, uint32_t, void *),
               void *ctx);

// ---- TX side (tick/fan-out) ----
void *sess_alloc_blob(session_t *s, size_t n); // freelist or malloc
void sess_free_blob(session_t *s, void *p);
// Queue one reliable message body (copies). 0 ok, -1 backlog exceeded.
int sess_queue_rel(session_t *s, const uint8_t *frames, size_t n, uint32_t tick);
void sess_ack(session_t *s, uint32_t ack); // pop seq<ack, recycle bodies
void sess_free_all(session_t *s);         // free TX + OOO state (not session)
uint64_t udp_stat_blobm(void);            // blob mallocs (freelist misses)
size_t data_hdr(uint8_t *out, uint32_t session, uint32_t ack, uint32_t tick,
                uint32_t rel_next, uint8_t seg, uint8_t nseg); // returns 21
