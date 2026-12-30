'use strict';

const $ = id => document.getElementById(id);
const clamp = (v, lo, hi) => Math.min(hi, Math.max(lo, v));
const calm = matchMedia('(prefers-reduced-motion: reduce)');

{
  const desk = $('desk');
  const MAX = 8;
  const about = {
    'master-stack': 'The first window keeps 60% of the screen and the rest share a column beside it.',
    'focus-fibonacci': 'Each new window splits the focused one in half, so what you focus decides where it goes.',
    'endless-canvas': 'Windows keep their size on an endless surface. Drag the background to look around, or drag a window to move it.',
  };
  const art = `<svg viewBox="0 0 400 300" preserveAspectRatio="xMidYMid slice">
    <rect width="400" height="300" fill="#ffd9c9"/><circle cx="270" cy="130" r="66" fill="#ff5226"/>
    <path d="M0 190Q90 120 190 178T400 150V300H0Z" fill="#8fbfe0"/>
    <path d="M0 228Q120 160 230 222T400 204V300H0Z" fill="#2f7fb8"/>
    <path d="M0 262Q100 214 210 256T400 246V300H0Z" fill="#143c5c"/></svg>`;
  const apps = [
    ['config', () => `<pre><b>layout</b> = {
  default = <em>"${layout}"</em>
  master-count = <em>1</em>
  master-ratio = <em>60</em>
  outer-gap = <em>16</em>
  inner-gap = <em>12</em>
}

<b>input</b> = {
  focus-mode = <em>"by-click"</em>
}</pre>`],
    ['', () => art],
    ['', () => `<pre><b>$</b> zwwmctl status
<b>$</b> zwwmctl clients -j
<b>$</b> zwwmctl dispatch tag 2
<b>$</b> zwwmctl dispatch overview ""
<b>$</b> zwwmctl reload
<b>$</b> </pre>`],
    ['clock', () => time()],
    ['', () => `<pre>#version 450
#include <em>"zwwm.glsl"</em>

<b>void</b> main() {
  zwwm_out =
    zwwm_window(zwwm_texture_rect_uv())
    * zwwm.opacity;
}</pre>`],
    ['light', () => `<ul><li><kbd>Super</kbd> <kbd>Enter</kbd> terminal</li><li><kbd>Super</kbd> <kbd>Q</kbd> close</li>
      <li><kbd>Super</kbd> <kbd>F</kbd> float</li><li><kbd>Super</kbd> <kbd>M</kbd> fullscreen</li></ul>`],
  ];
  const time = () => new Date().toLocaleTimeString([], { hour: '2-digit', minute: '2-digit' });

  let layout = 'master-stack';
  let wins = [];
  let recent = [];
  let next = 0;
  let cam = { x: 0, y: 0, z: 1 };
  let view = { w: 0, h: 0 };

  const focused = () => recent.at(-1);
  const focus = w => { recent = recent.filter(x => x !== w); recent.push(w); };
  const gaps = () => view.w < 600 ? [10, 8] : [16, 12];

  function split(w, target) {
    if (!target) { w.path = []; return; }
    w.path = [...target.path, 1];
    target.path = [...target.path, 0];
  }

  function collapse(w) {
    const depth = w.path.length - 1;
    if (depth < 0) return;
    const parent = w.path.slice(0, depth);
    for (const x of wins)
      if (x.path.length > depth && parent.every((side, i) => x.path[i] === side)) x.path.splice(depth, 1);
  }

  function column(list, x, y, w, h, gap) {
    const each = (h - gap * (list.length - 1)) / list.length;
    list.forEach((win, i) => { win.rect = { x, y: y + i * (each + gap), w, h: each, z: 1 }; });
  }

  function masterStack() {
    const [outer, inner] = gaps();
    const w = view.w - outer * 2, h = view.h - outer * 2;
    if (wins.length < 2) return column(wins, outer, outer, w, h, inner);
    const master = Math.floor((w - inner) * .6);
    column(wins.slice(0, 1), outer, outer, master, h, inner);
    column(wins.slice(1), outer + master + inner, outer, w - inner - master, h, inner);
  }

  function fibonacci() {
    const [outer, inner] = gaps();
    for (const win of wins) {
      let x = outer, y = outer, w = view.w - outer * 2, h = view.h - outer * 2;
      win.path.forEach((second, depth) => {
        if (depth % 2) {
          const half = (h - inner) / 2;
          if (second) y += half + inner;
          h = half;
        } else {
          const half = (w - inner) / 2;
          if (second) x += half + inner;
          w = half;
        }
      });
      win.rect = { x, y, w, h, z: 1 };
    }
  }

  function canvas() {
    for (const w of wins)
      w.rect = {
        x: (w.world.x - cam.x) * cam.z + view.w / 2,
        y: (w.world.y - cam.y) * cam.z + view.h / 2,
        w: w.world.w, h: w.world.h, z: cam.z,
      };
  }

  function scatter() {
    const spots = [[0, 0], [1, -.35], [-1, .3], [.75, .85], [-.7, -.85], [1.8, .5], [-1.8, -.4], [0, 1.5]];
    wins.forEach((w, i) => {
      const s = canvasSize(), [x, y] = spots[i % spots.length];
      w.world = { ...s, x: x * (s.w + 40) - s.w / 2, y: y * (s.h + 40) - s.h / 2 };
    });
  }

  const canvasSize = () => ({ w: clamp(view.w * .4, 210, 420), h: clamp(view.h * .45, 170, 290) });
  const centre = w => { cam.x = w.world.x + w.world.w / 2; cam.y = w.world.y + w.world.h / 2; };

  function render() {
    const free = layout === 'endless-canvas';
    if (free) canvas(); else if (layout === 'focus-fibonacci') fibonacci(); else masterStack();
    for (const w of wins) {
      const { x, y, w: width, h: height, z } = w.rect;
      w.el.style.transform = `translate(${x}px,${y}px) scale(${z})`;
      w.el.style.width = `${width}px`;
      w.el.style.height = `${height}px`;
      w.el.style.zIndex = recent.indexOf(w) + 1;
      w.el.classList.toggle('on', w === focused());
    }
    desk.classList.toggle('canvas', free);
    $('zoom').hidden = !free;
    $('zoom-level').textContent = `${cam.z.toFixed(2)}x`;
    $('zoom-in').disabled = cam.z >= 1.35;
    $('zoom-out').disabled = cam.z <= .25;
    $('win-open').disabled = wins.length >= MAX;
    $('win-close').disabled = !wins.length;
  }

  function open() {
    if (wins.length >= MAX) return;
    const [kind, body] = apps[next++ % apps.length];
    const el = document.createElement('div');
    el.className = 'win';
    el.innerHTML = `<div><div class="app ${kind}">${body()}</div></div>`;
    const s = canvasSize();
    const w = { el, kind, body, path: [], world: { ...s, x: cam.x - s.w / 2, y: cam.y - s.h / 2 } };
    split(w, focused());
    wins.push(w);
    focus(w);
    el.addEventListener('pointerdown', e => grab(e, w));
    render();
    desk.append(el);
  }

  function close() {
    const w = focused();
    if (!w) return;
    wins = wins.filter(x => x !== w);
    recent.pop();
    collapse(w);
    w.el.classList.add('bye');
    setTimeout(() => w.el.remove(), calm.matches ? 0 : 180);
    if (layout === 'endless-canvas' && focused()) centre(focused());
    render();
  }

  function setLayout(name) {
    layout = name;
    if (name === 'endless-canvas') {
      cam = { x: 0, y: 0, z: view.w < 600 ? .7 : 1 };
      scatter();
      if (focused()) centre(focused());
    }
    for (const b of $('layouts').children) b.setAttribute('aria-pressed', b.dataset.layout === name);
    for (const w of wins) if (w.kind === 'config') w.el.querySelector('.app').innerHTML = w.body();
    $('about').textContent = about[name];
    render();
  }

  function zoom(step) {
    cam.z = clamp(cam.z * step, .25, 1.35);
    if (Math.abs(cam.z - 1) < .05) cam.z = 1;
    render();
  }

  function move(dx, dy) {
    const from = focused();
    if (!from) return;
    const mid = w => [w.rect.x + w.rect.w * w.rect.z / 2, w.rect.y + w.rect.h * w.rect.z / 2];
    const [fx, fy] = mid(from);
    let best, least = Infinity;
    for (const w of wins) {
      const [x, y] = mid(w);
      const along = (x - fx) * dx + (y - fy) * dy;
      const away = Math.abs((x - fx) * dy) + Math.abs((y - fy) * dx);
      if (w !== from && along > 1 && along + away * 2 < least) { best = w; least = along + away * 2; }
    }
    if (!best) return;
    focus(best);
    if (layout === 'endless-canvas') centre(best);
    render();
  }

  function snap(w) {
    const reach = 16 / cam.z, gap = gaps()[1], a = w.world;
    let bx = reach, by = reach, sx = 0, sy = 0;
    for (const { world: b } of wins.filter(x => x !== w)) {
      if (a.y < b.y + b.h && b.y < a.y + a.h)
        for (const d of [b.x + b.w + gap - a.x, b.x - gap - a.w - a.x]) if (Math.abs(d) < bx) { bx = Math.abs(d); sx = d; }
      if (a.x < b.x + b.w && b.x < a.x + a.w)
        for (const d of [b.y + b.h + gap - a.y, b.y - gap - a.h - a.y]) if (Math.abs(d) < by) { by = Math.abs(d); sy = d; }
    }
    a.x += sx;
    a.y += sy;
  }

  function grab(e, w) {
    if (e.button) return;
    e.stopPropagation();
    if (w) { focus(w); render(); }
    if (layout !== 'endless-canvas') return;
    const start = { x: e.clientX, y: e.clientY, cx: cam.x, cy: cam.y, wx: w?.world.x, wy: w?.world.y };
    desk.setPointerCapture(e.pointerId);
    desk.classList.add('drag', 'pan');
    const drag = m => {
      const dx = (m.clientX - start.x) / cam.z, dy = (m.clientY - start.y) / cam.z;
      if (w) { w.world.x = start.wx + dx; w.world.y = start.wy + dy; snap(w); }
      else { cam.x = start.cx - dx; cam.y = start.cy - dy; }
      render();
    };
    const stop = () => {
      desk.classList.remove('drag', 'pan');
      desk.removeEventListener('pointermove', drag);
      desk.removeEventListener('pointerup', stop);
      desk.removeEventListener('pointercancel', stop);
    };
    desk.addEventListener('pointermove', drag);
    desk.addEventListener('pointerup', stop);
    desk.addEventListener('pointercancel', stop);
  }

  const keys = {
    Enter: open, q: close, Q: close,
    ArrowLeft: () => move(-1, 0), ArrowRight: () => move(1, 0),
    ArrowUp: () => move(0, -1), ArrowDown: () => move(0, 1),
  };
  desk.addEventListener('keydown', e => {
    if (e.ctrlKey || e.altKey || e.metaKey || !keys[e.key]) return;
    e.preventDefault();
    keys[e.key]();
  });
  desk.addEventListener('pointerdown', e => grab(e));
  $('layouts').addEventListener('click', e => e.target.dataset.layout && setLayout(e.target.dataset.layout));
  $('win-open').addEventListener('click', open);
  $('win-close').addEventListener('click', close);
  $('zoom-in').addEventListener('click', () => zoom(1.15));
  $('zoom-out').addEventListener('click', () => zoom(1 / 1.15));

  const measure = () => { view = { w: desk.clientWidth, h: desk.clientHeight }; };
  measure();
  open(); open(); open();
  const deskSize = new ResizeObserver(() => { measure(); render(); });
  deskSize.observe(desk);
  setInterval(() => { for (const c of desk.querySelectorAll('.clock')) c.textContent = time(); }, 5000);
}

