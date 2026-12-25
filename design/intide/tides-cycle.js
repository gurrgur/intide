// A whole day of Tides, driven by the sun's altitude as in scene.rs. The path is a plain
// equinox day at 50° N with a fixed half moon, not sky.rs's real position and phase. Load after tides-clear.js and the palettes.
(() => {
  const {sin, cos, asin, PI, max, min} = Math, RAD = PI / 180, LOOP = 30, STEPS = 1440;
  const smooth = (a, b, x) => { const t = max(0, min(1, (x - a) / (b - a))); return t * t * (3 - 2 * t); };
  const altitude = hour => asin(cos(50 * RAD) * cos((hour - 12) * 15 * RAD)) / RAD;
  // Twilight gets more screen time than the hours when nothing changes.
  const spent = [0];
  for (let i = 0; i < STEPS; i++) {
    const a = altitude((i + .5) / 60);
    spent.push(spent[i] + 1 + 4.5 * smooth(-18, -11, a) * (1 - smooth(9, 18, a)));
  }
  function hourAt(seconds) {
    const goal = (seconds % LOOP) / LOOP * spent[STEPS], i = max(1, spent.findIndex(v => v > goal));
    return (i - 1 + (goal - spent[i - 1]) / (spent[i] - spent[i - 1])) / 60;
  }
  const secondsAt = hour => { const i = min(STEPS - 1, Math.floor(hour * 60)); return (spent[i] + (hour * 60 - i) * (spent[i + 1] - spent[i])) / spent[STEPS] * LOOP; };
  function phase(hour) {
    const a = altitude(hour), morning = hour < 12;
    if (a <= -12) return 'Night';
    if (a < -1) return morning ? 'Dawn' : 'Dusk';
    if (a < 1) return morning ? 'Sunrise' : 'Sunset';
    return a < 10 ? morning ? 'Early morning' : 'Early evening' : 'Day';
  }

  const X = hour => hour / 24 * 1000, Y = a => 50 - a;
  const curve = Array.from({length: 97}, (_, i) => `${i ? 'L' : 'M'}${X(i / 4)} ${Y(altitude(i / 4)).toFixed(2)}`).join('');
  const STYLE = `
    .cycle { background: #141a22; color: #f7f9fc; font: 500 15px/1.3 Inter, 'Adwaita Sans', system-ui, sans-serif; }
    .cycle canvas { display: block; width: 100%; aspect-ratio: 16 / 9; }
    .cycle-bar { display: flex; align-items: center; gap: 24px; height: 120px; box-sizing: border-box; padding: 12px 28px; }
    .cycle button { flex: none; width: 44px; height: 44px; border: 0; border-radius: 50%; background: #2a3542; color: inherit; cursor: pointer; }
    .cycle svg { display: block; fill: none; }
    .cycle button svg { margin: auto; fill: currentColor; }
    .cycle-now { flex: none; width: 124px; }
    .cycle-now b { display: block; font-size: 30px; line-height: 1.1; font-variant-numeric: tabular-nums; }
    .cycle-path { position: relative; flex: 1; min-width: 0; height: 100%; }
    .cycle-path svg { width: 100%; height: 76px; overflow: visible; }
    .cycle-path path { stroke: #8fa3b8; stroke-width: 2; vector-effect: non-scaling-stroke; }
    .cycle-path .horizon { stroke: #43505f; stroke-width: 1; }
    .cycle-path i { position: absolute; width: 14px; height: 14px; margin: -7px; border-radius: 50%; background: #ffd598; }
    .cycle-path input { position: absolute; inset: 0; width: 100%; height: 100%; margin: 0; opacity: 0; cursor: ew-resize; }
    .cycle-path:focus-within, .cycle button:focus-visible { outline: 2px solid #ffc686; outline-offset: 3px; }
    .cycle-hours { display: flex; justify-content: space-between; color: #b6c1ce; font-size: 13px; }
  `;
  // Returns {seek(seconds), stop()}; seek pauses, for frame-by-frame recording.
  function mount(root, draft) {
    root.classList.add('cycle');
    root.innerHTML = `<style>${STYLE}</style><canvas role="img" aria-label="Tides through a whole day"></canvas>
      <div class="cycle-bar"><button></button><div class="cycle-now"><b></b><span></span></div>
      <div class="cycle-path"><svg viewBox="0 0 1000 100" preserveAspectRatio="none" aria-hidden="true"><path class="horizon" d="M0 50H1000"/><path d="${curve}"/></svg><i></i>
      <div class="cycle-hours"><span>00:00</span><span>06:00</span><span>12:00</span><span>18:00</span><span>24:00</span></div>
      <input type="range" min="0" max="23.99" step="0.01" aria-label="Time of day"></div></div>`;
    const [canvas, button, clock, label, dot, slider] = ['canvas', 'button', 'b', '.cycle-now span', 'i', 'input'].map(q => root.querySelector(q));
    const reduced = matchMedia('(prefers-reduced-motion: reduce)'), draw = TidesClear.painter(canvas, draft);
    let at = 0, last = 0, playing = !reduced.matches, seen = true, frame;
    function show() {
      const hour = hourAt(at), minutes = Math.floor(hour * 60 + 1e-6), width = Math.round(min(1920, root.clientWidth * devicePixelRatio)) || 1280;
      if (canvas.width !== width) { canvas.width = width; canvas.height = Math.round(width * 9 / 16); }
      draw(altitude(hour), 201 + at, 201 + at - LOOP, max(0, at - LOOP + 1.5) / 1.5);
      const time = [minutes / 60, minutes % 60].map(v => String(Math.floor(v)).padStart(2, '0')).join(':');
      clock.textContent = time; label.textContent = phase(hour);
      dot.style.left = hour / 24 * 100 + '%'; dot.style.top = Y(altitude(hour)) * .76 + 'px';
      slider.value = hour; slider.setAttribute('aria-valuetext', `${time}, ${phase(hour)}`);
    }
    function tick(now) {
      if (now - last > 30) { at = (at + min(.1, (now - last) / 1000)) % LOOP; last = now; show(); }
      frame = requestAnimationFrame(tick);
    }
    function run() {
      cancelAnimationFrame(frame);
      button.innerHTML = `<svg width="16" height="16" viewBox="0 0 16 16"><path d="${playing ? 'M3 2h4v12H3zM9 2h4v12H9z' : 'M4 2l10 6-10 6z'}"/></svg>`;
      button.setAttribute('aria-label', playing ? 'Pause' : 'Play');
      if (playing && seen) { last = performance.now(); frame = requestAnimationFrame(tick); }
    }
    button.onclick = () => { playing = !playing; run(); };
    slider.oninput = () => { playing = false; at = secondsAt(Number(slider.value)); run(); show(); };
    const calm = () => { if (reduced.matches) { playing = false; run(); } };
    reduced.addEventListener('change', calm);
    const watch = new IntersectionObserver(entries => { seen = entries.at(-1).isIntersecting; run(); });
    const sized = new ResizeObserver(show);
    watch.observe(canvas); sized.observe(root);
    if (!playing) at = LOOP / 2;
    run(); show();
    return {
      seek(seconds) { playing = false; at = seconds; run(); show(); },
      stop() { cancelAnimationFrame(frame); watch.disconnect(); sized.disconnect(); reduced.removeEventListener('change', calm); root.replaceChildren(); },
    };
  }
  window.TidesCycle = {mount, LOOP};
})();
