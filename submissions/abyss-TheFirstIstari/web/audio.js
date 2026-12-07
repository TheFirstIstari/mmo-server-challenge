// Procedural audio: water bed + event blips. Zero assets, zero server bytes.
'use strict';
const AudioSys = {
  ctx: null, muted: false,
  init() {
    if (this.ctx) return;
    const AC = window.AudioContext || window.webkitAudioContext;
    if (!AC) return;
    this.ctx = new AC();
    // water bed: looped noise through lowpass
    const len = 2 * this.ctx.sampleRate;
    const buf = this.ctx.createBuffer(1, len, this.ctx.sampleRate);
    const d = buf.getChannelData(0);
    let v = 0;
    for (let i = 0; i < len; i++) { v = v * 0.98 + (Math.random() * 2 - 1) * 0.02; d[i] = v * 8; }
    const src = this.ctx.createBufferSource();
    src.buffer = buf; src.loop = true;
    const lp = this.ctx.createBiquadFilter();
    lp.type = 'lowpass'; lp.frequency.value = 320;
    const g = this.ctx.createGain();
    g.gain.value = 0.05;
    src.connect(lp); lp.connect(g); g.connect(this.ctx.destination);
    src.start();
  },
  tone(freq0, freq1, dur, type, vol) {
    if (!this.ctx || this.muted) return;
    const t = this.ctx.currentTime;
    const o = this.ctx.createOscillator(), g = this.ctx.createGain();
    o.type = type; o.frequency.setValueAtTime(freq0, t);
    o.frequency.exponentialRampToValueAtTime(Math.max(20, freq1), t + dur);
    g.gain.setValueAtTime(vol, t);
    g.gain.exponentialRampToValueAtTime(0.0001, t + dur);
    o.connect(g); g.connect(this.ctx.destination);
    o.start(t); o.stop(t + dur + 0.02);
  },
  ping() { this.tone(880, 440, 0.35, 'sine', 0.12); },      // sonar
  harvest() { this.tone(520, 780, 0.12, 'triangle', 0.10); }, // harvest
  siphon() { this.tone(300, 140, 0.25, 'sawtooth', 0.08); },  // siphon
  mythic() { this.tone(660, 1320, 0.5, 'sine', 0.14); },      // mythic feed
  toggle() { this.muted = !this.muted; return this.muted; },
};
addEventListener('pointerdown', () => AudioSys.init(), { once: true });
addEventListener('keydown', () => AudioSys.init(), { once: true });
