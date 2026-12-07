// Fuzz: UDP datagram classifier (handshake + DATA + reliability intake).
// Build on rig: clang -std=gnu11 -D_GNU_SOURCE -g -O1 -fsanitize=fuzzer,address,undefined \
//   -I submissions/abyss-TheFirstIstari/src harness_dgram.c <src>/udp.c <src>/proto.c <src>/util.c -o /tmp/fz_dgram
#include "udp.h"
#include "util.h"

static udp_rx_t *U;
static ring_t R;
static struct sockaddr_in A1, A2;
static uint64_t now;
static uint8_t reply[2048];

static void noop_bye(const struct sockaddr *a, socklen_t l, uint32_t id,
                     void *c) {
    (void)a; (void)l; (void)id; (void)c;
}

__attribute__((constructor)) static void setup(void) {
    ring_init(&R, 8);
    U = udp_rx_new(&R, 0x1234, 1000000000ULL);
    memset(&A1, 0, sizeof A1);
    A1.sin_family = AF_INET;
    A1.sin_port = 1111;
    A1.sin_addr.s_addr = 0x0100007f;
    A2 = A1;
    A2.sin_port = 2222;
    now = 2000000000ULL;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size < 2 || size > 2048) return 0;
    // alternate peer addresses so table insert/remove/lookup all trigger
    const struct sockaddr *a =
        (data[0] & 1) ? (const struct sockaddr *)&A1 : (const struct sockaddr *)&A2;
    now += 1000000ULL; // 1 ms per datagram: sweep/timeout paths move
    udp_on_dgram(U, data, size, a, sizeof A1, reply,
                 (uint32_t)(now / 50000000ULL), now);
    if ((now % 37) == 0) udp_sweep(U, 0, now, noop_bye, NULL);
    // drain ring so a full ring (session-kill path) is reachable, not stuck
    ev_t e;
    while (ring_pop(&R, &e))
        if (e.kind == EV_EXT) free(e.ext.p);
    return 0;
}
