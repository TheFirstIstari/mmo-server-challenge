// Terrain map: 400x400 hex cells + free/hotspot masks, f32 movement, f64 hotspot.
#pragma once
#include <stdint.h>

void terrain_load(void);      // loads ./terrain.txt if present, else open map
int terrain_loaded(void);     // 1 if a file was loaded
uint8_t terrain_free(void);   // free-layer mask (default 0xF)
uint8_t terrain_hot(void);    // hotspot-layer mask (default: free)
// Cell hex at (x,y) f32 (movement) / f64 (hotspot). Open map: always 1.
uint8_t terrain_cell_f32(float x, float y);
uint8_t terrain_cell_f64(double x, double y);
// Exact core step_terrain for layer (f32). Open map: plain step+clamp.
void terrain_step(float x, float y, float dx, float dy, uint8_t layer, float *ox, float *oy);
// Hotspot helpers (f64, spec-exact). hot_ok: cell allows a hotspot layer.
int terrain_hot_ok(double x, double y);
void terrain_snap_hotspot(double x, double y, double *ox, double *oy);
