// Fan-out tests over loopback UDP: visibility, INFO/LEAVE, stagger, packing.
#include "fanout.h"
#include "tx.h"
#include "util.h"
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

static int fails = 0;
#define CHECK(cond, ...) do { \
    if (!(cond)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); \
        printf(__VA_ARGS__); printf("\n"); fails++; } \
} while (0)

typedef struct {
    uint32_t tick;
    uint8_t segs[64];
    uint8_t nseg;
    int ndgram;
    uint32_t infos[512]; int ninfo;
    uint32_t leaves[512]; int nleave;
    struct { uint32_t id; float x, y; } recs[2048]; int nrec;
    uint32_t rec_tick;
    int has_te, te_ok, te_seg, nte;
} snap_t;

static int info_cb(uint8_t op, const uint8_t *pl, size_t n, void *ctx) {
    snap_t *s = ctx;
    if (op == S_INFO && n >= 5) {
        rd_t r = {pl, n, 0};
        uint32_t id; const uint8_t *t; size_t m;
        if (rd_u32(&r, &id) && rd_str(&r, &t, &m) && s->ninfo < 512)
            s->infos[s->ninfo++] = id;
    } else if (op == S_LEAVE && n >= 6) {
        rd_t r = {pl, n, 0};
        uint32_t t; uint16_t m;
        if (rd_u32(&r, &t) && rd_u16(&r, &m)) {
            for (int i = 0; i < m && s->nleave < 512; i++) {
                uint32_t id;
                if (!rd_u32(&r, &id)) break;
                s->leaves[s->nleave++] = id;
            }
        }
    }
    return 1;
}

// Drain one client socket, merging all datagrams into s. Returns datagrams.
static int drain_cli(int sock, snap_t *s, uint32_t tick, float vx, float vy) {
    memset(s, 0, sizeof *s);
    s->tick = tick;
    uint8_t d[2048];
    int nd = 0;
    for (;;) {
        struct pollfd pfd = {sock, POLLIN, 0};
        if (poll(&pfd, 1, 10) <= 0) break; // quiescence: loopback is async
        ssize_t n = recv(sock, d, sizeof d, 0);
        if (n <= 0) break;
        nd++;
        if (n > DGRAM_MAX || d[0] != K_DATA) { CHECK(0, "dgram shape"); continue; }
        uint32_t t = rd32le(d + 9);
        if (t != tick) { CHECK(0, "tick stamp %u vs %u", t, tick); continue; }
        uint8_t seg = d[17], nseg = d[18];
        if (s->ndgram == 0) s->nseg = nseg;
        else if (s->nseg != nseg) CHECK(0, "nseg stable");
        if (seg < 64) s->segs[seg] = 1;
        uint16_t nrel = rd16le(d + 19);
        size_t p = DATA_HDR;
        for (int i = 0; i < nrel; i++) {
            if (p + 6 > (size_t)n) { CHECK(0, "rel trunc"); break; }
            uint16_t ml = rd16le(d + p + 4);
            p += 6;
            if (p + ml > (size_t)n) { CHECK(0, "rel body"); break; }
            frames_each(d + p, ml, s, info_cb);
            p += ml;
        }
        while (p + 2 <= (size_t)n) { // unreliable tail
            size_t fl = rd16le(d + p);
            if (!fl) break; // GSO padding
            if (p + 2 + fl > (size_t)n) { CHECK(0, "tail trunc"); break; }
            uint8_t op = d[p + 2];
            if (op == S_STATE) {
                rd_t r = {d + p + 3, fl - 1, 0};
                uint32_t st; uint16_t m;
                if (rd_u32(&r, &st) && rd_u16(&r, &m)) {
                    s->rec_tick = st;
                    if (st != tick) CHECK(0, "state tick %u", st);
                    for (int i = 0; i < m && s->nrec < 2048; i++) {
                        uint32_t id; float x, y; uint8_t f;
                        if (!rd_u32(&r, &id) || !rd_f32(&r, &x) || !rd_f32(&r, &y) || !rd_u8(&r, &f)) break;
                        float dx = x - vx, dy = y - vy;
                        if (dx * dx + dy * dy > 155.5f * 155.5f)
                            CHECK(0, "over-share id=%u", id);
                        s->recs[s->nrec].id = id;
                        s->recs[s->nrec].x = x; s->recs[s->nrec].y = y;
                        s->nrec++;
                    }
                }
            } else if (op == S_TICK_END) {
                rd_t r = {d + p + 3, fl - 1, 0};
                uint32_t tt, sq; float x, y; uint8_t f, l;
                if (rd_u32(&r, &tt) && rd_u32(&r, &sq) && rd_f32(&r, &x) &&
                    rd_f32(&r, &y) && rd_u8(&r, &f) && rd_u8(&r, &l) && rd_done(&r)) {
                    s->has_te = 1;
                    s->nte++;
                    s->te_ok = (tt == tick && x == vx && y == vy);
                    s->te_seg = seg;
                }
            }
            p += 2 + fl;
        }
        s->ndgram++;
    }
    for (int i = 0; i < s->nseg && i < 64; i++)
        if (!s->segs[i]) CHECK(0, "seg %d missing (nseg %d)", i, s->nseg);
    if (s->has_te && s->te_seg != s->nseg - 1)
        CHECK(0, "TICK_END in seg %d of %d (must be last)", s->te_seg, s->nseg);
    return nd;
}
static void flush_sock(int sock) { // discard loopback-delayed leftovers
    uint8_t d[2048];
    for (;;) {
        struct pollfd pfd = {sock, POLLIN, 0};
        if (poll(&pfd, 1, 10) <= 0) break;
        if (recv(sock, d, sizeof d, 0) <= 0) break;
    }
}

