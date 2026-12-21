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
(inputs, movement, USE, grid, cadence) → fan-out workers (port shards, pack
into per-port TxBlocks) → sender threads (`sendmmsg` + UDP GSO), or inline
send on the fan workers (`FANOUT_SENDERS=0`). Threads are pinned
topology-aware (one per physical core first, then SMT siblings; `PIN=off`
disables). Warehouse terrain (`terrain.txt`, adapted from doorbuster-miniminh's
MIT entry — thank you!): land/docks/shelves, layers 0+1 free, hotspot in docks.

## Optimizations

- Visibility is was/kept generation stamps by default (fastest measured here
  in both local holds and the official bench): each viewer fully recomputes
  every 4th tick (enter ≤150u, stay ≤150u), partial ticks scan the near ring
  only, and steady state (no joins in 4+ ticks) skips stamping entirely.
  A stateless prev4 mode (`VIS=prev4`) is also implemented — near every tick,
  far on the target's due tick, INFO/LEAVE derived from a 5-tick history
  ring — and is conformant, but measured ~1.5× the fan cost locally, so it
  is not the default.
- Whole-cell take: grid cells fully inside the scan circle are emitted
  without a distance test; only rim cells run the vector d² filter
  (AVX-512 compressstore, AVX2, scalar fallback; mul+add only, bit-identical
  to the bots' f32 math). Survivor stamp/record lines are prefetched.
- Grid-order record table: STATE records are encoded once per tick in grid
  order (`g_rec`); emit copies contiguous spans of it into datagrams instead
  of gathering per-record from slot order (both visibility modes).
- Counting-sort grid (25u cells), u16 slots, port-exclusive sharding (each
  port packed by one worker per tick: no TxBlock locking), spawn spreading
  (best of 8 layer-0 candidates by quietest 300u neighbourhood, away from
  the hotspot; `SPAWN=uniform` disables) so join storms don't land in crowds.
- Async send pipeline: fan packs snapshots into per-port TxBlocks (128
  clients/block, `TX_DEPTH` deep per port, default 16); dedicated senders
  (spin-then-park wakeup) `sendmmsg` them with UDP GSO (46 segs/message,
  exact-size segments only — no padding), hiding kernel send behind
  userspace pack. Optional sender stagger (`TX_STAGGER_US`) spreads flushes
  against ENA microburst shaping. Reliable first (64 KB/snapshot drain, so
  INFO storms never delay RESULT past its 2-tick deadline), then STATE, then
  TICK_END last; slow clients dropped past 512 KB.
- IPv4-only sockets (smaller addrs/headers on the hot path), stateless
  handshake cookies, 4 Hz RX sweeps, per-tick block reuse (zero
  steady-state mallocs), integer odds mapping.
- Event-only game extensions: crews/ore/vent visuals derive client-side
  from positions + flags + deterministic hashes, so bots cost ~nothing
  beyond one small personal reply per harvest; ore tiers cached on mutate
  (no per-tick division).
- STATS=1 diagnostics: per-phase p50/p95/max (drain/sim/fan), worker
  spread + slowest worker, sender queue depth, fan block-wait, and
  ready→flush lag per block.
