// Transport tests: scripted handshake/DATA vectors against udp_on_dgram.
#include "udp.h"
#include "util.h"

static int fails = 0;
#define CHECK(cond, ...) do { \
    if (!(cond)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); \
        printf(__VA_ARGS__); printf("\n"); fails++; } \
} while (0)

static ring_t ring;
static udp_rx_t *u;
static uint64_t now_ns_;
static session_t *seen[16];
static int nseen;

static void mkaddr(struct sockaddr_in *a, int port) {
    memset(a, 0, sizeof *a);
    a->sin_family = AF_INET;
    a->sin_addr.s_addr = htonl(0x7F000001);
    a->sin_port = htons((uint16_t)port);
}
static int drain(ev_t *out, int cap) {
    int n = 0;
    while (n < cap && ring_pop(&ring, &out[n])) {
        if (out[n].kind == EV_EXT) free(out[n].ext.p);
        if (nseen < 16 && out[n].s) {
            int dup = 0;
            for (int i = 0; i < nseen; i++)
                if (seen[i] == out[n].s) dup = 1;
            if (!dup) seen[nseen++] = out[n].s;
        }
        n++;
    }
    return n;
}
// full handshake for a port; returns session id (0 = failed)
static uint32_t handshake(int port, uint64_t nonce) {
    struct sockaddr_in a;
    mkaddr(&a, port);
    uint8_t hello[32] = {K_HELLO};
    wr64le(hello + 1, nonce);
    uint8_t rep[64];
    size_t rl = udp_on_dgram(u, hello, sizeof hello, (struct sockaddr *)&a,
                             sizeof a, rep, 0, now_ns_);
    if (rl != 17 || rep[0] != K_CHALLENGE || rd64le(rep + 1) != nonce) return 0;
    uint8_t conn[17] = {K_CONNECT};
    memcpy(conn + 1, rep + 1, 16); // nonce + cookie
    ev_t ev[4];
    rl = udp_on_dgram(u, conn, sizeof conn, (struct sockaddr *)&a, sizeof a,
                      rep, 0, now_ns_);
    if (rl != 13 || rep[0] != K_ACCEPT) return 0;
    if (drain(ev, 4) != 1 || ev[0].kind != EV_CONN) return 0;
    return rd32le(rep + 9);
}
static size_t data_msg(uint8_t *out, uint32_t sess, uint32_t ack, uint16_t nrel) {
    size_t p = data_hdr(out, sess, ack, 0, 99, 0, 1);
    wr16le(out + 19, nrel);
    return p;
}

static int nbyes;
static void bye_cb(const struct sockaddr *a, socklen_t l, uint32_t id, void *c) {
    (void)a; (void)l; (void)id; (void)c;
    nbyes++;
}

