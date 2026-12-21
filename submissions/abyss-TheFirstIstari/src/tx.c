// Async send pipeline implementation (Hell-style TxBlocks, adapted to our wire plan).
#include "tx.h"
#include <netinet/in.h>
#include <netinet/udp.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <sched.h>
#include <stdio.h>
#include "util.h"
#if defined(__x86_64__)
#include <immintrin.h>
#endif

#define NPORTS 16
#define BATCH 128

// Per-thread GSO batch state (senders and fan drainers each own one; no
// shared mutable io state, so any thread can flush any port's block).
typedef struct {
    struct mmsghdr msg[BATCH];
    struct iovec iov[BATCH];
    struct sockaddr_in addr[BATCH];
    uint8_t cmsg[BATCH][CMSG_SPACE(sizeof(uint16_t))];
    int count;
} tx_io_t;

typedef struct {
    tx_block_t *blocks; // [depth], allocated in tx_init (TX_DEPTH env, default 16)
    tx_block_t *current, *free;
    pthread_mutex_t lock; // held reserve->commit (steal-mode packers share a port block)
    pthread_cond_t returned; // signalled when a drained block re-enters free list
    struct sender *sender;
} portq_t;

typedef struct sender {
    pthread_mutex_t lock;
    pthread_cond_t ready, returned;
    tx_block_t *first, *last;
    _Atomic int has_work; // spin-then-park wake fast path
    int idx;              // sender index (pinning offset)
} sender_t;

static portq_t g_tx[NPORTS];
static sender_t g_senders[8];
static const int *g_fds;
static tx_block_t *g_flush_head;
static pthread_mutex_t g_flush_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_inline_flush; // FANOUT_SENDERS=0 + FAN_STEAL: fan workers drain flush queue
static int g_nsenders;
static int g_async_started;
static _Atomic uint64_t g_calls, g_drops, g_qmax, g_send_ns, g_outstanding;
static _Atomic uint64_t g_cbytes, g_cmax;
static _Atomic uint64_t g_qmaxw, g_wait_ns, g_lag_ns, g_nblocks;
static _Atomic uint64_t g_packv_ns, g_flush_ns;
static uint64_t g_stagger_ns; // TX_STAGGER_US total spread across senders (0=off)
void tx_stats(uint64_t *calls, uint64_t *drops, uint64_t *qmax, uint64_t *send_ns,
              uint64_t *cbytes, uint64_t *cmax) {
    *calls = atomic_load(&g_calls); *drops = atomic_load(&g_drops);
    *qmax = atomic_load(&g_qmax); *send_ns = atomic_load(&g_send_ns);
    *cbytes = atomic_load(&g_cbytes); *cmax = atomic_load(&g_cmax);
}
void tx_stats_window(uint64_t *qmaxw, uint64_t *wait_ns, uint64_t *lag_ns,
                     uint64_t *nblocks, uint64_t *packv_ns, uint64_t *flush_ns) {
    *qmaxw = atomic_exchange(&g_qmaxw, 0);
    *wait_ns = atomic_exchange(&g_wait_ns, 0);
    *lag_ns = atomic_exchange(&g_lag_ns, 0);
    *nblocks = atomic_exchange(&g_nblocks, 0);
    *packv_ns = atomic_exchange(&g_packv_ns, 0);
    *flush_ns = atomic_exchange(&g_flush_ns, 0);
}
int tx_nsenders(void) { return g_async_started ? g_nsenders : 0; }
int tx_inline_flush(void) { return g_inline_flush; }

uint64_t tx_now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static void flush_msgs(int port, tx_io_t *io) {
    if (!io->count) return;
    uint64_t ft0 = tx_now();
    int n = sendmmsg(g_fds[port], io->msg, (unsigned)io->count, MSG_DONTWAIT);
    atomic_fetch_add(&g_flush_ns, tx_now() - ft0);
    size_t cb = 0;
    for (int i = 0; i < io->count; i++) cb += io->iov[i].iov_len;
    atomic_fetch_add(&g_calls, 1);
    atomic_fetch_add(&g_cbytes, (uint64_t)cb);
    uint64_t mx = atomic_load(&g_cmax);
    if (cb > mx) atomic_compare_exchange_strong(&g_cmax, &mx, (uint64_t)cb);
    atomic_fetch_add(&g_drops, (uint64_t)(n < 0 ? io->count : io->count - n));
    io->count = 0;
}

