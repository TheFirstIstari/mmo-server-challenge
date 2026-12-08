// Core frame codec.
#include "proto.h"
#include "util.h"

void buf_init(buf_t *b) { b->p = NULL; b->len = b->cap = 0; }
void buf_free(buf_t *b) { free(b->p); b->p = NULL; b->len = b->cap = 0; }
static void buf_reserve(buf_t *b, size_t extra) {
    if (b->len + extra <= b->cap) return;
    size_t cap = b->cap ? b->cap * 2 : 256;
    while (cap < b->len + extra) cap *= 2;
    uint8_t *p = realloc(b->p, cap);
    if (!p) die("buf oom\n");
    b->p = p; b->cap = cap;
}
size_t frame_begin(buf_t *b, uint8_t op) {
    size_t at = b->len;
    buf_reserve(b, 3);
    b->p[b->len++] = 0; b->p[b->len++] = 0; b->p[b->len++] = op;
    return at;
}
void frame_end(buf_t *b, size_t at) {
    wr16le(b->p + at, (uint16_t)(b->len - at - 2));
}
void put_u8(buf_t *b, uint8_t v) { buf_reserve(b, 1); b->p[b->len++] = v; }
void put_u16(buf_t *b, uint16_t v) { buf_reserve(b, 2); wr16le(b->p + b->len, v); b->len += 2; }
void put_u32(buf_t *b, uint32_t v) { buf_reserve(b, 4); wr32le(b->p + b->len, v); b->len += 4; }
void put_u64(buf_t *b, uint64_t v) { buf_reserve(b, 8); wr64le(b->p + b->len, v); b->len += 8; }
void put_f32(buf_t *b, float v) { buf_reserve(b, 4); wrf32le(b->p + b->len, v); b->len += 4; }
void put_bytes(buf_t *b, const void *s, size_t n) {
    buf_reserve(b, n);
    memcpy(b->p + b->len, s, n);
    b->len += n;
}
void put_str(buf_t *b, const char *s, size_t n) {
    if (n > 255) n = 255;
    put_u8(b, (uint8_t)n);
    put_bytes(b, s, n);
}

#define RD(n, body) \
    if (unlikely(r->pos + (n) > r->len)) return 0; \
    body; \
    return 1;
int rd_u8(rd_t *r, uint8_t *v) { RD(1, *v = r->p[r->pos++]); }
int rd_u16(rd_t *r, uint16_t *v) { RD(2, *v = rd16le(r->p + r->pos); r->pos += 2); }
int rd_u32(rd_t *r, uint32_t *v) { RD(4, *v = rd32le(r->p + r->pos); r->pos += 4); }
int rd_u64(rd_t *r, uint64_t *v) { RD(8, *v = rd64le(r->p + r->pos); r->pos += 8); }
int rd_f32(rd_t *r, float *v) { RD(4, *v = rdf32le(r->p + r->pos); r->pos += 4); }
int rd_str(rd_t *r, const uint8_t **s, size_t *n) {
    uint8_t m;
    if (!rd_u8(r, &m)) return 0;
    if (r->pos + m > r->len) return 0;
    *s = r->p + r->pos; *n = m; r->pos += m;
    return 1;
}
int rd_done(const rd_t *r) { return r->pos == r->len; }

ptrdiff_t frames_each(const uint8_t *b, size_t n, void *ctx, frame_cb cb) {
    size_t p = 0;
    while (n - p >= 2) {
        size_t len = rd16le(b + p);
        if (len == 0) return -1; // zero padding terminates (GSO); len==0 ends parsing
        if (n - p - 2 < len) break;
        if (!cb(b[p + 2], b + p + 3, len - 1, ctx)) return -1;
        p += 2 + len;
    }
    return (ptrdiff_t)p;
}
// NOTE: len==0 also terminates zero-padded GSO tails. The unreliable tail
// parser stops there (not an error); the reliable parser treats it as malformed.
// Both call sites handle the -1 accordingly.

static int name_ok(uint8_t c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == ' ' || c == '_' || c == '-' || c == '.';
}
int name_clean(const uint8_t *in, size_t n, char out[17]) {
    size_t total = 0, w = 0;
    for (size_t i = 0; i < n; i++)
        if (name_ok(in[i])) {
            if (w < 16) out[w++] = (char)in[i];
            total++;
        }
    out[w] = 0;
    if (total == 0 || total > 16) return -1;
    return (int)w;
}

