# Change: goldrush-entry — C server + GOLDRUSH game

## Why

Tidepool holds 13,000 with fan-out at 49/50 ms and periodic extension
broadcasts (1 KB density map/5 s, global feed) taxed on every bot. A C
server with a game designed for zero benchmark-quiet systems can take both:
lower per-tick cost than the reference and a game that costs nothing until
a human acts.

> NOTE: the GOLDRUSH *theme* (design.md §1) is superseded by
> `changes/abyss-game/` (graphic-realism night ocean). The server,
> transport, and architecture design in this change stands unchanged —
> ABYSS is a zero-cost reskin. Entry folder: `submissions/abyss-…`.

## What changes

- **Game: GOLDRUSH**, a team claim-war on an open field (no terrain file):
  4 teams in `flags`, deterministic ore lattice mined with USE, hotspot as
  the 3× "motherlode", proximity GRAB stealing, 64×64 claimed territory,
  HP/stun in `flags`, on-demand leaderboard, local chat. Full rules in
  `design.md`. Every game message is gated on extension opcodes (bots never
  send them) or piggybacked free (`flags`, personal USE replies).
- **Server: from-scratch C** (this change's `design.md`): 2 RX + 1 tick +
  5 fan-out threads, SoA players, counting-sort grid, viewer-sharded
  fan-out, snapshot-only UDP sends via `sendmmsg` + GSO.
- **Client**: Canvas 2D reskin (forked structure, own art) speaking core +
  extensions through the bridge `/ws`.
- **Entry scripts**: `install.sh` (build-essential only), `build.sh`
  (one `gcc`), `run.sh` (PORT/HOTSPOT_SEED, 16 ports), `setup.sh` (sysctl).

## Success criteria

- M1: `tide-bot --mode check` → CONFORMANT (open map, no `--terrain`).
- M2: local ramp competitive; single-tick budget (sim+fanout+send p99)
  under 40 ms at 15k on a Linux box; bytes/player/s under 50 KB.
- M3: playable browser client vs `tide-bridge` + 1,000 bots.
- M4: upstream CI green on the submission PR; official-run ready.

## Risks

- From-scratch transport vs strict referee (mitigation: M1 first, fuzz +
  differential tests in `audit-harness`, keep Rust-fork fallback in mind
  until check is green).
- 19 days to Dec 26 (mitigation: milestone-gated, game stays minimal).

## Spec deltas

New capabilities (this change's `specs/`): `server`, `transport`,
`game`, `client`, `entry` — to be written as design stabilizes (tasks.md).