// Pack one viewer's parts into GSO chunks (equal segments except short tail).
static void pack_viewer(int port, uint64_t peer, tx_seg_t *parts, int count, tx_io_t *io) {
    uint32_t ip = (uint32_t)(peer >> 16);
    uint16_t p = (uint16_t)peer;
    int at = 0;
    while (at < count) {
        // width = first seg size; absorb following segs only if exactly equal
        // (payload packs contiguously, so no room to pad - unlike the old arena
        // stride). The viewer's last seg is always absorbed (GSO allows short tail).
        int width = parts[at].size, n = 1;
        while (at + n < count && n < TX_GSO_PARTS) {
            int last = (at + n == count - 1);
            int sz = parts[at + n].size;
            if (!last && sz != width) break;
            if (last && sz > width) break;
            n++;
        }
        // last seg of the chunk keeps its real (short) size
        if (io->count == BATCH) flush_msgs(port, io);
        int idx = io->count++;
        io->addr[idx].sin_family = AF_INET;
        io->addr[idx].sin_addr.s_addr = ip;
        io->addr[idx].sin_port = p;
        size_t len = (size_t)(n - 1) * (size_t)width + (size_t)parts[at + n - 1].size;
        io->iov[idx].iov_base = parts[at].bytes;
        io->iov[idx].iov_len = len;
        struct msghdr *h = &io->msg[idx].msg_hdr;
        memset(h, 0, sizeof *h);
        h->msg_name = &io->addr[idx];
        h->msg_namelen = sizeof io->addr[idx];
        h->msg_iov = &io->iov[idx];
        h->msg_iovlen = 1;
        if (n > 1) {
            h->msg_control = io->cmsg[idx];
            h->msg_controllen = sizeof io->cmsg[idx];
            struct cmsghdr *c = CMSG_FIRSTHDR(h);
            c->cmsg_level = SOL_UDP;
            c->cmsg_type = UDP_SEGMENT;
            c->cmsg_len = CMSG_LEN(sizeof(uint16_t));
            uint16_t w = (uint16_t)width;
            memcpy(CMSG_DATA(c), &w, sizeof w);
        }
        at += n;
    }
}

static void send_block(tx_block_t *b, tx_io_t *io) {
    for (int i = 0; i < b->count; i++)
        pack_viewer(b->port, b->clients[i].peer, &b->parts[b->clients[i].first], b->clients[i].count, io);
    flush_msgs(b->port, io);
    b->bytes = b->cursor = b->count = 0;
}

static void *send_loop(void *arg) {
    static __thread tx_io_t io; // per-sender GSO batch (zero-init once)
    sender_t *s = arg;
    { // pin after tick(1)+rx+fan slots in topology order (PIN=off disables)
        const char *ep = getenv("PIN");
        if (!ep || strcmp(ep, "off")) {
            int order[64];
            int no = cpu_order(order, 64);
            if (no > 0) {
                int nrx = getenv("N_RX") ? atoi(getenv("N_RX")) : 2;
                int nfan = getenv("N_FAN") ? atoi(getenv("N_FAN")) : 8;
                pin_self(order[(1 + nrx + nfan + s->idx) % no]);
            }
        }
    }
    for (;;) {
        // Spin briefly on the atomic flag (condvar wake latency is on every
        // block's delivery path), then park on the condvar.
        int spins = 0;
        while (!atomic_load_explicit(&s->has_work, memory_order_acquire)) {
            if (++spins < 2000) {
#if defined(__x86_64__)
                _mm_pause();
#else
                atomic_signal_fence(memory_order_seq_cst);
#endif
                continue;
            }
            pthread_mutex_lock(&s->lock);
            if (!s->first) {
                atomic_store_explicit(&s->has_work, 0, memory_order_relaxed);
                pthread_cond_wait(&s->ready, &s->lock);
            }
            pthread_mutex_unlock(&s->lock);
            spins = 0;
        }
        pthread_mutex_lock(&s->lock);
        tx_block_t *b = s->first;
        if (!b) {
            atomic_store_explicit(&s->has_work, 0, memory_order_relaxed);
            pthread_mutex_unlock(&s->lock);
            continue;
        }
        s->first = b->next;
        if (!s->first) {
            s->last = NULL;
            atomic_store_explicit(&s->has_work, 0, memory_order_relaxed);
        }
        pthread_mutex_unlock(&s->lock);
        uint64_t t0 = tx_now();
        if (b->scheduled_ns) atomic_fetch_add(&g_lag_ns, t0 - b->scheduled_ns);
        atomic_fetch_add(&g_nblocks, 1);
        if (g_stagger_ns && b->scheduled_ns) { // spread flushes vs ENA microbursts
            uint64_t tgt = b->scheduled_ns + (uint64_t)s->idx * g_stagger_ns / 8;
            if (tgt > t0) {
                uint64_t d = tgt - t0;
                struct timespec ts = {(time_t)(d / 1000000000ull), (long)(d % 1000000000ull)};
                nanosleep(&ts, NULL);
            }
        }
        t0 = tx_now();
        send_block(b, &io);
        atomic_fetch_add(&g_send_ns, tx_now() - t0);
        atomic_fetch_sub(&g_outstanding, 1);
        pthread_mutex_lock(&s->lock);
        portq_t *q = &g_tx[b->port];
        b->next = q->free;
        q->free = b;
        pthread_cond_broadcast(&s->returned);
        pthread_mutex_unlock(&s->lock);
    }
    return NULL;
}

