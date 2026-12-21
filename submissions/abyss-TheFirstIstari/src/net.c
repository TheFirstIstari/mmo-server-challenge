// Network + threads. Linux-only (epoll, recvmmsg, timer cadence).
#include "net.h"
#include "fanout.h"
#include "game.h"
#include "terrain.h"
#include "tx.h"
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/ip.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <sched.h>
#include <stdlib.h>

#define NPORTS 16
#define RBATCH 256
#define RBUF 2048

static atomic_bool g_stop;

typedef struct {
    sim_t *sim;
    ring_t *rings;
    udp_rx_t **urx;
    int *fds;
    int n_rx, n_fan;
    fan_w_t **fanw;
    pthread_barrier_t bar;
    atomic_uint *rx_tick;
    int stats;
    session_t **zombies;
    size_t zn, zcap;
} net_t;

typedef struct {
    net_t *n;
    int id;
    int cpu; // pinned vCPU or -1
    int *ports;
    int nports;
} rx_arg_t;

typedef struct {
    net_t *n;
    int id;
    int cpu;
} fan_arg_t;

static void on_bye(const struct sockaddr *a, socklen_t l, uint32_t id, void *ctx) {
    int fd = *(int *)ctx;
    uint8_t b[5] = {K_BYE};
    wr32le(b + 1, id);
    sendto(fd, b, sizeof b, 0, a, l);
}

static void *rx_thread(void *arg) {
    rx_arg_t *r = arg;
    if (r->cpu >= 0) pin_self(r->cpu);
    net_t *n = r->n;
    int ep = epoll_create1(EPOLL_CLOEXEC);
    if (ep < 0) die("epoll\n");
    for (int i = 0; i < r->nports; i++) {
        struct epoll_event e = {.events = EPOLLIN, .data.u32 = (uint32_t)r->ports[i]};
        if (epoll_ctl(ep, EPOLL_CTL_ADD, n->fds[r->ports[i]], &e)) die("epoll add\n");
    }
    struct mmsghdr msgs[RBATCH];
    struct iovec iov[RBATCH];
    static __thread uint8_t bufs[RBATCH][RBUF];
    static __thread struct sockaddr_storage addrs[RBATCH];
    struct epoll_event evs[16];
    uint8_t reply[DGRAM_MAX];
    uint64_t last_sweep = 0;
    while (!atomic_load(&g_stop)) {
        int nev = epoll_wait(ep, evs, 16, 50);
        uint32_t tick = atomic_load(&n->rx_tick[r->id]);
        uint64_t now = now_ns();
        for (int e = 0; e < nev; e++) {
            int port = (int)evs[e].data.u32;
            for (;;) {
                for (int i = 0; i < RBATCH; i++) {
                    iov[i].iov_base = bufs[i];
                    iov[i].iov_len = RBUF;
                    msgs[i].msg_hdr.msg_name = &addrs[i];
                    msgs[i].msg_hdr.msg_namelen = sizeof addrs[i];
                    msgs[i].msg_hdr.msg_iov = &iov[i];
                    msgs[i].msg_hdr.msg_iovlen = 1;
                    msgs[i].msg_hdr.msg_control = NULL;
                    msgs[i].msg_hdr.msg_controllen = 0;
                    msgs[i].msg_len = 0;
                }
                int got = recvmmsg(n->fds[port], msgs, RBATCH, 0, NULL);
                if (got <= 0) break;
                for (int i = 0; i < got; i++) {
                    size_t rl = udp_on_dgram(n->urx[port], bufs[i], msgs[i].msg_len,
                                             (struct sockaddr *)&addrs[i],
                                             msgs[i].msg_hdr.msg_namelen, reply, tick, now);
                    if (rl)
                        sendto(n->fds[port], reply, rl, 0,
                               (struct sockaddr *)&addrs[i], msgs[i].msg_hdr.msg_namelen);
                }
            }
        }
        // Sweep at 4 Hz: a full table scan per wakeup burns MBs of bandwidth
        // at load, while timeouts are 5 s and kill_req tolerates 250 ms.
        if (now - last_sweep >= 250000000ULL) {
            last_sweep = now;
            for (int i = 0; i < r->nports; i++)
                udp_sweep(n->urx[r->ports[i]], tick, now, on_bye, &n->fds[r->ports[i]]);
        }
    }
    close(ep);
    return NULL;
}

