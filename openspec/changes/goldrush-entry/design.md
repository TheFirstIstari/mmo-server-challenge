# Design: goldrush-entry

## 1. The game: GOLDRUSH (team claim-war)

Open 10,000 × 10,000 field. No terrain file, one layer. 4 teams, assigned
round-robin on join (stored 2 bits in `flags`).

- **Ore**: deterministic lattice — 32-bit integer hash of (cell, 6 s epoch)
  (xxhash32-style; bit-identical in C and JS via `Math.imul`). No depletion:
  nodes are infinite, each player has an 8-cell recent-mined ring (60 s).
  Zero storage, zero wire, zero per-tick CPU.
- **USE (`T`) = mine**: core roll (fixed odds → balance, untouched) plus ore
  credit if a node is within 40u (personal event, ~16 B). Bots mine too:
  ~2,300 USE/s server-wide at 15k ≈ 37 KB/s total. Negligible.
- **Hotspot = motherlode**: ore ×3 inside the radius. The benchmark crowd
  IS the gameplay crowd.
- **GRAB (`E`, ext `0xA0`)**: steal 10% ore from nearest visible opponent
  within 50u; 5 s victim cooldown. Bots never send it → zero benchmark cost.
- **CLAIM (`Q`, ext `0xA1`)**: claim your 156u territory cell (64×64) for
  ore; cells boost yield. Broadcast only to claimer's visible set
  (≈ viewers, free — computed already). Bots never claim.