void tx_init(const int *fds) {
    g_fds = fds;
    int depth = 16; // measured: depth 8 pool-exhausts fan workers at 20k+ (wait/lag stats)
    const char *ed = getenv("TX_DEPTH");
    if (ed) depth = atoi(ed);
    if (depth < 1) depth = 1;
    if (depth > TX_DEPTH_MAX) depth = TX_DEPTH_MAX;
    for (int p = 0; p < NPORTS; p++) {
        g_tx[p].blocks = calloc((size_t)depth, sizeof(tx_block_t));
        if (!g_tx[p].blocks) { fprintf(stderr, "tx block oom\n"); exit(1); }
        pthread_mutex_init(&g_tx[p].lock, NULL);
        pthread_cond_init(&g_tx[p].returned, NULL);
        g_tx[p].current = &g_tx[p].blocks[0];
        g_tx[p].blocks[0].port = p;
        for (int i = 1; i < depth; i++) {
            g_tx[p].blocks[i].port = p;
            g_tx[p].blocks[i].next = g_tx[p].free;
            g_tx[p].free = &g_tx[p].blocks[i];
        }
    }
    long ncpu = 8;
#ifdef _SC_NPROCESSORS_ONLN
    long q = sysconf(_SC_NPROCESSORS_ONLN);
    if (q > 0) ncpu = q;
#endif
    const char *est = getenv("TX_STAGGER_US");
    if (est) {
        long v = atol(est);
        if (v < 0) v = 0;
        if (v > 40000) v = 40000;
        g_stagger_ns = (uint64_t)v * 1000ull;
    }
    const char *es = getenv("FANOUT_SENDERS");
    if (es) {
        int v = atoi(es);
        g_nsenders = v < 0 ? 0 : v > 8 ? 8 : v; // 0 = inline send on fan workers
    } else {
        g_nsenders = ncpu <= 2 ? 0 : ncpu > 8 ? 8 : (int)ncpu;
    }
    g_inline_flush = (g_nsenders == 0); // fan workers drain the flush queue themselves
}

static void start_senders(void) {
    for (int i = 0; i < g_nsenders; i++) {
        sender_t *s = &g_senders[i];
        s->idx = i;
        pthread_mutex_init(&s->lock, NULL);
        pthread_cond_init(&s->ready, NULL);
        pthread_cond_init(&s->returned, NULL);
        atomic_init(&s->has_work, 0);
        pthread_t th;
        if (pthread_create(&th, NULL, send_loop, s)) break;
        pthread_detach(th);
        for (int p = i; p < NPORTS; p += g_nsenders) g_tx[p].sender = s;
    }
    g_async_started = 1;
}

void tx_tick_begin(int online) {
    if (online >= 512 && g_nsenders && !g_async_started) start_senders();
}

static void queue_block_locked(int port) { // port lock held
    portq_t *q = &g_tx[port];
    tx_block_t *b = q->current;
    if (!b || !b->count) return;
    sender_t *s = q->sender;
    if (!s && g_inline_flush) { // hand to fan-worker drain queue (no flush under port lock)
        b->next = NULL;
        q->current = NULL;
        b->scheduled_ns = tx_now();
        pthread_mutex_lock(&g_flush_lock);
        b->next = g_flush_head;
        g_flush_head = b;
        pthread_mutex_unlock(&g_flush_lock);
        return;
    }
    if (!s) { tx_io_t io = {0}; send_block(b, &io); return; } // sync inline (fan worker flushes under port lock)
    b->next = NULL;
    q->current = NULL;
    b->scheduled_ns = tx_now();
    pthread_mutex_lock(&s->lock);
    if (s->last) s->last->next = b;
    else s->first = b;
    s->last = b;
    uint64_t cur = atomic_fetch_add(&g_outstanding, 1) + 1;
    uint64_t mx = atomic_load(&g_qmax);
    if (cur > mx) atomic_compare_exchange_strong(&g_qmax, &mx, cur);
    uint64_t mw = atomic_load(&g_qmaxw);
    if (cur > mw) atomic_compare_exchange_strong(&g_qmaxw, &mw, cur);
    atomic_store_explicit(&s->has_work, 1, memory_order_release);
    pthread_cond_signal(&s->ready);
    pthread_mutex_unlock(&s->lock);
}

