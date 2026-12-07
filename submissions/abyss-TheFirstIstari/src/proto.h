// Core frame codec (frozen v1). Every frame: u16 len + u8 opcode + payload.
#pragma once
#include <stddef.h>
#include <stdint.h>

enum {
    C_HELLO = 0x01, C_MOVE = 0x02, C_USE = 0x03, C_LAYER = 0x04,
    S_WELCOME = 0x81, S_STATE = 0x82, S_LEAVE = 0x83, S_INFO = 0x84,
    S_RESULT = 0x85, S_HOTSPOT = 0x86, S_TICK_END = 0x87, S_REJECT = 0x88,
    EXT_FIRST = 0xA0,
};
enum { R_TOO_SOON = 15, R_LAYER = 16, R_LAYER_LOCKED = 17 };
#define STATE_RECORD 13
#define STATE_MAX_PER_FRAME 100 // 100*13+9 fits a 1400 B datagram
#define LEAVE_MAX_PER_FRAME 300

// ---- growable buffer (malloc-backed in tests; fixed arena on the server) ----
typedef struct {
    uint8_t *p;
    size_t len, cap;
    int fixed; // fixed: reserve fails instead of reallocating
} buf_t;
void buf_init(buf_t *b);
void buf_init_fixed(buf_t *b, uint8_t *mem, size_t cap);
void buf_free(buf_t *b);
int buf_reserve(buf_t *b, size_t extra); // 0 ok, -1 fixed-overflow/OOM
size_t frame_begin(buf_t *b, uint8_t op); // reserve len+op, returns offset
void frame_end(buf_t *b, size_t at);      // patch len
void put_u8(buf_t *b, uint8_t v);
void put_u16(buf_t *b, uint16_t v);
void put_u32(buf_t *b, uint32_t v);
void put_u64(buf_t *b, uint64_t v);
void put_f32(buf_t *b, float v);
void put_bytes(buf_t *b, const void *s, size_t n);
void put_str(buf_t *b, const char *s, size_t n); // u8 len + bytes, clamps 255

// ---- reader (bounds-checked; 0 = short) ----
typedef struct {
    const uint8_t *p;
    size_t len, pos;
} rd_t;
int rd_u8(rd_t *r, uint8_t *v);
int rd_u16(rd_t *r, uint16_t *v);
int rd_u32(rd_t *r, uint32_t *v);
int rd_u64(rd_t *r, uint64_t *v);
int rd_f32(rd_t *r, float *v);
int rd_str(rd_t *r, const uint8_t **s, size_t *n); // points into payload
int rd_done(const rd_t *r);

// Walk complete frames; cb(op, payload, len, ctx). Returns bytes consumed,
// -1 on zero-length frame. Stops at a partial tail.
typedef int (*frame_cb)(uint8_t op, const uint8_t *pl, size_t n, void *ctx);
ptrdiff_t frames_each(const uint8_t *b, size_t n, void *ctx, frame_cb cb);

// ---- parsed client message ----
typedef struct {
    uint8_t op;          // C_HELLO/MOVE/USE/LAYER
    uint32_t seq;        // MOVE/USE/LAYER
    float dx, dy;        // MOVE
    uint8_t layer;       // LAYER
    char name[17];       // HELLO (cleaned, NUL-terminated; "" = pick one)
} cmsg_t;
// 1 = ok, 0 = malformed core (drop client), -1 = extension (dispatch by op).
int cmsg_parse(uint8_t op, const uint8_t *pl, size_t n, cmsg_t *out);
// Strip to [A-Za-z0-9 _-.]; returns cleaned len, or -1 if empty/>16.
int name_clean(const uint8_t *in, size_t n, char out[17]);

// ---- server builders (append; caller sized the buffer) ----
void s_welcome(buf_t *b, uint32_t id, uint32_t tick, float x, float y,
               const char *name, size_t nlen);
size_t s_state_begin(buf_t *b, uint32_t tick); // returns offset of count field
void s_state_rec(buf_t *b, uint32_t id, float x, float y, uint8_t flags);
void s_state_end(buf_t *b, size_t at, uint16_t n);
size_t s_leave_begin(buf_t *b, uint32_t tick);
void s_leave_end(buf_t *b, size_t at, uint16_t n);
void s_info(buf_t *b, uint32_t id, const char *name, size_t nlen);
void s_result(buf_t *b, uint32_t seq, uint16_t outcome, uint64_t balance);
void s_hotspot(buf_t *b, uint32_t tick, float x, float y, float radius);
void s_tick_end(buf_t *b, uint32_t tick, uint32_t last_move, float x, float y,
                uint8_t flags, uint8_t layer);
void s_reject(buf_t *b, uint8_t op, uint8_t reason);