- **HP/stun**: grabs reduce HP tiers (2 bits in `flags`); 0 HP → drop 50%
  ore to grabbers + 5 s stun (1 bit; can't grab). No movement effects ever
  (teleports/knockback/slow would break movement checks — banned by design).
- **Leaderboard (`Tab`, ext `0xA2`)**: on-demand top-10 (tick-thread scan,
  human-rate). No periodic broadcast. Global feed: mythic pulls only,
  max 1/5 s.
- **Chat (`Enter`, ext `0xA3`)**: 120 B, 1/2 s, to visible set.

Zero-cost proofs: per-tick game CPU = flags compose (O(1)/player in the
existing loops); per-tick game bytes = 0 unless a human acts; bot-triggered
bytes ≈ personal USE events only (~37 KB/s @15k).

## 2. Server architecture (C, gnu11)

Threads on 8 vCPU: **2 RX** (epoll + recvmmsg, 8 ports each) → SPSC rings →
**1 tick** (inputs, movement, USE, grid, cadence) → **8 fan-out** (viewer
shards; build + `sendmmsg`+GSO direct per port; A/B'd 5–9, 8 wins, 9
regresses on barrier stragglers). No sender threads unless profiled necessary.

Tick pipeline (50 ms absolute cadence via timerfd):

1. Drain RX rings (bounded). HELLO→create+WELCOME+HOTSPOT; MOVE→dir+seq;
   USE→cooldown→splitmix roll→RESULT/`REJECT 15`; LAYER→no-op or
   `REJECT 16`.
2. Move all alive: f32 normalize + clamp (skip dir==0, ~20%).
   `-ffp-contract=off`, never `-ffast-math` (referee allows 0.01/tick).
3. Hotspot advance on `tick%1200==0`; queue HOTSPOT reliably to all.
4. Counting-sort grid (400×400, 25u cells; u16 slots, assert N < 65535) +
   grid-ordered position/id/flag arrays (sequential scan reads).
5. Fan-out per viewer: FULL recompute on the viewer's (tick+id)%4 turn
   (stamp set was/kept, scan KEEP radius, retain), PARTIAL otherwise (near
   scan records for all found + due-quarter set walk for far records and
   leaves, gated on the entered id so 3/4 skip the hot load). Far records
   go out exactly on the target's (tick+id)%4 turn — the floor the rules
   allow. INFO rides the full (≤3-tick trail for walkers-in, unchecked by
   bots). Reliable (FULL backlog drain — an INFO storm MUST NOT delay
   RESULT past its 2-tick deadline), then STATE, then TICK_END; `seg/nseg`
   over snapshot-only datagrams in BUILD order (TICK_END's datagram last —
   clients close the tick at TICK_END, so a size-sort turns later records
   into misses; found at 4k ramp). GSO pads all-but-last to max instead.
6. `sendmmsg` per port per thread (one entry = one player's GSO bundle).
7. Sweep: 5 s timeouts, resend unacked >5 ticks inside next snapshot,
   kill >512 KB backlogs.

Data: SoA players; u16 slots in grid items + visible lists (halves scan/diff
traffic); per-port open-address addr→session tables; tiny OOO arrays; FIFO
unacked queues (cumulative ack → O(1) pop); per-thread arenas (no malloc in
tick); gen-stamp visible-set diffs; plain id counter (creation on tick
thread only); 17 B names validated once; strided shard assignment (slot%n).

Transport: dual-stack v6 sockets (v6only=0, 16 FDs, v4+v6 safe); stateless
SipHash cookies (10 s epoch); DF bit (`IP_PMTUDISC_DO`); SO_SNDBUF 32 MB,
SO_RCVBUF 8–16 MB; EAGAIN/ENOBUFS → count + drop (reliable state stays
queued, never lost); RX-side 256 pkt/256 KB per-tick caps; HELLO-within-5 s;
SO_RXQ_OVFL for RX-drop visibility. Target: ~1.8 KB/tick → ~36 KB/s,
~40 dgrams/s per player (budget: 100 KB/100).

Game hooks: flags composer in encode loop; GRAB/CLAIM/CHAT/LEADERBOARD
handlers on tick thread (human-rate; GRAB scans requester's visible list,
O(visible)); territory 64×64 bytes; ore hash O(1).

## 3. Optimization register (living — extend until exhausted)

### Adopted (do from the start)

Open world (clamp-only movement, trivial LAYER); 2D uniform spawn (thins
the 60% non-swarmers permanently); snapshot-only sends; viewer (not
region) sharding, strided (slot%n); SoA + arenas + zero allocs in tick;
u16 slots; full/partial visibility (recompute 1-in-4 with was/kept stamps,
near scan + due-quarter walk otherwise; far records exactly on phase);
tick-fresh hot[] records (one cache line per entry, memcpy encode);
150/155 hysteresis; GSO build-order (TICK_END last); sendmmsg + recvmmsg;
full reliable drain per snapshot (RESULT latency proof under INFO storms);
stateless cookies; dual-stack sockets; DF bit; big buffers; slow-client
kill; resend-in-snapshot; 4 Hz RX sweeps; RX rate caps; SPSC rings; single
RNG + plain id counter on tick thread; integer odds mapping (multiply-high,
not f64); stopped-player skip; `-ffp-contract=off`, `-O3 -march=native
-flto`; N_FAN=8 (A/B'd 5–9); AVX-512/AVX2/scalar distance filter;
zero-copy stage→message queueing; event-only extensions; flags-encoded
state; deterministic lazy content (32-bit C/JS hash); no-depletion ore +
per-player cell ring; visible-set-as-viewers for game-local broadcasts;
on-demand leaderboard with 1/s throttle; `STATS=1` phase timings (default
off, zero per-tick logging); `SEED` env for deterministic debug; run.sh:
`ulimit -c 0`, no RT assumptions (unprivileged).

### Proposed (measure before/after, keep log)

Sender threads vs direct send; RX 2 vs 1; grid cell 25 vs 50 vs 100;
GSO vs plain mmsg A/B (loopback lies: ENA segments in hardware); io_uring
send/recv vs epoll+mmsg; mmsg batch sizes; CPU pinning layouts; claim
broadcast scope; leaderboard scan vs heap; `-march=x86-64-v4` pinned vs
native; INFO spreading over the 4-tick grace; SO_RCVBUF 8 vs 16 MB.

### Rejected (with reason)

Terrain file (movement cost, zero visibility gain — visibility is pure
distance); layer gameplay (REJECT-17 paths for nothing); periodic
WORLD/FEED broadcasts (Tidepool's tax); unthrottled global feed; proximity
auto-effects emitting messages (bots would spam — gate on GRAB/CLAIM);
presence-based territory (bots flip cells); teleports/knockback/slow
(break movement checks); region sharding (hotspot defeats it); full asm
(memory-bound); per-viewer bitmaps (30 MB); TCP; kernel bypass (banned);
io_uring provided buffers (rejected on 6.8.0-142, prior evidence);
jemalloc (no steady-state malloc to fix); PGO (cannot profile on the
scoring box at build time); busy-poll (burns CPU, RX latency irrelevant —
inputs apply next tick anyway); shared reliable segments (HOTSPOT is
1/60 s; 300 KB memcpy ≈ 30 µs); quantized distance prefilter (threshold
risk, branch cost); THP/mold/RT priority (no measurable need); GRO
(small unrelated datagrams).

## 6. Risks

- Cost is SUPERLINEAR in N at fixed hotspot area: more swarmers = denser
  crush = more visible each. Linear scaling is the design; nothing legal
  fixes density. Size headroom accordingly.
- Hotspot-jump INFO storms: full-drain snapshots spike bandwidth ~600 MB/s
  for a tick every 60 s. Within NIC budget; verify under load.
- GSO/AVX512 paths only exist on x86-64; guard with `#ifdef`/runtime
  checks so ARM dev builds and CI stay green.

## 4. Client (web/)

Canvas 2D top-down, camera + zoom, nameplates (INFO), deterministic ore
(JS hash port), motherlode ring (HOTSPOT), HP/team pips (`flags`), wallet
(personal events), leaderboard panel, chat bubbles, minimap from visible
STATE. Speaks bridge `/ws` (buffer + split by len). Fork Tidepool's
`web/` structure, own art.

## 5. Entry scripts

`install.sh`: `build-essential` only. `build.sh`: one `gcc -O3` (+flags).
`run.sh`: `PORT`/`HOTSPOT_SEED`, bind 16 UDP ports, foreground, HELLO in
<30 s. `setup.sh`: sysctl (rmem/wmem max, backlog) after tune-linux.sh.
