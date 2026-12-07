// UDP transport: handshake, sessions, DATA parse, reliability queues.
#include "udp.h"
#include "util.h"

static atomic_uint next_sess_id = 1;

static uint32_t fnv(const void *p, size_t n) {
    const uint8_t *b = p;
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 16777619u; }
    return h;
}

udp_rx_t *udp_rx_new(ring_t *ring, uint64_t secret, uint64_t boot_ns) {
    udp_rx_t *u = calloc(1, sizeof *u);
    if (!u) return NULL;
    u->tab = calloc(1u << TABLE_BITS, sizeof(tabent_t));
    if (!u->tab) { free(u); return NULL; }
    u->mask = (1u << TABLE_BITS) - 1;
    u->ring = ring;
    u->secret = secret;
    u->boot_ns = boot_ns;
    return u;
}
void udp_rx_free(udp_rx_t *u) { free(u->tab); free(u); }

static uint32_t addr_hash(const struct sockaddr *a, socklen_t l) {
    return fnv(a, (size_t)l);
}
static int addr_eq(const struct sockaddr_storage *a, socklen_t al,
                   const struct sockaddr *b, socklen_t bl) {
    return al == bl && !memcmp(a, b, al);
}
static tabent_t *tab_find(udp_rx_t *u, const struct sockaddr *a, socklen_t l) {
    uint32_t i = addr_hash(a, l) & u->mask;
    for (;;) {
        tabent_t *e = &u->tab[i];
        if (!e->used) return NULL;
        if (addr_eq(&e->addr, e->alen, a, l)) return e;
        i = (i + 1) & u->mask;
    }
}
static tabent_t *tab_slot(udp_rx_t *u, const struct sockaddr *a, socklen_t l) {
    uint32_t i = addr_hash(a, l) & u->mask;
    for (;;) {
        tabent_t *e = &u->tab[i];
        if (!e->used) return e;
        i = (i + 1) & u->mask;
    }
}
static void tab_remove(udp_rx_t *u, tabent_t *t) {
    uint32_t i = (uint32_t)(t - u->tab);
    u->tab[i].used = 0;
    uint32_t j = i;
    for (;;) { // Knuth Algorithm R: close the hole
        j = (j + 1) & u->mask;
        tabent_t *e = &u->tab[j];
        if (!e->used) return;
        uint32_t h = addr_hash((struct sockaddr *)&e->addr, e->alen) & u->mask;
        int move = (j > i) ? (h <= i || h > j) : (j < i) ? (h <= i && h > j) : 0;
        if (move) {
            u->tab[i] = *e;
            u->tab[j].used = 0;
            i = j;
        }
    }
}

static uint64_t cookie(udp_rx_t *u, const struct sockaddr *a, socklen_t l,
                       uint64_t nonce, uint64_t epoch) {
    uint8_t tmp[160];
    memcpy(tmp, &u->secret, 8);
    memcpy(tmp + 8, a, l);
    memcpy(tmp + 8 + l, &nonce, 8);
    memcpy(tmp + 16 + l, &epoch, 8);
    uint32_t lo = xxh32(tmp, 16 + (size_t)l + 8, 0xC001E9);
    uint32_t hi = xxh32(tmp, 16 + (size_t)l + 8, 0xE90C4);
    return (uint64_t)hi << 32 | lo;
}

// Push event; ring is sized to never fill. ACK may drop (next ack covers);
// anything else lost would diverge state, so the session dies instead.
static int push_ev(udp_rx_t *u, session_t *s, ev_t *e) {
    e->s = s;
    if (likely(ring_push(u->ring, e))) return 1;
    if (e->kind == EV_ACK) { u->n_drop++; return 1; }
    return 0;
}

// Mark dead, detach from table, tell tick. Tick frees (deferred zombies).
static void kill_session(udp_rx_t *u, session_t *s) {
    if (atomic_exchange(&s->dead, true)) return; // already dying
    tabent_t *e = tab_find(u, (struct sockaddr *)&s->addr, s->alen);
    if (e && e->s == s) { tab_remove(u, e); u->n_sess--; }
    ev_t ev = {.kind = EV_CLOSE};
    if (!push_ev(u, s, &ev)) { /* tick stalled; leak rather than UAF */ }
    u->n_kill++;
}
static size_t bye_into(uint8_t *reply, uint32_t sess_id) {
    reply[0] = K_BYE;
    wr32le(reply + 1, sess_id);
    return 5;
}

