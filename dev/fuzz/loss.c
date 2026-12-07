// Loss-injection shim for soak tests (dev-only, never in the submission).
// Drops 0.1% of server-side traffic at seeded rates (~500x the official
// ~2e-6 loss, an order below the 0.5% miss budget). A dropped GSO bundle
// loses a whole per-viewer snapshot, so wire-realistic per-segment loss
// would be gentler still.
// Build: cc -shared -fPIC -O2 -o /tmp/loss.so loss.c -ldl
// Run: LD_PRELOAD=/tmp/loss.so LOSS_SEED=7 ./run.sh
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <time.h>
static uint64_t rng = 0x12345678;
static uint64_t ndrop_in, ndrop_out, n_in, n_out;

static uint64_t next(void) {
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return rng;
}
static void seed(void) {
    if (!rng) return;
    const char *e = getenv("LOSS_SEED");
    rng = e ? strtoull(e, NULL, 10) : 7;
    if (!rng) rng = 7;
}

__attribute__((constructor)) static void init(void) { seed(); }
__attribute__((destructor)) static void fini(void) {
    fprintf(stderr, "loss.so: dropped %llu/%llu in, %llu/%llu out\n",
            (unsigned long long)ndrop_in, (unsigned long long)n_in,
            (unsigned long long)ndrop_out, (unsigned long long)n_out);
}

int recvmmsg(int fd, struct mmsghdr *m, unsigned vlen, int flags,
             struct timespec *t) {
    static int (*real)(int, struct mmsghdr *, unsigned, int,
                       struct timespec *) = NULL;
    if (!real) real = dlsym(RTLD_NEXT, "recvmmsg");
    int got = real(fd, m, vlen, flags, t);
    if (got <= 0) return got;
    unsigned w = 0;
    for (int i = 0; i < got; i++) {
        n_in++;
        if (next() % 1000 < 1) {
            ndrop_in++;
            continue;
        }
        if (w != (unsigned)i) m[w] = m[i];
        w++;
    }
    return (int)w;
}

int sendmmsg(int fd, struct mmsghdr *m, unsigned vlen, int flags) {
    static int (*real)(int, struct mmsghdr *, unsigned, int) = NULL;
    if (!real) real = dlsym(RTLD_NEXT, "sendmmsg");
    unsigned w = 0;
    for (unsigned i = 0; i < vlen; i++) {
        n_out++;
        if (next() % 1000 < 1) {
            ndrop_out++;
            continue;
        }
        if (w != i) m[w] = m[i];
        w++;
    }
    if (!w) return (int)vlen; // all dropped: report success
    int rc = real(fd, m, w, flags);
    return rc < 0 ? rc : (int)vlen; // callers count short sends as drops
}

ssize_t sendto(int fd, const void *b, size_t n, int flags,
               const struct sockaddr *a, socklen_t l) {
    static ssize_t (*real)(int, const void *, size_t, int,
                           const struct sockaddr *, socklen_t) = NULL;
    if (!real) real = dlsym(RTLD_NEXT, "sendto");
    n_in++;
    if (next() % 1000 < 1) {
        ndrop_in++;
        return (ssize_t)n;
    }
    return real(fd, b, n, flags, a, l);
}