{
  const types = {
    bezier: [['x1', .05, 0, 1, .01], ['y1', .9, -1, 2, .01], ['x2', .1, 0, 1, .01], ['y2', 1.1, -1, 2, .01]],
    back: [['overshoot', .12, .01, .99, .01]],
    spring: [['stiffness', 260, 20, 800, 10], ['damping', 14, 1, 60, 1], ['mass', 1, .5, 5, .1]],
    elastic: [['oscillations', 3, 1, 12, 1], ['damping', 6, 0, 20, 1]],
    bounce: [['bounces', 2, 1, 12, 1], ['damping', 4, 0, 20, 1]],
  };
  const values = Object.fromEntries(Object.entries(types).map(([t, f]) => [t, Object.fromEntries(f.map(([n, v]) => [n, v]))]));
  let type = 'spring', duration = 600, frame = 0;

  const cubic = (a, b, t) => 3 * (1 - t) ** 2 * t * a + 3 * (1 - t) * t * t * b + t ** 3;
  function solve(lo, hi, below) {
    for (let i = 0; i < 40; i++) { const m = (lo + hi) / 2; if (below(m)) lo = m; else hi = m; }
    return (lo + hi) / 2;
  }
  const curves = {
    bezier: ({ x1, y1, x2, y2 }) => t => cubic(y1, y2, solve(0, 1, m => cubic(x1, x2, m) < t)),
    back({ overshoot }) {
      const c = solve(0, 50, m => 4 * m ** 3 / (27 * (m + 1) ** 2) < overshoot);
      return t => 1 + (c + 1) * (t - 1) ** 3 + c * (t - 1) ** 2;
    },
    elastic: ({ oscillations, damping }) => t => 1 - Math.exp(-damping * t) * Math.cos(2 * Math.PI * oscillations * t) * (1 - t),
    bounce: ({ bounces, damping }) => t => 1 - Math.abs(Math.cos(Math.PI * (bounces + .5) * t)) * Math.exp(-damping * t),
    spring({ stiffness, damping, mass }) {
      const omega = Math.sqrt(stiffness / mass), zeta = damping / (2 * Math.sqrt(stiffness * mass));
      const root = Math.sqrt(Math.abs(zeta * zeta - 1));
      const decay = zeta < 1 ? Math.max(zeta, .02) * omega : omega * (zeta - root);
      const span = Math.log(10000) / decay;
      return t => {
        const s = t * span;
        if (zeta < .999) {
          const d = omega * root;
          return 1 - Math.exp(-zeta * omega * s) * (Math.cos(d * s) + zeta * omega / d * Math.sin(d * s));
        }
        if (zeta <= 1.001) return 1 - Math.exp(-omega * s) * (1 + omega * s);
        const r1 = -omega * (zeta - root), r2 = -omega * (zeta + root);
        return 1 + (r2 * Math.exp(r1 * s) - r1 * Math.exp(r2 * s)) / (r1 - r2);
      };
    },
  };
  const progress = () => {
    const f = curves[type](values[type]);
    return t => t <= 0 ? 0 : t >= 1 ? 1 : f(t);
  };

  function draw() {
    const svg = $('curve'), w = svg.clientWidth, h = svg.clientHeight, f = progress();
    if (!w) return;
    const ys = Array.from({ length: 301 }, (_, i) => f(i / 300));
    const lo = Math.min(0, ...ys) - .08, hi = Math.max(1, ...ys) + .08;
    const px = t => t * w, py = v => h - (v - lo) / (hi - lo) * h;
    const line = (v, name) => `<line x1="0" x2="${w}" y1="${py(v)}" y2="${py(v)}" stroke="#1a100d" stroke-opacity=".35" stroke-dasharray="4 5"/>
      <text x="${w}" y="${py(v) - 7}" text-anchor="end" font-size="14" fill="#1a100d">${name}</text>`;
    svg.setAttribute('viewBox', `0 0 ${w} ${h}`);
    svg.innerHTML = line(0, 'start') + line(1, 'target') +
      `<path d="M${ys.map((v, i) => `${px(i / 300).toFixed(1)} ${py(v).toFixed(1)}`).join('L')}" fill="none" stroke="#1a100d" stroke-width="4" stroke-linejoin="round" stroke-linecap="round"/>`;
  }

  function write() {
    const fields = types[type].map(([n]) => `${n} = ${values[type][n]}`).join(' ');
    $('curve-code').textContent = `animations = {
  enabled = true
  curves = {
    mine = { type = "${type}" ${fields} }
  }
  move = { curve = "mine" duration-ms = ${duration} }
}`;
  }

  function play() {
    cancelAnimationFrame(frame);
    const el = $('mover'), f = progress(), begin = performance.now();
    const travel = el.parentElement.clientWidth * .62, from = el.parentElement.clientWidth * .1;
    const place = t => { el.style.transform = `translateX(${from + travel * f(t)}px)`; };
    const tick = now => {
      const t = clamp((now - begin) / duration, 0, 1);
      place(t);
      if (t < 1) frame = requestAnimationFrame(tick);
    };
    place(0);
    frame = requestAnimationFrame(tick);
  }

  function update() {
    draw();
    write();
    if (!calm.matches) play();
  }

  function sliders() {
    const rows = [...types[type].map(([n, , ...r]) => [n, values[type][n], ...r]), ['duration-ms', duration, 100, 1500, 20]];
    $('sliders').innerHTML = rows.map(([n, v, lo, hi, step]) =>
      `<label for="s-${n}">${n}<output id="o-${n}">${v}</output><input type="range" id="s-${n}" data-name="${n}" min="${lo}" max="${hi}" step="${step}" value="${v}"></label>`).join('');
    for (const b of $('types').children) b.setAttribute('aria-pressed', b.dataset.type === type);
  }

  $('types').innerHTML = Object.keys(types).map(t => `<button id="t-${t}" data-type="${t}">${t[0].toUpperCase()}${t.slice(1)}</button>`).join('');
  $('types').addEventListener('click', e => {
    if (!e.target.dataset.type) return;
    type = e.target.dataset.type;
    sliders();
    update();
  });
  $('sliders').addEventListener('input', e => {
    const { name } = e.target.dataset, v = Number(e.target.value);
    if (name === 'duration-ms') duration = v; else values[type][name] = v;
    $(`o-${name}`).textContent = v;
    update();
  });
  $('play').addEventListener('click', play);
  sliders();
  update();
  const curveSize = new ResizeObserver(draw);
  curveSize.observe($('curve'));
}

for (const pre of document.querySelectorAll('.code pre')) {
  const button = document.createElement('button');
  button.className = 'copy';
  button.textContent = 'Copy';
  button.addEventListener('click', async () => {
    try {
      await navigator.clipboard.writeText(pre.textContent);
      button.textContent = 'Copied';
    } catch {
      getSelection().selectAllChildren(pre);
      button.textContent = 'Selected';
    }
    setTimeout(() => { button.textContent = 'Copy'; }, 1500);
  });
  pre.parentElement.append(button);
}