typedef struct { udp_rx_t *u; session_t *s; int kill; } deliver_ctx_t;
static int deliver_frame(uint8_t op, const uint8_t *pl, size_t n, void *ctx) {
    deliver_ctx_t *c = ctx;
    cmsg_t m;
    int r = cmsg_parse(op, pl, n, &m);
    if (r == 0) { c->kill = 1; return 0; } // malformed core: drop client
    if (r == -1) {                        // extension: copy for tick (rare)
        uint8_t *cp = malloc(n ? n : 1);
        if (!cp) { c->kill = 1; return 0; }
        memcpy(cp, pl, n);
        ev_t ev = {.kind = EV_EXT, .aux = op};
        ev.ext.p = cp; ev.ext.n = (uint32_t)n;
        if (!push_ev(c->u, c->s, &ev)) { free(cp); c->kill = 1; return 0; }
        return 1;
    }
    if (!c->s->hello) {
        if (op != C_HELLO) { c->kill = 1; return 0; } // HELLO must be first
        c->s->hello = 1;
    }
    ev_t ev = {.kind = EV_MSG};
    ev.m = m;
    if (!push_ev(c->u, c->s, &ev)) { c->kill = 1; return 0; }
    return 1;
}
static int deliver_msg(udp_rx_t *u, session_t *s, const uint8_t *p, size_t n) {
    deliver_ctx_t c = {u, s, 0};
    ptrdiff_t used = frames_each(p, n, &c, deliver_frame);
    if (used < 0 || (size_t)used != n || c.kill) return 0;
    return 1;
}
// Insert (seq,p,n); deliver in order. Returns 0 to kill.
static int rel_in(udp_rx_t *u, session_t *s, uint32_t seq, const uint8_t *p, size_t n) {
    uint32_t rn = atomic_load_explicit(&s->recv_next, memory_order_relaxed);
    if (seq < rn) return 1; // duplicate
    if (seq == rn) {
        if (!deliver_msg(u, s, p, n)) return 0;
        rn++;
        for (;;) { // drain OOO
            int found = -1;
            for (int i = 0; i < s->ooo_n; i++)
                if (s->ooo[i].seq == rn) { found = i; break; }
            if (found < 0) break;
            uint8_t *op = s->ooo[found].p;
            uint16_t ol = s->ooo[found].len;
            s->ooo[found] = s->ooo[--s->ooo_n];
            if (!deliver_msg(u, s, op, ol)) { free(op); return 0; }
            free(op);
            rn++;
        }
        atomic_store_explicit(&s->recv_next, rn, memory_order_relaxed);
        return 1;
    }
    // future: stash (loss is ~2e-6; resend covers a full stash)
    for (int i = 0; i < s->ooo_n; i++)
        if (s->ooo[i].seq == seq) return 1; // dup of stashed
    if (s->ooo_n == OOO_CAP) return 1;
    uint8_t *cp = malloc(n ? n : 1);
    if (!cp) return 0;
    if (n) memcpy(cp, p, n);
    s->ooo[s->ooo_n].seq = seq;
    s->ooo[s->ooo_n].p = cp;
    s->ooo[s->ooo_n].len = (uint16_t)n;
    s->ooo_n++;
    return 1;
}

