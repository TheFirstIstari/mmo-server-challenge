# Tasks: goldrush-entry

## M1 — Conformant (gate: `tide-bot --mode check` → CONFORMANT)

- [ ] Scaffold `submissions/goldrush-TheFirstIstari/` (src, web, scripts,
      README, .gitignore) on `submission/goldrush-TheFirstIstari`
- [ ] Frame codec (all core opcodes both directions) + unit tests
- [ ] UDP transport: handshake, sessions, DATA parse/build, reliability,
      resend, timeouts + unit tests
- [ ] Tick loop: cadence, movement (f32-exact), spawns, names, USE, LAYER,
      hotspot path (f64)
- [ ] Fan-out: grid, visibility, INFO/LEAVE, stagger, STATE/TICK_END pack
- [ ] RX/TX threads, SPSC rings, sendmmsg/GSO batching
- [ ] `install/build/run/setup.sh` + local `--mode check` green
- [ ] Write change spec deltas (`specs/server|transport|game|client|entry`)

## M2 — Competitive ramp

- [ ] Linux bench box: tick p99 < 40 ms @15k, < 50 KB/player/s
- [ ] Work the proposed-optimization list; log every A/B result in design.md
- [ ] 5-minute hold locally at increasing counts; fix voids/failures
- [ ] Open upstream PR (draft ok); upstream CI green

## M3 — Fun game + client

- [ ] GRAB/CLAIM/CHAT/LEADERBOARD/ore/territory/HP on tick thread
- [ ] Browser client playable via bridge + 1,000 bots
- [ ] Zero-cost audit: benchmark traffic with game compiled in == M2 ±1%

## M4 — Harden + submit

- [ ] Full `audit-harness` pass (fuzz, sanitizers, TSan, differential)
- [ ] AWS `c6in.2xlarge` validation runs (ramp + hold)
- [ ] README (game, stack, optimizations), final PR update