void tx_flush_port(int port) {
    portq_t *q = &g_tx[port];
    pthread_mutex_lock(&q->lock);
    queue_block_locked(port);
    pthread_mutex_unlock(&q->lock);
}

// Reserve snapshot space in the port's current block and LOCK the port until
// tx_commit (emit writes into the reserved ranges; other packers of this
// port wait — hold is one viewer's emit, microseconds).
tx_seg_t *tx_reserve(int port, int nsegs, int bytes) {
    // Exact planned segment count (fanout plan is authoritative; an
    // estimate here once under-reserved huge AOI snapshots and emit
    // overwrote the next viewer's slots).
    long need = nsegs < 1 ? 1 : nsegs > TX_MAX_SEGS ? TX_MAX_SEGS : nsegs;
    portq_t *q = &g_tx[port];
    pthread_mutex_lock(&q->lock);
    if (q->current && (q->current->cursor + need > 256 ||
                       q->current->bytes + bytes > (int)sizeof(q->current->payload) ||
                       q->current->count == TX_CLIENTS))
        queue_block_locked(port);
    if (!q->current) {
        sender_t *s = q->sender;
        if (!s && g_inline_flush) {
            if (!q->free) {
                uint64_t w0 = tx_now();
                while (!q->free) pthread_cond_wait(&q->returned, &q->lock);
                atomic_fetch_add(&g_wait_ns, tx_now() - w0);
            }
            q->current = q->free;
            q->free = q->free->next;
        } else if (!s) q->current = &q->blocks[0]; // sync path reuses block 0
        else {
            pthread_mutex_lock(&s->lock);
            if (!q->free) {
                uint64_t w0 = tx_now();
                while (!q->free) pthread_cond_wait(&s->returned, &s->lock);
                atomic_fetch_add(&g_wait_ns, tx_now() - w0);
            }
            q->current = q->free;
            q->free = q->free->next;
            pthread_mutex_unlock(&s->lock);
        }
    }
    tx_block_t *b = q->current;
    tx_seg_t *first = &b->parts[b->cursor];
    first->bytes = &b->payload[b->bytes];
    b->cursor += (int)need; // seg slots reserved (unused tail slots skipped)
    b->bytes += bytes;     // payload bytes reserved exactly
    return first;          // port lock held; tx_commit releases
}

void tx_commit(int port, uint64_t peer, tx_seg_t *parts, int count) {
    portq_t *q = &g_tx[port];
    tx_block_t *b = q->current;
    b->clients[b->count++] = (tx_delivery_t){peer, (int)(parts - b->parts), count};
    pthread_mutex_unlock(&q->lock);
}

// Steal-inline flush queue: fan workers drain completed blocks themselves.
int tx_drain_one(void) {
    pthread_mutex_lock(&g_flush_lock);
    tx_block_t *b = g_flush_head;
    if (b) g_flush_head = b->next;
    pthread_mutex_unlock(&g_flush_lock);
    if (!b) return 0;
    portq_t *q = &g_tx[b->port];
    uint64_t t0 = tx_now();
    if (b->scheduled_ns) atomic_fetch_add(&g_lag_ns, t0 - b->scheduled_ns);
    atomic_fetch_add(&g_nblocks, 1);
    static __thread tx_io_t io; // per-drainer batch: any thread may flush any block
    send_block(b, &io);
    atomic_fetch_add(&g_send_ns, tx_now() - t0);
    pthread_mutex_lock(&q->lock);
    b->next = q->free;
    q->free = b;
    pthread_cond_broadcast(&q->returned);
    pthread_mutex_unlock(&q->lock);
    return 1;
}
int tx_flush_pending(void) {
    pthread_mutex_lock(&g_flush_lock);
    int n = g_flush_head != NULL;
    pthread_mutex_unlock(&g_flush_lock);
    return n;
}