int main(void) {
    ring_init(&ring, 16);
    now_ns_ = 1000000000ULL;
    u = udp_rx_new(&ring, 0x1234, now_ns_);
    ev_t ev[8];
    uint8_t rep[64];

    // HELLO too short: dropped, stateless
    {
        struct sockaddr_in a;
        mkaddr(&a, 5000);
        uint8_t h[16] = {K_HELLO};
        CHECK(udp_on_dgram(u, h, sizeof h, (struct sockaddr *)&a, sizeof a, rep, 0, now_ns_) == 0, "short hello");
        CHECK(u->n_sess == 0, "stateless hello");
    }
    // bad cookie CONNECT: dropped
    {
        struct sockaddr_in a;
        mkaddr(&a, 5001);
        uint8_t c[17] = {K_CONNECT};
        wr64le(c + 1, 7); wr64le(c + 9, 0xDEAD);
        CHECK(udp_on_dgram(u, c, sizeof c, (struct sockaddr *)&a, sizeof a, rep, 0, now_ns_) == 0, "bad cookie");
        CHECK(u->n_sess == 0, "no session");
    }
    uint32_t sid = handshake(5010, 0xAAA);
    CHECK(sid != 0 && u->n_sess == 1, "handshake sid=%u", sid);
    // same CONNECT again: ACCEPT repeated, no dup session/event
    {
        struct sockaddr_in a;
        mkaddr(&a, 5010);
        uint8_t hello[32] = {K_HELLO};
        wr64le(hello + 1, 0xAAA);
        udp_on_dgram(u, hello, sizeof hello, (struct sockaddr *)&a, sizeof a, rep, 0, now_ns_);
        uint8_t c[17] = {K_CONNECT};
        memcpy(c + 1, rep + 1, 16);
        size_t rl = udp_on_dgram(u, c, sizeof c, (struct sockaddr *)&a, sizeof a, rep, 0, now_ns_);
        CHECK(rl == 13 && rd32le(rep + 9) == sid && u->n_sess == 1, "accept repeat");
        CHECK(drain(ev, 8) == 0, "no dup event");
    }
    // DATA carrying HELLO seq 1 -> MSG + ACK
    {
        struct sockaddr_in a;
        mkaddr(&a, 5010);
        buf_t f; buf_init(&f);
        size_t at = frame_begin(&f, C_HELLO); put_str(&f, "Zed9", 4); frame_end(&f, at);
        uint8_t d[256];
        size_t p = data_msg(d, sid, 1, 1);
        wr32le(d + p, 1); wr16le(d + p + 4, (uint16_t)f.len);
        memcpy(d + p + 6, f.p, f.len);
        size_t rl = udp_on_dgram(u, d, p + 6 + f.len, (struct sockaddr *)&a, sizeof a, rep, 0, now_ns_);
        CHECK(rl == 0, "data no reply");
        int n = drain(ev, 8);
        CHECK(n == 2 && ev[0].kind == EV_MSG && ev[0].m.op == C_HELLO &&
                  !strcmp(ev[0].m.name, "Zed9") && ev[1].kind == EV_ACK && ev[1].aux == 1,
              "hello msg+ack n=%d", n);
        buf_free(&f);
    }
    // duplicate seq 1: no new MSG
    {
        struct sockaddr_in a;
        mkaddr(&a, 5010);
        buf_t f; buf_init(&f);
        size_t at = frame_begin(&f, C_USE); put_u32(&f, 9); frame_end(&f, at);
        uint8_t d[256];
        size_t p = data_msg(d, sid, 1, 1);
        wr32le(d + p, 1); wr16le(d + p + 4, (uint16_t)f.len);
        memcpy(d + p + 6, f.p, f.len);
        udp_on_dgram(u, d, p + 6 + f.len, (struct sockaddr *)&a, sizeof a, rep, 0, now_ns_);
        int n = drain(ev, 8);
        CHECK(n == 1 && ev[0].kind == EV_ACK, "dup only acks n=%d", n);
        buf_free(&f);
    }
    // OOO: seq 3 stashed, then 2+3 delivered in order
    {
        struct sockaddr_in a;
        mkaddr(&a, 5010);
        buf_t f2, f3;
        buf_init(&f2); buf_init(&f3);
        size_t at = frame_begin(&f2, C_MOVE); put_u32(&f2, 2); put_f32(&f2, 1); put_f32(&f2, 0);
        frame_end(&f2, at);
        at = frame_begin(&f3, C_USE); put_u32(&f3, 3); frame_end(&f3, at);
        uint8_t d[256];
        size_t p = data_msg(d, sid, 1, 1);
        wr32le(d + p, 3); wr16le(d + p + 4, (uint16_t)f3.len);
        memcpy(d + p + 6, f3.p, f3.len);
        udp_on_dgram(u, d, p + 6 + f3.len, (struct sockaddr *)&a, sizeof a, rep, 0, now_ns_);
        int n = drain(ev, 8);
        CHECK(n == 1 && ev[0].kind == EV_ACK, "ooo stash n=%d", n);
        p = data_msg(d, sid, 1, 1);
        wr32le(d + p, 2); wr16le(d + p + 4, (uint16_t)f2.len);
        memcpy(d + p + 6, f2.p, f2.len);
        udp_on_dgram(u, d, p + 6 + f2.len, (struct sockaddr *)&a, sizeof a, rep, 0, now_ns_);
        n = drain(ev, 8);
        CHECK(n == 3 && ev[0].kind == EV_MSG && ev[0].m.op == C_MOVE &&
                  ev[1].kind == EV_MSG && ev[1].m.op == C_USE && ev[2].kind == EV_ACK,
              "ooo order n=%d", n);
        buf_free(&f2); buf_free(&f3);
    }
    // wrong session id: silent drop
    {
        struct sockaddr_in a;
        mkaddr(&a, 5010);
        uint8_t d[32] = {K_DATA};
        wr32le(d + 1, sid + 999);
        CHECK(udp_on_dgram(u, d, 21, (struct sockaddr *)&a, sizeof a, rep, 0, now_ns_) == 0, "stray id");
        CHECK(drain(ev, 8) == 0, "stray silent");
    }
    // malformed: nrel overrun, zero-len msg, trailing partial, bad op
    {
        struct sockaddr_in a;
        mkaddr(&a, 5010);
        uint8_t d[64] = {K_DATA};
        wr32le(d + 1, sid); wr16le(d + 19, 5);
        size_t rl = udp_on_dgram(u, d, 30, (struct sockaddr *)&a, sizeof a, rep, 0, now_ns_);
        CHECK(rl == 5 && rep[0] == K_BYE, "nrel overrun kills");
        int n = drain(ev, 8);
        CHECK(n == 1 && ev[0].kind == EV_CLOSE, "close emitted");
        CHECK(u->n_sess == 0, "detached");
        // further DATA from that addr: dropped (no session)
        CHECK(udp_on_dgram(u, d, 21, (struct sockaddr *)&a, sizeof a, rep, 0, now_ns_) == 0, "dead silent");
    }
    // MOVE before HELLO on a fresh session: killed
    {
        uint32_t s2 = handshake(5020, 0xBBB);
        CHECK(s2 != 0, "handshake2");
        struct sockaddr_in a;
        mkaddr(&a, 5020);
        buf_t f; buf_init(&f);
        size_t at = frame_begin(&f, C_MOVE); put_u32(&f, 1); put_f32(&f, 0); put_f32(&f, 1);
        frame_end(&f, at);
        uint8_t d[256];
        size_t p = data_msg(d, s2, 1, 1);
        wr32le(d + p, 1); wr16le(d + p + 4, (uint16_t)f.len);
        memcpy(d + p + 6, f.p, f.len);
        size_t rl = udp_on_dgram(u, d, p + 6 + f.len, (struct sockaddr *)&a, sizeof a, rep, 0, now_ns_);
        CHECK(rl == 5, "move-first kills");
        drain(ev, 8);
        buf_free(&f);
    }
    // zero tail padding ok; garbage overrun tail kills
    {
        uint32_t s3 = handshake(5030, 0xCCC);
        struct sockaddr_in a;
        mkaddr(&a, 5030);
        buf_t f; buf_init(&f);
        size_t at = frame_begin(&f, C_HELLO); put_str(&f, "Pad", 3); frame_end(&f, at);
        uint8_t d[256];
        size_t p = data_msg(d, s3, 1, 1);
        wr32le(d + p, 1); wr16le(d + p + 4, (uint16_t)f.len);
        memcpy(d + p + 6, f.p, f.len);
        p += 6 + f.len;
        memset(d + p, 0, 8); // GSO-style zero padding
        udp_on_dgram(u, d, p + 8, (struct sockaddr *)&a, sizeof a, rep, 0, now_ns_);
        int n = drain(ev, 8);
        CHECK(n == 2 && ev[0].kind == EV_MSG, "padded tail ok n=%d", n);
        // garbage overrun
        d[p] = 90; d[p + 1] = 0;
        size_t rl = udp_on_dgram(u, d, p + 4, (struct sockaddr *)&a, sizeof a, rep, 0, now_ns_);
        CHECK(rl == 5, "tail overrun kills");
        drain(ev, 8);
        buf_free(&f);
    }
    // extension frame -> EV_EXT with copied payload
    {
        uint32_t s4 = handshake(5040, 0xDDD);
        struct sockaddr_in a;
        mkaddr(&a, 5040);
        buf_t f; buf_init(&f);
        size_t at = frame_begin(&f, C_HELLO); put_str(&f, "Ex", 2); frame_end(&f, at);
        at = frame_begin(&f, 0xA3); put_str(&f, "yo", 2); frame_end(&f, at);
        uint8_t d[256];
        size_t p = data_msg(d, s4, 1, 1);
        wr32le(d + p, 1); wr16le(d + p + 4, (uint16_t)f.len);
        memcpy(d + p + 6, f.p, f.len);
        udp_on_dgram(u, d, p + 6 + f.len, (struct sockaddr *)&a, sizeof a, rep, 0, now_ns_);
        int n = drain(ev, 8);
        CHECK(n == 3 && ev[0].kind == EV_MSG && ev[1].kind == EV_EXT && ev[1].aux == 0xA3 &&
                  ev[1].ext.n == 3 && ev[2].kind == EV_ACK,
              "ext event n=%d", n);
        buf_free(&f);
        // BYE closes, no reply
        uint8_t b[5] = {K_BYE};
        wr32le(b + 1, s4);
        CHECK(udp_on_dgram(u, b, sizeof b, (struct sockaddr *)&a, sizeof a, rep, 0, now_ns_) == 0, "bye silent");
        n = drain(ev, 8);
        CHECK(n == 1 && ev[0].kind == EV_CLOSE, "bye closes");
    }
    // sweep: idle timeout + kill_req + HELLO grace
    {
        nbyes = 0;
        uint32_t s5 = handshake(5050, 0xEEE);
        (void)s5;
        now_ns_ += 6000000000ULL; // +6 s, no traffic
        udp_sweep(u, 999, now_ns_, bye_cb, NULL);
        CHECK(nbyes == 1 && u->n_sess == 0, "idle sweep byes=%d", nbyes);
        CHECK(drain(ev, 8) == 1, "sweep close");
    }
    // rate cap: 257 datagrams in one tick kills
    {
        uint32_t s6 = handshake(5060, 0xFFF);
        struct sockaddr_in a;
        mkaddr(&a, 5060);
        uint8_t d[32] = {K_DATA};
        wr32le(d + 1, s6); wr16le(d + 19, 0);
        size_t rl = 0;
        for (int i = 0; i < 257; i++)
            rl = udp_on_dgram(u, d, 21, (struct sockaddr *)&a, sizeof a, rep, 7, now_ns_);
        CHECK(rl == 5, "rate kills");
        drain(ev, 8);
    }
    // TX queue + ack + header layout
    {
        session_t s;
        memset(&s, 0, sizeof s);
        s.send_next = 1;
        uint8_t body[100];
        memset(body, 0xAB, sizeof body);
        CHECK(sess_queue_rel(&s, body, 100, 10) == 0, "queue1");
        CHECK(sess_queue_rel(&s, body, 50, 10) == 0, "queue2");
        CHECK(s.send_next == 3 && s.uq_bytes == 150, "queue state");
        sess_ack(&s, 2);
        CHECK(s.uq_len == 1 && s.uq_bytes == 50, "ack pops");
        sess_ack(&s, 99);
        CHECK(s.uq_len == 0 && s.uq_bytes == 0, "ack all");
        uint8_t h[32];
        CHECK(data_hdr(h, 0x11223344, 5, 6, 7, 2, 3) == 21, "hdr len");
        CHECK(h[0] == K_DATA && rd32le(h + 1) == 0x11223344 && rd32le(h + 5) == 5 &&
                  rd32le(h + 9) == 6 && rd32le(h + 13) == 7 && h[17] == 2 && h[18] == 3,
              "hdr layout");
        sess_free_all(&s);
    }

    for (int i = 0; i < nseen; i++) { sess_free_all(seen[i]); free(seen[i]); }
    udp_rx_free(u);
    free(ring.buf);
    if (!fails) printf("test_udp: all ok\n");
    return fails != 0;
}
