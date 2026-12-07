# ABYSS — night-ocean MMO (C server)

Dive crews harvest glowing plankton on a night ocean. The thermal vent
(hotspot) erupts every 60 s — whoever crowds it harvests triple. Siphon
rivals, stake buoy zones, watch the leaderboard.

**Controls:** WASD move · T harvest (USE) · E siphon · Q stake · Tab atlas ·
Enter sonar chat. (Full client lands in M3; M1 ships a minimal canvas.)

## Stack

C (gnu11), single `gcc` build, no dependencies beyond libc+pthreads.
2 RX threads (epoll + recvmmsg) → 1 tick thread → 5 fan-out threads
(`sendmmsg` + UDP GSO, direct per port).

## Optimizations

Open world (clamp-only movement); 2D uniform spawn; snapshot-only sends;
viewer-sharded fan-out with staggered full scans (near recheck every tick,
circle 1-in-4); u16 slots; SoA + arenas, zero tick mallocs; encode-once
STATE records; GSO largest-first; full reliable drain per snapshot;
stateless cookies; event-only game extensions (bots cost ~nothing).

See `openspec/` on the fork (not in this folder) for the full design.
