# Design: goldrush-entry

## 1. The game: GOLDRUSH (team claim-war)

Open 10,000 × 10,000 field. No terrain file, one layer. 4 teams, assigned
round-robin on join (stored 2 bits in `flags`).

- **Ore**: deterministic lattice — node existence/value at (x,y,tick) is a
  pure hash function. Client draws it (JS port of the hash); server resolves
  lazily only when someone mines. Zero storage, zero wire, zero per-tick CPU.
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
**1 tick** (inputs, movement, USE, grid, cadence) → **5 fan-out** (viewer
shards; build + `sendmmsg`+GSO direct per port). No sender threads unless
profiled necessary.

Tick pipeline (50 ms absolute cadence via timerfd):

1. Drain RX rings (bounded). HELLO→create+WELCOME+HOTSPOT; MOVE→dir+seq;
   USE→cooldown→splitmix roll→RESULT/`REJECT 15`; LAYER→no-op or
   `REJECT 16`.
2. Move all alive: f32 normalize + clamp (skip dir==0, ~20%).
   `-ffp-contract=off`, never `-ffast-math` (referee allows 0.01/tick).
3. Hotspot advance on `tick%1200==0`; queue HOTSPOT reliably to all.
4. Counting-sort grid (400×400, 25u) + encode-once 13 B STATE records.
5. Fan-out per viewer: circle-clipped row scan; near ≤50 every tick; far
   50–155 on `(tick+id)%4`; enter ≤150 (+INFO reliable), leave >155;
   flags-changed always sent. Reliable first, STATE, TICK_END; `seg/nseg`
   over snapshot-only datagrams (zero-padded, equal-size for GSO).
6. `sendmmsg` per port per thread (one entry = one player's GSO bundle).
7. Sweep: 5 s timeouts, resend unacked >5 ticks inside next snapshot,
   kill >512 KB backlogs.

Data: SoA players; per-port open-address addr→session tables; tiny OOO
arrays; FIFO unacked queues (cumulative ack → O(1) pop); per-thread arenas
(no malloc in tick); gen-stamp visible-set diffs; plain id counter
(creation on tick thread only); 17 B names validated once.

Transport: stateless SipHash cookies (10 s epoch), DF bit
(`IP_PMTUDISC_DO`), big socket buffers, RX-side 256 pkt/256 KB per-tick
caps, HELLO-within-5 s. Target: ~1.8 KB/tick → ~36 KB/s, ~40 dgrams/s
per player (budget: 100 KB/100).

Game hooks: flags composer in encode loop; GRAB/CLAIM/CHAT/LEADERBOARD
handlers on tick thread (human-rate; GRAB scans requester's visible list,
O(visible)); territory 64×64 bytes; ore hash O(1).

## 3. Optimization register (living — extend until exhausted)

### Adopted (do from the start)

Open world (clamp-only movement, trivial LAYER); 2D uniform spawn (thins
the 60% non-swarmers permanently); snapshot-only sends; viewer (not
region) sharding; SoA + arenas + zero allocs in tick; staggered far ring;
150/155 hysteresis; encode-once records; zero-pad GSO segments; sendmmsg +
recvmmsg; stateless cookies; `-ffp-contract=off`, `-O3 -march=native`
(scoring box builds get Ice Lake AVX512); DF bit; big buffers;
slow-client kill; resend-in-snapshot; timerfd cadence; RX rate caps; SPSC
rings; single RNG + plain id counter on tick thread; stopped-player skip;
event-only extensions; flags-encoded state; deterministic lazy content;
visible-set-as-viewers for game-local broadcasts; on-demand leaderboard.

### Proposed (measure before/after, keep log)

Sender threads vs direct send; RX 2 vs 4; fan-out 4/5/6; grid cell 25 vs
50; AVX512 distance kernel; LTO/PGO; GSO vs plain mmsg A/B; io_uring
send/recv vs epoll+mmsg; mmsg batch sizes; CPU pinning layouts; claim
broadcast scope; leaderboard scan vs heap; `-march=x86-64-v4` pinned vs
native.

### Rejected (with reason)

Terrain file (movement cost, zero visibility gain — visibility is pure
distance); layer gameplay (REJECT-17 paths for nothing); periodic
WORLD/FEED broadcasts (Tidepool's tax); unthrottled global feed; proximity
auto-effects emitting messages (bots would spam — gate on GRAB/CLAIM);
presence-based territory (bots flip cells); teleports/knockback/slow
(break movement checks); region sharding (hotspot defeats it); full asm
(memory-bound); per-viewer bitmaps (30 MB); TCP; kernel bypass (banned);
io_uring provided buffers (rejected on 6.8.0-142, prior evidence);
jemalloc (no steady-state malloc to fix).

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
