// Clear-day drafts for Tides, on a port of crates/intide-tides/src/scene.rs:
// Lunation mode, half moon, without the meteors.
// NIGHT and DUSK are the shipped colors. Each draft adds one more state with the
// same fields, blended in as the sun climbs from the horizon to DAY_AT degrees.
(() => {
  const {sin, PI, min, max, sqrt, round, floor} = Math;
  const TAU = 2 * PI, HORIZON = .535, DAY_AT = 10;
  const clamp = x => max(0, min(1, x));
  const smooth = (a, b, x) => { const t = clamp((x - a) / (b - a)); return t * t * (3 - 2 * t); };
  const lehmer = seed => () => (seed = seed * 16807 % 2147483647) / 2147483647;
  const css = ([r, g, b], a = 1) => `rgba(${round(r)},${round(g)},${round(b)},${a})`;

  // sky stops 0 .38 .7 .91 1; sea stops 0 .28 .73 1; inks far to near.
  const NIGHT = {
    sky: ['#060c20', '#102451', '#235984', '#54a9b5', '#97dfd5'], sea: ['#296581', '#122446', '#101831', '#070e1f'],
    inks: ['#30507b', '#20365f', '#13264c', '#0a1732'],
    glow: '#337ed9', glowA: .52, bandA: .8, stars: .98,
    disc: ['#fffdf3', '#c0f2ff'], halo: '#ffb25f', haloA: 0, core: '#ffe297', coreA: 0,
    ripple: '#86e4fc', rippleK: 1, path: '#a0edff', pathK: 1,
    climb: 0, size: 1, foot: .74, mirror: .55, swell: '#122446', swellA: 0, snow: 0, cirrus: 0, glitter: 0, shoal: '#ffffff', shoalA: 0,
  };
  const DUSK = {...NIGHT,
    sky: ['#101932', '#37385f', '#965575', '#ff9365', '#ffd598'], sea: ['#b86a65', '#482f4c', '#101831', '#070e1f'],
    inks: ['#884e69', '#513a5a', '#282845', '#141c36'],
    glow: '#ff9255', stars: .36, disc: ['#fffdf3', '#ffbd54'], haloA: .8, coreA: .75,
    ripple: '#ffcb8d', path: '#ffed9d', swell: '#482f4c',
  };
  const DAY = {...DUSK, stars: 0, glow: '#c8ecff', glowA: .24, bandA: .5, disc: ['#ffffff', '#fff3c2'], halo: '#fff4d2', haloA: .55, core: '#fffbe6', coreA: .6,
    ripple: '#d8f7ff', rippleK: 2.6, path: '#fff6d0', pathK: 1.1, foot: .8, swellA: .15};

  const drafts = {
    azure: {...DAY,
      sky: ['#1a68c6', '#3b95e2', '#7cc4f2', '#bfe6f7', '#e6f7f8'], sea: ['#4fb4d8', '#1d86c0', '#1064a0', '#0b4a80'],
      inks: ['#84b6d8', '#4c92ba', '#2a7097', '#185476'], swell: '#0a5590'},
    ascent: {...DAY,
      sky: ['#1d69c6', '#3c94e0', '#86ccf4', '#bde5f7', '#dff4f9'], sea: ['#74c6e4', '#2e95cc', '#1a70ac', '#10538a'],
      inks: ['#8fbfda', '#5a9cbf', '#357c9c', '#205f7b'], swell: '#0f5c98',
      climb: .19, size: .54, haloA: .8, pathK: .3, glitter: 1, disc: ['#ffffff', '#fffae0']},
    cobalt: {...DAY,
      sky: ['#0b46b4', '#1a6ddb', '#4fa2f0', '#a2d5f9', '#e0f3fd'], sea: ['#2c8bd8', '#1160b8', '#0b4596', '#083272'],
      inks: ['#c4d6ea', '#a3bdd9', '#7a9cc0', '#557ba3'], swell: '#083a88', mirror: .28, foot: .9,
      climb: .235, size: .36, disc: ['#ffffff', '#ffffff'], halo: '#eef7ff', haloA: .95, core: '#ffffff', coreA: .8, path: '#ffffff', pathK: .25, glitter: 1},
    lagoon: {...DAY,
      sky: ['#1c7dbb', '#3da2d6', '#93d9ee', '#caf0f0', '#effaf0'], sea: ['#8be3d8', '#3ccac8', '#1ba3b8', '#107c9e'],
      inks: ['#8ccbcc', '#53a9a6', '#2f8a85', '#1b6b6b'], glow: '#e0fff6', swell: '#0f8aa2', swellA: .2, ripple: '#effff6', shoal: '#e4f3cf', shoalA: .5,
      climb: .135, size: .66, pathK: .6, glitter: .5},
    alpine: {...DAY,
      sky: ['#2a78c4', '#5aa5e0', '#9bd0f0', '#d2ebf7', '#f3fafc'], sea: ['#9fd0e6', '#4c98c4', '#2b719f', '#1c537c'],
      inks: ['#93b7d6', '#6793b8', '#45749a', '#2f597c'], swell: '#22628f', snow: .95, mirror: .7, disc: ['#ffffff', '#fffbe8'], path: '#fffdf4',
      climb: .06, size: .7},
    evergreen: {...DAY,
      sky: ['#2472be', '#4a9fda', '#9cd8f1', '#d2f0f0', '#f3fae9'], sea: ['#93d0cc', '#3f9fae', '#1d7690', '#125672'],
      inks: ['#93c6b6', '#58a585', '#33845f', '#1d6345'], glow: '#e6fbf0', swell: '#14607a', swellA: .09, mirror: .85, rippleK: 1.7},
    honey: {...DAY,
      sky: ['#2670bc', '#4f9bd4', '#b0dae8', '#f8e8c2', '#fff2cc'], sea: ['#d9d3b4', '#5aa6c2', '#2478a6', '#15588a'],
      inks: ['#a9c0cc', '#7299b2', '#477794', '#2c5a78'], glow: '#ffeec8', glowA: .34, bandA: .65, swell: '#1c6290',
      disc: ['#fffdf3', '#ffdf8a'], halo: '#ffe3a0', haloA: .7, ripple: '#fff0d0', path: '#fff0b8'},
    breeze: {...DAY,
      sky: ['#2577cf', '#4ca4e8', '#8bcdf3', '#c6e9f7', '#ebf8f7'], sea: ['#66c0dc', '#2794c4', '#156ca4', '#0d5086'],
      inks: ['#8bc0d4', '#529db4', '#2f7e90', '#1b606f'], swell: '#0b5488', swellA: .26,
      climb: .085, size: .8, cirrus: 1, glitter: .55, pathK: .75, rippleK: 3.6},
  };

  const parse = v => typeof v === 'string' ? [1, 3, 5].map(i => parseInt(v.slice(i, i + 2), 16)) : v;
  function mix(a, b, t) {
    if (typeof a === 'number') return a + t * (b - a);
    a = parse(a); b = parse(b);
    return a.map((v, i) => mix(v, b[i], t));
  }
  // The color blend: scene.rs's `warm`, then one more step for daylight.
  function palette(draft, altitude) {
    const warm = smooth(-12, 0, altitude), day = smooth(0, DAY_AT, altitude), out = {warm, day};
    for (const key in NIGHT) out[key] = mix(mix(NIGHT[key], DUSK[key], warm), drafts[draft][key], day);
    return out;
  }

  function glow(c, x, y, r, color, alpha) {
    if (alpha <= 0) return;
    const g = c.createRadialGradient(x, y, 0, x, y, r);
    for (const [at, a] of [[0, 1], [.38, .39], [1, 0]]) g.addColorStop(at, css(color, a * alpha));
    c.fillStyle = g; c.fillRect(x - r, y - r, 2 * r, 2 * r);
  }
  function linear(c, y, end, stops) {
    const g = c.createLinearGradient(0, y, 0, end);
    for (const [at, color] of stops) g.addColorStop(at, color);
    return g;
  }
  let grain;
  function grainTile() {
    if (grain) return grain;
    const random = lehmer(41);
    grain = document.createElement('canvas'); grain.width = grain.height = 128;
    const k = grain.getContext('2d'), image = k.createImageData(128, 128);
    for (let i = 0; i < image.data.length; i += 4) { image.data.fill(random() * 255, i, i + 3); image.data[i + 3] = 255; }
    k.putImageData(image, 0, 0);
    return grain;
  }

  function scene(w, h, draft, altitude) {
    const p = palette(draft, altitude), y = round(h * HORIZON), full = min(h * .192, w * .26), r = full * p.size;
    const light = .5 + .5 * p.warm, lift = 1 - light;
    const radius = r * (1 - .29 * lift);
    return {w, h, p, y, u: h / 900, full, light, r: radius, x: w / 2, cy: y - radius * .085 - h * (.17 * lift + p.climb), angle: -.48 * lift};
  }

  const SHORES = [[.38, .36, .065, .09], [.30, .31, .14, .12], [.255, .19, .11, .21], [.13, .14, .065, .108]];
  function coasts(c, s) {
    const {w, h, y, p} = s, random = lehmer(23), span = min(w, (w * .5 - s.full) / .42);
    SHORES.forEach((ridge, layer) => {
      const fill = linear(c, y - h * .2, y, [[0, css(p.inks[layer])], [1, css(p.inks[layer], p.foot)]]);
      for (const side of [0, 1]) {
        const peak = ridge[side + 2] * min(h, w), phase = random() * TAU, line = [];
        for (let i = 0; i <= 600; i++) {
          const u = i / 600;
          let top = 1 + .21 * sin(9 * u + phase);
          for (let f = 1; f < 100; f *= 2.15) top += .16 * sin((24 * u + phase) * f) / f ** .8;
          const slope = peak * (1 - u) ** .9, broad = slope * (1 + .21 * sin(9 * u + phase) + .16 * sin(24 * u + phase));
          line.push([side * w + (side ? -1 : 1) * span * ridge[side] * u, slope * top, h * (.036 + .004 * sin(31 * u + phase) + .002 * sin(83 * u)) + .52 * broad]);
        }
        const path = new Path2D();
        path.moveTo(side * w, y);
        for (const [x, top] of line) path.lineTo(x, y - top);
        path.closePath();
        const snow = new Path2D();
        if (p.snow > 0) {
          // Snow holds above a soft line that follows the broad ridge, not its teeth.
          line.forEach(([x, top]) => snow.lineTo(x, y - top));
          line.slice().reverse().forEach(([x, top, edge]) => snow.lineTo(x, y - min(top, edge)));
          snow.closePath();
        }
        const draw = () => {
          c.fillStyle = fill; c.fill(path);
          if (p.snow > 0) { c.fillStyle = css([250, 253, 255], p.snow * (.72 + .08 * layer)); c.fill(snow); }
        };
        draw();
        c.save(); c.translate(0, y * 1.72); c.scale(1, -.72); c.globalAlpha = p.mirror; draw(); c.restore();
      }
    });
  }

  function disc(c, s) {
    const {p, r} = s, shift = 2 * sqrt(max(0, s.light * (1 - s.light)));
    c.save();
    c.beginPath(); c.rect(0, 0, s.w, s.y); c.clip();
    c.translate(s.x, s.cy); c.rotate(s.angle);
    c.globalCompositeOperation = 'screen';
    glow(c, 0, 0, r * 2.7, [136, 186, 255], .25 * (1 - p.warm));
    glow(c, -r * .25 * shift, 0, r * 2.4, p.halo, p.haloA);
    glow(c, 0, 0, r * 1.42, p.core, p.coreA);
    c.globalCompositeOperation = 'source-over';
    if (s.light < 1 - 1e-4) {
      c.beginPath(); c.arc(0, 0, r, 0, TAU);
      c.fillStyle = linear(c, -r, r, [[0, '#192e58'], [1, '#4976a1']]); c.fill();
      c.strokeStyle = `rgba(201,239,255,${smooth(1, .96, s.light) / 3})`; c.lineWidth = s.u; c.stroke();
    }
    c.beginPath(); c.arc(0, 0, r, -PI / 2, PI / 2, true); c.ellipse(0, 0, r * (2 * s.light - 1), r, 0, PI / 2, -PI / 2, true); c.closePath();
    c.fillStyle = linear(c, -r, r, [[0, css(p.disc[0])], [1, css(p.disc[1])]]); c.fill();
    c.restore();
  }

  function paint(c, s) {
    const {w, h, y, p} = s, stops = (at, colors) => at.map((v, i) => [v, css(colors[i])]);
    c.fillStyle = linear(c, 0, y, stops([0, .38, .7, .91, 1], p.sky)); c.fillRect(0, 0, w, y);
    c.fillStyle = linear(c, y, h, stops([0, .28, .73, 1], p.sea)); c.fillRect(0, y, w, h - y);
    glow(c, w / 2, y, h * .68, p.glow, p.glowA);
    c.save(); c.scale(1, .24); glow(c, w / 2, y / .24, h * .69, p.sky[4], p.bandA); c.restore();
    if (p.stars > 0) {
      const random = lehmer(31);
      for (let i = 0; i < floor(w * h / 1850); i++) {
        const x = random() * w, sy = random() * y, r = (.3 + 1.15 * random() ** 5) * s.u;
        c.fillStyle = `rgba(233,250,255,${(1 - sy / y) * p.stars})`;
        c.beginPath(); c.arc(x, sy, r, 0, TAU); c.fill();
      }
    }
    if (p.cirrus > 0) {
      // High wisps: overlapping soft arcs, plain strokes in cairo too.
      const random = lehmer(83), wide = min(w, h * 1.8), tall = wide / 1.8;
      c.lineCap = 'round';
      for (const [cx, cy, length, count] of [[.17, .2, .34, 120], [.36, .4, .22, 70], [.83, .26, .36, 130], [.68, .1, .2, 60]]) for (let i = 0; i < count; i++) {
        const q = random() + random() - 1, len = length * wide * (.15 + .55 * random() ** 2), off = random() + random() - 1;
        const x = w * cx + off * length * wide * .5, a = y * cy + (q * .03 * (1.3 - Math.abs(off)) - off * .05 - off * off * .03) * tall;
        c.strokeStyle = `rgba(255,255,255,${p.cirrus * .05 * (1 - Math.abs(q))})`;
        c.lineWidth = s.u * (3 + 15 * random() * (1 - Math.abs(off)));
        c.beginPath(); c.moveTo(x - len / 2, a + len * .06); c.quadraticCurveTo(x, a - len * .03, x + len / 2, a - len * .05); c.stroke();
      }
    }
    if (p.shoalA > 0) {
      // Sand showing through the shallows.
      const random = lehmer(577), bars = [[.13, .13, .12, 1], [.82, .2, .16, -1], [.34, .33, .2, 1], [.95, .46, .13, -1], [.62, .62, .22, 1], [.08, .72, .16, -1]];
      c.fillStyle = css(p.shoal);
      for (const [bx, v, half, bend] of bars) for (let i = 0; i < 70; i++) {
        const q = random() + random() - 1, spread = (random() + random() - 1) * (1 - q * q);
        c.globalAlpha = p.shoalA * smooth(.45, 1, p.day) * .2 * (1 - .4 * v);
        c.beginPath(); c.ellipse(w * (bx + half * q), y + (h - y) * (v + .07 * (.4 + v) * spread + .05 * bend * q * q), s.u * (40 + 170 * random()), s.u * (2 + 9 * v), 0, 0, TAU); c.fill();
      }
      c.globalAlpha = 1;
    }
    if (p.swellA > 0) {
      // Dark swell: bright water needs shadow, because effects() can only lighten.
      const random = lehmer(311);
      c.fillStyle = css(p.swell);
      for (let i = 0; i < 520; i++) {
        const v = random() ** 1.8, size = random(), x = random() * w;
        c.globalAlpha = p.swellA * (.35 + .65 * size) * (1 - .55 * v);
        c.beginPath(); c.ellipse(x, y + v * (h - y), s.u * (14 + 190 * v) * (.3 + size), s.u * (.5 + 2.6 * v), 0, 0, TAU); c.fill();
      }
      c.globalAlpha = 1;
    }
    coasts(c, s);
    disc(c, s);
    c.globalAlpha = .055 - .02 * p.day; c.fillStyle = c.createPattern(grainTile(), 'repeat'); c.fillRect(0, 0, w, h); c.globalAlpha = 1;
  }

  function effects(c, s, t) {
    const {w, h, y, u, p} = s, depth = h - y;
    let random = lehmer(719);
    c.globalCompositeOperation = 'screen';
    c.fillStyle = css(p.ripple);
    for (let i = 0; i < 320; i++) {
      const v = random() ** 2, sway = sin(t + random() * TAU), size = random();
      c.globalAlpha = clamp(p.rippleK * (.035 + .075 * size) * (1 - v) ** 2 * (1 + .4 * sway));
      c.fillRect(w * random() + u * 8 * sway, y + v * depth, u * (4 + 90 * v) * size, u * (.6 + 2 * v));
    }
    c.fillStyle = css(p.path);
    const x = s.x - s.r * .49 * 2 * sqrt(max(0, s.light * (1 - s.light)));
    for (let i = 0; i < 128; i++) {
      const n = i / 128, drift = sin(17 * i + t) + .55 * sin(6.7 * i - 1.4 * t);
      const half = s.r * (1 - .82 * n) * (.68 + .28 * sin(7.9 * i + .8 * t) + .12 * drift);
      c.globalAlpha = clamp(p.pathK * (1 - n) ** 1.65 * (.62 + .28 * sin(23 * i - t)) * (.28 + .72 * s.light));
      c.fillRect(x + s.r * (.035 + .31 * n) * drift - half, y + 1 + n * n * depth * .84, 2 * half, (.7 + 2 * n) * u);
    }
    if (p.warm < 1) {
      c.fillStyle = '#e2f6ff';
      for (let i = 0; i < 60; i++) {
        const x = random() * w, sy = random() * h * .32, twinkle = .34 + .26 * sin(t * (.55 + random()) + x);
        if (Math.hypot(s.x - x, s.cy - sy) <= s.r) continue;
        c.globalAlpha = twinkle * (1 - p.warm);
        c.fillRect(x, sy, u * 1.5, u * 1.5);
      }
    }
    if (p.glitter > 0) {
      // A raised sun scatters: glints wink on and off across a wider lane.
      random = lehmer(1213);
      for (let i = 0; i < 520; i++) {
        const v = random() ** 1.7, off = random() + random() + random() - 1.5, wink = sin(t * (.6 + random()) + random() * TAU), size = random();
        if (wink <= 0) continue;
        c.globalAlpha = clamp(p.glitter * wink ** 2 * (1 - .8 * v) * (1 - Math.abs(off) / 1.5));
        c.fillRect(s.x + off * s.full * 1.4 * (.55 + .9 * v), y + 2 + v * depth * .9, u * (3 + 26 * v) * (.4 + size), u * (.8 + 2.2 * v));
      }
    }
    c.globalAlpha = 1; c.globalCompositeOperation = 'source-over';
  }

  // Returns {set(altitude), stop()}. still: paint once, for thumbnails.
  function mount(canvas, draft, altitude = 45, still = false) {
    const reduced = matchMedia('(prefers-reduced-motion: reduce)');
    const c = canvas.getContext('2d', {alpha: false}), plate = document.createElement('canvas');
    let s, timer, pending, stale = false, seen = true;
    const frame = () => { c.drawImage(plate, 0, 0); effects(c, s, still || reduced.matches ? 201 : 201 + performance.now() / 1000); };
    function render() {
      const w = canvas.clientWidth || 1280, h = canvas.clientHeight || 720, scale = min(max(devicePixelRatio, 1.5), sqrt(4e6 / (w * h)));
      const W = max(1, round(w * scale)), H = max(1, round(h * scale));
      if (canvas.width !== W || canvas.height !== H || !s) { canvas.width = plate.width = W; canvas.height = plate.height = H; }
      stale = false;
      s = scene(W, H, draft, altitude);
      paint(plate.getContext('2d', {alpha: false}), s);
      frame();
    }
    function run() { clearInterval(timer); if (!s) return; if (!still && !reduced.matches && seen && !document.hidden) timer = setInterval(frame, 65); else frame(); }
    const sized = new ResizeObserver(() => { clearTimeout(pending); if (s) pending = setTimeout(render, 120); else { render(); run(); } });
    const watch = new IntersectionObserver(entries => { seen = entries.at(-1).isIntersecting; if (seen && stale) render(); run(); });
    sized.observe(canvas); watch.observe(canvas);
    reduced.addEventListener('change', run); document.addEventListener('visibilitychange', run);
    return {
      set(value) { if (value !== altitude) { altitude = value; if (s && seen) render(); else stale = true; } },
      stop() { clearInterval(timer); clearTimeout(pending); sized.disconnect(); watch.disconnect(); reduced.removeEventListener('change', run); document.removeEventListener('visibilitychange', run); },
    };
  }
  // Returns draw(altitude, seconds) at the canvas's own pixel size, for animations.
  // To close a loop, fade in the highlights of another moment on top.
  function painter(canvas, draft) {
    const c = canvas.getContext('2d', {alpha: false}), plate = document.createElement('canvas');
    let s, painted, layer;
    return (altitude, t, other = 0, fade = 0) => {
      // Colors hold still below -12 and above DAY_AT degrees, so the plate does too.
      const at = max(-12, min(DAY_AT, altitude)), key = `${at} ${canvas.width} ${canvas.height}`;
      if (key !== painted) {
        plate.width = canvas.width; plate.height = canvas.height;
        s = scene(plate.width, plate.height, draft, at);
        paint(plate.getContext('2d', {alpha: false}), s);
        painted = key;
      }
      c.drawImage(plate, 0, 0); effects(c, s, t);
      if (fade > 0) {
        layer ??= document.createElement('canvas');
        layer.width = canvas.width; layer.height = canvas.height;
        const k = layer.getContext('2d', {alpha: false});
        k.drawImage(plate, 0, 0); effects(k, s, other);
        c.globalAlpha = fade; c.drawImage(layer, 0, 0); c.globalAlpha = 1;
      }
    };
  }
  // Other studies add their own day states, given as changes to DAY.
  const define = (name, state) => { drafts[name] = {...DAY, ...state}; };
  window.TidesClear = {mount, painter, define};
})();
