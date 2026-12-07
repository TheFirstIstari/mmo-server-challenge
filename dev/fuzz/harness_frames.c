// Fuzz: reliable-message frame walk + core message parse.
// Build on rig: clang -std=gnu11 -D_GNU_SOURCE -g -O1 -fsanitize=fuzzer,address,undefined \
//   -I submissions/abyss-TheFirstIstari/src harness_frames.c <src>/proto.c <src>/util.c -o /tmp/fz_frames
#include "proto.h"

static int cb(uint8_t op, const uint8_t *pl, size_t n, void *ctx) {
    (void)ctx;
    cmsg_t m;
    cmsg_parse(op, pl, n, &m);
    return 1;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size > 4096) return 0;
    frames_each(data, size, NULL, cb);
    return 0;
}