static int has_id(uint32_t *a, int n, uint32_t id) {
    for (int i = 0; i < n; i++)
        if (a[i] == id) return 1;
    return 0;
}
static int has_rec(snap_t *s, uint32_t id) {
    for (int i = 0; i < s->nrec; i++)
        if (s->recs[i].id == id) return 1;
    return 0;
}
static void check_vis_uniq(sim_t *s, uint16_t v, uint32_t t) {
    for (int p = 0; p < 4; p++) {
        size_t li = VISP(v, p);
        for (uint32_t i = 0; i < s->vis_n[li]; i++)
            for (int q = 0; q < 4; q++) {
                size_t lj = VISP(v, q);
                for (uint32_t j = 0; j < s->vis_n[lj]; j++) {
                    if (p == q && j <= i) continue;
                    CHECK(s->vis[li][i].slot != s->vis[lj][j].slot ||
                          s->vis[li][i].id != s->vis[lj][j].id,
                          "dup vis v=%u t=%u", v, t);
                }
            }
    }
}
static int mksock(struct sockaddr_in *addr) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) die("socket\n");
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(0x7F000001);
    if (bind(fd, (struct sockaddr *)&a, sizeof a)) die("bind\n");
    socklen_t l = sizeof *addr;
    if (getsockname(fd, (struct sockaddr *)addr, &l)) die("getsockname\n");
    int fl = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    return fd;
}
static void mksess(session_t *s, uint32_t id, int port, struct sockaddr_in *addr) {
    memset(s, 0, sizeof *s);
    s->id = id;
    memcpy(&s->addr, addr, sizeof *addr);
    s->alen = sizeof *addr;
    atomic_init(&s->recv_next, 1);
    atomic_init(&s->dead, false);
    atomic_init(&s->kill_req, false);
    s->send_next = 1;
    s->port = (uint8_t)port;
    s->slot = SLOT_NONE;
    buf_init(&s->stage);
}

