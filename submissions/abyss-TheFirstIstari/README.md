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
(inputs, movement, USE, grid, cadence) → 8 fan-out workers (port shards,
pack into per-port TxBlocks) → 8 sender threads (`sendmmsg` + UDP GSO).
Warehouse terrain (`terrain.txt`, adapted from doorbuster-miniminh's MIT
entry — thank you!): land/docks/shelves, layers 0+1 free, hotspot in docks.

## Optimizations

- Viewer-stagger visibility: each viewer fully recomputes every 4th tick
  (was/kept generation stamps) and sends all its far records then; other
  ticks only scan the near ring. Far goes out exactly at each viewer's
  5 Hz phase — the floor the rules allow.
- Steady-state fast path: with no joins in 4+ ticks, partial turns skip
  stamping entirely (every found player is provably already in the set:
  all viewers full'd after every join, and 10 u/tick physics keeps near
  players inside it). Holds run almost fully in this mode.
- Tick-fresh `hot[]` STATE records (id/x/y,flags in one cache line)
  encoded via 13-byte copies with zero per-record branches.
- Vector distance filter (AVX-512 compressstore, AVX2, scalar fallback),
  counting-sort grid (25u cells), u16 slots, port-exclusive sharding (each
  port packed by one worker per tick: balanced phases, no socket sharing).
- Async send pipeline: fan packs snapshots into per-port TxBlocks (128
  clients/block, 4-deep per port); dedicated senders `sendmmsg` them with
  UDP GSO (46 segs/message), hiding kernel send behind userspace pack and
  pacing ENA microbursts into large infrequent flushes. Reliable first
  (64 KB/snapshot drain, so INFO storms never delay RESULT past its
  2-tick deadline), then STATE, then TICK_END last; slow clients dropped
  past 512 KB.
- IPv4-only sockets (smaller addrs/headers on the hot path), stateless
  handshake cookies, 4 Hz RX sweeps, per-tick block reuse (zero
  steady-state mallocs), integer odds mapping.
- Event-only game extensions: crews/ore/vent visuals derive client-side
  from positions + flags + deterministic hashes, so bots cost ~nothing
  beyond one small personal reply per harvest; ore tiers cached on mutate
  (no per-tick division).
