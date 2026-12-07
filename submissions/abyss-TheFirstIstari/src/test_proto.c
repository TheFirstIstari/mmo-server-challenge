// Unit tests: codec round-trips, malformed inputs, fuzz smoke. Zero deps.
#include "proto.h"
#include "util.h"

static int fails = 0;
#define CHECK(cond, ...) do { \
    if (!(cond)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); \
        printf(__VA_ARGS__); printf("\n"); fails++; } \
} while (0)

static int count_cb(uint8_t op, const uint8_t *pl, size_t n, void *ctx) {
    (void)pl; (void)n;
    int *v = ctx;
    v[op >= 128 ? 1 : 0]++;
    return 1;
}

int main(void) {
    // server builders produce parseable frames
    buf_t b;
    buf_init(&b);
    s_welcome(&b, 7, 100, 1.5f, 2.5f, "SaltySam", 8);
    s_result(&b, 3, 2, 12345);
    s_hotspot(&b, 1200, 5000.f, 5000.f, 200.f);
    s_tick_end(&b, 100, 9, 1.5f, 2.5f, 0x43, 0);
    s_reject(&b, C_USE, R_TOO_SOON);
    s_info(&b, 9, "Bo1", 3);
    size_t sp = s_state_begin(&b, 100);
    s_state_rec(&b, 9, 10.f, 20.f, 1);
    s_state_end(&b, sp, 2);
    size_t lp = s_leave_begin(&b, 100);
    put_u32(&b, 11); put_u32(&b, 12);
    s_leave_end(&b, lp, 2);
    int cnt[2] = {0, 0};
    ptrdiff_t used = frames_each(b.p, b.len, cnt, count_cb);
    CHECK(used == (ptrdiff_t)b.len, "walk %td vs %zu", used, b.len);
    CHECK(cnt[1] == 8, "server frames %d", cnt[1]);

    // spot-parse WELCOME and STATE
    {
        rd_t fr = {b.p, b.len, 0};
        uint16_t fl; uint8_t op;
        rd_u16(&fr, &fl); rd_u8(&fr, &op);
        CHECK(op == S_WELCOME && fl == 1 + 4 + 4 + 4 + 4 + 1 + 8, "welcome len");
        rd_t r = {fr.p + fr.pos, fl - 1, 0};
        uint32_t id, tick; float x, y; const uint8_t *s; size_t m;
        CHECK(rd_u32(&r, &id) && id == 7, "welcome id");
        CHECK(rd_u32(&r, &tick) && tick == 100, "welcome tick");
        CHECK(rd_f32(&r, &x) && x == 1.5f, "welcome x");
        CHECK(rd_f32(&r, &y) && y == 2.5f, "welcome y");
        CHECK(rd_str(&r, &s, &m) && m == 8 && !memcmp(s, "SaltySam", 8), "welcome name");
        CHECK(rd_done(&r), "welcome trailing");
    }

    // client messages round-trip
    {
        buf_t c; buf_init(&c);
        size_t a = frame_begin(&c, C_HELLO); put_str(&c, "Bo1", 3); frame_end(&c, a);
        a = frame_begin(&c, C_MOVE); put_u32(&c, 5); put_f32(&c, 1); put_f32(&c, 0); frame_end(&c, a);
        a = frame_begin(&c, C_USE); put_u32(&c, 6); frame_end(&c, a);
        a = frame_begin(&c, C_LAYER); put_u32(&c, 7); put_u8(&c, 1); frame_end(&c, a);
        a = frame_begin(&c, 0xA3); put_str(&c, "hi", 2); frame_end(&c, a); // extension
        size_t p = 0;
        int seen = 0;
        while (p + 2 <= c.len) {
            size_t L = rd16le(c.p + p);
            CHECK(L > 0, "zero len");
            uint8_t op = c.p[p + 2];
            cmsg_t m;
            int r = cmsg_parse(op, c.p + p + 3, L - 1, &m);
            if (op == C_HELLO) { CHECK(r == 1 && !strcmp(m.name, "Bo1"), "hello"); }
            if (op == C_MOVE) { CHECK(r == 1 && m.seq == 5 && m.dx == 1.f, "move"); }
            if (op == C_USE) { CHECK(r == 1 && m.seq == 6, "use"); }
            if (op == C_LAYER) { CHECK(r == 1 && m.seq == 7 && m.layer == 1, "layer"); }
            if (op == 0xA3) { CHECK(r == -1, "ext passthrough"); }
            seen++;
            p += 2 + L;
        }
        CHECK(seen == 5, "client frames %d", seen);
        buf_free(&c);
    }

    // malformed core frames -> 0 (drop client)
    {
        cmsg_t m;
        uint8_t short_move[] = {5, 0, 0, 0, 0, 0, 128, 63}; // seq + dx, missing dy
        CHECK(cmsg_parse(C_MOVE, short_move, sizeof short_move, &m) == 0, "short move");
        uint8_t trail[] = {6, 0, 0, 0, 0xFF};
        CHECK(cmsg_parse(C_USE, trail, sizeof trail, &m) == 0, "trailing use");
        CHECK(cmsg_parse(0x05, trail, 1, &m) == 0, "unknown core op");
        CHECK(cmsg_parse(0x7F, trail, 1, &m) == 0, "unknown core op 2");
        uint8_t badstr[] = {9, 'a'}; // str len overruns
        CHECK(cmsg_parse(C_HELLO, badstr, sizeof badstr, &m) == 0, "hello overrun");
    }

    // names
    {
        char out[17];
        CHECK(name_clean((uint8_t *)"Bo1", 3, out) == 3 && !strcmp(out, "Bo1"), "name ok");
        CHECK(name_clean((uint8_t *)"a!b@c#", 6, out) == 3 && !strcmp(out, "abc"), "name strip");
        CHECK(name_clean((uint8_t *)"!!!", 3, out) == -1, "name empty");
        CHECK(name_clean((uint8_t *)"0123456789abcdefg", 17, out) == -1, "name long");
        CHECK(name_clean((uint8_t *)"a b_c-d.e", 8, out) == 8, "name punct");
    }

    // zero-length frame + partial tail handling in stream walk
    {
        uint8_t z[] = {0, 0, 0x82};
        CHECK(frames_each(z, sizeof z, cnt, count_cb) == -1, "zero len stops");
        uint8_t part[] = {5, 0, 0x82, 1};
        CHECK(frames_each(part, sizeof part, cnt, count_cb) == 0, "partial tail");
    }

    // fuzz smoke: random bytes never crash, always decide
    {
        rng_t r = {0x12345};
        uint8_t tmp[64];
        cmsg_t m;
        for (int i = 0; i < 200000; i++) {
            size_t n = 1 + rng_below(&r, (uint32_t)sizeof tmp);
            for (size_t k = 0; k < n; k++) tmp[k] = (uint8_t)rng_below(&r, 256);
            uint8_t op = tmp[0];
            (void)cmsg_parse(op, tmp + 1, n - 1, &m);
            (void)frames_each(tmp, n, cnt, count_cb);
        }
    }

    // rng_below stays in range (regression: 64-bit overflow)
    {
        rng_t r = {0xDEAD};
        CHECK(rng_below(&r, 1) == 0, "below(1)");
        for (int i = 0; i < 100000; i++)
            if (rng_below(&r, 1000) >= 1000) { CHECK(0, "below(1000) range"); break; }
    }

    // xxh32 sanity (matches reference: "" seed 0 = 0x02cc5d05)
    CHECK(xxh32("", 0, 0) == 0x02CC5D05U, "xxh32 empty %08x", xxh32("", 0, 0));
    CHECK(xxh32("abc", 3, 0) == 0x32D153FFU, "xxh32 abc");

    // fixed buffer overflow is reported, not silent
    {
        uint8_t mem[16];
        buf_t f;
        buf_init_fixed(&f, mem, sizeof mem);
        CHECK(buf_reserve(&f, 17) == -1, "fixed overflow");
    }

    buf_free(&b);
    if (!fails) printf("test_proto: all ok\n");
    return fails != 0;
}