static void zombie_push(net_t *n, session_t *s) {
    if (n->zn == n->zcap) {
        size_t nc = n->zcap ? n->zcap * 2 : 256;
        session_t **p = realloc(n->zombies, nc * sizeof *p);
        if (!p) die("zombie oom\n");
        n->zombies = p;
        n->zcap = nc;
    }
    n->zombies[n->zn++] = s;
}

static void apply_ev(net_t *n, ev_t *e, uint32_t tick) {
    sim_t *s = n->sim;
    session_t *sess = e->s;
    switch (e->kind) {
    case EV_MSG: {
        if (atomic_load(&sess->dead)) break;
        uint16_t slot = sess->slot;
        cmsg_t *m = &e->m;
        if (m->op == C_HELLO) {
            if (slot != SLOT_NONE) break; // duplicate HELLO: ignore
            float x, y; uint32_t id;
            slot = sim_add(s, sess, m->name, &x, &y, &id);
            if (slot == SLOT_NONE) { // server full (64k): drop
                atomic_store(&sess->kill_req, true);
                break;
            }
            s->last_join_tick = tick;
            s->joined[slot] = tick;
            const char *nm = s->names + (size_t)slot * 17;
            s_welcome(&sess->stage, id, tick, x, y, nm, strlen(nm));
            float hx, hy;
            sim_hotspot(s, tick, &hx, &hy);
            s_hotspot(&sess->stage, tick, hx, hy, HOTSPOT_RADIUS);
            game_on_join(s, slot, tick);
        }
        if (slot == SLOT_NONE) break;
        if (m->op == C_MOVE) {
            sim_move(s, slot, m->seq, m->dx, m->dy);
        } else if (m->op == C_USE) {
            uint16_t o; uint64_t b;
            if (sim_use(s, slot, tick, &o, &b)) {
                s_result(&sess->stage, m->seq, o, b);
                game_on_harvest(s, slot, tick, m->seq, o);
            } else
                s_reject(&sess->stage, C_USE, R_TOO_SOON);
        } else if (m->op == C_LAYER) {
            if (m->layer == s->layers[slot]) break; // same layer: harmless no-op
            if (m->layer >= 4) { s_reject(&sess->stage, C_LAYER, R_LAYER); break; }
            uint8_t bit = (uint8_t)(1u << m->layer);
            if (!(terrain_cell_f32(s->xs[slot], s->ys[slot]) & bit)) {
                s_reject(&sess->stage, C_LAYER, R_LAYER); // 16: map checked first
            } else if (!(s->unlocked[slot] & bit)) {
                s_reject(&sess->stage, C_LAYER, R_LAYER_LOCKED); // 17: locked
            } else {
                s->layers[slot] = m->layer; // applied before this tick's movement
            }
        }
        break;
    }
    case EV_EXT:
        if (sess->slot != SLOT_NONE && !atomic_load(&sess->dead))
            game_on_ext(s, sess->slot, tick, (uint8_t)e->aux, e->ext.p, e->ext.n);
        free(e->ext.p);
        break;
    case EV_ACK:
        sess_ack(sess, e->aux);
        break;
    case EV_CLOSE:
        if (sess->slot != SLOT_NONE) sim_remove(s, sess->slot, tick);
        zombie_push(n, sess);
        break;
    }
}

