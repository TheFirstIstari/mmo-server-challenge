// Net + state + input. Speaks core + ABYSS extensions over bridge /ws.
'use strict';
const S = {
  ws: null, buf: new Uint8Array(0), connected: false,
  id: 0, tick: 0, x: 5000, y: 5000, flags: 0, moveSeq: 0, useSeq: 0,
  players: new Map(), names: new Map(),
  vent: { x: 1e9, y: 1e9, r: 1 },
  ore: 0, crew: 0, balance: 0,
  stake: new Uint8Array(4096).fill(0xFF),
  atlas: [], chats: new Map(), beams: [], rings: [], bursts: [],
  keys: {}, dir: { x: 0, y: 0 }, lastUse: 0,
};
const CREWS = ['Abyssal', 'Vent', 'Trench', 'Pelagic'];
const CREW_COL = ['#2e86ff', '#ff5e4d', '#43d68a', '#c77dff'];
const TD = new TextDecoder();

function send(op, payload) {
  if (!S.connected) return;
  const b = new Uint8Array(3 + payload.length);
  const dv = new DataView(b.buffer);
  dv.setUint16(0, 1 + payload.length, true);
  b[2] = op; b.set(payload, 3);
  S.ws.send(b);
}
function sendMove() {
  const b = new Uint8Array(12), dv = new DataView(b.buffer);
  dv.setUint32(0, ++S.moveSeq, true);
  dv.setFloat32(4, S.dir.x, true); dv.setFloat32(8, S.dir.y, true);
  send(0x02, b);
}
function sendUse() {
  const now = performance.now();
  if (now - S.lastUse < 1050) return;
  S.lastUse = now;
  const b = new Uint8Array(4);
  new DataView(b.buffer).setUint32(0, ++S.useSeq, true);
  send(0x03, b);
}
function sendExt(op, payload) { send(op, payload || new Uint8Array(0)); }
function sendChat(text) {
  const tb = new TextEncoder().encode(text).slice(0, 120);
  const p = new Uint8Array(1 + tb.length);
  p[0] = tb.length; p.set(tb, 1);
  sendExt(0xa3, p);
}

function onFrames(op, dv, q, len, buf) {
  if (op === 0x81) { // WELCOME
    S.id = dv.getUint32(q, true);
    S.tick = dv.getUint32(q + 4, true);
    S.x = dv.getFloat32(q + 8, true); S.y = dv.getFloat32(q + 12, true);
  } else if (op === 0x87) { // TICK_END
    S.tick = dv.getUint32(q, true);
    S.x = dv.getFloat32(q + 8, true); S.y = dv.getFloat32(q + 12, true);
    S.flags = buf[q + 16];
  } else if (op === 0x82) { // STATE
    const n = dv.getUint16(q + 4, true);
    for (let i = 0; i < n; i++) {
      const o = q + 6 + i * 13;
      S.players.set(dv.getUint32(o, true),
        { x: dv.getFloat32(o + 4, true), y: dv.getFloat32(o + 8, true), f: buf[o + 12] });
    }
  } else if (op === 0x84) { // INFO
    const id = dv.getUint32(q, true), m = buf[q + 4];
    S.names.set(id, TD.decode(buf.slice(q + 5, q + 5 + m)));
  } else if (op === 0x83) { // LEAVE
    const n = dv.getUint16(q + 4, true);
    for (let i = 0; i < n; i++) {
      const id = dv.getUint32(q + 6 + i * 4, true);
      S.players.delete(id); S.names.delete(id);
    }
  } else if (op === 0x86) { // HOTSPOT
    S.vent = { x: dv.getFloat32(q + 4, true), y: dv.getFloat32(q + 8, true), r: dv.getFloat32(q + 12, true) };
  } else if (op === 0x85) { // RESULT
    S.balance = Number(dv.getBigUint64(q + 6, true));
  } else if (op === 0xa0) { // G_HARVEST
    const gained = dv.getUint32(q + 4, true);
    S.ore = Number(dv.getBigUint64(q + 8, true));
    if (gained > 0) { S.bursts.push({ x: S.x, y: S.y, t: performance.now() }); AudioSys.harvest(); }
  } else if (op === 0xa1) { // G_SIPHON
    const other = dv.getUint32(q, true), stolen = dv.getUint32(q + 4, true);
    S.ore = Number(dv.getBigUint64(q + 8, true));
    const o = S.players.get(other);
    if (o && stolen > 0) {
      S.beams.push({ x1: S.x, y1: S.y, x2: o.x, y2: o.y, t: performance.now() });
      AudioSys.siphon();
    }
  } else if (op === 0xa2) { // G_STAKE
    const cell = dv.getUint16(q, true), team = buf[q + 2];
    if (cell < 4096 && team < 4) { S.stake[cell] = team; Render.stakeDirty = true; }
  } else if (op === 0xa3) { // G_SONAR
    const from = dv.getUint32(q, true), m = buf[q + 4];
    const text = TD.decode(buf.slice(q + 5, q + 5 + m));
    const nm = S.names.get(from) || ('#' + from);
    S.chats.set(from, { text, until: performance.now() + 4000 });
    const o = S.players.get(from);
    if (o) S.rings.push({ x: o.x, y: o.y, t: performance.now() });
    chatLog(`${nm}: ${text}`);
    AudioSys.ping();
  } else if (op === 0xa4) { // G_ATLAS
    const n = buf[q], end = q + len;
    S.atlas = [];
    let p = q + 1;
    for (let i = 0; i < n && i < 32 && p + 13 <= end; i++) {
      const id = dv.getUint32(p, true), ore = Number(dv.getBigUint64(p + 4, true));
      const m = buf[p + 12];
      if (p + 13 + m > end) break;
      S.atlas.push({ id, ore, name: TD.decode(buf.slice(p + 13, p + 13 + m)) });
      p += 13 + m;
    }
    showAtlas();
  } else if (op === 0xa5) { // G_CREW
    const team = buf[q];
    if (team > 3) return;
    S.crew = team;
    const runs = dv.getUint16(q + 1, true), end = q + len;
    let p = q + 3, cell = 0;
    // chunks arrive in order; first chunk resets
    if (S._crewChunks === undefined || performance.now() - S._crewAt > 1000) {
      S.stake.fill(0xFF); S._crewCell = 0; S._crewAt = performance.now();
    }
    cell = S._crewCell;
    for (let i = 0; i < runs && p + 3 <= end; i++) {
      const t = buf[p], c = dv.getUint16(p + 1, true);
      if (t > 3 && t !== 0xFF) { p += 3; continue; }
      for (let k = 0; k < c && cell < 4096; k++) S.stake[cell++] = t;
      p += 3;
    }
    S._crewCell = cell;
    Render.stakeDirty = true;
  } else if (op === 0xa6) { // G_FEED
    const type = buf[q], id = dv.getUint32(q + 1, true), m = buf[q + 5];
    const nm = TD.decode(buf.slice(q + 6, q + 6 + m));
    if (type === 1) {
      feed(`◈ ${nm} pulled a MYTHIC from the deep`);
      AudioSys.mythic();
    }
  }
}