int main(void) {
    setenv("VIS", "prev4", 1); // this scenario pins prev4 semantics (default is stamp)
    int fds[16];
    struct sockaddr_in faddr;
    for (int i = 0; i < 16; i++) fds[i] = mksock(&faddr);
    struct sockaddr_in aa, ba, ca, da;
    int ca_sock = mksock(&aa), cb_sock = mksock(&ba), cc_sock = mksock(&ca), cd_sock = mksock(&da);
    session_t sa, sb, sc, sd;
    mksess(&sa, 100, 0, &aa); mksess(&sb, 101, 1, &ba);
    mksess(&sc, 102, 2, &ca); mksess(&sd, 103, 1, &da);

    sim_t s;
    sim_init(&s, 42, 7);
    float x, y; uint32_t id;
    uint16_t A = sim_add(&s, &sa, "A", &x, &y, &id);
    uint16_t B = sim_add(&s, &sb, "B", &x, &y, &id);
    uint16_t C = sim_add(&s, &sc, "C", &x, &y, &id);
    CHECK(id == 3, "ids");
    s.xs[A] = 5000; s.ys[A] = 5000;   // viewer
    s.xs[B] = 5020; s.ys[B] = 5020;   // near (d=28)
    s.xs[C] = 5100; s.ys[C] = 5100;   // far (d=141)

    fan_init();
    tx_init(fds); // sync fallback (<512 online): sends inline for drain_cli
    fan_w_t *w = fan_w_new();
    snap_t snap;
    int infoed[8] = {0}; // ids A has INFO for (INFO-before-first-position)
    // ticks 0..9: near every tick, far on viewer's full ((t+1)%4==0)
    for (uint32_t t = 0; t < 10; t++) {
        if (t == 5) { // 3 KB reliable storm -> multi-datagram snapshot
            buf_t f; buf_init(&f);
            for (int i = 0; i < 100; i++) {
                char nm[16];
                snprintf(nm, sizeof nm, "X%d", i);
                s_info(&f, 1000 + i, nm, strlen(nm));
            }
            for (int k = 0; k < 3; k++)
                CHECK(sess_queue_rel(&sa, f.p, f.len, (uint32_t)-1) == 0, "storm queue");
            buf_free(&f);
        }
        fan_build(&s, t);
        fan_shard(w, &s, t, 0, 1, fds);
        drain_cli(ca_sock, &snap, t, 5000, 5000);
        CHECK(snap.has_te && snap.te_ok, "A tick_end t=%u", t);
        CHECK(has_rec(&snap, 2), "A sees B t=%u", t);
        // C (id 3, far at ~141u) records on its due ticks (t+id)%4==0 (prev4).
        int want_c = (t == 1 || t == 5 || t == 9);
        CHECK(has_rec(&snap, 3) == want_c, "A sees C t=%u", t);
        if (t == 0) CHECK(has_id(snap.infos, snap.ninfo, 2), "INFO B t0 (near immediate)");
        if (t == 1) CHECK(has_id(snap.infos, snap.ninfo, 3), "INFO C t1 (far on due)");
        if (t == 5) CHECK(snap.ndgram >= 3, "multi-dgram %d", snap.ndgram);
        for (int i = 0; i < snap.ninfo; i++) if (snap.infos[i] < 8) infoed[snap.infos[i]] = 1;
        for (int i = 0; i < snap.nrec; i++) CHECK(infoed[snap.recs[i].id], "INFO before pos id=%u t=%u", snap.recs[i].id, t);
        drain_cli(cb_sock, &snap, t, 5020, 5020);
        CHECK(snap.has_te, "B tick_end t=%u", t);
        drain_cli(cc_sock, &snap, t, 5100, 5100);
        CHECK(snap.has_te, "C tick_end t=%u", t);
        check_vis_uniq(&s, A, t); check_vis_uniq(&s, B, t); check_vis_uniq(&s, C, t);
    }
    // move C away: partial t=10 (C not due) keeps it, full t=11 leaves it
    s.xs[C] = 5170; s.ys[C] = 5000; // 170u from A: outside view, inside prev4 leave-scan band
    fan_build(&s, 10);
    fan_shard(w, &s, 10, 0, 1, fds);
    drain_cli(ca_sock, &snap, 10, 5000, 5000);
    CHECK(!has_id(snap.leaves, snap.nleave, 3), "LEAVE C waits for due");
    CHECK(snap.ndgram >= 3, "storm resend t10 (%d)", snap.ndgram);
    for (int i = 0; i < snap.ninfo; i++) if (snap.infos[i] < 8) infoed[snap.infos[i]] = 1;
    for (int i = 0; i < snap.nrec; i++) CHECK(infoed[snap.recs[i].id], "INFO before pos id=%u t=10", snap.recs[i].id);
    // slot reuse: remove B, add D (reuses slot); t=11 is A's full turn
    sim_remove(&s, B, 11);
    float dx, dy; uint32_t did;
    uint16_t D = sim_add(&s, &sd, "D", &dx, &dy, &did);
    s.last_join_tick = 11; // D joins now (re-arms prestamping)
    s.joined[D] = 11;
    CHECK(D == B && did == 4, "slot reuse D=%u id=%u", D, did);
    s.xs[D] = 5010; s.ys[D] = 5010;
    fan_build(&s, 11);
    fan_shard(w, &s, 11, 0, 1, fds);
    drain_cli(ca_sock, &snap, 11, 5000, 5000);
    CHECK(!has_id(snap.leaves, snap.nleave, 3), "LEAVE C waits for due t13");
    CHECK(!has_id(snap.leaves, snap.nleave, 2), "LEAVE old B waits for due t14");
    CHECK(has_id(snap.infos, snap.ninfo, 4) && has_rec(&snap, 4), "INFO new D");
    for (int i = 0; i < snap.ninfo; i++) if (snap.infos[i] < 8) infoed[snap.infos[i]] = 1;
    for (int i = 0; i < snap.nrec; i++) CHECK(infoed[snap.recs[i].id], "INFO before pos id=%u t=11", snap.recs[i].id);
    drain_cli(cd_sock, &snap, 11, 5010, 5010);
    CHECK(snap.has_te && snap.te_ok, "D tick_end");
    check_vis_uniq(&s, A, 11); check_vis_uniq(&s, D, 11);
    CHECK(fan_w_viewers(w) == 3 * 10 + 3 + 3, "viewers %llu", (unsigned long long)fan_w_viewers(w));
    // multi-shard: 4 workers serve A/C/D (slots 0/2/1) exactly once
    fan_w_t *w2[4];
    for (int i = 0; i < 4; i++) w2[i] = fan_w_new();
    flush_sock(ca_sock); flush_sock(cc_sock); flush_sock(cd_sock);
    fan_build(&s, 12);
    for (int i = 0; i < 4; i++) fan_shard(w2[i], &s, 12, i, 4, fds);
    drain_cli(ca_sock, &snap, 12, 5000, 5000);
    CHECK(snap.nte == 1, "A served once (%d)", snap.nte);
    drain_cli(cc_sock, &snap, 12, 5170, 5000);
    CHECK(snap.nte == 1, "C served once (%d)", snap.nte);
    drain_cli(cd_sock, &snap, 12, 5010, 5010);
    CHECK(snap.nte == 1, "D served once (%d)", snap.nte);
    // prev4 LEAVEs land on the targets' due ticks: C (id3) at 13, old B (id2) at 14
    fan_build(&s, 13);
    fan_shard(w, &s, 13, 0, 1, fds);
    drain_cli(ca_sock, &snap, 13, 5000, 5000);
    CHECK(has_id(snap.leaves, snap.nleave, 3) && !has_rec(&snap, 3), "LEAVE C due t13");
    fan_build(&s, 14);
    fan_shard(w, &s, 14, 0, 1, fds);
    drain_cli(ca_sock, &snap, 14, 5000, 5000);
    CHECK(has_id(snap.leaves, snap.nleave, 2), "LEAVE old B due t14");
    for (int i = 0; i < 4; i++) fan_w_free(w2[i]);

    for (int i = 0; i < 16; i++) close(fds[i]);
    close(ca_sock); close(cb_sock); close(cc_sock); close(cd_sock);
    sess_free_all(&sa); sess_free_all(&sb); sess_free_all(&sc); sess_free_all(&sd);
    sim_free(&s);
    fan_w_free(w);
    if (!fails) printf("test_fanout: all ok\n");
    return fails != 0;
}