static void *fan_thread(void *arg) {
    fan_arg_t *f = arg;
    if (f->cpu >= 0) pin_self(f->cpu);
    net_t *n = f->n;
    extern atomic_uint g_tick;
    for (;;) {
        pthread_barrier_wait(&n->bar); // B1: pre-work done
        if (!atomic_load(&g_stop))
            fan_shard(n->fanw[f->id], n->sim, atomic_load(&g_tick), f->id, n->n_fan, n->fds);
        pthread_barrier_wait(&n->bar); // B2: shard done
        if (atomic_load(&g_stop)) break;
    }
    return NULL;
}

atomic_uint g_tick;

static void on_sig(int sig) {
    (void)sig;
    atomic_store(&g_stop, true);
}

static int mk_sock(int port) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) die("socket: %s\n", strerror(errno));
    int sz = 32 << 20;
    setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &sz, sizeof sz);
    sz = 16 << 20;
    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &sz, sizeof sz);
    int df = IP_PMTUDISC_DO; // skip hashed IP-id generation
    setsockopt(fd, IPPROTO_IP, IP_MTU_DISCOVER, &df, sizeof df);
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    if (bind(fd, (struct sockaddr *)&a, sizeof a)) die("bind %d: %s\n", port, strerror(errno));
    return fd;
}

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}
// Percentile (0..1000 per-mille) over the last `n` ring slots ending at tick-1.
static uint64_t hist_pct(const uint64_t *hist, uint32_t tick, uint32_t n, int permille) {
    if (!n) return 0;
    uint64_t tmp[120];
    for (uint32_t i = 0; i < n; i++) tmp[i] = hist[(tick - n + i) % 120];
    qsort(tmp, n, sizeof tmp[0], cmp_u64);
    size_t idx = (size_t)((uint64_t)n * (uint64_t)permille / 1000);
    if (idx >= n) idx = n - 1;
    return tmp[idx];
}

