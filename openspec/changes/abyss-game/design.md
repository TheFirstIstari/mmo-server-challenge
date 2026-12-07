# Design: abyss-game

## 1. Visual tech (client-only, zero server bytes)

- **Water**: fullscreen fragment pass — fbm-normal-perturbed vertical
  gradient, moon specular streak, vent-light tint by distance to HOTSPOT,
  vignette + film grain. One draw call.
- **Entities**: single instanced quad buffer (pos from STATE, hue from
  `hash(id)`, lamp sprite additive). Diver + lamp + siphon-beam + buoy
  variants by `flags`/events. Nameplates: one canvas-texture atlas,
  updated on INFO.
- **Particles**: fixed pool (marine snow always; vent motes near HOTSPOT;
  harvest bursts on personal events; sonar rings on chat). All parametric
  in (tick, seed) — deterministic, no sync.
- **Lightning/swell**: global flash envelope = `hash(seed, tick/40)`;
  identical on all clients, zero bytes.
- **Audio**: WebAudio procedural — water bed (filtered noise), sonar ping
  (sine burst), harvest/siphon blips. No assets.
- **Perf budget**: ≤5 draw calls/frame, no per-frame allocation, 60fps at
  400 entities on Intel iGPU (voters' laptops).

## 2. Server-visible surface (the only part that can cost score)

| Need | Bytes | Rule |
|---|---|---|
| Crew/HP/stun/harvest-tier | 0 (`flags`) | compose in encode loop |
| Plankton lattice | 0 (hash) | C/JS 32-bit identical |
| Vent light/eruptions | 0 (HOTSPOT + hash) | client derives |
| Harvest result | ~16 B personal | on USE only |
| Siphon beam endpoints | 0 (positions known) | events carry ids only |
| Stake map | ~1 KB RLE join snapshot + deltas | human-rate; 0 in benchmark |
| Sonar/chat | ≤120 B to visible set | 1/2 s cap |
| Atlas/leaderboard | on demand | human-rate scan |
| Mythic feed | global, max 1/5 s | throttle |

## 3. Game optimization register (server-cost pressure)

### Adopted

Derive-everything-client-side (no visual state on server); deterministic
(hash, tick) visual events; appearance-from-id; join-snapshot+RLE stake
map; throttle global feed; personal/local-only game messages; fixed night
(no cycled state); procedural audio.

### Proposed (measure)

32×32 vs 64×64 stake map; RLE vs raw snapshot; feed 1/5 s vs 1/10 s;
sonar radius = visible set vs ≤100u subset.

### Rejected

Per-player visual state on server (sync cost); periodic visual ticks;
asset downloads in client (bridge serves `web/` — keep it <2 MB total);
day cycle (state + art cost, no vote gain vs night); physics debris
(unbounded entities).
