// Eight daylight studies for the Tides wallpaper. All keep the horizon of
// crates/intide-tides/src/scene.rs, and most its headlands and solar radius. Each study paints one still
// plate; effects() then only adds light, like the shell's screen-blended strokes.
(() => {
  const {sin, cos, PI, exp, sqrt, abs, min, max, floor, hypot, atan2} = Math;
  const TAU = 2 * PI, HORIZON = .535;
  const clamp = (x, a = 0, b = 1) => max(a, min(b, x));
  const smooth = (a, b, x) => { const t = clamp((x - a) / (b - a)); return t * t * (3 - 2 * t); };
  const rgb = hex => [1, 3, 5].map(i => parseInt(hex.slice(i, i + 2), 16));
  const rgba = (hex, a) => `rgba(${rgb(hex)},${a})`;
  const lehmer = seed => () => (seed = seed * 16807 % 2147483647) / 2147483647;

  // Value noise and its fractal sum, for clouds, mist and sand.
  const lattice = (() => { const r = lehmer(97); return Float32Array.from({length: 65536}, r); })();
  function noise(x, y) {
    const i = floor(x), j = floor(y);
    let u = x - i, v = y - j;
    u = u * u * (3 - 2 * u); v = v * v * (3 - 2 * v);
    const at = (a, b) => lattice[(a & 255) + 256 * (b & 255)];
    const p = at(i, j), q = at(i, j + 1);
    return p + u * (at(i + 1, j) - p) + v * (q + u * (at(i + 1, j + 1) - q) - p - u * (at(i + 1, j) - p));
  }
  function fbm(x, y, octaves = 5) {
    let sum = 0, amp = .5;
    for (let i = 0; i < octaves; i++) { sum += amp * noise(x, y); x = x * 2.03 + 17.3; y = y * 2.03 + 9.1; amp *= .5; }
    return sum / (1 - amp * 2);
  }

  const linear = (c, y, end, stops) => {
    const g = c.createLinearGradient(0, y, 0, end);
    for (const [at, color] of stops) g.addColorStop(at, color);
    return g;
  };
  function glow(c, x, y, r, color, alpha, squash = 1) {
    c.save();
    c.translate(x, y); c.scale(1, squash);
    const g = c.createRadialGradient(0, 0, 0, 0, 0, r);
    g.addColorStop(0, rgba(color, alpha)); g.addColorStop(.38, rgba(color, .39 * alpha)); g.addColorStop(1, rgba(color, 0));
    c.fillStyle = g; c.fillRect(-r, -r, 2 * r, 2 * r);
    c.restore();
  }
  // Per-pixel layer at reduced size; f returns [r, g, b, alpha 0..1].
  function field(c, x0, y0, w, h, step, f) {
    const cols = Math.ceil(w / step), rows = Math.ceil(h / step);
    const layer = document.createElement('canvas');
    layer.width = cols; layer.height = rows;
    const k = layer.getContext('2d'), image = k.createImageData(cols, rows);
    for (let j = 0, n = 0; j < rows; j++) for (let i = 0; i < cols; i++, n += 4) {
      const p = f(x0 + (i + .5) * step, y0 + (j + .5) * step);
      image.data[n] = p[0]; image.data[n + 1] = p[1]; image.data[n + 2] = p[2]; image.data[n + 3] = 255 * p[3];
    }
    k.putImageData(image, 0, 0);
    c.imageSmoothingQuality = 'high';
    c.drawImage(layer, x0, y0, cols * step, rows * step);
  }
  const blend = (a, b, t) => [a[0] + t * (b[0] - a[0]), a[1] + t * (b[1] - a[1]), a[2] + t * (b[2] - a[2])];

  const SHORES = [[.38, .36, .065, .09], [.30, .31, .14, .12], [.255, .19, .11, .21], [.13, .14, .065, .108]];
  function coastPaths(s) {
    const random = lehmer(23), span = min(s.w, (s.w / 2 - s.r) / .42), out = [];
    SHORES.forEach((ridge, layer) => {
      for (const side of [0, 1]) {
        const path = new Path2D(), peak = ridge[side + 2] * min(s.h, s.w), phase = random() * TAU;
        path.moveTo(side * s.w, s.y);
        for (let i = 0; i <= 600; i++) {
          const u = i / 600;
          let top = 1 + .21 * sin(9 * u + phase);
          for (let f = 1; f < 100; f *= 2.15) top += .16 * sin(24 * u * f + phase * f) / f ** .8;
          path.lineTo(side * s.w + (side ? -1 : 1) * u * span * ridge[side], s.y - peak * top * (1 - u) ** .9);
        }
        path.closePath();
        out.push({path, layer});
      }
    });
    return out;
  }
  // inks: four [top, foot] pairs, far to near. mist > 0 drowns each foot in sea air.
  function coast(c, s, inks, {reflect = .4, mist, mistAlpha = 0} = {}) {
    for (const {path, layer} of s.coasts) {
      const [top, foot] = inks[layer];
      c.fillStyle = linear(c, s.y - s.h * .2, s.y, [[0, top], [1, foot]]);
      c.fill(path);
      if (mist) {
        c.save(); c.clip(path);
        c.fillStyle = linear(c, s.y - s.h * .11, s.y, [[0, rgba(mist, 0)], [1, rgba(mist, mistAlpha * (1 - layer * .17))]]);
        c.fillRect(0, 0, s.w, s.y); c.restore();
      }
      if (!reflect) continue;
      c.save();
      c.translate(0, s.y * 1.72); c.scale(1, -.72);
      c.globalAlpha = reflect;
      c.fillStyle = linear(c, s.y - s.h * .22, s.y, [[0, rgba(top, 0)], [.45, rgba(top, .7)], [1, foot]]);
      c.fill(path);
      c.restore();
    }
  }
  const sky = (c, s, stops) => { c.fillStyle = linear(c, 0, s.y, stops); c.fillRect(0, 0, s.w, s.y); };
  const sea = (c, s, stops) => { c.fillStyle = linear(c, s.y, s.h, stops); c.fillRect(0, s.y, s.w, s.h - s.y); };
  function above(c, s, draw) { c.save(); c.beginPath(); c.rect(0, 0, s.w, s.y); c.clip(); draw(); c.restore(); }
  function disc(c, s, x, y, r, top, bottom) {
    c.fillStyle = linear(c, y - r, y + r, [[0, top], [1, bottom]]);
    c.beginPath(); c.arc(x, y, r, 0, TAU); c.fill();
  }
  // Long, low swell drawn into the plate so daylight water has shadow as well as glint.
  function swell(c, s, color, alpha, seed = 311, count = 520) {
    const random = lehmer(seed);
    c.fillStyle = color;
    for (let i = 0; i < count; i++) {
      const v = random() ** 1.8, size = random(), x = random() * s.w, y = s.y + v * (s.h - s.y);
      c.globalAlpha = alpha * (.35 + .65 * size) * (1 - .55 * v);
      c.beginPath();
      c.ellipse(x, y, s.u * (14 + 190 * v) * (.3 + size), s.u * (.5 + 2.6 * v), 0, 0, TAU);
      c.fill();
    }
    c.globalAlpha = 1;
  }
  // The shipped effects(): 320 ripples and a 128-step reflected path, lighten only.
  function ripples(c, s, t, color, strength) {
    const random = lehmer(719), depth = s.h - s.y;
    c.fillStyle = color;
    for (let i = 0; i < 320; i++) {
      const v = random() ** 2, sway = sin(t + random() * TAU), size = random();
      c.globalAlpha = clamp(strength * (.035 + .075 * size) * (1 - v) ** 2 * (1 + .4 * sway));
      c.fillRect(s.w * random() + s.u * 8 * sway, s.y + v * depth, s.u * (4 + 90 * v) * size, s.u * (.6 + 2 * v));
    }
    c.globalAlpha = 1;
  }
  function trail(c, s, t, color, strength, x = s.w / 2, r = s.r, spread = 1) {
    c.fillStyle = color;
    for (let i = 0; i < 128; i++) {
      const u = i / 128, drift = sin(17 * i + t) + .55 * sin(6.7 * i - 1.4 * t);
      const half = r * (1 - .82 * u * (2 - spread)) * (.68 + .28 * sin(7.9 * i + .8 * t) + .12 * drift);
      c.globalAlpha = clamp(strength * (1 - u) ** 1.65 * (.62 + .28 * sin(23 * i - t)));
      c.fillRect(x + r * (.035 + .31 * u) * drift - half, s.y + 1 + u * u * (s.h - s.y) * .84, 2 * half, (.7 + 2 * u) * s.u);
    }
    c.globalAlpha = 1;
  }
  // Scattered sparkle for a high sun: small glints that wink on and off.
  function glitter(c, s, t, color, strength, x, width, count = 420) {
    const random = lehmer(1213), depth = s.h - s.y;
    c.fillStyle = color;
    for (let i = 0; i < count; i++) {
      const v = random() ** 1.7, off = random() + random() + random() - 1.5, wink = sin(t * (.6 + random()) + random() * TAU);
      const size = random();
      c.globalAlpha = clamp(strength * max(0, wink) ** 2 * (1 - .8 * v) * (1 - abs(off) / 1.5));
      c.fillRect(x + off * width * (.55 + .9 * v), s.y + 2 + v * depth * .9, s.u * (3 + 26 * v) * (.4 + size), s.u * (.8 + 2.2 * v));
    }
    c.globalAlpha = 1;
  }

  // Heaped cloud: puffs budding off puffs in a depth buffer, lit by its slope.
  // towers: [x / w, height / h, half-width / h]; air fades the bank into the sky.
  function cumuli(c, s, sx, sy, seed, towers, air) {
    const step = s.h / 540, cols = Math.ceil(s.w / step), rows = Math.ceil(s.y / step);
    const z = new Float32Array(cols * rows), random = lehmer(seed), H = s.h / step;
    function puff(x, y, d, r) {
      for (let j = max(0, floor(y - r)); j < min(rows, y + r); j++) for (let i = max(0, floor(x - r)); i < min(cols, x + r); i++) {
        const q = r * r - (i - x) ** 2 - (j - y) ** 2;
        if (q > 0) z[j * cols + i] = max(z[j * cols + i], d + sqrt(q));
      }
    }
    function bud(x, y, d, r, level) {
      puff(x, y, d, r);
      if (!level || r < 2) return;
      for (let i = 0; i < 9; i++) {
        const a = -PI * (random() * 1.3 - .15), out = r * (.55 + .4 * random());
        bud(x + out * cos(a), y + out * sin(a) * .9, d + r * .5 * random(), r * (.3 + .26 * random()), level - 1);
      }
    }
    for (const [tx, height, half] of towers) for (let i = 0; i < 11; i++) {
      const q = 2 * random() - 1, top = height * (1 - q * q) * (.55 + .45 * random());
      for (let y = 0; y <= top; y += .035) bud(tx * cols + q * half * H * (1 - .45 * y / height), rows - y * H, 40 + 25 * random(), H * (.026 + .022 * random()), 2);
    }
    const layer = document.createElement('canvas'); layer.width = cols; layer.height = rows;
    const k = layer.getContext('2d'), image = k.createImageData(cols, rows);
    const shade = rgb('#86a9ca'), mid = rgb('#cfdfec'), lit = rgb('#ffffff'), haze = rgb('#d3ecf3');
    const at = (i, j) => z[clamp(j, 0, rows - 1) * cols + clamp(i, 0, cols - 1)];
    for (let j = 0; j < rows; j++) for (let i = 0; i < cols; i++) {
      const here = at(i, j); if (!here) continue;
      // Two slope scales: whole towers, then the buds on them.
      let nx = 0, ny = 0;
      for (const [m, g] of [[2, .5], [7, 1.1]]) { nx += g * clamp((at(i - m, j) - at(i + m, j)) / (2 * m), -1.6, 1.6); ny += g * clamp((at(i, j - m) - at(i, j + m)) / (2 * m), -1.6, 1.6); }
      const lx = sx / step - i, ly = sy / step - H * .12 - j, l = hypot(lx, ly), n = 1 / hypot(nx, ny, 1);
      const sun = (nx * lx / l * .75 + ny * ly / l + .55) * n, soft = .1 * (fbm(i * .06, j * .08, 4) - .5);
      const light = clamp(.42 + .5 * sun + soft);
      let p = blend(shade, mid, smooth(.05, .5, light)); p = blend(p, lit, smooth(.42, .86, light));
      p = blend(p, haze, max(air, .92 * smooth(rows - H * .15, rows, j)));
      const o = 4 * (j * cols + i);
      image.data[o] = p[0]; image.data[o + 1] = p[1]; image.data[o + 2] = p[2]; image.data[o + 3] = 255;
    }
    k.putImageData(image, 0, 0);
    c.save(); c.imageSmoothingQuality = 'high'; c.filter = `blur(${1.1 * s.u}px)`;
    // Overscan, so the blur never reaches past the cloud at the screen edge.
    const pad = 4 * s.u;
    c.drawImage(layer, -pad, 0, cols * step + 2 * pad, rows * step); c.restore();
  }

  const LOW = s => s.y - s.r * .085;
  const studies = {
    noon: {
      plate(c, s) {
        sky(c, s, [[0, '#1c63b4'], [.4, '#3f8fd4'], [.75, '#86c3ea'], [1, '#d9eef4']]);
        glow(c, s.w / 2, s.y, s.h * .8, '#e9f8ff', .55);
        sea(c, s, [[0, '#5aa9c4'], [.12, '#2f86ae'], [.45, '#165f8f'], [1, '#0c3d69']]);
        swell(c, s, '#0b4a78', .16);
        coast(c, s, [['#7fabc8', '#a4c8da'], ['#4f86a4', '#78a9bf'], ['#2f6a80', '#4d8797'], ['#1d4d5c', '#2f6470']], {mist: '#d9eef4', mistAlpha: .4});
        above(c, s, () => {
          glow(c, s.w / 2, LOW(s), s.r * 2.5, '#fff6d4', .8);
          disc(c, s, s.w / 2, LOW(s), s.r, '#ffffff', '#fff0b8');
        });
      },
      effects(c, s, t) { ripples(c, s, t, '#c9f3ff', 2.4); trail(c, s, t, '#fff3c4', .82); },
    },
    haze: {
      plate(c, s) {
        sky(c, s, [[0, '#6f8d9c'], [.45, '#9fb4ba'], [.82, '#dcdfd8'], [1, '#ece9de']]);
        sea(c, s, [[0, '#dfe0d8'], [.2, '#a9bbbe'], [.6, '#7f99a3'], [1, '#5f7d8a']]);
        const y = s.y - s.r * .9, r = s.r * .74;
        glow(c, s.w / 2, y, s.r * 2.3, '#fffaf0', .7);
        disc(c, s, s.w / 2, y, r, '#ffffff', '#fdf6e6');
        // Each headland stands in its own bank of sea fog.
        const inks = [['#b6c5c8', '#d5dbd6'], ['#93a9b0', '#c6d0ce'], ['#6c8993', '#afbfc0'], ['#4a6b77', '#93a9ae']];
        coast(c, s, inks, {reflect: .3, mist: '#eceae0', mistAlpha: .95});
        field(c, 0, s.y - s.h * .16, s.w, s.h * .34, 3, (x, y) => {
          const v = (y - s.y) / s.h, body = exp(-((v / .05) ** 2));
          const n = fbm(x / s.h * 1.5, y / s.h * 11, 5);
          return [240, 238, 229, clamp(body * (.4 + .8 * (n - .3)) + .5 * exp(-((v / .085) ** 2)) * smooth(.35, .8, n))];
        });
        swell(c, s, '#5d7a86', .07);
      },
      effects(c, s, t) { ripples(c, s, t, '#ffffff', 2.2); trail(c, s, t, '#fffaf0', .95, s.w / 2, s.r * .8, 1.25); },
    },
    apricot: {
      plate(c, s) {
        sky(c, s, [[0, '#5f97c2'], [.36, '#a3c4d0'], [.68, '#fbe0bb'], [.9, '#ffce97'], [1, '#ffe8c0']]);
        glow(c, s.w / 2, s.y, s.h * .72, '#ffdca6', .6);
        sea(c, s, [[0, '#f7c9a0'], [.16, '#d3a59b'], [.5, '#7f94b0'], [1, '#48709a']]);
        swell(c, s, '#4d5d80', .13);
        coast(c, s, [['#d3a596', '#ecc29f'], ['#a77f86', '#d2a592'], ['#72637c', '#a4838a'], ['#48496a', '#74667f']], {mist: '#ffd9a6', mistAlpha: .5});
        above(c, s, () => {
          glow(c, s.w / 2, LOW(s), s.r * 2.4, '#ffd48c', .85);
          disc(c, s, s.w / 2, LOW(s), s.r, '#fffdf3', '#ffc766');
        });
      },
      effects(c, s, t) { ripples(c, s, t, '#ffe3b8', 2.2); trail(c, s, t, '#fff0b8', .85); },
    },
    lowtide: {
      plate(c, s) {
        sky(c, s, [[0, '#4a9ac0'], [.5, '#8cc6d6'], [.85, '#cfe6df'], [1, '#f0eedb']]);
        glow(c, s.w / 2, s.y, s.h * .7, '#fff8df', .6);
        sea(c, s, [[0, '#7fc4c6'], [.1, '#4fa9b3'], [.24, '#6fbdbb'], [1, '#c9b48d']]);
        coast(c, s, [['#8fb9c0', '#b7d2cd'], ['#5f97a0', '#90b9b5'], ['#3e7780', '#669a98'], ['#285a63', '#467d7e']], {reflect: .35, mist: '#eef0dd', mistAlpha: .45});
        above(c, s, () => {
          glow(c, s.w / 2, LOW(s), s.r * 2.4, '#fff3cc', .8);
          disc(c, s, s.w / 2, LOW(s), s.r, '#ffffff', '#ffe9a8');
        });
        // Drained flats in perspective: ridged sand, with pools that keep the sky.
        const depth = s.h - s.y, dry = rgb('#ecdcb8'), wet = rgb('#c3ab84'), high = rgb('#5fafc4'), low = rgb('#d9ede0');
        field(c, 0, s.y, s.w, depth, 1.5, (x, y) => {
          const v = (y - s.y) / depth, z = 1 / (v + .09), X = (x - s.w / 2) / s.h * z;
          const edge = smooth(.15, .2, v + .13 * (fbm(X * .45 + 40, z * .7, 4) - .5));
          if (edge <= 0) return [0, 0, 0, 0];
          // Runnels lie along the shore, so stretch the ground sideways.
          const ground = fbm(X * .34 + 11, z * 1.35 + 5, 5) - .012 - .045 * smooth(.6, .15, v);
          const bend = 5 * fbm(X * .7 + 3, z * .9, 3), near = smooth(.12, .5, v);
          const ridge = clamp(.5 + (sin(z * 62 + 3.4 * bend + X * 1.6) * .5) * smooth(.3, .62, fbm(X * 1.6 + 9, z * 3, 3)) * 1.25);
          let p = blend(wet, dry, smooth(.47, .6, ground));
          p = blend(p, [150, 124, 92], .24 * near * (1 - ridge) ** 2);
          p = blend(p, [255, 250, 232], .3 * near * ridge ** 3);
          const pool = smooth(.496, .482, ground + .008 * near * ridge);
          const sun = exp(-(((x - s.w / 2) / (s.r * (1.05 - .35 * v))) ** 2)) * (1 - .6 * v);
          const water = blend(blend(low, high, clamp(v * 1.2)), [255, 248, 220], .85 * sun);
          p = blend(p, [255, 243, 208], .3 * sun);
          p = blend(p, water, pool);
          return [p[0], p[1], p[2], edge];
        });
        // A thin wash of foam where the sea has stopped falling.
        field(c, 0, s.y, s.w, depth * .3, 1, (x, y) => {
          const v = (y - s.y) / depth, z = 1 / (v + .09), X = (x - s.w / 2) / s.h * z;
          const e = v + .13 * (fbm(X * .45 + 40, z * .7, 4) - .5);
          return [255, 255, 250, .75 * exp(-(((e - .158) / .007) ** 2)) * smooth(.3, .55, fbm(X * 4, z * 5, 3))];
        });
      },
      effects(c, s, t) {
        c.save(); c.beginPath(); c.rect(0, s.y, s.w, (s.h - s.y) * .15); c.clip();
        ripples(c, s, t, '#ffffff', 3.2); trail(c, s, t, '#fff6d2', .8); c.restore();
      },
    },
    cumulus: {
      plate(c, s) {
        sky(c, s, [[0, '#1f6fc0'], [.45, '#4b9cdb'], [.85, '#9fd2ee'], [1, '#d3ecf3']]);
        const sx = s.w * .7, sy = s.y * .3;
        glow(c, sx, sy, s.h * .52, '#f4fbff', .9);
        cumuli(c, s, sx, sy, 5, [[.02, .3, .24], [.24, .2, .15], [.77, .18, .15], [.97, .33, .24]], .38);
        cumuli(c, s, sx, sy, 29, [[.13, .21, .15], [.3, .1, .1], [.41, .045, .07], [.6, .055, .08], [.7, .1, .11], [.86, .2, .15]], .12);
        disc(c, s, sx, sy, s.r * .36, '#ffffff', '#fffbe6');
        sea(c, s, [[0, '#8cc6da'], [.1, '#4a9dc4'], [.45, '#1f6fa3'], [1, '#114a7c']]);
        glow(c, sx, s.y, s.w * .5, '#eaf8fb', .5, .12);
        swell(c, s, '#0d4d80', .17);
        coast(c, s, [['#86b0c8', '#b0d0de'], ['#4f8a92', '#7fb0b4'], ['#2f7068', '#558f88'], ['#1c5148', '#356e64']], {mist: '#d3ecf3', mistAlpha: .4});
      },
      effects(c, s, t) { ripples(c, s, t, '#d9f6ff', 2.6); glitter(c, s, t, '#ffffff', .95, s.w * .7, s.r * 1.5, 620); },
    },
    bands: {
      // The Solstice mark at wallpaper size: 24-unit geometry, flat ink, no texture.
      plate(c, s) {
        c.fillStyle = '#6ca8c0'; c.fillRect(0, 0, s.w, s.h);
        const k = s.r / 9.4, cx = s.w / 2, cy = s.y - 0.8 * k;
        above(c, s, () => ['#80b6ca', '#93c4d3', '#b3d9e0'].forEach((color, i) => {
          c.fillStyle = color; c.beginPath(); c.arc(cx, cy, s.r * [3.9, 2.75, 1.75][i], 0, TAU); c.fill();
        }));
        above(c, s, () => { c.fillStyle = '#fff4d0'; c.beginPath(); c.arc(cx, cy, s.r, 0, TAU); c.fill(); });
        const hills = [[-.02, .34, .15, '#5f9fb4'], [1.03, .36, .19, '#5f9fb4'], [-.05, .24, .2, '#2f7690'], [1.05, .22, .14, '#2f7690']];
        above(c, s, () => hills.forEach(([x, rx, ry, color]) => {
          c.fillStyle = color; c.beginPath(); c.ellipse(x * s.w, s.y, rx * min(s.h * 1.25, s.w * .72), ry * min(s.h, s.w), 0, 0, TAU); c.fill();
        }));
        ['#3c8ba3', '#2f7c97', '#246c89', '#1b5c7a', '#144d6a'].forEach((color, i) => {
          c.fillStyle = color; c.fillRect(0, s.y + (s.h - s.y) * (i / 5) ** 1.25, s.w, s.h);
        });
        // The mark's two bands. Kept, so the moving light can pass behind them.
        s.bars = [[19.42, 2, 2.4], [11.74, 6.2, 2.2]].map(([w, y, h]) => [w * k, y * k, h * k]);
        c.fillStyle = '#fff4d0';
        for (const [w, y, h] of s.bars) { c.beginPath(); c.roundRect(cx - w / 2, s.y + y, w, h, h / 2); c.fill(); }
      },
      effects(c, s, t) {
        c.save(); c.beginPath(); c.rect(0, 0, s.w, s.h);
        for (const [w, y, h] of s.bars) c.roundRect((s.w - w) / 2, s.y + y, w, h, h / 2);
        c.clip('evenodd');
        // Glide: one long light slips along each step of the water.
        for (let i = 0; i < 5; i++) {
          const y = s.y + (s.h - s.y) * (i / 5) ** 1.25, x = s.w * (.5 + .34 * sin(t * .16 + i * 2.1));
          for (const [dx, w] of [[-.27, .16], [.2, .1], [.36, .045]]) {
            const len = w * s.w; let left = x + dx * s.w * (i % 2 ? -1 : 1);
            c.fillStyle = '#9fd3dc'; c.globalAlpha = .34 - .035 * i;
            c.beginPath(); c.roundRect(left - len / 2, y + s.u * (13 + 7 * i), len, s.u * (3 + i), 9 * s.u); c.fill();
          }
        }
        c.restore();
      },
    },
    daymoon: {
      plate(c, s) {
        sky(c, s, [[0, '#4b7fb8'], [.4, '#7aa9d2'], [.75, '#b5cfe0'], [.92, '#e6dcda'], [1, '#f3e3d6']]);
        // A fixed gibbous phase, tilted like Lunation but raised higher.
        const light = .88, lift = .75, r = s.r * (1 - .29 * lift), x = s.w / 2, y = s.y - s.r * .085 - s.h * .2 * lift;
        s.moon = {x, y, r};
        glow(c, x, y, r * 2.3, '#eef6fb', .4);
        c.save(); c.translate(x, y); c.rotate(-.48 * lift); c.scale(-1, 1);
        // The night side stays clear, so the real sky shows through past the terminator.
        field(c, -r - 2, -r - 2, 2 * r + 4, 2 * r + 4, 1, (a, b) => {
          const half = sqrt(max(0, r * r - b * b)), d = hypot(a, b);
          const day = half && smooth(-.02, .34, (half * (2 * light - 1) - a) / half);
          const seas = smooth(.42, .72, fbm(a / r * 1.9 + 5.2, b / r * 1.9 + 8.6, 5));
          return [...blend([252, 253, 253], [176, 201, 222], .55 * seas + .15 * smooth(.75, 1, d / r)), clamp(r - d + .5) * day];
        });
        c.restore();
        field(c, 0, 0, s.w, s.y, 3, (a, b) => {
          const q = a / s.h, z = b / s.h, n = fbm(q * 1.1 + 2.5 * z + 3, z * 7 - q * .9 + 1.7 * fbm(q * 2, z * 2, 3), 6);
          return [255, 252, 250, .6 * smooth(.5, .82, n) * smooth(0, .3, z) ];
        });
        sea(c, s, [[0, '#d9d3d6'], [.14, '#9db8cd'], [.5, '#5b87ae'], [1, '#365f8c']]);
        swell(c, s, '#3d6a98', .14);
        coast(c, s, [['#a9bdd0', '#d0d2d8'], ['#7f9dba', '#b0bfcd'], ['#56799b', '#869fb8'], ['#385a7e', '#5f7f9f']], {mist: '#f3e3d6', mistAlpha: .55});
      },
      effects(c, s, t) { ripples(c, s, t, '#ffffff', 2.4); trail(c, s, t, '#f6fbff', .36, s.moon.x + s.moon.r * .3, s.moon.r * .8); },
    },
    shafts: {
      plate(c, s) {
        const sx = s.w * .5, sy = s.y * .3, top = rgb('#3d5566'), dark = rgb('#566f7f'), pale = rgb('#c5d2d3');
        sky(c, s, [[0, '#6d8592'], [.6, '#a9bcc1'], [1, '#f1e6c8']]);
        glow(c, s.w / 2, s.y, s.w * .5, '#fff0c4', .8, .3);
        const lid = (x, y) => (s.y * .44 - y) / (s.h * .13) + 2.2 * (fbm(x / s.h * 2 + 6, y / s.h * 4.6 + 2, 6) - .5);
        field(c, 0, 0, s.w, s.y, 2, (x, y) => {
          // Shafts fan out from the hidden sun through gaps in the lid.
          const a = atan2(x - sx, y - sy + s.h * .1), beam = smooth(.44, .7, fbm(a * 8 + 20, 2.5, 3));
          const fall = smooth(s.y * .22, s.y * .6, y) * exp(-((a / .85) ** 2));
          return [255, 243, 209, .72 * beam * fall];
        });
        field(c, 0, 0, s.w, s.y, 1.5, (x, y) => {
          const k = lid(x, y); if (k <= 0) return [0, 0, 0, 0];
          const near = exp(-((hypot(x - sx, (y - sy) * 1.7) / (s.h * .34)) ** 2));
          const relief = clamp(.5 + .55 * (lid(x, y) - lid(x + (sx - x) * .03, y + s.h * .02)));
          let p = blend(blend(top, dark, relief), pale, .55 * relief * smooth(2.4, .2, k));
          p = blend(p, [255, 246, 222], near * (.35 + .6 * smooth(1.6, 0, k)));
          return [...p, smooth(0, .7, k)];
        });
        sea(c, s, [[0, '#a9b8b4'], [.12, '#6f8c94'], [.45, '#3d6070'], [1, '#213f50']]);
        glow(c, s.w / 2, s.y + 2, s.h * .62, '#fff1c8', .85, .16);
        swell(c, s, '#1f4354', .2);
        coast(c, s, [['#8fa3a9', '#c4c8bb'], ['#617d87', '#96a5a3'], ['#3f5d69', '#6c838a'], ['#27434f', '#456069']], {mist: '#f1e6c8', mistAlpha: .4});
      },
      effects(c, s, t) { ripples(c, s, t, '#e8f1ec', 1.9); glitter(c, s, t, '#fff4d2', .95, s.w / 2, s.r * 2.1, 700); trail(c, s, t, '#fff0c8', .3, s.w / 2, s.r * 1.5); },
    },
  };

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

  function mount(canvas, id) {
    const study = studies[id], reduced = matchMedia('(prefers-reduced-motion: reduce)');
    const c = canvas.getContext('2d', {alpha: false}), plate = document.createElement('canvas');
    let s, timer, seen = true;
    function resize() {
      const w = canvas.clientWidth || 1280, h = canvas.clientHeight || 720, scale = min(max(devicePixelRatio, 1.5), sqrt(4e6 / (w * h)));
      canvas.width = plate.width = Math.round(w * scale); canvas.height = plate.height = Math.round(h * scale);
      s = {w: canvas.width, h: canvas.height};
      s.y = Math.round(s.h * HORIZON); s.u = s.h / 900; s.r = min(s.h * .192, s.w * .26); s.coasts = coastPaths(s);
      const k = plate.getContext('2d', {alpha: false});
      study.plate(k, s);
      if (id !== 'bands') { k.globalAlpha = .035; k.fillStyle = k.createPattern(grainTile(), 'repeat'); k.fillRect(0, 0, s.w, s.h); k.globalAlpha = 1; }
      frame();
    }
    function frame() {
      c.globalCompositeOperation = 'source-over'; c.globalAlpha = 1;
      c.drawImage(plate, 0, 0);
      c.globalCompositeOperation = 'screen';
      study.effects(c, s, reduced.matches ? 201 : 201 + performance.now() / 1000);
    }
    // Same 65 ms cadence as the shell on AC power.
    function run() { clearInterval(timer); if (!reduced.matches && seen && !document.hidden) timer = setInterval(frame, 65); else if (s) frame(); }
    const watch = new IntersectionObserver(([e]) => { seen = e.isIntersecting; run(); });
    // Also covers entering full screen, and paints the first frame.
    let pending;
    const sized = new ResizeObserver(() => { clearTimeout(pending); if (s) pending = setTimeout(resize, 120); else resize(); });
    sized.observe(canvas); watch.observe(canvas);
    reduced.addEventListener('change', run); document.addEventListener('visibilitychange', run);
    return () => { clearInterval(timer); watch.disconnect(); sized.disconnect(); clearTimeout(pending); reduced.removeEventListener('change', run); document.removeEventListener('visibilitychange', run); };
  }
  window.TidesDay = {mount, ids: Object.keys(studies)};
})();
