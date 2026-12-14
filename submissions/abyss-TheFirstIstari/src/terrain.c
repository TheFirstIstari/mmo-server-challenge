// Terrain map implementation. Matches core.rs step_terrain + map.rs hot_at/snap.
#include "terrain.h"
#include "util.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GRID 400
#define CELLF 25.0f
#define CELLD 25.0

static uint8_t g_cells[GRID * GRID];
static uint8_t g_free = 0xF, g_hot = 0xF;
static int g_loaded;

static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

void terrain_load(void) {
    FILE *f = fopen("terrain.txt", "r");
    if (!f) { // open map: every cell layer 0
        memset(g_cells, 1, sizeof g_cells);
        g_free = 0xF; g_hot = 0xF; g_loaded = 0;
        return;
    }
    char line[520];
    uint8_t fr = 0xF, ho = 0xF;
    int have_fr = 0, have_ho = 0, row = 0;
    while (fgets(line, sizeof line, f)) {
        size_t n = strlen(line);
        while (n && (line[n-1] == '\n' || line[n-1] == '\r')) line[--n] = 0;
        if (!n) continue;
        if (!strncmp(line, "free ", 5)) {
            fr = (uint8_t)(strtoul(line + 5, NULL, 16) & 0xF);
            have_fr = 1; continue;
        }
        if (!strncmp(line, "hotspot ", 8)) {
            ho = (uint8_t)(strtoul(line + 8, NULL, 16) & 0xF);
            have_ho = 1; continue;
        }
        if (row >= GRID) die("terrain: too many rows\n");
        if (n < GRID) die("terrain: short row %d\n", row);
        for (int c = 0; c < GRID; c++) {
            int v = hexval((unsigned char)line[c]);
            if (v < 0) die("terrain: bad char row %d\n", row);
            g_cells[row * GRID + c] = (uint8_t)v;
        }
        row++;
    }
    fclose(f);
    if (row != GRID) die("terrain: want 400 rows, got %d\n", row);
    g_free = fr;
    g_hot = have_ho ? ho : fr;
    (void)have_fr;
    g_loaded = 1;
}

int terrain_loaded(void) { return g_loaded; }
uint8_t terrain_free(void) { return g_free; }
uint8_t terrain_hot(void) { return g_hot; }

static inline int cell_of_f32(float v) {
    int c = (int)(v / CELLF);
    if ((unsigned)c >= GRID) c = c < 0 ? 0 : GRID - 1;
    return c;
}

uint8_t terrain_cell_f32(float x, float y) {
    return g_cells[cell_of_f32(y) * GRID + cell_of_f32(x)];
}

uint8_t terrain_cell_f64(double x, double y) {
    long cx = (long)floor(x / CELLD), cy = (long)floor(y / CELLD);
    if (cx < 0) cx = 0; else if (cx > GRID - 1) cx = GRID - 1;
    if (cy < 0) cy = 0; else if (cy > GRID - 1) cy = GRID - 1;
    return g_cells[cy * GRID + cx];
}

static inline float clampf(float v) { return v < 0 ? 0 : v > 10000.0f ? 10000.0f : v; }

void terrain_step(float x, float y, float dx, float dy, uint8_t layer, float *ox, float *oy) {
    if (!g_loaded) { // open fast path (matches sim_step exactly)
        *ox = clampf(x + 5.0f * dx);
        *oy = clampf(y + 5.0f * dy);
        return;
    }
    uint8_t bit = (uint8_t)(1u << layer);
    float tx = clampf(x + 5.0f * dx), ty = clampf(y + 5.0f * dy);
    if (terrain_cell_f32(tx, ty) & bit) { *ox = tx; *oy = ty; return; }
    if (dx != 0) {
        float sx = clampf(x + 5.0f * dx);
        if (terrain_cell_f32(sx, y) & bit) { *ox = sx; *oy = y; return; }
    }
    if (dy != 0) {
        float sy = clampf(y + 5.0f * dy);
        if (terrain_cell_f32(x, sy) & bit) { *ox = x; *oy = sy; return; }
    }
    *ox = x; *oy = y;
}

int terrain_hot_ok(double x, double y) {
    return (terrain_cell_f64(x, y) & g_hot) != 0;
}

void terrain_snap_hotspot(double x, double y, double *ox, double *oy) {
    long cx0 = (long)floor(x / CELLD), cy0 = (long)floor(y / CELLD);
    if (cx0 < 0) cx0 = 0; else if (cx0 > GRID - 1) cx0 = GRID - 1;
    if (cy0 < 0) cy0 = 0; else if (cy0 > GRID - 1) cy0 = GRID - 1;
    if (g_cells[cy0 * GRID + cx0] & g_hot) { *ox = x; *oy = y; return; }
    double best_d = 0; long best_i = -1;
    for (long ring = 1; ring < GRID; ring++) {
        if (best_i >= 0 && ((double)ring - 0.5) * CELLD > best_d) break;
        long r0 = cy0 - ring < 0 ? 0 : cy0 - ring, r1 = cy0 + ring > GRID - 1 ? GRID - 1 : cy0 + ring;
        long c0 = cx0 - ring < 0 ? 0 : cx0 - ring, c1 = cx0 + ring > GRID - 1 ? GRID - 1 : cx0 + ring;
        for (long r = r0; r <= r1; r++) {
            for (long c = c0; c <= c1; c++) {
                if (labs(r - cy0) != ring && labs(c - cx0) != ring) continue;
                long i = r * GRID + c;
                if (!(g_cells[i] & g_hot)) continue;
                double px = ((double)c + 0.5) * CELLD, py = ((double)r + 0.5) * CELLD;
                double dx = px - x, dy = py - y;
                double d = sqrt(dx * dx + dy * dy);
                if (best_i < 0 || d < best_d || (d == best_d && i < best_i)) {
                    best_d = d; best_i = i;
                }
            }
        }
    }
    if (best_i < 0) { *ox = x; *oy = y; return; }
    *ox = ((double)(best_i % GRID) + 0.5) * CELLD;
    *oy = ((double)(best_i / GRID) + 0.5) * CELLD;
}
