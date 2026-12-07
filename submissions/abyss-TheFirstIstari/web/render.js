// Renderer: WebGL water + entities + particles, 2D overlay + minimap.
// Layout: 5 GL draws/frame, no per-frame allocation on the hot path.
'use strict';
const Render = {
  stakeDirty: true,
  cam: { x: 5000, y: 5000, zoom: 3 },
  init() {
    this.glCanvas = document.getElementById('gl');
    this.ov = document.getElementById('overlay');
    this.octx = this.ov.getContext('2d');
    this.mm = document.getElementById('minimap').getContext('2d');
    const gl = (this.gl = this.glCanvas.getContext('webgl', { antialias: false, alpha: false }));
    if (!gl) { setStatus('WebGL unavailable'); return; }
    this.fit();
    addEventListener('resize', () => this.fit());
    addEventListener('wheel', e => {
      this.cam.zoom = Math.min(8, Math.max(1, this.cam.zoom * (e.deltaY > 0 ? 0.9 : 1.1)));
    }, { passive: true });
    this.water = this.prog(
      'attribute vec2 p;varying vec2 v;void main(){v=p*.5+.5;gl_Position=vec4(p,0.,1.);}',
      `precision mediump float;varying vec2 v;
      uniform vec2 u_res;uniform float u_time;uniform vec2 u_cam;uniform float u_zoom;uniform vec3 u_vent;
      float hash(vec2 p){return fract(sin(dot(p,vec2(127.1,311.7)))*43758.5453);}
      float noise(vec2 p){vec2 i=floor(p),f=fract(p);f=f*f*(3.-2.*f);
        return mix(mix(hash(i),hash(i+vec2(1.,0.)),f.x),mix(hash(i+vec2(0.,1.)),hash(i+vec2(1.,1.)),f.x),f.y);}
      void main(){
        vec2 world=u_cam+(v-.5)*u_res/u_zoom;
        vec2 p=world*.01;
        float n=noise(p+u_time*.05)*.6+noise(p*2.7-u_time*.03)*.3+noise(p*6.1+u_time*.06)*.1;
        vec3 col=mix(vec3(.004,.012,.030),vec3(.012,.050,.100),n);
        float streak=exp(-abs(world.x-5000.)/900.);
        float glint=pow(noise(world*.05+vec2(0.,u_time*.4)),8.)*streak;
        col+=vec3(.10,.16,.24)*glint*2.+vec3(.02,.04,.07)*streak;
        float vd=distance(world,u_vent.xy);
        float glow=exp(-vd/max(u_vent.z,1.))*(.75+.25*sin(u_time*2.2));
        col+=vec3(.95,.42,.15)*glow*.45+vec3(.2,.9,.8)*exp(-vd/70.)*(.3+.3*sin(u_time*3.1));
        col+=(hash(v*u_res+u_time)-.5)*.035;
        col*=1.-.55*pow(distance(v,vec2(.5))*1.4,2.);
        gl_FragColor=vec4(col,1.);}`);
    this.terr = this.prog(
      'attribute vec2 p;varying vec2 v;void main(){v=p*.5+.5;gl_Position=vec4(p,0.,1.);}',
      `precision mediump float;varying vec2 v;
      uniform vec2 u_res;uniform vec2 u_cam;uniform float u_zoom;uniform sampler2D u_map;
      void main(){
        vec2 world=u_cam+(v-.5)*u_res/u_zoom;
        if(world.x<0.||world.x>10000.||world.y<0.||world.y>10000.)discard;
        float t=texture2D(u_map,world/10000.).r*255.;
        if(t>3.5)discard;
        vec3 c=t<0.5?vec3(.18,.53,1.):t<1.5?vec3(1.,.37,.30):t<2.5?vec3(.26,.84,.54):vec3(.78,.49,1.);
        gl_FragColor=vec4(c,.16);}`);
    this.spr = this.prog(
      `attribute vec2 p;attribute vec2 c;attribute float sz;attribute vec4 col;
      uniform vec2 u_cam;uniform vec2 u_res;uniform float u_zoom;
      varying vec4 v_col;varying vec2 v_p;
      void main(){vec2 w=c+p*sz;gl_Position=vec4((w-u_cam)*u_zoom/u_res*2.,0.,1.);v_col=col;v_p=p;}`,
      `precision mediump float;varying vec4 v_col;varying vec2 v_p;
      void main(){float d=length(v_p)*2.;if(d>1.)discard;float f=(1.-d);gl_FragColor=vec4(v_col.rgb,v_col.a*f*f);}`);
    this.pts = this.prog(
      `attribute vec2 c;attribute float sz;attribute vec4 col;
      uniform vec2 u_cam;uniform vec2 u_res;uniform float u_zoom;
      varying vec4 v_col;
      void main(){gl_Position=vec4((c-u_cam)*u_zoom/u_res*2.,0.,1.);gl_PointSize=sz;v_col=col;}`,
      `precision mediump float;varying vec4 v_col;
      void main(){float d=length(gl_PointCoord-.5);if(d>.5)discard;
        gl_FragColor=vec4(v_col.rgb,v_col.a*(1.-d*2.));}`);
    this.tri = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER, this.tri);
    gl.bufferData(gl.ARRAY_BUFFER, new Float32Array([-1, -1, 3, -1, -1, 3]), gl.STATIC_DRAW);
    this.vbo = gl.createBuffer();
    this.vdata = new Float32Array(4096 * 9);
    this.pbo = gl.createBuffer();
    this.pdata = new Float32Array(2048 * 7);
    this.mapTex = gl.createTexture();
    gl.bindTexture(gl.TEXTURE_2D, this.mapTex);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.NEAREST);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.NEAREST);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, 64, 64, 0, gl.RGBA, gl.UNSIGNED_BYTE, null);
    this.mapPx = new Uint8Array(64 * 64 * 4);
    this.snow = [];
    for (let i = 0; i < 220; i++)
      this.snow.push({ x: Math.random() * 10000, y: Math.random() * 10000, s: Math.random() });
    requestAnimationFrame(t => this.frame(t));
  },
  fit() {
    const w = innerWidth, h = innerHeight;
    this.glCanvas.width = w; this.glCanvas.height = h;
    this.ov.width = w; this.ov.height = h;
    this.gl.viewport(0, 0, w, h);
  },
  prog(vs, fs) {
    const gl = this.gl;
    const cp = (t, s) => {
      const sh = gl.createShader(t);
      gl.shaderSource(sh, s); gl.compileShader(sh);
      if (!gl.getShaderParameter(sh, gl.COMPILE_STATUS)) setStatus('shader: ' + gl.getShaderInfoLog(sh));
      return sh;
    };
    const p = gl.createProgram();
    gl.attachShader(p, cp(gl.VERTEX_SHADER, vs));
    gl.attachShader(p, cp(gl.FRAGMENT_SHADER, fs));
    gl.linkProgram(p);
    p._u = {}; p._a = {};
    return p;
  },
  uni(p, n) { return p._u[n] || (p._u[n] = this.gl.getUniformLocation(p, n)); },
  attr(p, n) {
    if (p._a[n] === undefined) p._a[n] = this.gl.getAttribLocation(p, n);
    return p._a[n];
  },
  frame(tms) {
    const gl = this.gl, t = tms / 1000;
    const W = this.glCanvas.width, H = this.glCanvas.height;
    this.cam.x += (S.x - this.cam.x) * 0.12;
    this.cam.y += (S.y - this.cam.y) * 0.12;
    const cx = this.cam.x, cy = this.cam.y, zm = this.cam.zoom;
    gl.disable(gl.BLEND);
    gl.useProgram(this.water);
    gl.uniform2f(this.uni(this.water, 'u_res'), W, H);
    gl.uniform1f(this.uni(this.water, 'u_time'), t);
    gl.uniform2f(this.uni(this.water, 'u_cam'), cx, cy);
    gl.uniform1f(this.uni(this.water, 'u_zoom'), zm);
    gl.uniform3f(this.uni(this.water, 'u_vent'), S.vent.x, S.vent.y, S.vent.r);
    gl.bindBuffer(gl.ARRAY_BUFFER, this.tri);
    gl.enableVertexAttribArray(0);
    gl.vertexAttribPointer(0, 2, gl.FLOAT, false, 0, 0);
    gl.drawArrays(gl.TRIANGLES, 0, 3);
    gl.disableVertexAttribArray(0);
    if (this.stakeDirty) {
      for (let i = 0; i < 4096; i++) {
        this.mapPx[i * 4] = S.stake[i];
        this.mapPx[i * 4 + 3] = 255;
      }
      gl.bindTexture(gl.TEXTURE_2D, this.mapTex);
      gl.texSubImage2D(gl.TEXTURE_2D, 0, 0, 0, 64, 64, gl.RGBA, gl.UNSIGNED_BYTE, this.mapPx);
      this.stakeDirty = false;
    }
    gl.enable(gl.BLEND); gl.blendFunc(gl.SRC_ALPHA, gl.ONE_MINUS_SRC_ALPHA);
    gl.useProgram(this.terr);
    gl.uniform2f(this.uni(this.terr, 'u_res'), W, H);
    gl.uniform2f(this.uni(this.terr, 'u_cam'), cx, cy);
    gl.uniform1f(this.uni(this.terr, 'u_zoom'), zm);
    gl.bindBuffer(gl.ARRAY_BUFFER, this.tri);
    gl.enableVertexAttribArray(0);
    gl.vertexAttribPointer(0, 2, gl.FLOAT, false, 0, 0);
    gl.drawArrays(gl.TRIANGLES, 0, 3);
    gl.disableVertexAttribArray(0);
    const hw = W / zm / 2 + 60, hh = H / zm / 2 + 60;
    const ents = [{ x: S.x, y: S.y, f: S.flags, id: S.id, self: true }];
    for (const [id, p] of S.players) {
      if (Math.abs(p.x - cx) < hw && Math.abs(p.y - cy) < hh)
        ents.push({ x: p.x, y: p.y, f: p.f, id, self: false });
    }
    this.drawSprites(ents, false);
    gl.blendFunc(gl.ONE, gl.ONE);
    this.drawSprites(ents, true);
    gl.blendFunc(gl.SRC_ALPHA, gl.ONE_MINUS_SRC_ALPHA);
    this.drawPoints(ents, t, W, H);
    this.overlay(ents, W, H, tms);
    this.minimap();
    this.hud();
    requestAnimationFrame(tt => this.frame(tt));
  },
  drawSprites(ents, glow) {
    const gl = this.gl;
    gl.useProgram(this.spr);
    gl.uniform2f(this.uni(this.spr, 'u_cam'), this.cam.x, this.cam.y);
    gl.uniform2f(this.uni(this.spr, 'u_res'), this.glCanvas.width, this.glCanvas.height);
    gl.uniform1f(this.uni(this.spr, 'u_zoom'), this.cam.zoom);
    let v = 0;
    const crewRGB = [[0.10, 0.35, 0.75], [0.75, 0.22, 0.18], [0.16, 0.62, 0.38], [0.55, 0.32, 0.78]];
    const corners = [[-0.5, -0.5], [0.5, -0.5], [0.5, 0.5], [-0.5, -0.5], [0.5, 0.5], [-0.5, 0.5]];
    for (const e of ents) {
      const crew = e.f & 3, stun = e.f & 16;
      const hue = hueOf(e.id);
      let r, g, b, a, sz;
      if (!glow) {
        if (stun) { r = 0.25; g = 0.27; b = 0.30; }
        else { r = crewRGB[crew][0]; g = crewRGB[crew][1]; b = crewRGB[crew][2]; }
        a = 1; sz = e.self ? 11 : 9;
      } else {
        const pulse = 0.55 + 0.2 * Math.sin(performance.now() / 300 + hue * 9);
        if (e.self) { r = 1.0; g = 0.95; b = 0.85; a = 0.32; }
        else if ((e.f & 3) === (S.flags & 3)) { r = 0.3; g = 1.0; b = 0.5; a = pulse * 0.38; }
        else { r = 1.0; g = 0.35; b = 0.3; a = pulse * 0.38; }
        sz = e.self ? 20 : 16;
      }
      for (let k = 0; k < 6; k++) {
        if (v + 9 > this.vdata.length) break;
        this.vdata[v++] = corners[k][0]; this.vdata[v++] = corners[k][1];
        this.vdata[v++] = e.x; this.vdata[v++] = e.y;
        this.vdata[v++] = sz;
        this.vdata[v++] = r; this.vdata[v++] = g; this.vdata[v++] = b; this.vdata[v++] = a;
      }
    }
    const nverts = Math.floor(v / 9);
    gl.bindBuffer(gl.ARRAY_BUFFER, this.vbo);
    gl.bufferData(gl.ARRAY_BUFFER, this.vdata.subarray(0, v), gl.DYNAMIC_DRAW);
    const P = this.spr;
    const ap = this.attr(P, 'p'), ac = this.attr(P, 'c'),
      as = this.attr(P, 'sz'), ao = this.attr(P, 'col');
    gl.enableVertexAttribArray(ap); gl.enableVertexAttribArray(ac);
    gl.enableVertexAttribArray(as); gl.enableVertexAttribArray(ao);
    gl.vertexAttribPointer(ap, 2, gl.FLOAT, false, 36, 0);
    gl.vertexAttribPointer(ac, 2, gl.FLOAT, false, 36, 8);
    gl.vertexAttribPointer(as, 1, gl.FLOAT, false, 36, 16);
    gl.vertexAttribPointer(ao, 4, gl.FLOAT, false, 36, 20);
    gl.drawArrays(gl.TRIANGLES, 0, nverts);
    gl.disableVertexAttribArray(ap); gl.disableVertexAttribArray(ac);
    gl.disableVertexAttribArray(as); gl.disableVertexAttribArray(ao);
  },
  drawPoints(ents, t, W, H) {
    const gl = this.gl;
    gl.useProgram(this.pts);
    gl.enable(gl.BLEND); gl.blendFunc(gl.ONE, gl.ONE);
    gl.uniform2f(this.uni(this.pts, 'u_cam'), this.cam.x, this.cam.y);
    gl.uniform2f(this.uni(this.pts, 'u_res'), W, H);
    gl.uniform1f(this.uni(this.pts, 'u_zoom'), this.cam.zoom);
    let v = 0;
    const dot = (x, y, sz, r, g, b, a) => {
      if (v + 7 > this.pdata.length) return;
      this.pdata[v++] = x; this.pdata[v++] = y; this.pdata[v++] = sz;
      this.pdata[v++] = r; this.pdata[v++] = g; this.pdata[v++] = b; this.pdata[v++] = a;
    };
    const hw = W / this.cam.zoom / 2, hh = H / this.cam.zoom / 2;
    for (const s of this.snow) {
      const sx = (((s.x + t * 6) % 10000) + 10000) % 10000;
      const sy = (((s.y + t * (2 + s.s * 4)) % 10000) + 10000) % 10000;
      if (Math.abs(sx - this.cam.x) < hw && Math.abs(sy - this.cam.y) < hh)
        dot(sx, sy, 1.5 + s.s * 2, 0.5, 0.65, 0.8, 0.25);
    }
    const vd = Math.hypot(S.vent.x - this.cam.x, S.vent.y - this.cam.y);
    if (vd < hw + 400) {
      for (let i = 0; i < 60; i++) {
        const a = hueOf(i * 77 + ((t * 2) | 0)) * 6.28;
        const r = 20 + hueOf(i * 131) * S.vent.r;
        dot(S.vent.x + Math.cos(a) * r, S.vent.y + Math.sin(a) * r * 0.7,
          2.5, 1.0, 0.55, 0.2, 0.5);
      }
    }
    const x0 = Math.floor((this.cam.x - hw) / 50), x1 = Math.ceil((this.cam.x + hw) / 50);
    const y0 = Math.floor((this.cam.y - hh) / 50), y1 = Math.ceil((this.cam.y + hh) / 50);
    for (let cx = x0; cx <= x1; cx++) {
      for (let cy = y0; cy <= y1; cy++) {
        if (cx < 0 || cy < 0 || cx >= 200 || cy >= 200) continue;
        const nr = oreAt(cx * 50 + 25, cy * 50 + 25, S.tick);
        if (!nr[0]) continue;
        const pulse = 0.6 + 0.4 * Math.sin(t * 3 + cx + cy);
        dot(cx * 50 + 25, cy * 50 + 25, 5, 0.45 * pulse + 0.3, 0.9, 0.75, 0.8);
      }
    }
    const now = performance.now();
    S.bursts = S.bursts.filter(b => now - b.t < 700);
    for (const b of S.bursts) {
      const k = (now - b.t) / 700;
      for (let i = 0; i < 10; i++) {
        const a = (i / 10) * 6.28;
        dot(b.x + Math.cos(a) * k * 40, b.y + Math.sin(a) * k * 40, 3, 0.5, 1, 0.8, 1 - k);
      }
    }
    const npts = Math.floor(v / 7);
    gl.bindBuffer(gl.ARRAY_BUFFER, this.pbo);
    gl.bufferData(gl.ARRAY_BUFFER, this.pdata.subarray(0, v), gl.DYNAMIC_DRAW);
    const P = this.pts;
    const ac = this.attr(P, 'c'), as = this.attr(P, 'sz'), ao = this.attr(P, 'col');
    gl.enableVertexAttribArray(ac); gl.enableVertexAttribArray(as); gl.enableVertexAttribArray(ao);
    gl.vertexAttribPointer(ac, 2, gl.FLOAT, false, 28, 0);
    gl.vertexAttribPointer(as, 1, gl.FLOAT, false, 28, 8);
    gl.vertexAttribPointer(ao, 4, gl.FLOAT, false, 28, 12);
    gl.drawArrays(gl.POINTS, 0, npts);
    gl.disableVertexAttribArray(ac); gl.disableVertexAttribArray(as); gl.disableVertexAttribArray(ao);
    gl.blendFunc(gl.SRC_ALPHA, gl.ONE_MINUS_SRC_ALPHA);
  },
  w2s(x, y) {
    return [
      (x - this.cam.x) * this.cam.zoom + this.glCanvas.width / 2,
      (y - this.cam.y) * this.cam.zoom + this.glCanvas.height / 2,
    ];
  },
  overlay(ents, W, H, now) {
    const c = this.octx;
    c.clearRect(0, 0, W, H);
    c.textAlign = 'center';
    S.beams = S.beams.filter(b => now - b.t < 400);
    for (const b of S.beams) {
      const p1 = this.w2s(b.x1, b.y1), p2 = this.w2s(b.x2, b.y2);
      c.strokeStyle = 'rgba(255,90,70,' + (1 - (now - b.t) / 400).toFixed(2) + ')';
      c.lineWidth = 3;
      c.beginPath(); c.moveTo(p1[0], p1[1]); c.lineTo(p2[0], p2[1]); c.stroke();
    }
    S.rings = S.rings.filter(r => now - r.t < 1200);
    for (const r of S.rings) {
      const p = this.w2s(r.x, r.y);
      const k = (now - r.t) / 1200;
      c.strokeStyle = 'rgba(120,220,255,' + (1 - k).toFixed(2) + ')';
      c.lineWidth = 2;
      c.beginPath(); c.arc(p[0], p[1], 10 + k * 120, 0, 6.29); c.stroke();
    }
    c.font = '11px monospace';
    for (const e of ents) {
      if (e.self) continue;
      const p = this.w2s(e.x, e.y);
      if (p[0] < -40 || p[1] < -40 || p[0] > W + 40 || p[1] > H + 40) continue;
      c.fillStyle = 'rgba(200,230,255,0.9)';
      c.fillText(S.names.get(e.id) || ('#' + e.id), p[0], p[1] - 14);
      const ch = S.chats.get(e.id);
      if (ch && now < ch.until) {
        c.fillStyle = '#dff2ff';
        c.fillText(ch.text.slice(0, 40), p[0], p[1] - 28);
      }
    }
    const sp = this.w2s(S.x, S.y);
    c.strokeStyle = 'rgba(255,255,255,0.8)';
    c.lineWidth = 2;
    c.beginPath(); c.arc(sp[0], sp[1], 12, 0, 6.29); c.stroke();
  },
  minimap() {
    const c = this.mm, k = 150 / 10000;
    c.fillStyle = '#010409'; c.fillRect(0, 0, 150, 150);
    c.strokeStyle = '#ff8c2e';
    c.beginPath(); c.arc(S.vent.x * k, S.vent.y * k, Math.max(2, S.vent.r * k), 0, 6.29); c.stroke();
    for (const entry of S.players) {
      const p = entry[1];
      c.fillStyle = ((p.f & 3) === (S.flags & 3)) ? '#43d68a' : '#ff5e4d';
      c.fillRect(p.x * k - 1, p.y * k - 1, 2, 2);
    }
    c.fillStyle = '#fff';
    c.fillRect(S.x * k - 2, S.y * k - 2, 4, 4);
  },
  hud() {
    document.getElementById('ore').textContent = '◈ ' + S.ore;
    document.getElementById('crew').textContent = CREWS[S.crew] + ' crew';
    document.getElementById('crew').style.color = CREW_COL[S.crew];
    const hp = (S.flags >> 2) & 3;
    document.getElementById('hp').textContent =
      '♥'.repeat(hp) + '♡'.repeat(3 - hp) + (S.flags & 16 ? ' STUNNED' : '');
    document.getElementById('tick').textContent =
      't' + S.tick + ' · (' + (S.x | 0) + ', ' + (S.y | 0) + ') · ' +
      S.players.size + ' nearby · ◈' + S.balance + ' caught';
  },
};
addEventListener('load', () => Render.init());