int cmsg_parse(uint8_t op, const uint8_t *pl, size_t n, cmsg_t *out) {
    rd_t r = {pl, n, 0};
    out->op = op;
    switch (op) {
    case C_HELLO: {
        const uint8_t *s; size_t m;
        if (!rd_str(&r, &s, &m) || !rd_done(&r)) return 0;
        if (name_clean(s, m, out->name) < 0) out->name[0] = 0; // server picks
        return 1;
    }
    case C_MOVE:
        if (!rd_u32(&r, &out->seq) || !rd_f32(&r, &out->dx) ||
            !rd_f32(&r, &out->dy) || !rd_done(&r))
            return 0;
        return 1;
    case C_USE:
        if (!rd_u32(&r, &out->seq) || !rd_done(&r)) return 0;
        return 1;
    case C_LAYER: {
        uint8_t layer;
        if (!rd_u32(&r, &out->seq) || !rd_u8(&r, &layer) || !rd_done(&r))
            return 0;
        out->layer = layer;
        return 1;
    }
    default:
        return op >= EXT_FIRST ? -1 : 0;
    }
}

void s_welcome(buf_t *b, uint32_t id, uint32_t tick, float x, float y,
               const char *name, size_t nlen) {
    size_t at = frame_begin(b, S_WELCOME);
    put_u32(b, id); put_u32(b, tick); put_f32(b, x); put_f32(b, y);
    put_str(b, name, nlen);
    frame_end(b, at);
}
size_t s_leave_begin(buf_t *b, uint32_t tick) {
    size_t at = frame_begin(b, S_LEAVE);
    put_u32(b, tick);
    size_t npos = b->len;
    put_u16(b, 0);
    (void)at;
    return npos;
}
void s_leave_end(buf_t *b, size_t npos, uint16_t n) {
    wr16le(b->p + npos, n);
    frame_end(b, npos - 7);
}
void s_info(buf_t *b, uint32_t id, const char *name, size_t nlen) {
    size_t at = frame_begin(b, S_INFO);
    put_u32(b, id);
    put_str(b, name, nlen);
    frame_end(b, at);
}
// Frame many INFOs at once: one reserve, direct writes, no per-frame calls.
// names are 17-byte slots, nlen precomputed. Hot during enter storms.
void s_info_many(buf_t *b, const uint32_t *ids, const char *names,
                 const uint8_t *nlen, const uint16_t *slots, uint32_t n) {
    if (!n) return;
    size_t need = 0;
    for (uint32_t i = 0; i < n; i++) need += 8 + nlen[slots[i]];
    buf_reserve(b, need);
    for (uint32_t i = 0; i < n; i++) {
        uint16_t q = slots[i];
        uint8_t nl = nlen[q];
        uint8_t *p = b->p + b->len;
        wr16le(p, (uint16_t)(6 + nl));
        p[2] = S_INFO;
        wr32le(p + 3, ids[q]);
        p[7] = nl;
        memcpy(p + 8, names + (size_t)q * 17, nl);
        b->len += 8 + nl;
    }
}
// Frame many LEAVEs at once, split at LEAVE_MAX_PER_FRAME.
void s_leave_many(buf_t *b, uint32_t tick, const uint32_t *ids, uint32_t n) {
    for (uint32_t i = 0; i < n;) {
        uint16_t m = (uint16_t)(n - i > LEAVE_MAX_PER_FRAME ? LEAVE_MAX_PER_FRAME : n - i);
        buf_reserve(b, 9 + (size_t)m * 4);
        uint8_t *p = b->p + b->len;
        wr16le(p, (uint16_t)(7 + (size_t)m * 4));
        p[2] = S_LEAVE;
        wr32le(p + 3, tick);
        wr16le(p + 7, m);
        for (uint16_t k = 0; k < m; k++) wr32le(p + 9 + (size_t)k * 4, ids[i++]);
        b->len += 9 + (size_t)m * 4;
    }
}
void s_result(buf_t *b, uint32_t seq, uint16_t outcome, uint64_t balance) {
    size_t at = frame_begin(b, S_RESULT);
    put_u32(b, seq); put_u16(b, outcome); put_u64(b, balance);
    frame_end(b, at);
}
void s_hotspot(buf_t *b, uint32_t tick, float x, float y, float radius) {
    size_t at = frame_begin(b, S_HOTSPOT);
    put_u32(b, tick); put_f32(b, x); put_f32(b, y); put_f32(b, radius);
    frame_end(b, at);
}
void s_tick_end(buf_t *b, uint32_t tick, uint32_t last_move, float x, float y,
                uint8_t flags, uint8_t layer) {
    size_t at = frame_begin(b, S_TICK_END);
    put_u32(b, tick); put_u32(b, last_move); put_f32(b, x); put_f32(b, y);
    put_u8(b, flags); put_u8(b, layer);
    frame_end(b, at);
}
void s_reject(buf_t *b, uint8_t op, uint8_t reason) {
    size_t at = frame_begin(b, S_REJECT);
    put_u8(b, op); put_u8(b, reason);
    frame_end(b, at);
}
