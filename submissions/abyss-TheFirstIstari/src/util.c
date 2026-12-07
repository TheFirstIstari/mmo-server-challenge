// xxh32 (short-input path is all we need, but keep it complete).
#include "util.h"

uint32_t xxh32(const void *data, size_t len, uint32_t seed) {
    static const uint32_t P1 = 2654435761U, P2 = 2246822519U, P3 = 3266489917U,
                           P4 = 668265263U, P5 = 374761393U;
    const uint8_t *p = data;
    uint32_t h;
    if (len >= 16) {
        uint32_t v1 = seed + P1 + P2, v2 = seed + P2, v3 = seed, v4 = seed - P1;
        while (len >= 16) {
            uint32_t k;
            memcpy(&k, p, 4); v1 = (v1 + k * P2); v1 = (v1 << 13) | (v1 >> 19); v1 *= P1; p += 4;
            memcpy(&k, p, 4); v2 = (v2 + k * P2); v2 = (v2 << 13) | (v2 >> 19); v2 *= P1; p += 4;
            memcpy(&k, p, 4); v3 = (v3 + k * P2); v3 = (v3 << 13) | (v3 >> 19); v3 *= P1; p += 4;
            memcpy(&k, p, 4); v4 = (v4 + k * P2); v4 = (v4 << 13) | (v4 >> 19); v4 *= P1; p += 4;
            len -= 16;
        }
        h = ((v1 << 1) | (v1 >> 31)) + ((v2 << 7) | (v2 >> 25)) +
            ((v3 << 12) | (v3 >> 20)) + ((v4 << 18) | (v4 >> 14));
    } else {
        h = seed + P5;
    }
    h += (uint32_t)(p - (const uint8_t *)data) + (uint32_t)len;
    while (len >= 4) {
        uint32_t k;
        memcpy(&k, p, 4);
        h = (((h + k * P3) << 17) | ((h + k * P3) >> 15)) * P4;
        p += 4;
        len -= 4;
    }
    while (len--) {
        h += (uint32_t)*p++ * P5;
        h = ((h << 11) | (h >> 21)) * P1;
    }
    h ^= h >> 15; h *= P2; h ^= h >> 13; h *= P3; h ^= h >> 16;
    return h;
}
