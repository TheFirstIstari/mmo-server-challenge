# Change: abyss-game — graphic-realism night ocean (supersedes GOLDRUSH theme)

## Why

Same server, better vote magnet. Community votes Best MMO; Tidepool is
stylized Canvas 2D (~3.5k lines, no WebGL). A night-ocean game with
shader-driven realistic water, dynamic diver lamps, and bloom wins the
"which looks real" comparison — while the server keeps every GOLDRUSH
zero-cost property (theme is a reskin; `goldrush-entry` server design
stands unchanged).

Research notes ("graphic realism" = fidelity-first rendering: believable
light, water, materials, atmosphere over stylization):

- Night scenes are the cheapest realism: darkness hides missing detail;
  a few dynamic lights + particles read as "real" (standard film/game
  trick; fits our tiny state: lamp positions = player positions).
- Realistic top-down water in WebGL = normal-perturbed gradient +
  specular streak + vignette/grain, one fullscreen pass (cf. Codeinflash
  water/reflection/bloom shader notes, ittybitty surface shader).
- Procedural WebAudio (sonar, water bed) is zero server bytes, large
  immersion gain.

## What changes (vs goldrush-entry §1)

- **ABYSS**: night diving. 4 crews (`flags`), glowing plankton lattice
  (same deterministic 32-bit hash), hotspot = thermal vent motherlode
  (light cone + particles, rendered from the HOTSPOT frame alone).
- USE (`T`) = harvest; SIPHON (`E`, `0xA0`) = GRAB reskinned (beam drawn
  from attacker+victim positions, both already synced); STAKE (`Q`,
  `0xA1`) = CLAIM (buoy zones, 32×32 map, RLE snapshot on join + deltas);
  SONAR (`Enter`, `0xA3`) = chat (ping rings); ATLAS (`Tab`, `0xA2`) =
  leaderboard.
- Deterministic visual events from `(seed, tick)` integer hashes shared
  C/JS: vent eruptions, plankton blooms, current streaks, lightning swell.
- Player appearance (suit/lamp hue) = hash of id. Zero bytes, consistent
  for all viewers.
- Client: WebGL — one water pass, instanced entity quads, pooled
  particles, additive lights; must hold 400+ entities @60fps on a laptop
  (smoothness wins votes; it never touches the score).
- Entry folder becomes `submissions/abyss-TheFirstIstari`.

## Non-goals

No assets/art pipeline (all procedural); no day cycle (fixed night is the
art direction); no server-visible changes beyond opcode semantics.

## Success criteria

- Zero-cost audit: benchmark traffic/cost vs theme-less core = ±1%.
- Blind "which looks more real" test vs Tidepool client wins internally.
- Playable + smooth vs bridge + 1,000 bots (M3 gate, unchanged).