size_t udp_on_dgram(udp_rx_t *u, const uint8_t *d, size_t n,
                    const struct sockaddr *addr, socklen_t alen,
                    uint8_t *reply, uint32_t tick_no, uint64_t now_ns) {
    if (n == 0) return 0;
    u->n_rx++;
    switch (d[0]) {
    case K_HELLO: {
        if (n < HELLO_MIN) return 0;
        u->n_hello++;
        uint64_t nonce = rd64le(d + 1);
        uint64_t epoch = (now_ns - u->boot_ns) / 10000000000ULL;
        reply[0] = K_CHALLENGE;
        wr64le(reply + 1, nonce);
        wr64le(reply + 9, cookie(u, addr, alen, nonce, epoch));
        return 17;
    }
    case K_CONNECT: {
        if (n < 17) return 0;
        u->n_conn++;
        uint64_t nonce = rd64le(d + 1), ck = rd64le(d + 9);
        uint64_t epoch = (now_ns - u->boot_ns) / 10000000000ULL;
        if (ck != cookie(u, addr, alen, nonce, epoch) &&
            ck != cookie(u, addr, alen, nonce, epoch - 1))
            return 0;
        tabent_t *e = tab_find(u, addr, alen);
        if (e && e->s->nonce == nonce) { // lost ACCEPT: say it again
            reply[0] = K_ACCEPT;
            wr64le(reply + 1, nonce);
            wr32le(reply + 9, e->s->id);
            return 13;
        }
        if (e) kill_session(u, e->s); // new connection from same address
        if (u->n_sess >= (u->mask + 1) * 3 / 4) return 0; // table guard
        session_t *s = calloc(1, sizeof *s);
        if (!s) return 0;
        uint32_t id = atomic_fetch_add(&next_sess_id, 1);
        if (id == 0) id = atomic_fetch_add(&next_sess_id, 1);
        s->id = id;
        memcpy(&s->addr, addr, alen);
        s->alen = alen;
        s->nonce = nonce;
        s->last_ns = s->born_ns = now_ns;
        atomic_init(&s->recv_next, 1);
        atomic_init(&s->dead, false);
        atomic_init(&s->kill_req, false);
        s->send_next = 1;
        s->port = u->port_idx;
        s->slot = SLOT_NONE;
        buf_init(&s->stage);
        e = tab_slot(u, addr, alen);
        e->used = 1;
        memcpy(&e->addr, addr, alen);
        e->alen = alen;
        e->s = s;
        u->n_sess++;
        ev_t ev = {.kind = EV_CONN};
        if (!push_ev(u, s, &ev)) { kill_session(u, s); return 0; }
        reply[0] = K_ACCEPT;
        wr64le(reply + 1, nonce);
        wr32le(reply + 9, id);
        return 13;
    }
    case K_DATA: {
        if (n < DATA_HDR) return 0;
        tabent_t *e = tab_find(u, addr, alen);
        if (!e) return 0;
        session_t *s = e->s;
        if (rd32le(d + 1) != s->id) return 0; // stray from another session
        // rate window
        if (tick_no != s->win_tick) {
            s->win_tick = tick_no; s->win_msgs = 0; s->win_bytes = 0;
        }
        if (++s->win_msgs > MAX_MSG_PER_TICK || (s->win_bytes += n) > MAX_BYTES_PER_TICK) {
            kill_session(u, s);
            return bye_into(reply, s->id);
        }
        s->last_ns = now_ns;
        u->n_data++;
        uint32_t ack = rd32le(d + 5);
        uint16_t nrel = rd16le(d + 19);
        size_t p = DATA_HDR;
        for (uint16_t i = 0; i < nrel; i++) {
            if (p + 6 > n) goto malformed;
            uint32_t seq = rd32le(d + p);
            uint16_t ml = rd16le(d + p + 4);
            p += 6;
            if (ml == 0 || p + ml > n) goto malformed;
            if (!rel_in(u, s, seq, d + p, ml)) goto malformed;
            if (atomic_load(&s->dead)) return 0; // killed mid-delivery
            p += ml;
        }
        // unreliable tail: validate shape, ignore content (clients send none)
        while (n - p >= 2) {
            size_t fl = rd16le(d + p);
            if (fl == 0) break; // zero padding ends parsing
            if (n - p - 2 < fl) goto malformed;
            p += 2 + fl;
        }
        { ev_t ev = {.kind = EV_ACK, .aux = ack}; push_ev(u, s, &ev); }
        return 0;
    malformed:
        kill_session(u, s);
        return bye_into(reply, s->id);
    }
    case K_BYE: {
        if (n < 5) return 0;
        tabent_t *e = tab_find(u, addr, alen);
        if (e && rd32le(d + 1) == e->s->id) kill_session(u, e->s);
        return 0;
    }
    default:
        return 0;
    }
}

