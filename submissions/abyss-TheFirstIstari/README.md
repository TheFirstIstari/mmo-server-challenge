# ABYSS — night-ocean MMO

Dive crews harvest glowing plankton on a night ocean. Every 60 s the thermal
vent erupts somewhere new — whoever crowds it harvests triple. Siphon rivals
for their ore, stake buoy zones for your crew, watch the atlas.

**Controls:** WASD / arrows move · T harvest (USE) · E siphon (steal 10%
ore from a nearby rival, 5 s victim cooldown; knockout drops half + stuns)
· Q stake your zone for your crew (100 ore) · Tab atlas (top 10) · Enter
sonar chat with nearby divers. Crews, hull, stun and harvest tier all show
in your lamp color and pips; the vent glows on the water from anywhere.

**Rules in short:** 4 crews (round-robin on join); plankton nodes are a
deterministic lattice (30% of 50-unit cells per 6 s epoch, ×3 inside the
vent, ×2 on your crew's staked zones); siphoning drains hull (3 hits knock
you out); mythic harvests hit the global feed (throttled).

## Stack

C (gnu11), single `gcc` build, no dependencies beyond libc + pthreads + libm.
2 RX threads (epoll + recvmmsg, 8 ports each) → SPSC rings → 1 tick thread
(inputs, movement, USE, grid, cadence) → 8 fan-out workers (viewer shards,
`sendmmsg` + UDP GSO, direct per port). Open world, no terrain file.

## Optimizations

- Full/partial visibility: each viewer fully recomputes its set every 4th
  tick (was/kept generation stamps), other ticks do the near ring plus the
  due quarter of the set; far records go out exactly on the target's 5 Hz
  phase — the floor the rules allow. Visible sets are split by due phase,
  so the partial walk touches one quarter with no membership test.
- Steady-state fast path: with no joins in 4+ ticks, partial turns skip
  stamping entirely (every found player is provably already in the set:
  all viewers full'd after every join, and 10 u/tick physics keeps near
  players inside it). Holds run almost fully in this mode.
- Tick-fresh `hot[]` STATE records (id/x/y/flags in one cache line):
  the visibility walk reads one line per entry, and STATE encodes via
  13-byte copies with zero per-record branches.
- Vector distance filter (AVX-512 compressstore, AVX2, scalar fallback),
  counting-sort grid (25u cells), u16 slots, strided viewer sharding.
- Snapshot-only sends: reliable first (a 64 KB/snapshot drain, so INFO
  storms never delay RESULT past its 2-tick deadline), then STATE, then
  TICK_END last; GSO bundles split past 42 datagrams so crush snapshots
  never exceed the 64 KB UDP message limit; 1024-entry batches (one
  sendmmsg per port per tick at density); slow clients dropped past 512 KB.
- Stateless handshake cookies, dual-stack sockets, 4 Hz RX sweeps, per-tick
  arenas (zero steady-state mallocs), integer odds mapping.
- Event-only game extensions: crews/ore/vent visuals derive client-side
  from positions + flags + deterministic hashes, so bots cost ~nothing
  beyond one small personal reply per harvest; ore tiers cached on mutate
  (no per-tick division).