int net_run(cfg_t *cfg) {
    net_t n;
    memset(&n, 0, sizeof n);
    n.n_rx = cfg->n_rx; n.n_fan = cfg->n_fan;
    n.stats = cfg->stats;
    static sim_t sim;
    n.sim = &sim;
    terrain_load(); // ./terrain.txt if present, else open map
    sim_init(&sim, cfg->seed, cfg->rng_seed);
    game_init();
    fan_init();

    n.fds = malloc(NPORTS * sizeof *n.fds);
    n.urx = malloc(NPORTS * sizeof *n.urx);
    n.rings = malloc((size_t)n.n_rx * sizeof *n.rings);
    n.rx_tick = malloc((size_t)n.n_rx * sizeof *n.rx_tick);
    n.fanw = malloc((size_t)n.n_fan * sizeof *n.fanw);
    if (!n.fds || !n.urx || !n.rings || !n.rx_tick || !n.fanw) die("net oom\n");
    for (int i = 0; i < NPORTS; i++) n.fds[i] = mk_sock(cfg->port_base + i);
    tx_init(n.fds);
    uint64_t boot = now_ns();
    for (int i = 0; i < n.n_rx; i++) {
        if (ring_init(&n.rings[i], 16)) die("ring oom\n");
        atomic_init(&n.rx_tick[i], 0);
    }
    for (int i = 0; i < NPORTS; i++) {
        n.urx[i] = udp_rx_new(&n.rings[i % n.n_rx], boot ^ (uint64_t)(i + 1) * 0x9E3779B9u, boot);
        if (!n.urx[i]) die("urx oom\n");
        n.urx[i]->port_idx = (uint8_t)i;
    }
    for (int i = 0; i < n.n_fan; i++) n.fanw[i] = fan_w_new();

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    pthread_barrier_init(&n.bar, NULL, (unsigned)n.n_fan + 1);

    // Topology-aware pinning (PIN=off disables): order[] is primaries-first,
    // so tick/rx/fan claim physical cores before SMT siblings.
    int order[64];
    const char *epin = getenv("PIN");
    int norder = (!epin || strcmp(epin, "off")) ? cpu_order(order, 64) : 0;
    if (norder > 0) pin_self(order[0]);
    if (getenv("TICK_FIFO")) {
        struct sched_param sp = {.sched_priority = 1};
        sched_setscheduler(0, SCHED_FIFO, &sp); // experiment; input p95 is the guardrail
    }

    pthread_t *rx = malloc((size_t)n.n_rx * sizeof *rx);
    pthread_t *fan = malloc((size_t)n.n_fan * sizeof *fan);
    rx_arg_t *rxa = malloc((size_t)n.n_rx * sizeof *rxa);
    fan_arg_t *fana = malloc((size_t)n.n_fan * sizeof *fana);
    int (*ports)[16] = malloc((size_t)n.n_rx * sizeof *ports);
    for (int i = 0; i < n.n_rx; i++) {
        rxa[i].n = &n; rxa[i].id = i;
        rxa[i].cpu = norder > 0 ? order[(1 + i) % norder] : -1;
        rxa[i].ports = ports[i]; rxa[i].nports = 0;
        for (int p = 0; p < NPORTS; p++)
            if (p % n.n_rx == i) ports[i][rxa[i].nports++] = p;
        pthread_create(&rx[i], NULL, rx_thread, &rxa[i]);
    }
    for (int i = 0; i < n.n_fan; i++) {
        fana[i].n = &n; fana[i].id = i;
        fana[i].cpu = norder > 0 ? order[(1 + n.n_rx + i) % norder] : -1;
        pthread_create(&fan[i], NULL, fan_thread, &fana[i]);
    }

    struct timespec next;
    clock_gettime(CLOCK_MONOTONIC, &next);
    uint32_t tick = 0;
    uint64_t last_hk = (uint64_t)-1, last_stat = boot;
    uint32_t last_ptick = 0;
    uint64_t last_psc = 0, last_ppk = 0, last_ppk2 = 0, last_grw = 0, last_blobm = 0;
    uint64_t last_txt = 0, last_txc = 0, last_txb = 0;
    uint64_t md = 0, ms = 0, mf = 0; // per-tick maxima this second
    uint64_t ad = 0, as = 0, af = 0; // per-tick sums this second
    uint64_t mwake = 0, nlate = 0; // max wake lateness, ticks >10ms late
    uint64_t hist_d[120], hist_s[120], hist_f[120]; // last 120 ticks (6 s) per phase
    uint64_t last_sc_w[32] = {0}, last_pk2_w[32] = {0}; // per-worker spread deltas
    for (;;) {
        next.tv_nsec += 50000000;
        if (next.tv_nsec >= 1000000000) { next.tv_nsec -= 1000000000; next.tv_sec++; }
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
        uint64_t t0 = now_ns();
        { // wake lateness (steal/scheduler stalls hide here, not in fan)
            uint64_t due = (uint64_t)next.tv_sec * 1000000000ULL + (uint64_t)next.tv_nsec;
            uint64_t late = t0 > due ? t0 - due : 0;
            if (late > mwake) mwake = late;
            if (late > 10000000ULL) nlate++;
        }
        // zombies from last tick (no thread references them now)
        for (size_t i = 0; i < n.zn; i++) {
            sess_free_all(n.zombies[i]);
            free(n.zombies[i]);
        }
        n.zn = 0;
        // drain inputs
        ev_t e;
        for (int i = 0; i < n.n_rx; i++)
            while (ring_pop(&n.rings[i], &e)) apply_ev(&n, &e, tick);
        uint64_t t1 = now_ns();
        // hotspot broadcast on period change
        uint64_t hk = tick / HOTSPOT_EVERY;
        if (hk != last_hk) {
            last_hk = hk;
            float hx, hy;
            sim_hotspot(&sim, tick, &hx, &hy);
            for (uint32_t i = 0; i < sim.n; i++)
                if (sim.alive[i]) s_hotspot(&sim.sess[i]->stage, tick, hx, hy, HOTSPOT_RADIUS);
        }
        sim_step(&sim);
        game_tick(&sim, tick);
        fan_build(&sim, tick);
        uint64_t t2 = now_ns();
        for (int i = 0; i < n.n_rx; i++)
            atomic_store(&n.rx_tick[i], tick);
        atomic_store(&g_tick, tick);
        tx_tick_begin((int)fan_count());
        pthread_barrier_wait(&n.bar); // B1: fan-out runs
        pthread_barrier_wait(&n.bar); // B2: fan-out done
        uint64_t t3 = now_ns();
        if (t1 - t0 > md) md = t1 - t0;
        if (t2 - t1 > ms) ms = t2 - t1;
        if (t3 - t2 > mf) mf = t3 - t2;
        ad += t1 - t0; as += t2 - t1; af += t3 - t2;
        hist_d[tick % 120] = t1 - t0; hist_s[tick % 120] = t2 - t1; hist_f[tick % 120] = t3 - t2;
        if (n.stats && t3 - last_stat >= 1000000000ULL) {
            last_stat = t3; // KEEP! lost twice to block edits (spam + useless max)
            uint64_t txb = 0, txd = 0, psc = 0, ppk = 0, ppk2 = 0, ctx = 0, grw = 0;
            uint64_t rbig = 0, rmax = 0;
#ifdef FAN_INSTR
            fan_instr_t fi = {0};
#endif
            uint64_t wmin = UINT64_MAX, wmax = 0;
            int slow_w = -1;
            for (int i = 0; i < n.n_fan; i++) {
                txb += fan_w_bytes(n.fanw[i]);
                txd += fan_w_dgrams(n.fanw[i]);
                psc += fan_w_tscan(n.fanw[i]);
                ppk += fan_w_tpack(n.fanw[i]);
                ppk2 += fan_w_tpack2(n.fanw[i]);
                ctx += fan_w_content(n.fanw[i]);
                grw += fan_w_grows(n.fanw[i]);
                rbig += fan_w_relbig(n.fanw[i]);
                if (fan_w_relmax(n.fanw[i]) > rmax) rmax = fan_w_relmax(n.fanw[i]);
                uint64_t dw = (fan_w_tscan(n.fanw[i]) - last_sc_w[i]) +
                              (fan_w_tpack2(n.fanw[i]) - last_pk2_w[i]);
                last_sc_w[i] = fan_w_tscan(n.fanw[i]);
                last_pk2_w[i] = fan_w_tpack2(n.fanw[i]);
                if (dw < wmin) wmin = dw;
                if (dw > wmax) { wmax = dw; slow_w = i; }
#ifdef FAN_INSTR
                fan_instr_t g = fan_w_instr(n.fanw[i]);
                fi.filt += g.filt; fi.emit += g.emit; fi.due += g.due; fi.ret += g.ret;
                fi.cand += g.cand; fi.dscan += g.dscan; fi.dhit += g.dhit;
#endif
            }
            if (wmin == UINT64_MAX) wmin = 0;
            double nt = (double)(tick - last_ptick ? tick - last_ptick : 1);
            uint64_t blobm = udp_stat_blobm();
            uint64_t txc, txdr, txq, txt, txb2, txm;
            tx_stats(&txc, &txdr, &txq, &txt, &txb2, &txm);
            uint64_t qmaxw, waitns, lagns, nblk, pkvns, fluns;
            tx_stats_window(&qmaxw, &waitns, &lagns, &nblk, &pkvns, &fluns);
            int nsend = tx_nsenders();
            uint32_t hn = tick < 120 ? tick : 120;
            fprintf(stderr,
                    "tick=%u players=%u drain=%.1fms sim=%.1fms fan=%.1fms max=%.0f/%.0f/%.0f wake=%.0fms/%llu scan=%.1f pack=%.1f+%.1f send=%.1f tx=%lluMB/%lludg drop=%llu waste=%.0f%% grows=%llu blobm=%llu relbig=%llu relmax=%lluKB sndn=%llu sndavg=%lluKB sndmax=%lluKB txq=%llu fanp50=%.0f fanp95=%.0f lag=%.1fms wait=%.2fms/tick spread=%.1fms slow=%d qmaxw=%llu simp95=%.0f drainp95=%.0f pkv=%.1f flush=%.1f\n",
                    tick, fan_count(), ad / 1e6 / nt, as / 1e6 / nt, af / 1e6 / nt,
                    md / 1e6, ms / 1e6, mf / 1e6, mwake / 1e6, (unsigned long long)nlate,
                    (psc - last_psc) / 1e6 / nt / n.n_fan, (ppk - last_ppk) / 1e6 / nt / n.n_fan,
                    (ppk2 - last_ppk2) / 1e6 / nt / n.n_fan,
                    nsend ? (txt - last_txt) / 1e6 / nt / nsend : 0.0,
                    (unsigned long long)txb >> 20, (unsigned long long)txd,
                    (unsigned long long)txdr,
                    txb ? 100.0 * (1.0 - (double)ctx / txb) : 0.0,
                    (unsigned long long)(grw - last_grw) / (unsigned long long)nt,
                    (unsigned long long)(blobm - last_blobm) / (unsigned long long)nt,
                    (unsigned long long)rbig, (unsigned long long)rmax >> 10,
                    (unsigned long long)((txc - last_txc) / (unsigned long long)nt),
                    txc > last_txc ? (unsigned long long)((txb2 - last_txb) / (txc - last_txc)) >> 10 : 0,
                    (unsigned long long)txm >> 10, (unsigned long long)txq,
                    hist_pct(hist_f, tick, hn, 500) / 1e6, hist_pct(hist_f, tick, hn, 950) / 1e6,
                    nblk ? (double)lagns / (double)nblk / 1e6 : 0.0,
                    (double)waitns / 1e6 / nt,
                    (double)(wmax - wmin) / 1e6 / nt, slow_w,
                    (unsigned long long)qmaxw,
                    hist_pct(hist_s, tick, hn, 950) / 1e6, hist_pct(hist_d, tick, hn, 950) / 1e6,
                    nsend ? ((txt - last_txt) - (double)fluns) / 1e6 / nt / nsend : 0.0,
                    nsend ? (double)fluns / 1e6 / nt / nsend : 0.0);
#ifdef FAN_INSTR
            fprintf(stderr,
                    "  instr filt=%.1fms emit=%.1fms due=%.1fms ret=%.1fms cand=%.1fM duescan=%.1fM duehit=%.1fM\n",
                    fi.filt / 1e6 / (double)(tick ? tick : 1) / n.n_fan,
                    fi.emit / 1e6 / (double)(tick ? tick : 1) / n.n_fan,
                    fi.due / 1e6 / (double)(tick ? tick : 1) / n.n_fan,
                    fi.ret / 1e6 / (double)(tick ? tick : 1) / n.n_fan,
                    fi.cand / 1e6 / (double)(tick ? tick : 1) / n.n_fan,
                    fi.dscan / 1e6 / (double)(tick ? tick : 1) / n.n_fan,
                    fi.dhit / 1e6 / (double)(tick ? tick : 1) / n.n_fan);
#endif
            last_ptick = tick; last_psc = psc; last_ppk = ppk;
            last_grw = grw; last_blobm = blobm; last_ppk2 = ppk2;
            last_txt = txt; last_txc = txc; last_txb = txb2;
            md = ms = mf = ad = as = af = 0;
            mwake = 0; nlate = 0;
        }
        tick++;
        if (atomic_load(&g_stop)) break;
    }
    for (int i = 0; i < n.n_rx; i++) pthread_join(rx[i], NULL);
    for (int i = 0; i < n.n_fan; i++) pthread_join(fan[i], NULL);
    return 0;
}