void udp_sweep(udp_rx_t *u, uint32_t tick_no, uint64_t now_ns,
               void (*bye)(const struct sockaddr *, socklen_t, uint32_t, void *),
               void *ctx) {
    (void)tick_no;
    uint32_t cap = u->mask + 1;
    for (uint32_t i = 0; i < cap; i++) {
        tabent_t *e = &u->tab[i];
        if (!e->used) continue;
        session_t *s = e->s;
        if (atomic_exchange(&s->kill_req, false) || now_ns - s->last_ns > 5000000000ULL ||
            (!s->hello && now_ns - s->born_ns > 5000000000ULL)) {
            struct sockaddr_storage a = s->addr;
            socklen_t al = s->alen;
            uint32_t id = s->id;
            kill_session(u, s);
            bye((struct sockaddr *)&a, al, id, ctx);
        }
    }
}

// ---- TX side ----

static atomic_ullong st_blobm;
uint64_t udp_stat_blobm(void) { return atomic_load(&st_blobm); }
void *sess_alloc_blob(session_t *s, size_t n) {
    (void)n;
    if (s->blobs) {
        void *p = s->blobs;
        s->blobs = *(void **)p;
        s->blobs_n--;
        return p;
    }
    atomic_fetch_add(&st_blobm, 1);
    return malloc(REL_MAX + 64);
}
void sess_free_blob(session_t *s, void *p) {
    if (s->blobs_n < 64) { // storms recycle fully; barrier-ordered, race-free
        *(void **)p = s->blobs;
        s->blobs = p;
        s->blobs_n++;
    } else {
        free(p);
    }
}
int sess_queue_rel(session_t *s, const uint8_t *frames, size_t n, uint32_t tick) {
    void *body = sess_alloc_blob(s, n);
    if (!body) return -1;
    memcpy(body, frames, n);
    if (s->uq_len == s->uq_cap) {
        size_t cap = s->uq_cap ? s->uq_cap * 2 : 8;
        void *q = malloc(cap * sizeof(*s->uq));
        if (!q) { sess_free_blob(s, body); return -1; }
        for (size_t i = 0; i < s->uq_len; i++) // unrotate into fresh array
            ((typeof(*s->uq) *)q)[i] = s->uq[(s->uq_head + i) % s->uq_cap];
        free(s->uq);
        s->uq = q;
        s->uq_cap = cap;
        s->uq_head = 0;
    }
    size_t at = (s->uq_head + s->uq_len++) % s->uq_cap;
    s->uq[at].seq = s->send_next++;
    s->uq[at].sent_tick = tick;
    s->uq[at].p = body;
    s->uq[at].len = (uint16_t)n;
    s->uq_bytes += n;
    return s->uq_bytes > MAX_BACKLOG ? -1 : 0;
}
void sess_ack(session_t *s, uint32_t ack) {
    while (s->uq_len && s->uq[s->uq_head].seq < ack) {
        sess_free_blob(s, s->uq[s->uq_head].p);
        s->uq_bytes -= s->uq[s->uq_head].len;
        s->uq_head = (s->uq_head + 1) % s->uq_cap;
        s->uq_len--;
    }
}
void sess_free_all(session_t *s) {
    for (size_t i = 0; i < s->uq_len; i++) {
        size_t at = (s->uq_head + i) % s->uq_cap;
        free(s->uq[at].p);
    }
    free(s->uq);
    s->uq = NULL; s->uq_len = s->uq_cap = s->uq_head = s->uq_bytes = 0;
    while (s->blobs) {
        void *p = s->blobs;
        s->blobs = *(void **)p;
        free(p);
    }
    for (int i = 0; i < s->ooo_n; i++) free(s->ooo[i].p);
    s->ooo_n = 0;
    buf_free(&s->stage);
}
size_t data_hdr(uint8_t *out, uint32_t session, uint32_t ack, uint32_t tick,
                uint32_t rel_next, uint8_t seg, uint8_t nseg) {
    out[0] = K_DATA;
    wr32le(out + 1, session);
    wr32le(out + 5, ack);
    wr32le(out + 9, tick);
    wr32le(out + 13, rel_next);
    out[17] = seg;
    out[18] = nseg;
    // nrel (bytes 19-20) filled by the packer
    return DATA_HDR;
}