function connect() {
  const proto = location.protocol === 'https:' ? 'wss://' : 'ws://';
  const ws = new WebSocket(proto + location.host + '/ws');
  ws.binaryType = 'arraybuffer';
  S.ws = ws;
  ws.onopen = () => {
    S.connected = true;
    S.players.clear(); S.names.clear(); S.chats.clear();
    setStatus('diving…');
    const name = 'Diver' + (Math.random() * 999 | 0);
    const nb = new TextEncoder().encode(name).slice(0, 16);
    const p = new Uint8Array(1 + nb.length);
    p[0] = nb.length; p.set(nb, 1);
    send(0x01, p);
  };
  ws.onmessage = ev => {
    const add = new Uint8Array(ev.data);
    const nb = new Uint8Array(S.buf.length + add.length);
    nb.set(S.buf); nb.set(add, S.buf.length);
    S.buf = nb;
    const dv = new DataView(S.buf.buffer);
    let p = 0;
    try {
      while (p + 2 <= S.buf.length) {
        const len = dv.getUint16(p, true);
        if (!len || p + 2 + len > S.buf.length) break;
        onFrames(S.buf[p + 2], dv, p + 3, len, S.buf);
        p += 2 + len;
      }
    } catch (err) { ws.close(); return; } // corrupt stream: reconnect
    S.buf = S.buf.slice(p);
  };
  ws.onclose = () => {
    S.connected = false;
    setStatus('reconnecting…');
    setTimeout(connect, 2000);
  };
}

// input
addEventListener('keydown', e => {
  if (e.key === 'Tab') { e.preventDefault(); sendExt(0xa2); return; }
  if (e.key === 'Enter') {
    const inp = document.getElementById('chat_in');
    if (document.activeElement === inp) {
      if (inp.value.trim()) sendChat(inp.value.trim());
      inp.value = ''; inp.style.display = 'none'; inp.blur();
    } else { inp.style.display = 'block'; inp.focus(); }
    return;
  }
  if (document.activeElement === document.getElementById('chat_in')) return;
  const k = e.key.toLowerCase();
  if (k === 't') return sendUse();
  if (k === 'e') return sendExt(0xa0);
  if (k === 'q') return sendExt(0xa1);
  if (k === 'm') { document.getElementById('status').textContent = AudioSys.toggle() ? 'muted' : 'diving…'; return; }
  S.keys[k] = true;
  updDir();
});
addEventListener('keyup', e => { S.keys[e.key.toLowerCase()] = false; updDir(); });
function updDir() {
  const x = ((S.keys['d'] || S.keys['arrowright']) ? 1 : 0) - ((S.keys['a'] || S.keys['arrowleft']) ? 1 : 0);
  const y = ((S.keys['s'] || S.keys['arrowdown']) ? 1 : 0) - ((S.keys['w'] || S.keys['arrowup']) ? 1 : 0);
  if (x !== S.dir.x || y !== S.dir.y) { S.dir = { x, y }; if (S.connected) sendMove(); }
}
// HUD helpers (render.js owns the canvases)
function setStatus(t) { document.getElementById('status').textContent = t; }
function chatLog(t) {
  const log = document.getElementById('chat_log');
  const div = document.createElement('div');
  div.textContent = t;
  log.appendChild(div);
  while (log.children.length > 6) log.removeChild(log.firstChild);
}
function showAtlas() {
  const el = document.getElementById('atlas'), ol = document.getElementById('atlas_list');
  ol.innerHTML = '';
  for (const e of S.atlas) {
    const li = document.createElement('li');
    li.textContent = `${e.name} — ◈${e.ore}`;
    ol.appendChild(li);
  }
  el.classList.remove('hidden');
  clearTimeout(showAtlas._t);
  showAtlas._t = setTimeout(() => el.classList.add('hidden'), 6000);
}
function feed(t) {
  const el = document.getElementById('feed');
  const div = document.createElement('div');
  div.textContent = t;
  el.appendChild(div);
  while (el.children.length > 3) el.removeChild(el.firstChild);
  setTimeout(() => div.remove(), 8000);
}
connect();
