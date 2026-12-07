# core-conformance

## Purpose

The frozen v1 core contract every entry must satisfy, distilled from
`docs/CORE.md` + `docs/PROTOCOL.md` (vendor). The bots referee this;
`--mode check` (200 bots, 120s) is the local gate, ramp + 5-minute hold
is the score. This spec is the source of DONE for M1.

## Requirements

### Requirement: World and tick

The server SHALL simulate one shared 10,000 × 10,000 world at 20 Hz with a
single tick counter starting at 0, incrementing every 50 ms, identical on
all 16 ports. No shards/instances: adjacent players MUST always see each
other regardless of port or join time.

### Requirement: Movement

The server SHALL move each player 5 units per tick along the f32-normalized
last MOVE direction (`len <= 1e-6` or non-finite = stop), clamped to
`[0, 10000]`, within 0.01 units/tick of the reference. Open map (no terrain
file): every step succeeds, no wall/slide logic. MOVE MUST be acknowledged
in TICK_END within 10 ticks.

### Requirement: Layers without terrain

The server SHALL start every player on layer 0. LAYER for the current layer
is a no-op; LAYER for any other layer SHALL answer `REJECT(0x04, 16)`.
`REJECT(0x04, 17)` SHALL never occur (no locked layers exist).

### Requirement: Visibility

The server SHALL send every player within 150 units and never beyond 155
(0.01% tolerance at 155.5 in the referee). Within 50 units: every tick.
50–155 units: at least every 4th tick; enters/leaves within 4 ticks.
Positions MUST match the target's own TICK_END for that tick. Visibility is
pure distance — layers/teams/game state MUST NOT hide anyone.

### Requirement: USE

The server SHALL answer every legal USE with RESULT (outcome index +
exact cumulative balance) within 2 ticks; USE inside the 20-tick cooldown
SHALL get `REJECT(0x03, 15)`. Outcomes MUST match `data/core.json` weights
(600/250/100/40/9/1) within 5σ over the run — a failed odds test scores 0.
Balance is the USE-only ledger; game spending MUST NOT touch it.

### Requirement: Hotspot

The server SHALL place radius-200 hotspot periods per the seeded splitmix64
path (period 0 uniform in [500,9500]², then exact 3,000-unit jumps with
reflection, all f64), send HOTSPOT on join and within 2 s of every move
(every 1,200 ticks), within 0.5 units of the reference.

### Requirement: Wire format

Every frame SHALL be `u16 len + u8 opcode + payload`, little-endian, opcodes
below 0xA0 per the core table, 0xA0–0xFF reserved for extensions. STATE
records are exactly 13 bytes. A malformed core frame (unknown opcode < 0xA0,
short payload, trailing bytes, zero length) SHALL disconnect the client.

### Requirement: UDP transport

The server SHALL speak the UDP transport on PORT..PORT+15: stateless
HELLO→CHALLENGE→CONNECT→ACCEPT handshake (CHALLENGE smaller than the ≥32-byte
HELLO, no session state before CONNECT), DATA datagrams ≤ 1,400 bytes with
the 21-byte header, two lanes (STATE 0x82 + TICK_END 0x87 unreliable;
everything else numbered reliable ≤1,300 bytes/msg, resent until acked,
delivered in order), `seg/nseg` per-tick snapshots, 5 s idle timeout,
survival of loss/dup/reorder.

### Requirement: Tick ordering

For player and tick T, the server SHALL emit that tick's reliable frames,
then STATE for T, then TICK_END(T), all stamped T, positions post-movement.
TICK_END ticks MUST be non-decreasing per player. STATE counts only for the
tick its TICK_END closes.

### Requirement: Spawns and names

Every WELCOME SHALL carry a unique non-zero server-wide id, the join tick,
a spawn point on a layer-0 cell (anywhere on the open map), and a name:
client name stripped to `[A-Za-z0-9 _-.]`, ≤16 bytes, else server-picked.
≥99.9% of HELLOs MUST be welcomed within 2 s.

### Requirement: Traffic budget

The server SHALL stay under 100 KB and 100 datagrams per player per second;
above it, an overloaded load generator fails the step instead of voiding it.

### Requirement: Scoring thresholds (per judged window)

Tick jitter p95 < 50 ms / p99 < 100 ms; input latency p95 < 100 ms /
p99 < 150 ms; missed ticks + drops < 0.5% combined; ≥99% target connected;
visibility ≥ 99.9%; exact rules (positions/movement/acks/hotspot/ledger/
layers/probes) ≤ 0.2% wrong; ≥1 answered USE per player-minute.
