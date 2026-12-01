// Сгенерировано tools/embed_phone.py из web/phone/index.html — не править руками.
#pragma once
#include <pgmspace.h>
static const char PHONE_PAGE[] PROGMEM = R"PAGE(<!doctype html>
<html lang="ru">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1, maximum-scale=1, user-scalable=no, viewport-fit=cover">
<meta name="theme-color" content="#18191b">
<title>Пульт ровера</title>
<style>
:root{--bg:#18191b;--surface:#222427;--surface-2:#2c2e32;--line:#33363b;--ink:#eff0f1;--ink-2:#c9cbce;--muted:#9c9ea3;--accent:#ff4a1f;--warn:#e8b04a;--ok:#5fbf7a;--r:16px;--r-sm:10px}
*{box-sizing:border-box;margin:0}
html,body{height:100%;background:var(--bg);color:var(--ink);font:400 16px/1.4 system-ui,-apple-system,"Segoe UI",sans-serif;-webkit-tap-highlight-color:transparent;overscroll-behavior:none}
body{display:flex;flex-direction:column;gap:12px;padding:max(12px,env(safe-area-inset-top)) 16px max(16px,env(safe-area-inset-bottom));user-select:none;-webkit-user-select:none}
.top{display:flex;align-items:center;gap:12px}
.top h1{font-size:18px;line-height:1.2;font-weight:500;flex:1}
.link{display:inline-flex;align-items:center;gap:8px;font-size:13px;font-weight:500;color:var(--ink-2)}
.link::before{content:'';width:8px;height:8px;border-radius:50%;background:var(--muted)}
.link.on::before{background:var(--ok)}
.link.bad{color:var(--accent)}
.link.bad::before{background:var(--accent)}
.state{display:flex;align-items:center;gap:12px;padding:12px 16px;border-radius:var(--r);background:var(--surface)}
.score{display:flex;align-items:baseline;gap:6px;font-size:32px;line-height:1;font-weight:500;font-variant-numeric:tabular-nums}
.score small{font-size:15px;color:var(--muted);font-weight:400}
.alert{margin-left:auto;font-size:14px;font-weight:500;color:var(--ink-2)}
.alert.a1{color:var(--warn)}
.alert.a2,.alert.a3{color:var(--accent)}
.main{flex:1;display:flex;flex-direction:column;align-items:center;justify-content:center;gap:16px;min-height:0}
.pad{position:relative;width:min(84vw,52vh,420px);aspect-ratio:1;border-radius:50%;background:var(--surface);touch-action:none;border:1px solid var(--line)}
.pad::before,.pad::after{content:'';position:absolute;background:var(--line)}
.pad::before{left:50%;top:12%;bottom:12%;width:1px}
.pad::after{top:50%;left:12%;right:12%;height:1px}
.knob{position:absolute;left:50%;top:50%;width:34%;aspect-ratio:1;margin:-17% 0 0 -17%;border-radius:50%;background:var(--ink);box-shadow:0 0 0 6px rgba(239,240,241,.08);transition:transform .12s ease-out;z-index:1}
.pad.is-on .knob{transition:none;background:var(--accent);box-shadow:0 0 0 6px rgba(255,74,31,.18)}
.hint{position:absolute;font-size:13px;color:var(--muted)}
.hint.n{top:4%;left:50%;transform:translateX(-50%)}
.hint.s{bottom:4%;left:50%;transform:translateX(-50%)}
.readout{font-size:14px;color:var(--muted);font-variant-numeric:tabular-nums;min-height:20px}
.row{display:flex;gap:8px}
.seg{display:flex;flex:1;padding:4px;border-radius:var(--r-sm);background:var(--surface)}
.seg button{flex:1}
button{min-height:48px;padding:0 14px;border:none;border-radius:var(--r-sm);background:var(--surface);color:var(--ink);font-family:inherit;font-size:15px;line-height:1;font-weight:500;cursor:pointer}
.seg button{min-height:40px;background:transparent;color:var(--ink-2)}
.seg button.is-on{background:var(--surface-2);color:var(--ink)}
.cmd{flex:1}
.cmd.is-arm{background:var(--accent);color:var(--bg)}
.foot{display:flex;justify-content:space-between;font-size:13px;color:var(--muted)}
.foot a{color:var(--ink-2)}
@media (orientation:landscape) and (max-height:560px){
  body{display:grid;grid-template-columns:1fr auto;grid-template-rows:auto auto 1fr auto auto;column-gap:24px}
  .top,.state,.row,.foot,.seg-row{grid-column:1}
  .main{grid-column:2;grid-row:1/-1}
  .pad{width:min(86vh,46vw)}
}
@media (prefers-reduced-motion:reduce){.knob{transition:none}}
</style>
</head>
<body>
<header class="top"><h1>Пульт ровера</h1><span id="link" class="link">подключаюсь</span></header>
<section class="state" aria-live="polite"><span class="score"><span id="score">–</span> <small>баллов</small></span><span id="alert" class="alert">нет данных</span></section>
<main class="main">
  <div id="pad" class="pad" role="application" aria-label="Джойстик: вверх вперёд, вниз назад, в стороны поворот">
    <span class="hint n">вперёд</span><span class="hint s">назад</span>
    <div id="knob" class="knob"></div>
  </div>
  <div id="readout" class="readout">Ведите пальцем от центра</div>
</main>
<div class="seg-row row"><div class="seg" role="group" aria-label="Скорость">
  <button type="button" class="is-on" data-fast="0" aria-pressed="true">Медленно, 50%</button>
  <button type="button" data-fast="1" aria-pressed="false">Быстро, 100%</button>
</div></div>
<div class="row">
  <button type="button" class="cmd" id="cmdNew" data-c="n">Новая смена</button>
  <button type="button" class="cmd" id="cmdEnd" data-c="e">Завершить смену</button>
</div>
<footer class="foot"><span id="via"></span><a href="/files">Смены во флеше</a></footer>
<script>
const $ = (id) => document.getElementById(id);
const host = location.hostname || '192.168.4.1';
let ws = null, wsOk = false, wsFails = 0, fast = 0, thr = 0, steer = 0, active = false, tailUntil = 0, lastStatus = 0;
const ALERT = ['Норма', 'Предупреждение', 'Нарушение', 'Критично'];

function setLink(state) {
  const el = $('link');
  el.className = 'link' + (state === 'on' ? ' on' : state === 'bad' ? ' bad' : '');
  el.textContent = state === 'on' ? 'на связи' : state === 'bad' ? 'нет связи' : 'подключаюсь';
}

function status(text) {
  // s,балл,тревога,закрыта
  const f = String(text).trim().split(',');
  if (f[0] !== 's') return;
  lastStatus = Date.now();
  setLink('on');
  $('score').textContent = f[1];
  const a = +f[2], ended = f[3] === '1';
  const el = $('alert');
  el.className = 'alert' + (ended ? '' : ` a${a}`);
  el.textContent = ended ? 'Смена закрыта' : ALERT[a] || '';
}

function connect() {
  try { ws = new WebSocket(`ws://${host}:81/`); } catch { wsFails++; return; }
  ws.onopen = () => { wsOk = true; wsFails = 0; $('via').textContent = 'WebSocket'; };
  ws.onmessage = (e) => status(e.data);
  ws.onclose = () => {
    wsOk = false; wsFails++;
    if (wsFails >= 2) $('via').textContent = 'HTTP';
    setTimeout(connect, 1500);
  };
  ws.onerror = () => {};
}

let httpBusy = false;
async function http(path) {
  if (httpBusy) return;
  httpBusy = true;
  try {
    const r = await fetch(path, { cache: 'no-store', signal: AbortSignal.timeout(800) });
    status(await r.text());
  } catch {} finally { httpBusy = false; }
}

function send(msg, path) {
  if (wsOk && ws.readyState === 1) ws.send(msg);
  else if (wsFails >= 2) http(path);
}

// 20 раз в секунду, пока палец на джойстике и ещё 0,3 с после: ровер отпускает газ сам, если команд нет
setInterval(() => {
  const now = Date.now();
  if (active || now < tailUntil) send(`d,${thr},${steer},${fast}`, `/drive?t=${thr}&s=${steer}&f=${fast}`);
  else if (!wsOk && wsFails >= 2 && now - lastStatus > 1000) http('/drive');
  if (now - lastStatus > 2000) setLink(wsOk || wsFails < 2 ? 'wait' : 'bad');
}, 50);

const pad = $('pad'), knob = $('knob');
let pid = null;
function move(e) {
  const r = pad.getBoundingClientRect();
  const R = r.width / 2 - r.width * 0.17;
  let dx = e.clientX - (r.left + r.width / 2), dy = e.clientY - (r.top + r.height / 2);
  const d = Math.hypot(dx, dy);
  if (d > R) { dx *= R / d; dy *= R / d; }
  knob.style.transform = `translate(${dx}px,${dy}px)`;
  thr = Math.round((-dy / R) * 100);
  steer = Math.round((dx / R) * 100);
  if (Math.abs(thr) < 8) thr = 0;
  if (Math.abs(steer) < 8) steer = 0;
  $('readout').textContent = `газ ${thr > 0 ? '+' : ''}${thr}%, руль ${steer > 0 ? '+' : ''}${steer}%`;
}
function release() {
  pid = null; active = false; thr = 0; steer = 0;
  tailUntil = Date.now() + 300;
  pad.classList.remove('is-on');
  knob.style.transform = '';
  $('readout').textContent = 'Стоп';
}
pad.addEventListener('pointerdown', (e) => {
  if (pid !== null) return;
  pid = e.pointerId; pad.setPointerCapture(pid); active = true; pad.classList.add('is-on'); move(e);
  e.preventDefault();
});
pad.addEventListener('pointermove', (e) => { if (e.pointerId === pid) move(e); });
pad.addEventListener('pointerup', (e) => { if (e.pointerId === pid) release(); });
pad.addEventListener('pointercancel', (e) => { if (e.pointerId === pid) release(); });
document.addEventListener('visibilitychange', () => { if (document.hidden && active) release(); });
window.addEventListener('blur', () => { if (active) release(); });

document.querySelectorAll('[data-fast]').forEach((b) => b.addEventListener('click', () => {
  fast = +b.dataset.fast;
  document.querySelectorAll('[data-fast]').forEach((x) => { x.classList.toggle('is-on', x === b); x.setAttribute('aria-pressed', String(x === b)); });
}));

// команды смены: два нажатия, чтобы случайный тап не закрыл смену
document.querySelectorAll('.cmd').forEach((b) => {
  const label = b.textContent;
  let armT = 0;
  b.addEventListener('click', () => {
    if (!b.classList.contains('is-arm')) {
      b.classList.add('is-arm'); b.textContent = 'Нажмите ещё раз';
      armT = setTimeout(() => { b.classList.remove('is-arm'); b.textContent = label; }, 3000);
      return;
    }
    clearTimeout(armT); b.classList.remove('is-arm'); b.textContent = label;
    const c = b.dataset.c;
    if (wsOk && ws.readyState === 1) ws.send(`c,${c}`); else fetch(`/cmd?c=${c}`).catch(() => {});
  });
});

connect();
</script>
</body>
</html>
)PAGE";
