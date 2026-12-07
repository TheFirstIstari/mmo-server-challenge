// Shared deterministic hashes. MUST match src/game.c + src/util.c bit for bit.
// xxh32 over little-endian u32s; Math.imul keeps 32-bit semantics exact.
'use strict';
function xxh32(bytes, seed) {
  const P1 = 2654435761, P2 = 2246822519, P3 = 3266489917, P4 = 668265263, P5 = 374761393;
  const rotl = (v, n) => ((v << n) | (v >>> (32 - n))) | 0;
  const read32 = o => (bytes[o] | (bytes[o + 1] << 8) | (bytes[o + 2] << 16) | (bytes[o + 3] << 24)) | 0;
  let p = 0, h, len = bytes.length;
  if (len >= 16) {
    let v1 = (seed + P1 + P2) | 0, v2 = (seed + P2) | 0, v3 = seed | 0, v4 = (seed - P1) | 0;
    while (len >= 16) {
      v1 = Math.imul(rotl((v1 + Math.imul(read32(p), P2)) | 0, 13), P1); p += 4;
      v2 = Math.imul(rotl((v2 + Math.imul(read32(p), P2)) | 0, 13), P1); p += 4;
      v3 = Math.imul(rotl((v3 + Math.imul(read32(p), P2)) | 0, 13), P1); p += 4;
      v4 = Math.imul(rotl((v4 + Math.imul(read32(p), P2)) | 0, 13), P1); p += 4;
      len -= 16;
    }
    h = (rotl(v1, 1) + rotl(v2, 7) + rotl(v3, 12) + rotl(v4, 18)) | 0;
  } else {
    h = (seed + P5) | 0;
  }
  h = (h + (p + len)) | 0;
  while (len >= 4) {
    h = Math.imul(rotl((h + Math.imul(read32(p), P3)) | 0, 17), P4); p += 4; len -= 4;
  }
  while (len--) {
    h = Math.imul(rotl((h + Math.imul(bytes[p++], P5)) | 0, 11), P1);
  }
  h ^= h >>> 15; h = Math.imul(h, P2); h ^= h >>> 13; h = Math.imul(h, P3); h ^= h >>> 16;
  return h >>> 0;
}
// Ore lattice: [hasNode, value]. Mirrors ore_at() in game.c.
function oreAt(x, y, tick) {
  const b = new Uint8Array(12);
  const dv = new DataView(b.buffer);
  dv.setUint32(0, Math.floor(x / 50), true);
  dv.setUint32(4, Math.floor(y / 50), true);
  dv.setUint32(8, Math.floor(tick / 120), true);
  const h = xxh32(b, 0x0e5);
  if (h % 100 >= 30) return [false, 0];
  return [true, 10 + (h % 91)];
}
// Stable hue from id (suits, lamps). Integer hash -> [0,1).
function hueOf(id) {
  let h = Math.imul(id >>> 0, 2654435761) >>> 0;
  h ^= h >>> 15; h = Math.imul(h, 2246822519) >>> 0; h ^= h >>> 13;
  return (h >>> 0) / 4294967296;
}
