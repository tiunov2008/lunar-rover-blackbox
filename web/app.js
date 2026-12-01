// Разбор смены ровера: загрузка выгрузки, 3D-вид, плеер, графики, таблица.
import * as THREE from 'three';
import { OrbitControls } from './vendor/OrbitControls.js';
import { GLTFLoader } from './vendor/GLTFLoader.js';
import { CHANNELS, SEVERITY, DumpError, parseDump, scoreAt, indexAt, valueAt, fmtTime, fmtNum, buildTrack, trackAt, bearingDeg } from './dump.js';

const $ = (id) => document.getElementById(id);
const C = {
  ink: '#eff0f1', ink2: '#c9cbce', muted: '#9c9ea3', line: '#2c2e32', surface: '#222427',
  bg: '#18191b', accent: '#ff4a1f',
};

const state = {
  shifts: [], cur: null, t: 0, playing: false, speed: 1, lastFrame: 0,
  charts: [], chartQueue: new Map(), chartsSig: '', hoverIdx: -1, zoomedAt: 0, csvUrl: null,
};

/* ---------- загрузка ---------- */

function shiftName(fileName, n) {
  const sm = /smena_0*(\d+)/i.exec(fileName || ''); // у ESP32 нет часов: смены по номерам
  if (sm) return `№ ${sm[1]}`;
  const m = /(\d{4})(\d{2})(\d{2})_(\d{2})(\d{2})(\d{2})/.exec(fileName || '');
  if (m) return `${m[3]}.${m[2]} ${m[4]}:${m[5]}`;
  return fileName ? fileName.replace(/\.(csv|txt)$/i, '') : `вставка ${n}`;
}

// opts.journalOnly — с ESP32 пришёл только журнал платы (нарушения и итог), пересчитать графики было нечем;
// opts.warn — предупреждение пересчёта (tools/replay)
function addShift(text, fileName, opts = {}) {
  const dup = fileName && state.shifts.find((s) => s.fileName === fileName && s.raw.length);
  if (dup && dup.rawText === text) { openShift(dup); return true; }
  let shift;
  try {
    shift = parseDump(text);
  } catch (e) {
    showError(e instanceof DumpError ? e.message : `Не удалось разобрать файл: ${e.message}`);
    return false;
  }
  shift.name = shiftName(fileName, state.shifts.length + 1);
  shift.fileName = fileName || `shift_${state.shifts.length + 1}.csv`;
  shift.rawText = text;
  shift.journalOnly = !!opts.journalOnly;
  if (opts.warn) shift.warnings.push(opts.warn);
  state.shifts.push(shift);
  renderShiftList();
  openShift(shift);
  return true;
}

let toastTimer = 0;
function showError(msg) {
  const el = $('loadError');
  el.textContent = msg;
  el.hidden = false;
  if (state.cur) toast(msg);
}

// короткое сообщение поверх сцены (видно и в режиме показа), само гаснет
function toast(msg) {
  const t = $('toast');
  t.textContent = msg;
  t.hidden = false;
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => { t.hidden = true; }, 8000);
}

async function readFiles(files) {
  for (const f of files) addShift(await f.text(), f.name);
}

// ?demo — лунный маршрут, ?demo=lift — проверка на столе: ровер подняли рукой, опустили, проехал, подняли ещё
async function loadDemo(kind) {
  try {
    const lift = kind === 'lift';
    const r = await fetch(lift ? 'samples/shift_lift.csv' : 'samples/shift_demo.csv');
    if (!r.ok) throw new Error(`HTTP ${r.status}`);
    addShift(await r.text(), lift ? 'демо: подъём рукой' : 'демо');
  } catch (e) {
    showError(`Демо-смена не загрузилась (${e.message}). Страница должна быть открыта через локальный сервер, см. web/README.md.`);
  }
}

const usb = { port: null, writer: null, stop: null };

async function loadSerial() {
  if (usb.port) { usb.stop?.(); return; } // идёт живой поток: кнопка его выключает
  if (!('serial' in navigator)) {
    showError('Этот браузер не умеет работать с USB-портом. Откройте страницу в Chrome или Edge через http://localhost.');
    return;
  }
  let port;
  try {
    port = await navigator.serial.requestPort();
    await port.open({ baudRate: 115200 });
  } catch (e) {
    if (e.name !== 'NotFoundError') showError(`Порт не открылся: ${e.message}`);
    return;
  }
  const btns = document.querySelectorAll('[data-action="serial"]');
  const label = (txt, busy) => btns.forEach((b) => { b.dataset.txt ||= b.textContent; b.disabled = busy; b.textContent = txt || b.dataset.txt; });
  label('Жду выгрузку с платы…', true);
  try { await serialSession(port, label); } finally {
    label('', false);
    usb.port = null; usb.stop = null;
  }
}

// Плата по USB: если смена закрыта, забираем выгрузку (команда d). Если идёт, включаем живой
// поток (команда l), а когда смену закроют, выключаем его и забираем полную выгрузку.
async function serialSession(port, label) {
  const writer = port.writable.getWriter();
  const reader = port.readable.pipeThrough(new TextDecoderStream()).getReader();
  const send = (c) => writer.write(new TextEncoder().encode(c));
  let buf = '';      // для выгрузки
  let tail = '';     // недочитанная строка живого потока
  let mode = 'dump'; // dump → live → final
  let stopped = false;
  let timer = setTimeout(() => { if (!buf.includes('DUMP,BEGIN')) startLive(); }, 4000);
  let applyAt = 0;
  usb.port = port;
  usb.stop = () => { stopped = true; reader.cancel().catch(() => {}); };

  async function startLive() {
    if (mode !== 'dump') return;
    mode = 'live';
    clearTimeout(timer);
    liveReset(null);
    live.source = 'вживую по USB';
    live.autoOpen = true;
    await send('l');
    usb.send = send;  // кнопки «Завершить смену» / «Новая смена» идут по USB
    $('espCmds').hidden = false;
    label('Вживую по USB · отключить', false);
    timer = setTimeout(() => { if (live.sess == null) { stopped = true; reader.cancel().catch(() => {}); } }, 4000);
  }

  try {
    await send('d');
    for (;;) {
      const { value, done } = await reader.read();
      if (done) break;
      if (mode === 'dump' || mode === 'final') {
        buf += value;
        if (mode === 'dump' && /после завершения смены/i.test(buf) && !buf.includes('DUMP,BEGIN')) { await startLive(); buf = ''; continue; }
        if (/DUMP,END\s*$/m.test(buf) && buf.includes('DUMP,BEGIN')) break;
        continue;
      }
      // живой поток: только целые строки
      tail += value;
      const cut = tail.lastIndexOf('\n');
      if (cut < 0) continue;
      const chunk = tail.slice(0, cut);
      tail = tail.slice(cut + 1);
      if (liveFeed(chunk)) {
        const now = performance.now();
        if (now - applyAt > 200 || live.ended) { applyAt = now; liveApply(); }
      }
      if (live.ended) {
        // смену закрыли: выключаем поток и забираем полную выгрузку
        liveApply();
        mode = 'final';
        buf = '';
        await send('l');
        await new Promise((r) => setTimeout(r, 300));
        await send('d');
        clearTimeout(timer);
        timer = setTimeout(() => reader.cancel().catch(() => {}), 20000);
      }
    }
  } catch (e) {
    if (!stopped) showError(`Чтение порта прервалось: ${e.message}`);
  } finally {
    clearTimeout(timer);
    usb.send = null;
    setRemoteStatus();
    if (mode === 'live' && stopped) { try { await send('l'); } catch {} } // выключить поток на плате
    try { writer.releaseLock(); } catch {}
    try { await reader.cancel(); } catch {}
    try { reader.releaseLock(); } catch {}
    try { await port.close(); } catch {}
  }
  if (mode === 'live') {
    if (live.sess == null) showError('Плата не отвечает на живой поток. Возможно, прошивка старая: обновите её или завершите смену и нажмите «Плата по USB» снова.');
    return;
  }
  if (!buf.includes('DUMP,END')) {
    if (mode === 'dump') showError('Плата не прислала выгрузку за 20 секунд. Проверьте, что выбран нужный порт.');
    return;
  }
  const d = new Date();
  const p = (n) => String(n).padStart(2, '0');
  addShift(buf, `shift_${d.getFullYear()}${p(d.getMonth() + 1)}${p(d.getDate())}_${p(d.getHours())}${p(d.getMinutes())}${p(d.getSeconds())}.csv`);
}

function bindLoaders() {
  const input = $('fileInput');
  document.querySelectorAll('[data-action]').forEach((b) => b.addEventListener('click', () => {
    const a = b.dataset.action;
    if (a === 'open') input.click();
    if (a === 'demo') loadDemo();
    if (a === 'serial') loadSerial();
    if (a === 'paste') { $('pasteErr').hidden = true; $('pasteDlg').showModal(); }
    if (a === 'wifi') {
      let v = '192.168.4.1';
      try { v = localStorage.getItem('espAddr') || v; } catch {}
      $('espAddr').value = v;
      $('wifiDlg').showModal();
    }
  }));
  input.addEventListener('change', () => { readFiles([...input.files]); input.value = ''; });
  $('espEnd').addEventListener('click', () => espCmd('e'));
  $('espNew').addEventListener('click', () => espCmd('n'));
  $('wifiDlg').addEventListener('close', () => {
    if ($('wifiDlg').returnValue === 'ok') connectEsp($('espAddr').value);
  });
  $('pasteOk').addEventListener('click', () => {
    const txt = $('pasteText').value;
    const err = $('pasteErr');
    if (!txt.trim()) { err.textContent = 'Вставьте текст выгрузки.'; err.hidden = false; $('pasteText').focus(); return; }
    try { parseDump(txt); } catch (e) {
      err.textContent = e instanceof DumpError ? e.message : `Не удалось разобрать: ${e.message}`;
      err.hidden = false; $('pasteText').focus(); return;
    }
    $('pasteDlg').close('ok');
    addShift(txt, null);
    $('pasteText').value = '';
  });
  document.querySelectorAll('[data-close]').forEach((b) => b.addEventListener('click', () => b.closest('dialog').close('cancel')));

  const drop = $('drop');
  let depth = 0;
  document.addEventListener('dragenter', (e) => { e.preventDefault(); depth++; drop.classList.add('is-over'); });
  document.addEventListener('dragleave', () => { if (--depth <= 0) { depth = 0; drop.classList.remove('is-over'); } });
  document.addEventListener('dragover', (e) => e.preventDefault());
  document.addEventListener('drop', (e) => {
    e.preventDefault(); depth = 0; drop.classList.remove('is-over');
    if (e.dataTransfer.files.length) readFiles([...e.dataTransfer.files]);
  });
}

/* ---------- список смен и шапка ---------- */

/* ---------- смены из папки shifts/ (tools/serve.py, позже ESP32) ---------- */

// base: '' — тот же сервер (tools/serve.py), иначе адрес ESP32 вида http://192.168.4.1/
const remote = { base: '', names: [], known: new Set(), first: true, open: false, timer: 0, ok: false };

async function pollShifts() {
  clearTimeout(remote.timer);
  const base = remote.base;
  let list;
  try {
    const r = await fetch(`${base}shifts`, { cache: 'no-store', signal: AbortSignal.timeout(4000) });
    if (!r.ok || !(r.headers.get('content-type') || '').includes('json')) throw new Error(`HTTP ${r.status}`);
    list = await r.json();
  } catch (e) {
    if (base !== remote.base) return;
    if (!base) return stopPolling(); // обычный http.server: списка смен нет, это не ошибка
    if (remote.ok || remote.first) {
      showError(`ESP32 по адресу ${base} не отвечает. Подключите ноутбук к Wi-Fi сети ровера; страница будет пробовать снова.`);
    }
    remote.ok = false; remote.first = false;
    setRemoteStatus();
    remote.timer = setTimeout(pollShifts, 3000);
    return;
  }
  if (base !== remote.base) return; // пока ждали ответ, источник сменили
  remote.ok = true;
  const fresh = list.filter((x) => !remote.known.has(x.id));
  fresh.forEach((x) => remote.known.add(x.id));
  remote.names = list.map((x) => x.id);
  if (remote.first) {
    remote.first = false;
    if ((remote.open || !state.cur) && list.length) await loadRemote(list[0].id, true);
    remote.open = false;
  } else if (fresh.length) {
    // свежая выгрузка открывается сама, но не прерывает проигрывание: тогда она просто появится в списке
    if (!state.playing) await loadRemote(fresh[0].id);
  }
  setRemoteStatus();
  renderShiftList();
  remote.timer = setTimeout(pollShifts, 2000);
}

function stopPolling() { clearTimeout(remote.timer); remote.timer = 0; }

function setRemoteStatus() {
  const el = $('remoteStatus');
  if (!remote.base) { el.hidden = true; $('espCmds').hidden = !usb.send; return; }
  el.hidden = false;
  const host = remote.base.replace(/^https?:\/\//, '').replace(/\/$/, '');
  el.textContent = remote.ok ? `ESP32 ${host}: на связи` : remote.first ? `ESP32 ${host}: подключаюсь…` : `ESP32 ${host}: нет связи`;
  el.classList.toggle('is-bad', !remote.ok);
  $('espCmds').hidden = !remote.ok && !usb.send;
}

async function espCmd(c) {
  if (usb.send) {
    try { await usb.send(c); toast(c === 'e' ? 'Смена завершается: ровер пришлёт итог' : 'Новая смена: держите ровер неподвижно 1 с'); }
    catch (e) { showError(`Команда не ушла в порт: ${e.message}`); }
    return;
  }
  if (!remote.base) return;
  try {
    const r = await fetch(`${remote.base}cmd?c=${c}`, { cache: 'no-store', signal: AbortSignal.timeout(4000) });
    if (!r.ok) throw new Error(`HTTP ${r.status}`);
    setTimeout(pollShifts, 600);
  } catch (e) {
    showError(`Команда не дошла до ESP32: ${e.message}`);
  }
}

function connectEsp(addr) {
  let a = String(addr || '').trim();
  if (!a) return;
  if (!/^https?:\/\//.test(a)) a = `http://${a}`;
  if (!a.endsWith('/')) a += '/';
  try { localStorage.setItem('espAddr', addr.trim()); } catch {}
  stopPolling();
  remote.base = a;
  remote.names = []; remote.known = new Set();
  remote.first = true; remote.open = true; remote.ok = false;
  setRemoteStatus();
  liveReset(null);
  live.autoOpen = true;
  renderShiftList();
  pollShifts();
  pollLive();
}

async function loadRemote(id, auto = false) {
  const have = state.shifts.find((s) => s.fileName === id);
  if (have) { openShift(have); return; }
  try {
    const r = await fetch(`${remote.base}shift?id=${encodeURIComponent(id)}`, { cache: 'no-store', signal: AbortSignal.timeout(4000) });
    if (!r.ok) throw new Error(`HTTP ${r.status}`);
    let text = await r.text();
    let opts = {};
    // Новая прошивка хранит только журнал платы и сырую запись датчика: отсчёты (D) пересчитывает
    // ноутбук тем же кодом (tools/replay через POST /replay у tools/serve.py)
    if (!/^D,/m.test(text)) {
      const rep = await replayRemote(id, text);
      if (rep.text) { text = rep.text; opts = { warn: rep.warn }; } else opts = { journalOnly: true, warn: rep.warn };
    }
    if (auto && state.cur?.live) return; // пока качали, открылась живая смена: она важнее
    addShift(text, id, opts);
  } catch (e) {
    showError(`Смена ${id} не загрузилась: ${e.message}`);
  }
}

// Сырая запись смены с ESP32 (/raw?id=) → пересчёт на ноутбуке (POST /replay у tools/serve.py).
// { text } — полная выгрузка; без text — пересчитать не вышло (warn — почему)
async function replayRemote(id, journal) {
  if (!/^https?:$/.test(location.protocol)) return { warn: '' };   // страница открыта файлом: сервера пересчёта нет
  let raw;
  try {
    const r = await fetch(`${remote.base}raw?id=${encodeURIComponent(id)}`, { cache: 'no-store', signal: AbortSignal.timeout(60000) });
    if (!r.ok) return { warn: r.status === 404 ? 'Сырой записи этой смены на плате нет.' : `Сырая запись не скачалась: HTTP ${r.status}.` };
    raw = new Uint8Array(await r.arrayBuffer());
  } catch (e) {
    return { warn: `Сырая запись не скачалась: ${e.message}.` };
  }
  let b64 = '';
  for (let i = 0; i < raw.length; i += 0x8000) b64 += String.fromCharCode.apply(null, raw.subarray(i, i + 0x8000));
  b64 = btoa(b64);
  try {
    const r = await fetch(`${location.origin}/replay`, {
      method: 'POST', headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ name: id, journal, raw: b64 }), signal: AbortSignal.timeout(60000),
    });
    if (!r.ok) {
      let msg = `HTTP ${r.status}`;
      try { msg = (await r.json()).error || msg; } catch {}
      return { warn: `Пересчёт на ноутбуке не удался: ${msg}.` };
    }
    let warn = '';
    try {
      const h = r.headers.get('X-Replay-Warning');
      if (h) warn = new TextDecoder().decode(Uint8Array.from(atob(h), (c) => c.charCodeAt(0)));
    } catch {}
    // «Пересчитано: N отсчётов…» — не предупреждение, показываем только ВНИМАНИЕ
    const i = warn.indexOf('ВНИМАНИЕ:');
    return { text: await r.text(), warn: i >= 0 ? warn.slice(i).replace(/\s+/g, ' ').trim() : '' };
  } catch (e) {
    return { warn: `Пересчёт на ноутбуке не удался: ${e.message}.` };
  }
}

/* ---------- живой режим: смена идёт, данные приходят по ходу ---------- */

// Строки те же, что в выгрузке (L, CFG, TH, D, E, S), источник любой: /live у ESP32 или поток по USB.
// Из накопленного собирается обычная выгрузка и разбирается parseDump, дальше всё как у записи.
const live = {
  sess: null, cfg: [], d: [], lastT: -1, ev: new Map(), s: null, ended: false, score: null,
  shift: null, timer: 0, fails: 0, dirty: false, chartsAt: 0, evSig: '', source: '',
};

function liveReset(sess) {
  Object.assign(live, { sess, cfg: [], d: [], lastT: -1, ev: new Map(), s: null, ended: false, score: null, shift: null, evSig: '' });
}

// одна порция строк; true — пришло что-то новое
function liveFeed(text) {
  let changed = false;
  for (const raw of String(text).split('\n')) {
    const line = raw.trim();
    const f = line.split(',');
    switch (f[0]) {
      case 'L': {
        if (live.sess !== f[1]) { liveReset(f[1]); changed = true; }
        const ended = f[2] === '1';
        if (ended !== live.ended || +f[3] !== live.score) changed = true;
        live.ended = ended; live.score = +f[3];
        break;
      }
      case 'CFG': if (!live.cfg.length || live.cfg[0] !== line) { live.cfg = [line]; changed = true; } break;
      case 'TH': if (!live.cfg.includes(line)) { live.cfg.push(line); changed = true; } break;
      case 'D': {
        const t = +f[1];
        if (t > live.lastT) { live.d.push(line); live.lastT = t; changed = true; }
        break;
      }
      case 'E': if (live.ev.get(+f[1]) !== line) { live.ev.set(+f[1], line); changed = true; } break;
      case 'S': if (live.s !== line) { live.s = line; live.ended = true; changed = true; } break;
      default:
    }
  }
  return changed;
}

function liveText() {
  const first = live.d.length ? live.d[0].split(',')[1] : 0;
  const ev = [...live.ev.keys()].sort((a, b) => a - b).map((k) => live.ev.get(k));
  return ['DUMP,BEGIN,1', ...live.cfg, `H,10,${live.d.length},${first},${live.lastT},${live.ended ? 1 : 0}`,
    ...live.d, ...ev, ...(live.s ? [live.s] : []), 'DUMP,END'].join('\n');
}

function liveShift() {
  if (!live.cfg.length || !live.d.length) return null;
  let shift;
  try { shift = parseDump(liveText()); } catch { return null; }
  shift.name = 'вживую';
  shift.fileName = 'live.csv';
  shift.live = true;
  shift.liveScore = live.score;
  shift.rawText = '';
  shift.track = buildTrack(shift);
  return shift;
}

// новые данные: пересобрать смену и, если она на экране, обновить вид без перезапуска
function liveApply() {
  const shift = liveShift();
  if (!shift) return;
  const wasOpen = state.cur?.live;
  live.shift = shift;
  if (!wasOpen) {
    // живая смена открывается сама, если на экране ничего не проигрывается
    if (!state.cur || (!state.playing && !state.cur.live && live.autoOpen)) { live.autoOpen = false; openLive(); }
    renderShiftList();
    return;
  }
  if (live.openSess !== live.sess) { openLive(); return; } // на плате началась новая смена
  const keepT = state.t;
  state.cur = shift;
  renderShiftList();
  state.t = Math.min(keepT, shift.tEnd);
  liveHeader(shift);
  const sig = shift.events.map((e) => `${e.n}:${e.penalty}:${e.dur}`).join('|');
  if (sig !== live.evSig) { live.evSig = sig; renderSide(shift); renderTable(shift); }
  renderTrack(shift);
  rover.setTrack(shift.track, shift);
  const now = performance.now();
  if (now - live.chartsAt > 3000 || live.ended) { live.chartsAt = now; renderCharts(shift); renderRoute(shift); renderReport(shift); }
  if (!state.playing) update();
}

function liveHeader(shift) {
  const dur = shift.tEnd - shift.tStart;
  $('shiftTitle').textContent = live.ended ? 'Смена закрыта' : 'Смена идёт';
  $('shiftMeta').textContent = `${shift.cfg.planet}, ${fmtTime(dur)}, ${live.source}`;
  const s = shift.summary;
  const score = s ? s.score : shift.liveScore ?? scoreAt(shift, shift.tEnd);
  $('scoreTotal').textContent = `${score} из ${shift.cfg.startScore}`;
  const chip = $('gradeChip');
  chip.textContent = s ? s.grade : 'Вживую';
  chip.className = 'chip' + (s && s.gradeCode === 'OTSTRANEN' ? ' chip--bad' : '') + (s ? '' : ' chip--live');
  $('csvLink').hidden = !live.ended;
}

function openLive() {
  if (!live.shift) return;
  live.openSess = live.sess;
  openShift(live.shift);
  live.evSig = live.shift.events.map((e) => `${e.n}:${e.penalty}:${e.dur}`).join('|');
  live.chartsAt = performance.now();
  liveHeader(live.shift);
  state.t = Math.max(live.shift.tStart, live.shift.tEnd - LIVE_LAG);
  state.follow = true;
  setPlaying(true);
}

const LIVE_LAG = 400; // мс: ровер отстаёт от последнего отсчёта, зато едет плавно между опросами

async function pollLive() {
  clearTimeout(live.timer);
  const base = remote.base; // '' — тот же сервер (tools/serve.py --live)
  try {
    const q = live.sess == null ? '' : `?s=${encodeURIComponent(live.sess)}&t=${live.lastT}`;
    const r = await fetch(`${base}live${q}`, { cache: 'no-store', signal: AbortSignal.timeout(2000) });
    if (r.status === 404) { live.timer = setTimeout(pollLive, 3000); return; } // потока нет (старая прошивка, нет wokwi_dump.py)
    if (!r.ok) throw new Error(`HTTP ${r.status}`);
    const text = await r.text();
    if (base !== remote.base) return;
    live.fails = 0;
    live.source = base ? 'вживую с ESP32' : 'вживую с локального сервера';
    if (liveFeed(text)) liveApply();
  } catch {
    if (base !== remote.base) return;
    live.fails++;
  }
  live.timer = setTimeout(pollLive, live.fails ? Math.min(3000, 250 * 2 ** live.fails) : 250);
}

function renderShiftList() {
  const box = $('shiftList');
  box.innerHTML = '';
  const pending = remote.names.filter((n) => !state.shifts.some((s) => s.fileName === n));
  for (const n of pending) {
    const b = document.createElement('button');
    b.type = 'button';
    b.className = 'shift-item';
    b.innerHTML = '<span></span><span class="mono"></span>';
    b.children[0].textContent = shiftName(n);
    b.children[1].textContent = 'не открыта';
    b.addEventListener('click', () => loadRemote(n));
    box.appendChild(b);
  }
  if (live.shift) {
    const b = document.createElement('button');
    b.type = 'button';
    b.className = 'shift-item shift-item--live' + (state.cur?.live ? ' is-on' : '');
    b.innerHTML = '<span></span><span class="mono"></span>';
    b.children[0].textContent = live.ended ? 'Только что, вживую' : 'Сейчас, вживую';
    b.children[1].textContent = live.score != null ? `${live.score} б.` : '';
    if (state.cur?.live) b.setAttribute('aria-current', 'true');
    b.addEventListener('click', openLive);
    box.appendChild(b);
  }
  if (!state.shifts.length && !pending.length && !live.shift) {
    box.innerHTML = '<span class="empty-note small" style="padding:0 12px">Пока ничего не открыто</span>';
    return;
  }
  [...state.shifts].reverse().forEach((s) => {
    const b = document.createElement('button');
    b.type = 'button';
    b.className = 'shift-item' + (s === state.cur ? ' is-on' : '');
    b.innerHTML = `<span></span><span class="mono"></span>`;
    b.children[0].textContent = s.name === 'демо' ? 'Демо-смена' : s.name;
    b.children[1].textContent = s.summary ? `${s.summary.score} б.` : '';
    if (s === state.cur) b.setAttribute('aria-current', 'true');
    b.addEventListener('click', () => openShift(s));
    box.appendChild(b);
  });
}

function evName(e) { return CHANNELS[e.ch]?.event || `Канал ${e.ch}`; }
const withUnit = (v, unit) => (unit === '°' ? `${v}°` : `${v} ${unit}`);
function evPeak(e) { const c = CHANNELS[e.ch]; return c ? withUnit(fmtNum(e.peak, c.digits), c.unit) : fmtNum(e.peak, 2); }
const isCrit = (e) => e.sev >= 3;

function openShift(shift) {
  shift.track = shift.track || buildTrack(shift);
  state.cur = shift;
  state.selEv = -1;
  state.hoverIdx = -1;
  state.t = shift.tStart;
  setPlaying(false);
  $('empty').hidden = true;
  document.querySelector('.app').classList.remove('is-empty');
  $('view').hidden = false;
  $('loadError').hidden = true;
  renderShiftList();

  const dur = shift.tEnd - shift.tStart;
  $('shiftTitle').textContent = `Смена ${shift.name}`.replace('Смена демо', 'Демо-смена');
  $('shiftMeta').textContent = `${shift.cfg.planet}, g = ${fmtNum(shift.cfg.g, 2)} м/с², ${fmtTime(dur)}, ${shift.t.length} отсчётов по ${shift.hz} Гц${shift.ended ? '' : ', смена не завершена'}`;
  const s = shift.summary;
  $('scoreTotal').textContent = s ? `${s.score} из ${shift.cfg.startScore}` : '';
  const chip = $('gradeChip');
  chip.textContent = s ? s.grade : 'Нет итога';
  chip.className = 'chip' + (s && s.gradeCode === 'OTSTRANEN' ? ' chip--bad' : '') + (!s ? ' chip--none' : '');
  for (const sel of ['#theater', '.charts-block', '.table-block']) document.querySelector(sel).hidden = shift.empty;
  if (state.csvUrl) URL.revokeObjectURL(state.csvUrl);
  state.csvUrl = URL.createObjectURL(new Blob([shift.raw], { type: 'text/csv' }));
  $('csvLink').href = state.csvUrl;
  $('csvLink').download = /\.csv$/i.test(shift.fileName) ? shift.fileName : 'shift.csv';
  $('csvLink').hidden = !!shift.live;
  state.follow = false;

  const warns = [...shift.warnings];
  if (shift.journalOnly) {
    warns.unshift('С платы пришёл только журнал нарушений и итог. Графики и маршрут пересчитывает ноутбук из сырой записи: '
      + 'откройте страницу через start.py (или python tools/serve.py) и выберите смену ещё раз.');
  } else if (shift.empty) warns.unshift('В выгрузке нет отсчётов: смена не записывалась.');
  if (s?.overturned) warns.unshift('По итогам смены ровер опрокинулся.');
  $('warnings').hidden = !warns.length;
  $('warnings').textContent = warns.join(' ');

  renderSide(shift);
  renderTable(shift);
  renderTrack(shift);
  renderCharts(shift);
  rover.setThresholds(shift);
  shift.track = shift.track || buildTrack(shift);
  rover.setTrack(shift.track, shift);
  renderReport(shift);
  renderRoute(shift);
  $('lMove').textContent = shift.track.hasDist ? 'Скорость и путь' : 'Скорость и путь, оценка';
  update();
  if (!shift.empty) $('play').focus({ preventScroll: true });
}

function renderSide(shift) {
  const n = shift.events.length;
  $('sideTitle').textContent = n ? `Замечания, ${n}` : 'Замечаний нет';
  $('tableTitle').textContent = n ? `Нарушения, ${n}` : 'Нарушений нет';
  const list = $('sideList');
  list.innerHTML = '';
  shift.events.forEach((e, i) => {
    const b = document.createElement('button');
    b.type = 'button';
    b.className = 'side-item' + (isCrit(e) ? ' is-crit' : '');
    b.dataset.i = i;
    b.innerHTML = '<span class="mono"></span><span></span><span class="mono"></span>';
    b.children[0].textContent = fmtTime(e.t - shift.tStart);
    b.children[1].textContent = evName(e);
    if (isCrit(e)) b.setAttribute('aria-label', `${fmtTime(e.t - shift.tStart)}, ${evName(e)}, критичное, штраф ${e.penalty}`);
    b.children[2].textContent = `−${e.penalty}`;
    b.addEventListener('click', () => seekEvent(i));
    list.appendChild(b);
  });
  if (!n) list.innerHTML = '<p class="empty-note">Ровер прошёл смену без нарушений.</p>';
  if (shift.empty && !(shift.journalOnly && n)) {
    $('sideTitle').textContent = 'Нет данных';
    list.innerHTML = '<p class="empty-note">Отсчётов нет: смена не записывалась. Запустите смену и сделайте выгрузку снова (команда d).</p>';
  }
  $('prevEv').disabled = $('nextEv').disabled = !n;

  const p = $('params');
  p.innerHTML = '';
  const row = (k, v) => {
    const d = document.createElement('div');
    d.className = 'row-kv';
    d.innerHTML = '<span></span><span class="mono"></span>';
    d.children[0].textContent = k; d.children[1].textContent = v;
    p.appendChild(d);
  };
  CHANNELS.forEach((c) => {
    const th = shift.th[c.id];
    if (th) row(c.name, withUnit(`${fmtNum(th.light, c.digits)} / ${fmtNum(th.crit, c.digits)}`, c.unit));
  });
  row('Опрокидывание', `${fmtNum(shift.cfg.rolloverRoll, 0)}° / ${fmtNum(shift.cfg.rolloverPitch, 0)}°`);
  row('Оценки', `от ${shift.cfg.excellentMin} и от ${shift.cfg.okMin}`);
}

function renderTable(shift) {
  const tb = $('eventRows');
  tb.innerHTML = '';
  shift.events.forEach((e, i) => {
    const tr = document.createElement('tr');
    tr.className = isCrit(e) ? 'is-crit' : '';
    tr.dataset.i = i;
    const cells = [
      [e.n], [fmtTime(e.t - shift.tStart, true)], [evName(e), 'txt'], [SEVERITY[e.sev] || e.sev, 'txt'],
      [evPeak(e)], [`${fmtNum(e.dur / 1000, 1)} с`],
      [fmtNum(e.ax, 2), 'r'], [fmtNum(e.ay, 2), 'r'], [fmtNum(e.az, 2), 'r'],
      [`−${e.penalty}`, 'r'], [e.scoreAfter, 'r'],
    ];
    for (const [v, cls] of cells) {
      const td = document.createElement('td');
      if (cls) td.className = cls;
      td.textContent = v;
      tr.appendChild(td);
    }
    tr.addEventListener('click', () => seekEvent(i));
    tb.appendChild(tr);
  });
  if (!shift.events.length) tb.innerHTML = '<tr><td colspan="11" class="txt muted">Нарушений нет</td></tr>';
}

/* ---------- дорожка плеера ---------- */

const xOf = (shift, t) => ((t - shift.tStart) / Math.max(1, shift.tEnd - shift.tStart)) * 1000;

function renderTrack(shift) {
  const svg = $('scoreStrip');
  const y = (s) => 92 - (Math.max(0, s) / shift.cfg.startScore) * 80;
  let d = `M0 ${y(shift.scoreSteps[0].score)}`;
  for (const st of shift.scoreSteps.slice(1)) d += ` H${xOf(shift, st.t).toFixed(1)} V${y(st.score).toFixed(1)}`;
  d += ' H1000';
  let ticks = '';
  for (const e of shift.events) {
    const x0 = xOf(shift, e.t), x1 = Math.max(x0 + 3, xOf(shift, e.t + e.dur));
    ticks += `<rect x="${x0.toFixed(1)}" y="0" width="${(x1 - x0).toFixed(1)}" height="100" fill="${isCrit(e) ? C.accent : C.muted}" opacity="${isCrit(e) ? 0.45 : 0.25}"/>`;
  }
  svg.innerHTML = `${ticks}<path d="${d}" fill="none" stroke="${C.ink2}" stroke-width="2" vector-effect="non-scaling-stroke"/>`;

  // флажки над дорожкой, близкие события склеиваются
  const flags = $('flags');
  flags.innerHTML = '';
  const groups = [];
  shift.events.forEach((e, i) => {
    const x = xOf(shift, e.t) / 10;
    const g = groups[groups.length - 1];
    if (g && x - g.x < 7) { g.idx.push(i); g.crit ||= isCrit(e); } else groups.push({ x, idx: [i], crit: isCrit(e) });
  });
  for (const g of groups) {
    const b = document.createElement('button');
    b.type = 'button';
    b.style.left = `${Math.min(96, Math.max(3, g.x))}%`;
    b.className = g.crit ? 'is-crit' : '';
    const e = shift.events[g.idx[0]];
    b.textContent = g.idx.length > 1 ? `${CHANNELS[e.ch]?.name || ''} +${g.idx.length - 1}` : CHANNELS[e.ch]?.name || '';
    b.title = g.idx.map((i) => `${fmtTime(shift.events[i].t - shift.tStart)} ${evName(shift.events[i])}${isCrit(shift.events[i]) ? ', критичное' : ''}`).join('\n');
    b.setAttribute('aria-label', b.title);
    b.tabIndex = -1;
    b.addEventListener('click', () => seekEvent(g.idx[0]));
    flags.appendChild(b);
  }
}

/* ---------- графики ---------- */

function thresholdAnnotations(th, digits, both = true, labels = ['', '']) {
  if (!th) return [];
  const line = (y, color, dash, text) => ({
    y, borderColor: color, strokeDashArray: dash, opacity: 1,
    label: { text: text || '', position: 'right', textAnchor: 'end', offsetX: -4, borderWidth: 0, style: { background: 'transparent', color, fontSize: '11px', fontFamily: 'Geist Mono' } },
  });
  const out = [
    line(th.light, C.muted, 4, ''),
    line(th.crit, C.accent, 4, `${labels[0]}${fmtNum(th.crit, digits)}`),
  ];
  if (both) {
    const lo = typeof both === 'object' ? both : th;
    out.push(line(-lo.light, C.muted, 4, ''), line(-lo.crit, C.accent, 4, `${labels[1]}${fmtNum(-lo.crit, digits)}`));
  }
  return out;
}

function tooltipHtml(shift, i) {
  if (i < 0 || i >= shift.t.length) return '';
  const t = shift.t[i];
  const row = (k, v, bad) => `<div class="row"><span>${k}</span><span class="v${bad ? ' bad' : ''}">${v}</span></div>`;
  const over = (v, th) => th && Math.abs(v) >= th.light;
  const acc = shift.acc[i];
  const accTh = acc >= 0 ? shift.th[2] : shift.th[3];
  let html = `<div class="tip"><div class="t">${fmtTime(t - shift.tStart, true)}</div>`;
  html += row('Крен', `${fmtNum(shift.roll[i], 1)}°`, over(shift.roll[i], shift.th[0]));
  html += row('Тангаж', `${fmtNum(shift.pitch[i], 1)}°`, over(shift.pitch[i], shift.th[1]));
  html += row(acc >= 0 ? 'Разгон' : 'Торможение', `${fmtNum(acc, 2)} g`, over(acc, accTh));
  html += row('Рывок', `${fmtNum(shift.jerk[i], 1)} g/с`, over(shift.jerk[i], shift.th[4]));
  if (shift.track) {
    html += row(shift.track.hasDist ? 'Скорость' : 'Скорость, оценка', `${fmtNum(shift.track.v[i], 2)} м/с`);
    if (shift.track.hasYaw) html += row('Курс', `${fmtNum(shift.track.h[i], 0)}°`);
    if (shift.track.hasPos) {
      html += row('От старта', `${fmtNum(shift.track.r[i], 2)} м`);
      html += row('Высота', `${fmtNum(shift.track.alt[i], 2)} м`);
    }
  }
  html += row('Балл', scoreAt(shift, t));
  const ev = shift.events.find((e) => t >= e.t && t <= e.t + e.dur);
  if (ev) html += `<div class="row"><span class="bad">${evName(ev)}</span><span class="v bad">−${ev.penalty}</span></div>`;
  return html + '</div>';
}

function renderCharts(shift) {
  if (shift.empty) { dropCharts(); return; }

  shift.track = shift.track || buildTrack(shift);
  const tr = shift.track;
  // длинную смену прореживаем до ~3000 точек на график (min и max в каждом ведре), подсказка берёт исходный отсчёт
  const N = shift.t.length, MAXP = 3000;
  let ix = [...Array(N).keys()];
  if (N > MAXP) {
    const k = Math.ceil(N / (MAXP / 2));
    ix = [];
    for (let a = 0; a < N; a += k) {
      let lo = a, hi = a;
      for (let j = a; j < Math.min(N, a + k); j++) {
        if (shift.roll[j] < shift.roll[lo]) lo = j;
        if (shift.roll[j] > shift.roll[hi]) hi = j;
      }
      ix.push(Math.min(lo, hi)); if (lo !== hi) ix.push(Math.max(lo, hi));
    }
  }
  const xs = ix.map((i) => (shift.t[i] - shift.tStart) / 1000);
  const series = (key) => ix.map((i, n) => [xs[n], shift[key][i]]);
  const evAnn = shift.events.map((e) => ({
    x: (e.t - shift.tStart) / 1000, x2: (e.t + Math.max(e.dur, 300) - shift.tStart) / 1000,
    fillColor: isCrit(e) ? C.accent : C.muted, opacity: isCrit(e) ? 0.18 : 0.1, borderColor: 'transparent',
  }));
  const span = (vals, ths) => {
    let m = 0;
    for (const v of vals) if (Number.isFinite(v)) m = Math.max(m, Math.abs(v));
    for (const t of ths) if (t) m = Math.max(m, t.crit);
    return niceSpan(m * 1.08);
  };
  const durS = xs[xs.length - 1];
  const tickStep = [10, 15, 30, 60, 120, 300, 600].find((st) => durS / st <= 12) || 600;
  const xMax = Math.ceil(durS / tickStep) * tickStep;

  const base = (id, height, extra) => ({
    chart: {
      id, type: 'line', height, background: 'transparent', fontFamily: 'Geist, sans-serif',
      foreColor: C.muted, animations: { enabled: false }, parentHeightOffset: 0,
      toolbar: { show: false }, zoom: { enabled: true, type: 'x', autoScaleYaxis: false },
      selection: { enabled: true },
      events: {
        click: (e, ctx) => {
          if (performance.now() - state.zoomedAt < 300) return;
          const g = ctx.w.globals;
          const inner = ctx.el.querySelector('.apexcharts-inner');
          if (!inner) return;
          const r = inner.getBoundingClientRect();
          const cx = e.clientX ?? e.changedTouches?.[0]?.clientX;
          if (!Number.isFinite(cx) || !r.width) return;
          const x = g.minX + ((cx - r.left) / r.width) * (g.maxX - g.minX);
          clearTimeout(state.clickTimer);
          state.clickTimer = setTimeout(() => seek(shift.tStart + x * 1000), 250); // двойной клик это сброс масштаба, не переход
        },
        zoomed: (_c, { xaxis }) => { state.zoomedAt = performance.now(); syncZoom(id, xaxis.min, xaxis.max); },
        updated: () => requestAnimationFrame(update),
      },
    },
    theme: { mode: 'dark' },
    stroke: { width: 1.6, curve: 'straight' },
    colors: [C.ink2],
    grid: { borderColor: C.line, strokeDashArray: 0, padding: { left: 8, right: 12, top: 0, bottom: 0 }, xaxis: { lines: { show: false } } },
    dataLabels: { enabled: false },
    legend: { show: false },
    markers: { size: 0, hover: { size: 3 } },
    xaxis: {
      type: 'numeric', min: 0, max: xMax, tickAmount: Math.round(xMax / tickStep) / (innerWidth < 600 ? 2 : 1),
      labels: { rotate: 0, hideOverlappingLabels: true, formatter: (v) => fmtTime(v * 1000), style: { fontFamily: 'Geist Mono', fontSize: '11px' } },
      axisBorder: { color: C.line }, axisTicks: { color: C.line }, tooltip: { enabled: false },
      crosshairs: { stroke: { color: C.muted, width: 1, dashArray: 0 } },
    },
    yaxis: { labels: { minWidth: 44, maxWidth: 44, style: { fontFamily: 'Geist Mono', fontSize: '11px' } } },
    tooltip: {
      theme: 'dark', shared: true, intersect: false, followCursor: true,
      custom: ({ dataPointIndex }) => tooltipHtml(shift, ix[dataPointIndex] ?? -1),
    },
    annotations: { xaxis: evAnn },
    ...extra,
  });
  const yawAxis = (h) => {
    let lo = Infinity, hi = -Infinity;
    for (const v of h) { lo = Math.min(lo, v); hi = Math.max(hi, v); }
    const step = niceSpan(Math.max(20, hi - lo)) / 4;
    return yax(Math.floor(lo / step) * step, Math.ceil(hi / step) * step + (hi === lo ? step : 0), 0);
  };
  const yax = (min, max, digits) => ({
    min, max, tickAmount: 4, forceNiceScale: false,
    labels: { minWidth: 44, maxWidth: 44, formatter: (v) => fmtNum(v, digits), style: { fontFamily: 'Geist Mono', fontSize: '11px' } },
  });

  // ось от lo до hi (с нулём внутри), шаг — круглый, делений 4
  const rangeAxis = (lo, hi, minSpan) => {
    lo = Math.min(0, lo); hi = Math.max(0, hi, lo + minSpan);
    const step = [0.05, 0.1, 0.2, 0.25, 0.5, 1, 2, 5, 10, 20, 50, 100].find((st) => Math.ceil(hi / st) - Math.floor(lo / st) <= 4) || 200;
    const a = Math.floor(lo / step), b = Math.ceil(hi / step);
    return { ...yax(a * step, b * step, step < 0.1 ? 2 : step < 1 ? 1 : 0), tickAmount: b - a };
  };
  // ось скорости: ноль всегда на делении, ниже нуля только если ровер ехал назад
  const speedAxis = () => {
    const up = Math.max(0.05, ...tr.v) * 1.1, down = Math.max(0, ...tr.v.map((q) => -q)) * 1.1;
    const step = [0.1, 0.2, 0.25, 0.5, 1, 2].find((st) => Math.ceil(up / st) + Math.ceil(down / st) <= 5) || 2;
    const hi = Math.ceil(up / step), lo = Math.ceil(down / step);
    return { ...yax(-lo * step, hi * step, step === 0.25 ? 2 : 1), tickAmount: hi + lo };
  };
  const rollM = span(shift.roll, [shift.th[0]]);
  const pitchM = span(shift.pitch, [shift.th[1]]);
  const accM = span(shift.acc, [shift.th[2], shift.th[3]]);
  const jerkM = span(shift.jerk, [shift.th[4]]);
  const defs = [
    ['chRoll', 150, { series: [{ name: 'Крен', data: series('roll') }], yaxis: yax(-rollM, rollM, 0),
      annotations: { xaxis: evAnn, yaxis: thresholdAnnotations(shift.th[0], 0) } }],
    ['chPitch', 150, { series: [{ name: 'Тангаж', data: series('pitch') }], yaxis: yax(-pitchM, pitchM, 0),
      annotations: { xaxis: evAnn, yaxis: thresholdAnnotations(shift.th[1], 0) } }],
    ['chAcc', 150, { series: [{ name: 'Ускорение', data: series('acc') }], yaxis: yax(-accM, accM, 2),
      annotations: { xaxis: evAnn, yaxis: thresholdAnnotations(shift.th[2], 2, shift.th[3] || true, ['разгон ', 'торм. ']) } }],
    ['chJerk', 150, { series: [{ name: 'Рывок', data: series('jerk') }], yaxis: yax(-jerkM, jerkM, 0),
      annotations: { xaxis: evAnn, yaxis: thresholdAnnotations(shift.th[4], 1) } }],
    ['chSpeed', 130, { series: [{ name: 'Скорость', data: ix.map((i, n) => [xs[n], tr.v[i]]) }],
      yaxis: speedAxis(), annotations: { xaxis: evAnn } }],
    ...(tr.hasPos ? [
      ['chAlt', 130, { series: [{ name: 'Высота', data: ix.map((i, n) => [xs[n], tr.alt[i]]) }],
        yaxis: rangeAxis(tr.altMin, tr.altMax, 0.2), annotations: { xaxis: evAnn } }],
      ['chHome', 130, { series: [{ name: 'От старта', data: ix.map((i, n) => [xs[n], tr.r[i]]) }],
        yaxis: rangeAxis(0, tr.maxR, 1), annotations: { xaxis: evAnn } }],
    ] : []),
    ...(tr.hasYaw ? [['chYaw', 130, { series: [{ name: 'Курс', data: ix.map((i, n) => [xs[n], tr.h[i]]) }],
      yaxis: yawAxis(tr.h), annotations: { xaxis: evAnn } }]] : []),
    ['chScore', 130, {
      series: [{ name: 'Балл', data: ix.map((i, n) => [xs[n], scoreAt(shift, shift.t[i])]) }],
      stroke: { width: 2, curve: 'stepline' }, colors: [C.ink],
      yaxis: yax(0, shift.cfg.startScore, 0),
      annotations: {
        xaxis: evAnn,
        yaxis: [
          { y: shift.cfg.excellentMin, borderColor: C.muted, strokeDashArray: 4, label: { text: `отлично от ${shift.cfg.excellentMin}`, position: 'right', textAnchor: 'end', offsetX: -4, borderWidth: 0, style: { background: 'transparent', color: C.muted, fontSize: '11px' } } },
          { y: shift.cfg.okMin, borderColor: C.accent, strokeDashArray: 4, label: { text: `зачёт от ${shift.cfg.okMin}`, position: 'right', textAnchor: 'end', offsetX: -4, borderWidth: 0, style: { background: 'transparent', color: C.accent, fontSize: '11px' } } },
        ],
      },
    }],
  ];
  const max = (a) => a.reduce((m, v) => (Number.isFinite(v) ? Math.max(m, Math.abs(v)) : m), 0);
  $('lblRoll').textContent = `макс. ${fmtNum(max(shift.roll), 1)}°`;
  $('lblPitch').textContent = `макс. ${fmtNum(max(shift.pitch), 1)}°`;
  $('lblAcc').textContent = `макс. ${fmtNum(max(shift.acc), 2)} g`;
  $('lblJerk').textContent = `макс. ${fmtNum(max(shift.jerk), 1)} g/с`;
  $('ttlSpeed').textContent = tr.hasDist ? 'Скорость, м/с, назад со знаком минус'
    : tr.hasDir ? 'Скорость, м/с, оценка по ускорению, назад со знаком минус' : 'Скорость, м/с, оценка по ускорению';
  const vBack = Math.min(0, ...tr.v);
  $('lblSpeed').textContent = `макс. ${fmtNum(Math.max(...tr.v), 2)} м/с${vBack < -0.005 ? `, назад до ${fmtNum(-vBack, 2)} м/с` : ''}, путь ${fmtNum(tr.total, 1)} м`;
  $('boxAlt').hidden = $('boxHome').hidden = !tr.hasPos;
  if (tr.hasPos) {
    $('lblAlt').textContent = `${fmtNum(tr.altMin, 2)}…${fmtNum(tr.altMax, 2)} м, подъём ${fmtNum(tr.climb, 2)} м`;
    $('lblHome').textContent = `макс. ${fmtNum(tr.maxR, 1)} м`;
  }
  $('boxYaw').hidden = !tr.hasYaw;
  if (tr.hasYaw) $('lblYaw').textContent = `итог ${fmtNum(tr.h[tr.h.length - 1], 0)}°`;
  $('lblScore').textContent = `итог ${shift.summary ? shift.summary.score : scoreAt(shift, shift.tEnd)}`;

  // Живая смена: графики те же, растут данные. Пересоздание 9 графиков ApexCharts — это полсекунды
  // зависания каждые 3 с, поэтому меняем только данные и оси, по одному графику за кадр и только видимые
  const sig = `${shift.live ? `live:${live.openSess}` : shift.fileName}|${defs.map((d) => d[0]).join()}`;
  if (shift.live && state.chartsSig === sig && state.charts.length === defs.length) {
    const zoomed = !$('resetZoom').hidden;
    for (const [id, h, extra] of defs) {
      const full = base(id, h, extra);
      const opts = { series: extra.series, yaxis: full.yaxis, annotations: full.annotations, tooltip: full.tooltip };
      if (!zoomed) opts.xaxis = { min: full.xaxis.min, max: full.xaxis.max, tickAmount: full.xaxis.tickAmount };
      state.chartQueue.set(id, opts);
    }
    return;
  }
  dropCharts();
  state.chartsSig = sig;
  for (const [id, h, extra] of defs) {
    const el = $(id);
    el.innerHTML = '';
    const ch = new ApexCharts(el, base(id, h, extra));
    ch.render();
    const now = document.createElement('div');
    now.className = 'chart__now';
    el.appendChild(now);
    state.charts.push({ chart: ch, el, now, id });
  }
}

function dropCharts() {
  state.charts.forEach((c) => c.chart.destroy());
  state.charts = [];
  state.chartQueue.clear();
  state.chartsSig = '';
  $('resetZoom').hidden = true;
  document.querySelectorAll('.chart__now').forEach((n) => n.remove());
}

// один отложенный график за кадр (живая смена), невидимые ждут, пока до них прокрутят
function flushChartQueue() {
  if (!state.chartQueue.size) return;
  for (const [id, opts] of state.chartQueue) {
    const c = state.charts.find((q) => q.id === id);
    if (!c) { state.chartQueue.delete(id); continue; }
    if (!onScreen(c.el)) continue;
    state.chartQueue.delete(id);
    c.chart.updateOptions(opts, false, false, false);
    return;
  }
}

function niceSpan(m) {
  if (!(m > 0)) return 1;
  const q = m / 2;
  const pow = 10 ** Math.floor(Math.log10(q));
  const n = [1, 2, 2.5, 5, 10].find((k) => k * pow >= q);
  return 2 * n * pow;
}

let syncing = false;
function syncZoom(fromId, min, max) {
  if (syncing) return;
  syncing = true;
  for (const c of state.charts) if (c.el.id !== fromId) c.chart.zoomX(min, max);
  syncing = false;
  $('resetZoom').hidden = false;
  requestAnimationFrame(update);
}

function resetZoom() {
  const c = state.charts[0];
  if (!c) return;
  const max = c.chart.w.config.xaxis.max;
  syncing = true;
  for (const x of state.charts) x.chart.zoomX(0, max);
  syncing = false;
  $('resetZoom').hidden = true;
  requestAnimationFrame(update);
}

function updateChartCursors(shift) {
  const x = (state.t - shift.tStart) / 1000;
  for (const { chart, now } of state.charts) {
    const g = chart.w?.globals;
    if (!g || !g.gridWidth) continue;
    const k = (x - g.minX) / (g.maxX - g.minX);
    if (k < 0 || k > 1) { now.style.display = 'none'; continue; }
    now.style.display = '';
    now.style.left = `${g.translateX + k * g.gridWidth}px`;
    now.style.top = `${g.translateY}px`;
    now.style.height = `${g.gridHeight}px`;
  }
}

/* ---------- 3D ---------- */

// Лунный грунт: серый реголит с камешками и кратерами, по нему сетка 1 м (тонкие линии — 10 см).
// Одна текстура на 4 × 4 м, повторяется; рисуется один раз на канвасе — без загрузки файлов.
const TEX_M = 4;
function regolithTexture() {
  const N = 1024, px = N / TEX_M;               // пикселей на метр
  const cv = document.createElement('canvas');
  cv.width = cv.height = N;
  const g = cv.getContext('2d');
  g.fillStyle = '#4b4c50';
  g.fillRect(0, 0, N, N);
  let seed = 7;
  const rnd = () => ((seed = (seed * 16807) % 2147483647) / 2147483647);
  // пятна разной яркости — неровный тон грунта
  for (let i = 0; i < 260; i++) {
    const x = rnd() * N, y = rnd() * N, r = 20 + rnd() * 90, l = 62 + rnd() * 26;
    const gr = g.createRadialGradient(x, y, 0, x, y, r);
    gr.addColorStop(0, `hsla(220,3%,${l / 2.4}%,0.22)`);
    gr.addColorStop(1, 'hsla(220,3%,30%,0)');
    for (const dx of [-N, 0, N]) for (const dy of [-N, 0, N]) {
      g.save(); g.translate(dx, dy); g.fillStyle = gr; g.beginPath(); g.arc(x, y, r, 0, 7); g.fill(); g.restore();
    }
  }
  // кратеры: светлый вал, тёмная чаша, тень с одной стороны
  for (let i = 0; i < 34; i++) {
    const x = rnd() * N, y = rnd() * N, r = 6 + rnd() ** 2 * 46;
    for (const dx of [-N, 0, N]) for (const dy of [-N, 0, N]) {
      const cx = x + dx, cy = y + dy;
      if (cx < -r || cy < -r || cx > N + r || cy > N + r) continue;
      g.fillStyle = 'rgba(120,122,128,0.35)'; g.beginPath(); g.arc(cx, cy, r * 1.18, 0, 7); g.fill();
      g.fillStyle = 'rgba(40,41,44,0.55)'; g.beginPath(); g.arc(cx + r * 0.12, cy + r * 0.12, r, 0, 7); g.fill();
      g.fillStyle = 'rgba(85,86,90,0.6)'; g.beginPath(); g.arc(cx - r * 0.1, cy - r * 0.1, r * 0.78, 0, 7); g.fill();
    }
  }
  // мелкие камешки
  for (let i = 0; i < 5000; i++) {
    const v = 50 + rnd() * 90;
    g.fillStyle = `rgba(${v},${v},${v + 3},${0.25 + rnd() * 0.4})`;
    g.fillRect(rnd() * N, rnd() * N, 1 + rnd() * 2.2, 1 + rnd() * 2.2);
  }
  // сетка: 10 см тонко, 1 м заметно
  g.lineWidth = 1;
  g.strokeStyle = 'rgba(210,212,216,0.07)';
  for (let k = 0; k <= TEX_M * 10; k++) {
    const p = Math.round(k * px / 10) + 0.5;
    g.beginPath(); g.moveTo(p, 0); g.lineTo(p, N); g.moveTo(0, p); g.lineTo(N, p); g.stroke();
  }
  g.lineWidth = 2.5;
  g.strokeStyle = 'rgba(225,227,230,0.30)';
  for (let k = 0; k <= TEX_M; k++) {
    const p = Math.min(N - 1.25, Math.max(1.25, k * px));
    g.beginPath(); g.moveTo(p, 0); g.lineTo(p, N); g.moveTo(0, p); g.lineTo(N, p); g.stroke();
  }
  const tex = new THREE.CanvasTexture(cv);
  tex.wrapS = tex.wrapT = THREE.RepeatWrapping;
  tex.colorSpace = THREE.SRGBColorSpace;
  return tex;
}

// подпись в сцене (всегда лицом к камере), размер в метрах
function textSprite(text, color = '#c9cbce', h = 0.28) {
  const cv = document.createElement('canvas');
  const g = cv.getContext('2d');
  const font = '500 64px Geist, system-ui, sans-serif';
  g.font = font;
  const w = Math.ceil(g.measureText(text).width) + 24;
  cv.width = w; cv.height = 88;
  g.font = font;
  g.fillStyle = 'rgba(24,25,27,0.72)';
  g.beginPath(); g.roundRect(0, 0, w, 88, 16); g.fill();
  g.fillStyle = color;
  g.textBaseline = 'middle';
  g.fillText(text, 12, 46);
  const tex = new THREE.CanvasTexture(cv);
  tex.colorSpace = THREE.SRGBColorSpace;
  const sp = new THREE.Sprite(new THREE.SpriteMaterial({ map: tex, depthWrite: false, transparent: true }));
  sp.scale.set((h * w) / 88, h, 1);
  return sp;
}

const rover = (() => {
  const host = $('three');
  const renderer = new THREE.WebGLRenderer({ antialias: true, alpha: true });
  renderer.setPixelRatio(Math.min(2, window.devicePixelRatio));
  host.appendChild(renderer.domElement);
  const scene = new THREE.Scene();
  const camera = new THREE.PerspectiveCamera(32, 1, 0.1, 8000);
  const controls = new OrbitControls(camera, renderer.domElement);
  controls.enableDamping = true;
  controls.enablePan = false;
  controls.minDistance = 3;
  controls.maxDistance = 3000;
  controls.target.set(0, 0.6, 0);

  scene.add(new THREE.HemisphereLight(0xffffff, 0x303236, 1.5));
  const sun = new THREE.DirectionalLight(0xffffff, 2.4);   // низкое Солнце — рельеф читается по теням
  sun.position.set(4, 5, 2);
  scene.add(sun);
  scene.fog = new THREE.Fog(0x222427, 40, 260);

  // мир в метрах: грунт, сетка, кольца дальности, след. Масштаб — сколько единиц сцены в метре
  let unitsPerM = 10;
  const world = new THREE.Group();
  world.scale.setScalar(unitsPerM);
  scene.add(world);

  const tex = regolithTexture();
  tex.anisotropy = renderer.capabilities.getMaxAnisotropy();
  // дальний горизонт: плоский грунт до края тумана
  const farTex = tex.clone();
  farTex.repeat.set(1000 / TEX_M, 1000 / TEX_M);
  const horizon = new THREE.Mesh(new THREE.PlaneGeometry(1000, 1000),
    new THREE.MeshStandardMaterial({ map: farTex, roughness: 1, metalness: 0, polygonOffset: true, polygonOffsetFactor: 2, polygonOffsetUnits: 2 }));
  horizon.rotation.x = -Math.PI / 2;
  horizon.position.y = -0.004;
  world.add(horizon);
  // рельеф вокруг маршрута: высота грунта повторяет высоту, которую намерил ровер (инерциальная навигация)
  const terrainMat = new THREE.MeshStandardMaterial({ map: tex, roughness: 1, metalness: 0 });
  let terrain = null;
  const FLAT = Object.assign(() => 0, { flat: true });
  let heightAt = FLAT;

  // старт: площадка, флажок, оси «вперёд» (X) и «влево» (Y) на момент старта
  const startG = new THREE.Group();
  world.add(startG);
  {
    const pad = new THREE.Mesh(new THREE.RingGeometry(0.16, 0.22, 48), new THREE.MeshBasicMaterial({ color: C.accent, side: THREE.DoubleSide }));
    pad.rotation.x = -Math.PI / 2;
    pad.position.y = 0.012;
    startG.add(pad);
    const pole = new THREE.Mesh(new THREE.CylinderGeometry(0.008, 0.008, 0.5, 8), new THREE.MeshStandardMaterial({ color: 0xc9cbce }));
    pole.position.set(-0.25, 0.25, 0);
    startG.add(pole);
    const flag = new THREE.Mesh(new THREE.PlaneGeometry(0.16, 0.1), new THREE.MeshBasicMaterial({ color: C.accent, side: THREE.DoubleSide }));
    flag.position.set(-0.25 + 0.08, 0.45, 0);
    startG.add(flag);
    const lbl = textSprite('СТАРТ', '#eff0f1', 0.16);
    lbl.position.set(-0.25, 0.62, 0);
    startG.add(lbl);
    const axis = (dir, text) => {
      const a = new THREE.ArrowHelper(dir, new THREE.Vector3(0, 0.015, 0), 0.9, 0x9c9ea3, 0.12, 0.07);
      startG.add(a);
      const l = textSprite(text, '#9c9ea3', 0.12);
      l.position.copy(dir.clone().multiplyScalar(1.05)).setY(0.08);
      startG.add(l);
    };
    axis(new THREE.Vector3(0, 0, 1), 'X вперёд');
    axis(new THREE.Vector3(1, 0, 0), 'Y влево');
  }

  // кольца дальности от старта
  const rings = new THREE.Group();
  world.add(rings);

  // след: весь маршрут блёкло, пройденное — ярко, участки нарушений подсвечены
  const routeGeo = new THREE.BufferGeometry();
  const route = new THREE.Line(routeGeo, new THREE.LineBasicMaterial({ color: 0x6a6c71, transparent: true, opacity: 0.55 }));
  route.frustumCulled = false;
  world.add(route);
  const trailGeo = new THREE.BufferGeometry();
  const trail = new THREE.Line(trailGeo, new THREE.LineBasicMaterial({ vertexColors: true }));
  trail.frustumCulled = false;
  world.add(trail);
  // от старта до ровера — пунктир: «где я относительно базы»
  const homeGeo = new THREE.BufferGeometry().setFromPoints([new THREE.Vector3(), new THREE.Vector3(0, 0, 1)]);
  const home = new THREE.Line(homeGeo, new THREE.LineDashedMaterial({ color: 0xff8a6b, dashSize: 0.12, gapSize: 0.08, transparent: true, opacity: 0.8 }));
  home.frustumCulled = false;
  world.add(home);

  // Ровер подняли над грунтом (рукой): отвес до грунта и пятно-тень, чтобы высота читалась в 3D
  const liftGeo = new THREE.BufferGeometry().setFromPoints([new THREE.Vector3(), new THREE.Vector3(0, 1, 0)]);
  const liftLine = new THREE.Line(liftGeo, new THREE.LineDashedMaterial({ color: 0x9ad0ff, dashSize: 0.05, gapSize: 0.035 }));
  liftLine.frustumCulled = false;
  const liftSpot = new THREE.Mesh(new THREE.RingGeometry(0.16, 0.22, 40).rotateX(-Math.PI / 2),
    new THREE.MeshBasicMaterial({ color: 0x9ad0ff, transparent: true, opacity: 0.7, depthWrite: false }));
  liftSpot.renderOrder = 2;
  liftLine.visible = liftSpot.visible = false;
  world.add(liftLine, liftSpot);

  // rig: положение и курс ровера; внутри наклоны и лучи порогов
  const rig = new THREE.Group();
  scene.add(rig);
  // метка ровера для вида «Карта»: сверху модель меньше пикселя, поэтому рисуем стрелку по курсу
  const arrowShape = new THREE.Shape([
    new THREE.Vector2(0, 1.4), new THREE.Vector2(0.9, -0.8), new THREE.Vector2(0, -0.35), new THREE.Vector2(-0.9, -0.8),
  ]);
  const marker = new THREE.Mesh(new THREE.ShapeGeometry(arrowShape),
    new THREE.MeshBasicMaterial({ color: 0xeff0f1, depthTest: false, transparent: true, side: THREE.DoubleSide }));
  marker.rotation.x = Math.PI / 2; // фигура в плоскости XY, нос по +Y → кладём на грунт носом по +Z
  marker.renderOrder = 10;
  marker.visible = false;
  rig.add(marker);

  // размеры из config.h: колея 120 мм, база 150 мм; у заготовки 1 ед. = 100 мм
  const track = 1.2, base = 1.5;
  const pivot = new THREE.Group(); // вращаемся вокруг точки на грунте под центром
  rig.add(pivot);
  const body = new THREE.Group();
  pivot.add(body);

  const mat = new THREE.MeshStandardMaterial({ color: 0xc9cbce, roughness: 0.55, metalness: 0.1 });
  const dark = new THREE.MeshStandardMaterial({ color: 0x3a3d42, roughness: 0.8 });
  const acc = new THREE.MeshStandardMaterial({ color: C.accent, roughness: 0.5 });
  const procedural = new THREE.Group();
  const deck = new THREE.Mesh(new THREE.BoxGeometry(track * 0.78, 0.22, base * 0.95), mat);
  deck.position.y = 0.5;
  procedural.add(deck);
  const box = new THREE.Mesh(new THREE.BoxGeometry(track * 0.5, 0.26, base * 0.45), dark);
  box.position.set(0, 0.74, -0.1);
  procedural.add(box);
  const mast = new THREE.Mesh(new THREE.CylinderGeometry(0.03, 0.03, 0.5), dark);
  mast.position.set(0.18, 0.95, 0.45);
  procedural.add(mast);
  const headM = new THREE.Mesh(new THREE.BoxGeometry(0.22, 0.12, 0.14), mat);
  headM.position.set(0.18, 1.22, 0.47);
  procedural.add(headM);
  const nose = new THREE.Mesh(new THREE.BoxGeometry(track * 0.5, 0.06, 0.06), acc);
  nose.position.set(0, 0.5, base * 0.48);
  procedural.add(nose);
  const wheelGeo = new THREE.CylinderGeometry(0.26, 0.26, 0.18, 12); // гранёные, чтобы вращение было видно
  wheelGeo.rotateZ(Math.PI / 2);
  // колёса: объект, ось вращения и радиус настоящего колеса в метрах (Ø50 мм)
  let wheels = [];
  for (const sx of [-1, 1]) for (const sz of [-1, 0, 1]) {
    const w = new THREE.Mesh(wheelGeo, dark);
    w.position.set(sx * track / 2, 0.26, sz * base / 2);
    procedural.add(w);
    wheels.push({ obj: w, axis: 'x', sign: 1, r: 0.025 });
  }
  body.add(procedural);
  // пятно тени под ровером — видно, что он стоит на грунте
  const blob = new THREE.Mesh(new THREE.CircleGeometry(1, 32), new THREE.MeshBasicMaterial({ color: 0x000000, transparent: true, opacity: 0.35, depthWrite: false }));
  blob.rotation.x = -Math.PI / 2;
  blob.scale.set(track * 0.75, base * 0.7, 1);
  blob.position.y = 0.02;
  rig.add(blob);

  // если рядом лежит настоящая модель, подменяем заготовку
  fetch('models/rover.glb', { method: 'HEAD' }).then((r) => {
    if (!r.ok) return;
    new GLTFLoader().load('models/rover.glb', (g) => {
      const m = g.scene;
      // колёса крутятся вокруг своего центра: переносим начало координат меша в центр колеса
      const modelWheels = [];
      m.traverse((o) => {
        if (!o.isMesh || !/^wheel_/i.test(o.name)) return;
        o.geometry.computeBoundingBox();
        const c = o.geometry.boundingBox.getCenter(new THREE.Vector3());
        const sz = o.geometry.boundingBox.getSize(new THREE.Vector3());
        o.geometry.translate(-c.x, -c.y, -c.z);
        o.position.add(c);
        modelWheels.push({ obj: o, axis: 'z', sign: -1, r: Math.max(sz.x, sz.y) / 2 || 0.025 });
      });
      m.rotation.y = -Math.PI / 2; // в модели нос смотрит по +X, в сцене вперёд это +Z
      m.updateMatrixWorld(true);
      const bb = new THREE.Box3().setFromObject(m);
      const size = bb.getSize(new THREE.Vector3());
      const k = base / Math.max(size.x, size.z);
      m.scale.setScalar(k);
      bb.setFromObject(m);
      const c = bb.getCenter(new THREE.Vector3());
      m.position.set(-c.x, -bb.min.y, -c.z);
      shock.position.y = bb.max.y - bb.min.y + 0.15; // стрелка толчка над крышей модели
      body.remove(procedural);
      body.add(m);
      unitsPerM = k; // модель в метрах: k единиц сцены на метр
      world.scale.setScalar(unitsPerM);
      if (modelWheels.length) wheels = modelWheels;
      if (lastMotion) setMotion(lastMotion);
      if (view === 'map') setView('map');
    });
  }).catch(() => {});

  // направление толчка по ax/ay/az в момент нарушения
  const shock = new THREE.ArrowHelper(new THREE.Vector3(1, 0, 0), new THREE.Vector3(0, 0.6, 0), 1.2, C.accent, 0.22, 0.14);
  shock.visible = false;
  body.add(shock);

  // пороги крена: лучи из точки опоры перед ровером, видны в виде сзади
  const fan = new THREE.Group();
  fan.position.z = base * 0.9;
  rig.add(fan);
  const needle = new THREE.Line(new THREE.BufferGeometry().setFromPoints([new THREE.Vector3(0, 0, 0), new THREE.Vector3(0, 2.2, 0)]),
    new THREE.LineBasicMaterial({ color: C.ink }));
  needle.position.z = base * 0.9;
  rig.add(needle);

  function setThresholds(shift) {
    fan.clear();
    const th = shift.th[0];
    if (!th) return;
    const ray = (deg, color, dashed) => {
      const a = THREE.MathUtils.degToRad(deg);
      const g = new THREE.BufferGeometry().setFromPoints([new THREE.Vector3(0, 0, 0), new THREE.Vector3(Math.sin(a) * 2.4, Math.cos(a) * 2.4, 0)]);
      const m = dashed ? new THREE.LineDashedMaterial({ color, dashSize: 0.08, gapSize: 0.06 }) : new THREE.LineBasicMaterial({ color });
      const l = new THREE.Line(g, m);
      if (dashed) l.computeLineDistances();
      fan.add(l);
    };
    for (const s of [-1, 1]) {
      ray(s * th.light, 0x9c9ea3, true);
      ray(s * th.crit, 0xff4a1f, false);
      if (shift.cfg.rolloverRoll) ray(s * shift.cfg.rolloverRoll, 0xff4a1f, true);
    }
  }

  // ---- рельеф по маршруту ----
  // Высота грунта в точке — взвешенная по расстоянию высота ближайших точек маршрута (гауссово окно 0,8 м);
  // дальше ~2 м от следа грунт плавно уходит в ноль. Считается один раз на сетке 0,25 м (каждая точка
  // маршрута «размазывает» свой вес по узлам в радиусе CUT), дальше — билинейно по сетке: и рельеф
  // из сотни тысяч вершин, и высота под ровером на каждом кадре берутся за микросекунды и совпадают
  const SIG = 0.8, CUT = 2.6, HSTEP = 0.25;
  function makeHeight(tr) {
    const n = tr.x.length, pts = [];
    let lastS = -1;
    for (let i = 0; i < n; i++) {
      // грунт — только там, где ровер ехал (путь растёт): если его подняли рукой на месте,
      // это не холм под ним, а ровер в воздухе
      if (i === 0 || tr.s[i] - lastS >= 0.2) { pts.push([tr.x[i], tr.z[i], tr.alt[i]]); lastS = tr.s[i]; }
    }
    if (!pts.some((p) => Math.abs(p[2]) > 0.005)) return FLAT;  // ровно: старая прошивка или плоский маршрут
    let minX = Infinity, maxX = -Infinity, minZ = Infinity, maxZ = -Infinity;
    for (const p of pts) {
      minX = Math.min(minX, p[0]); maxX = Math.max(maxX, p[0]);
      minZ = Math.min(minZ, p[1]); maxZ = Math.max(maxZ, p[1]);
    }
    const x0 = minX - CUT - HSTEP, z0 = minZ - CUT - HSTEP;
    const nx = Math.ceil((maxX - minX + 2 * CUT) / HSTEP) + 3, nz = Math.ceil((maxZ - minZ + 2 * CUT) / HSTEP) + 3;
    const ws = new Float32Array(nx * nz), sum = new Float32Array(nx * nz);
    const inv = 1 / (2 * SIG * SIG), R = Math.ceil(CUT / HSTEP);
    for (const [px, pz, pa] of pts) {
      const ci = Math.round((px - x0) / HSTEP), cj = Math.round((pz - z0) / HSTEP);
      for (let i = Math.max(0, ci - R); i <= Math.min(nx - 1, ci + R); i++) {
        const dx = x0 + i * HSTEP - px;
        for (let j = Math.max(0, cj - R); j <= Math.min(nz - 1, cj + R); j++) {
          const dz = z0 + j * HSTEP - pz, d2 = dx * dx + dz * dz;
          if (d2 > CUT * CUT) continue;
          const w = Math.exp(-d2 * inv), k = i * nz + j;
          ws[k] += w; sum[k] += w * pa;
        }
      }
    }
    const h = new Float32Array(nx * nz);
    for (let k = 0; k < h.length; k++) {
      if (ws[k] < 1e-6) continue;
      const s = Math.min(1, ws[k] / 3);
      h[k] = (sum[k] / ws[k]) * s * s * (3 - 2 * s);
    }
    return (x, z) => {
      const fx = (x - x0) / HSTEP, fz = (z - z0) / HSTEP;
      const i = Math.floor(fx), j = Math.floor(fz);
      if (i < 0 || j < 0 || i >= nx - 1 || j >= nz - 1) return 0;
      const ax = fx - i, az = fz - j, k = i * nz + j;
      return (h[k] * (1 - az) + h[k + 1] * az) * (1 - ax) + (h[k + nz] * (1 - az) + h[k + nz + 1] * az) * ax;
    };
  }

  let terrainExt = null;
  function buildTerrain(tr, grow) {
    const wasFlat = heightAt.flat;
    heightAt = makeHeight(tr);
    const b = tr.bounds;
    const M = 14, EDGE = 6, BLK = 8;   // поле вокруг маршрута, м
    // В живой смене поле растёт блоками по 8 м и только когда маршрут подошёл к краю ближе 6 м:
    // сетка почти всегда та же — меняем в ней высоты, а не создаём заново сотню тысяч вершин
    let e = grow ? terrainExt : null;
    if (!e || b.minX - EDGE < e.x0 || b.maxX + EDGE > e.x1 || b.minZ - EDGE < e.z0 || b.maxZ + EDGE > e.z1) {
      const lo = (v) => (grow ? Math.floor((v - M) / BLK) * BLK : Math.floor(v - M));
      const hi = (v) => (grow ? Math.ceil((v + M) / BLK) * BLK : Math.ceil(v + M));
      e = { x0: lo(b.minX), x1: hi(b.maxX), z0: lo(b.minZ), z1: hi(b.maxZ) };
    }
    terrainExt = e;
    const key = `${e.x0},${e.x1},${e.z0},${e.z1}`;
    if (terrain && terrain.userData.key === key && wasFlat && heightAt.flat) return;   // ровно было и осталось
    if (!terrain || terrain.userData.key !== key) {
      if (terrain) { world.remove(terrain); terrain.geometry.dispose(); }
      const sx = Math.min(320, Math.ceil((e.x1 - e.x0) / 0.2)), sz = Math.min(320, Math.ceil((e.z1 - e.z0) / 0.2));
      const geo = new THREE.PlaneGeometry(e.x1 - e.x0, e.z1 - e.z0, sx, sz);
      geo.rotateX(-Math.PI / 2);
      geo.translate((e.x0 + e.x1) / 2, 0, (e.z0 + e.z1) / 2);
      const uv = geo.attributes.uv, p0 = geo.attributes.position;
      for (let i = 0; i < p0.count; i++) uv.setXY(i, p0.getX(i) / TEX_M, -p0.getZ(i) / TEX_M);   // текстура привязана к миру
      terrain = new THREE.Mesh(geo, terrainMat);
      terrain.userData.key = key;
      world.add(terrain);
    }
    // высоты и нормали по сетке высот (центральные разности), без computeVertexNormals
    const geo = terrain.geometry, pos = geo.attributes.position, nor = geo.attributes.normal;
    const pa = pos.array, na = nor.array, d = 0.1;
    for (let i = 0, k = 0; i < pos.count; i++, k += 3) {
      const x = pa[k], z = pa[k + 2];
      pa[k + 1] = heightAt(x, z);
      const nx = heightAt(x - d, z) - heightAt(x + d, z), nz = heightAt(x, z - d) - heightAt(x, z + d), ny = 2 * d;
      const l = Math.hypot(nx, ny, nz);
      na[k] = nx / l; na[k + 1] = ny / l; na[k + 2] = nz / l;
    }
    pos.needsUpdate = nor.needsUpdate = true;
    geo.computeBoundingSphere();
  }

  function buildRings(tr) {
    // в живой смене кольца пересобираются каждые 3 с: старые геометрии и текстуры подписей освобождаем
    for (const o of rings.children) { if (!o.isSprite) o.geometry?.dispose(); o.material?.map?.dispose(); o.material?.dispose(); }   // геометрия спрайтов общая
    rings.clear();
    const maxR = Math.max(tr.maxR, 0.5);
    const list = [1, 2, 5, 10, 20, 50, 100].filter((r, i, a) => r <= maxR * 1.25 + 0.5 || (i > 0 && a[i - 1] < maxR && r <= Math.max(2, maxR * 2.2)));
    for (const r of list) {
      const pts = [];
      for (let k = 0; k <= 128; k++) {
        const a = (k / 128) * Math.PI * 2;
        const x = Math.sin(a) * r, z = Math.cos(a) * r;
        pts.push(new THREE.Vector3(x, heightAt(x, z) + 0.02, z));
      }
      const l = new THREE.Line(new THREE.BufferGeometry().setFromPoints(pts),
        new THREE.LineDashedMaterial({ color: 0xb8bbc0, dashSize: 0.18 + r * 0.02, gapSize: 0.12 + r * 0.015, transparent: true, opacity: 0.55 }));
      l.computeLineDistances();
      rings.add(l);
      const lbl = textSprite(`${r} м`, '#c9cbce', 0.13 + r * 0.012);
      const a = -Math.PI / 4;   // подпись справа-спереди от старта
      lbl.position.set(Math.sin(a) * r, heightAt(Math.sin(a) * r, Math.cos(a) * r) + 0.12 + r * 0.01, Math.cos(a) * r);
      rings.add(lbl);
    }
  }

  let curTrack = null, lastMotion = null, curShift = null, builtAt = 0, buildTimer = 0;
  // в живой смене след меняется 5 раз в секунду: рельеф и кольца пересобираем не чаще раза в 3 с
  function setTrack(tr, shift) {
    curTrack = tr; curShift = shift || curShift;
    rebuildTrail();
    const now = performance.now();
    clearTimeout(buildTimer);
    const all = () => { builtAt = performance.now(); buildTerrain(tr, !!shift?.live); buildRings(tr); rebuildTrail(); };
    if (!shift?.live || now - builtAt > 3000) all();
    else buildTimer = setTimeout(all, 3000);
  }
  const COL = { ok: new THREE.Color(0xd9dbde), light: new THREE.Color(0xffb199), crit: new THREE.Color(C.accent) };
  function rebuildTrail() {
    if (!curTrack) return;
    const tr = curTrack, n = tr.x.length;
    const pos = new Float32Array(n * 3), col = new Float32Array(n * 3);
    const evs = curShift?.events || [];
    let e = 0;
    for (let i = 0; i < n; i++) {
      pos[i * 3] = tr.x[i];
      pos[i * 3 + 1] = Math.max(tr.alt[i], heightAt(tr.x[i], tr.z[i])) + 0.025;
      pos[i * 3 + 2] = tr.z[i];
      // цвет точки — худшее нарушение, которое в этот момент шло
      const t = curShift ? curShift.t[i] : 0;
      let sev = 0;
      for (let k = e; k < evs.length && evs[k].t <= t; k++) if (t <= evs[k].t + evs[k].dur) sev = Math.max(sev, evs[k].sev);
      const c = sev >= 3 ? COL.crit : sev >= 2 ? COL.light : COL.ok;
      col[i * 3] = c.r; col[i * 3 + 1] = c.g; col[i * 3 + 2] = c.b;
    }
    trailGeo.setAttribute('position', new THREE.BufferAttribute(pos, 3));
    trailGeo.setAttribute('color', new THREE.BufferAttribute(col, 3));
    routeGeo.setAttribute('position', new THREE.BufferAttribute(pos.slice(), 3));
    trailGeo.setDrawRange(0, 0);
  }

  // виды: смещение камеры от ровера; сзади и сбоку крутятся вместе с курсом; «Карта» — весь маршрут сверху
  const views = {
    back: { off: [0, 1.6, -7.2], follow: true }, // по умолчанию смотрим роверу в спину
    side: { off: [7.2, 1.5, 0], follow: true },
    top: { off: [0, 28, -0.01], follow: false },
    free: { off: [5.5, 4.2, -6.5], follow: false },
    map: { follow: false, fixed: true },
  };
  let view = 'back';
  const tmp = new THREE.Vector3();
  function mapCamera() {
    const b = curTrack?.bounds || { minX: -1, maxX: 1, minZ: -1, maxZ: 1 };
    const cx = (b.minX + b.maxX) / 2, cz = (b.minZ + b.maxZ) / 2;
    // слева на сцене колонка цифр (~40% ширины): маршрут вписываем в правые 60%
    const wide = host.clientWidth > 700;
    const sx = (b.maxX - b.minX + 2) / (wide ? 0.58 : 0.95), sz = (b.maxZ - b.minZ + 2) / 0.8;
    const ext = Math.max(5, sx, sz * camera.aspect);
    const hgt = (ext / 2 / Math.tan(THREE.MathUtils.degToRad(camera.fov / 2))) / Math.max(1, camera.aspect) + 2;
    // +x сцены на экране слева: сдвигаем точку взгляда влево, чтобы маршрут уехал вправо
    const target = new THREE.Vector3(cx + (wide ? ext * 0.06 : 0), (curTrack?.altMax || 0) / 2, cz).multiplyScalar(unitsPerM);
    controls.target.copy(target);
    // чуть с юга, чтобы «вперёд от старта» смотрело вверх экрана, а «влево» — влево
    camera.position.copy(target).add(new THREE.Vector3(0, hgt * unitsPerM, -hgt * unitsPerM * 0.18));
    marker.scale.setScalar((ext / 45) * unitsPerM);
  }
  function setView(v) {
    view = v;
    const vw = views[v];
    if (vw.fixed) mapCamera();
    else {
      const target = rig.position.clone().add(new THREE.Vector3(0, 0.6, 0));
      const o = new THREE.Vector3(...vw.off);
      if (vw.follow) o.applyAxisAngle(new THREE.Vector3(0, 1, 0), rig.rotation.y);
      camera.position.copy(target).add(o);
      controls.target.copy(target);
    }
    controls.enableRotate = v === 'free' || v === 'map';
    controls.enableZoom = true;
    // туман: вблизи прячет край поля, сверху и на карте мешает
    scene.fog.near = v === 'map' ? 1e5 : v === 'top' ? 200 : 45;
    scene.fog.far = v === 'map' ? 2e5 : v === 'top' ? 900 : 320;
    fan.visible = needle.visible = v === 'back'; // лучи порогов крена читаются только сзади
    marker.visible = v === 'map';
    host.closest('.stage')?.classList.toggle('is-map', v === 'map'); // миникарта на карте не нужна
    controls.update();
  }
  setView('back');

  function resize() {
    const w = host.clientWidth, h = host.clientHeight;
    if (!w || !h) return;
    renderer.setSize(w, h, false);
    camera.aspect = w / h;
    // слева колонка цифр: сдвигаем картинку вправо, чтобы ровер стоял по центру свободного места
    if (w > 700) camera.setViewOffset(w, h, -Math.min(140, w * 0.12), 0, w, h); else camera.clearViewOffset();
    camera.updateProjectionMatrix();
  }
  new ResizeObserver(resize).observe(host);
  resize();

  function setPose(roll, pitch, ev) {
    // как в прошивке: крен + левый борт выше (левый борт в сцене на +X), тангаж + нос вверх (нос на +Z)
    const r = THREE.MathUtils.degToRad(Number.isFinite(roll) ? roll : 0);
    const p = THREE.MathUtils.degToRad(Number.isFinite(pitch) ? pitch : 0);
    pivot.rotation.set(-p, 0, r, 'ZXY');
    needle.rotation.z = r;
    if (ev && Number.isFinite(ev.ax)) {
      // оси ровера: x вперёд, y влево, z вверх; в сцене вперёд +Z, влево +X, вверх +Y
      const v = new THREE.Vector3(ev.ay, ev.az - 1, ev.ax);
      if (v.lengthSq() > 1e-4) {
        shock.setDirection(v.normalize());
        shock.visible = true;
      } else shock.visible = false;
    } else shock.visible = false;
  }

  // положение на траектории: x, z, alt в метрах, h курс в градусах, s пройденный путь в метрах
  function setMotion(mo) {
    lastMotion = mo;
    const ground = heightAt(mo.x, mo.z);
    const y = Math.max(mo.alt || 0, ground);
    // над грунтом: ровер подняли (высота выросла без пути, dump.js). Сглаженный рельеф под свежим
    // краем трека отстаёт от ровера, поэтому «поднят» по нему не определяем — на склоне был бы ложный
    const air = Number.isFinite(mo.lift) ? mo.lift : 0;
    liftLine.visible = liftSpot.visible = air > 0.03;
    if (air > 0.03) {
      const base = Math.min(y - air, y);
      const lp = liftGeo.attributes.position;
      lp.setXYZ(0, mo.x, base + 0.01, mo.z);
      lp.setXYZ(1, mo.x, y, mo.z);
      lp.needsUpdate = true;
      liftLine.computeLineDistances();
      liftSpot.position.set(mo.x, base + 0.012, mo.z);
    }
    rig.position.set(mo.x * unitsPerM, y * unitsPerM, mo.z * unitsPerM);
    rig.rotation.y = THREE.MathUtils.degToRad(mo.h);
    for (const w of wheels) w.obj.rotation[w.axis] = (w.sign * (mo.w ?? mo.s)) / w.r; // w со знаком: назад колёса крутятся обратно
    if (Number.isFinite(mo.i)) trailGeo.setDrawRange(0, mo.i + 1);
    const p = homeGeo.attributes.position;
    p.setXYZ(0, 0, 0.06, 0);
    p.setXYZ(1, mo.x, y + 0.06, mo.z);
    p.needsUpdate = true;
    home.computeLineDistances();
    home.visible = Math.hypot(mo.x, mo.z) > 0.3;
    return air;
  }

  function frame() {
    const target = tmp.copy(rig.position).add(new THREE.Vector3(0, 0.6, 0));
    const vw = views[view];
    if (vw.fixed) {
      // карта стоит на месте: ровер ездит по ней
    } else if (vw.follow) {
      const o = new THREE.Vector3(...vw.off).applyAxisAngle(new THREE.Vector3(0, 1, 0), rig.rotation.y);
      camera.position.copy(target).add(o);
      controls.target.copy(target);
    } else {
      // камера едет за ровером, сохраняя ракурс, который выбрал пользователь
      const d = target.clone().sub(controls.target);
      camera.position.add(d);
      controls.target.copy(target);
    }
    controls.update();
    renderer.render(scene, camera);
  }
  return { setThresholds, setTrack, setView, setPose, setMotion, frame, get view() { return view; } };
})();

/* ---------- карта маршрута (мини-карта в сцене и план в блоке «Маршрут») ---------- */

const SEV_COL = { 0: '#d9dbde', 2: '#ffb199', 3: C.accent };

// худшее нарушение, которое шло в каждом отсчёте (для раскраски следа)
function sevSeries(shift) {
  if (shift._sev) return shift._sev;
  const n = shift.t.length, out = new Uint8Array(n);
  for (const e of shift.events) {
    const i0 = indexAt(shift, e.t), i1 = indexAt(shift, e.t + e.dur);
    for (let i = Math.max(0, i0); i <= i1 && i < n; i++) out[i] = Math.max(out[i], e.sev);
  }
  shift._sev = out;
  return out;
}

function fitCanvas(cv) {
  const dpr = Math.min(2, window.devicePixelRatio || 1);
  const W = cv.clientWidth, H = cv.clientHeight;
  if (!W || !H) return null;
  if (cv.width !== Math.round(W * dpr) || cv.height !== Math.round(H * dpr)) {
    cv.width = Math.round(W * dpr); cv.height = Math.round(H * dpr);
    cv._static = null;
  }
  const g = cv.getContext('2d');
  g.setTransform(dpr, 0, 0, dpr, 0, 0);
  return { g, W, H, dpr };
}

// Неподвижная часть карты (сетка, кольца, весь маршрут, нарушения, старт) рисуется один раз в
// невидимый канвас; на каждом кадре — только пройденный путь и ровер поверх
function drawMap(cv, shift, t, big) {
  const tr = shift.track;
  const f = fitCanvas(cv);
  if (!tr || !f) return;
  const { g, W, H, dpr } = f;
  const key = `${shift.fileName}|${shift.t.length}|${W}x${H}`;
  if (!cv._static || cv._key !== key) {
    cv._key = key;
    const off = document.createElement('canvas');
    off.width = cv.width; off.height = cv.height;
    const o = off.getContext('2d');
    o.setTransform(dpr, 0, 0, dpr, 0, 0);
    const b = tr.bounds, pad = big ? 34 : 16;
    const spanX = Math.max(big ? 4 : 2, b.maxX - b.minX), spanZ = Math.max(big ? 4 : 2, b.maxZ - b.minZ);
    const k = Math.min((W - 2 * pad) / spanX, (H - 2 * pad) / spanZ);
    const cx = (b.minX + b.maxX) / 2, cz = (b.minZ + b.maxZ) / 2;
    // вверх — вперёд от старта (мировая X, сцена z), влево — влево (сцена x)
    const P = (x, z) => [W / 2 - (x - cx) * k, H / 2 - (z - cz) * k];
    cv._P = P; cv._k = k; cv._cx = cx; cv._cz = cz;
    if (!big) { o.fillStyle = 'rgba(24,25,27,0.82)'; o.beginPath(); o.roundRect(0, 0, W, H, 10); o.fill(); }
    // сетка
    const step = [0.5, 1, 2, 5, 10, 20, 50, 100].find((s) => s * k >= (big ? 36 : 22)) || 200;
    o.strokeStyle = 'rgba(239,240,241,0.07)'; o.lineWidth = 1;
    const [x0w, z1w] = [cx + W / 2 / k, cz + H / 2 / k];
    for (let x = Math.floor((cx - W / 2 / k) / step) * step; x <= x0w; x += step) {
      const [sx] = P(x, 0); o.beginPath(); o.moveTo(sx, 0); o.lineTo(sx, H); o.stroke();
    }
    for (let z = Math.floor((cz - H / 2 / k) / step) * step; z <= z1w; z += step) {
      const [, sy] = P(0, z); o.beginPath(); o.moveTo(0, sy); o.lineTo(W, sy); o.stroke();
    }
    // кольца дальности
    const [sx0, sy0] = P(0, 0);
    o.setLineDash([4, 4]);
    o.strokeStyle = 'rgba(201,203,206,0.28)';
    o.fillStyle = 'rgba(201,203,206,0.6)';
    o.font = `${big ? 12 : 10}px Geist Mono, monospace`;
    for (const r of [1, 2, 5, 10, 20, 50, 100]) {
      if (r * k < (big ? 18 : 12) || r > tr.maxR * 1.6 + 1) continue;
      o.beginPath(); o.arc(sx0, sy0, r * k, 0, Math.PI * 2); o.stroke();
      if (big) o.fillText(`${r} м`, sx0 + r * k * 0.71 + 3, sy0 - r * k * 0.71 - 3);
    }
    o.setLineDash([]);
    // весь маршрут блёкло
    o.lineJoin = o.lineCap = 'round';
    o.strokeStyle = 'rgba(156,158,163,0.45)'; o.lineWidth = big ? 2 : 1.5;
    o.beginPath();
    for (let i = 0; i < tr.x.length; i++) { const [x, y] = P(tr.x[i], tr.z[i]); i ? o.lineTo(x, y) : o.moveTo(x, y); }
    o.stroke();
    // нарушения: кружок там, где эпизод начался
    for (const e of shift.events) {
      const i = indexAt(shift, e.t);
      if (i < 0) continue;
      const [x, y] = P(tr.x[i], tr.z[i]);
      o.fillStyle = isCrit(e) ? C.accent : '#ffb199';
      o.beginPath(); o.arc(x, y, big ? 5 : 3.2, 0, Math.PI * 2); o.fill();
      if (big) { o.fillStyle = C.bg; o.font = '600 9px Geist, sans-serif'; o.textAlign = 'center'; o.fillText(String(e.n), x, y + 3); o.textAlign = 'left'; }
    }
    // старт
    o.strokeStyle = C.accent; o.lineWidth = 2;
    o.beginPath(); o.arc(sx0, sy0, big ? 6 : 4, 0, Math.PI * 2); o.stroke();
    if (big) {
      o.fillStyle = C.ink2; o.font = '500 12px Geist, sans-serif';
      o.fillText('старт', sx0 + 9, sy0 + 4);
      // масштаб
      const bar = step * k;
      o.strokeStyle = C.ink2; o.lineWidth = 2;
      o.beginPath(); o.moveTo(12, H - 14); o.lineTo(12 + bar, H - 14); o.stroke();
      o.fillStyle = C.muted; o.font = '11px Geist Mono, monospace';
      o.fillText(`${step} м`, 16 + bar, H - 10);
      // стрелка «вперёд на старте»
      o.fillStyle = C.muted; o.font = '500 11px Geist, sans-serif';
      o.fillText('↑ X вперёд на старте', W - 140, 16);
    }
    cv._static = off;
  }
  g.clearRect(0, 0, W, H);
  g.drawImage(cv._static, 0, 0, W, H);
  // пройденный путь цветом нарушений
  const P = cv._P;
  const sev = sevSeries(shift);
  const mo = trackAt(shift, tr, t);
  const last = Number.isFinite(mo.i) ? mo.i : 0;
  g.lineJoin = g.lineCap = 'round';
  g.lineWidth = big ? 3 : 2.2;
  let cur = -1;
  for (let i = 0; i <= last; i++) {
    const s = sev[i] >= 3 ? 3 : sev[i] >= 2 ? 2 : 0;
    const [x, y] = P(tr.x[i], tr.z[i]);
    if (s !== cur) {
      if (cur >= 0) { g.lineTo(x, y); g.stroke(); }
      g.strokeStyle = SEV_COL[s]; g.beginPath(); g.moveTo(x, y); cur = s;
    } else g.lineTo(x, y);
  }
  const [rx, ry] = P(mo.x, mo.z);
  if (cur >= 0) { g.lineTo(rx, ry); g.stroke(); }
  // линия до старта
  const [sx0, sy0] = P(0, 0);
  g.setLineDash([3, 3]); g.strokeStyle = 'rgba(255,138,107,0.7)'; g.lineWidth = 1;
  g.beginPath(); g.moveTo(sx0, sy0); g.lineTo(rx, ry); g.stroke(); g.setLineDash([]);
  // ровер — стрелка по курсу (курс + влево; на карте влево — минус x экрана)
  const a = (mo.h * Math.PI) / 180, s = big ? 9 : 7;
  const fx = -Math.sin(a), fy = -Math.cos(a);
  g.fillStyle = C.ink; g.strokeStyle = C.bg; g.lineWidth = 1.5;
  g.beginPath();
  g.moveTo(rx + fx * s * 1.4, ry + fy * s * 1.4);
  g.lineTo(rx - fx * s * 0.8 - fy * s * 0.8, ry - fy * s * 0.8 + fx * s * 0.8);
  g.lineTo(rx - fx * s * 0.4, ry - fy * s * 0.4);
  g.lineTo(rx - fx * s * 0.8 + fy * s * 0.8, ry - fy * s * 0.8 - fx * s * 0.8);
  g.closePath(); g.fill(); g.stroke();
}

// щелчок по карте — ближайшая точка маршрута (из пройденных и будущих)
function mapSeek(cv, ev) {
  const shift = state.cur;
  if (!shift?.track || !cv._P) return;
  const r = cv.getBoundingClientRect();
  const px = ev.clientX - r.left, py = ev.clientY - r.top;
  const tr = shift.track;
  let best = -1, bd = Infinity;
  for (let i = 0; i < tr.x.length; i++) {
    const [x, y] = cv._P(tr.x[i], tr.z[i]);
    const d = (x - px) ** 2 + (y - py) ** 2;
    if (d < bd) { bd = d; best = i; }
  }
  if (best >= 0 && bd < 40 * 40) { state.selEv = -1; seek(shift.t[best]); }
}

function drawProfile(cv, shift, t) {
  const tr = shift.track;
  const f = fitCanvas(cv);
  if (!tr || !f) return;
  const { g, W, H } = f;
  const total = Math.max(0.1, tr.total);
  const lo = Math.min(0, tr.altMin), hi = Math.max(tr.altMax, lo + 0.2);
  const padL = 40, padB = 18, padT = 8;
  const X = (s) => padL + (s / total) * (W - padL - 8);
  const Y = (a) => padT + (1 - (a - lo) / (hi - lo)) * (H - padT - padB);
  g.clearRect(0, 0, W, H);
  g.font = '11px Geist Mono, monospace';
  g.fillStyle = C.muted; g.strokeStyle = C.line; g.lineWidth = 1;
  for (const a of [lo, (lo + hi) / 2, hi]) {
    g.beginPath(); g.moveTo(padL, Y(a)); g.lineTo(W - 8, Y(a)); g.stroke();
    g.fillText(fmtNum(a, 2), 0, Y(a) + 4);
  }
  g.fillText('0 м', padL, H - 3);
  const tl = `${fmtNum(total, 1)} м`;
  g.fillText(tl, W - 8 - g.measureText(tl).width, H - 3);
  // залитый профиль
  const n = tr.x.length;
  g.beginPath(); g.moveTo(X(0), Y(lo));
  for (let i = 0; i < n; i++) g.lineTo(X(tr.s[i]), Y(tr.alt[i]));
  g.lineTo(X(tr.s[n - 1]), Y(lo)); g.closePath();
  g.fillStyle = 'rgba(156,158,163,0.18)'; g.fill();
  const sev = sevSeries(shift);
  g.lineWidth = 2;
  for (let i = 1; i < n; i++) {
    g.strokeStyle = SEV_COL[sev[i] >= 3 ? 3 : sev[i] >= 2 ? 2 : 0];
    g.beginPath(); g.moveTo(X(tr.s[i - 1]), Y(tr.alt[i - 1])); g.lineTo(X(tr.s[i]), Y(tr.alt[i])); g.stroke();
  }
  const mo = trackAt(shift, tr, t);
  g.strokeStyle = C.ink; g.lineWidth = 1.5;
  g.beginPath(); g.moveTo(X(mo.s), padT); g.lineTo(X(mo.s), H - padB); g.stroke();
  g.fillStyle = C.ink; g.beginPath(); g.arc(X(mo.s), Y(mo.alt), 4, 0, Math.PI * 2); g.fill();
}

function renderRoute(shift) {
  const tr = shift.track;
  $('routeBlock').hidden = shift.empty;
  if (shift.empty || !tr) return;
  $('routeMap')._static = null; $('minimap')._static = null;
  shift._sev = null;
  $('routeNote').textContent = tr.hasPos
    ? 'положение посчитано на борту: инерциальная навигация (гироскоп + акселерометр, остановки, газ с пульта)'
    : 'старая выгрузка без координат: маршрут восстановлен по курсу и пути, высоты нет';
  // время в движении и средняя скорость
  let moving = 0;
  for (let i = 1; i < shift.t.length; i++) if (Math.abs(tr.v[i]) > 0.03) moving += (shift.t[i] - shift.t[i - 1]) / 1000;
  const n = tr.x.length;
  const ex = tr.x[n - 1], ez = tr.z[n - 1];
  const er = Math.hypot(ex, ez);
  const rows = [
    ['Пройдено', `${fmtNum(tr.total, 1)} м`],
    ['В движении', `${fmtTime(moving * 1000)}, в среднем ${fmtNum(moving ? tr.total / moving : 0, 2)} м/с`],
    ['Макс. скорость', `${fmtNum(tr.vMax, 2)} м/с${tr.vBack < -0.03 ? `, назад ${fmtNum(-tr.vBack, 2)}` : ''}`],
    ['Дальше всего от старта', `${fmtNum(tr.maxR, 1)} м, на ${fmtTime(shift.t[tr.maxRi] - shift.tStart)}`],
    ['Конечная точка', `${fmtNum(er, 1)} м от старта, азимут ${fmtNum(bearingDeg(ex, ez), 0)}°`],
    ['Вперёд / влево', `${fmtNum(ez, 2)} м / ${fmtNum(ex, 2)} м`],
  ];
  if (tr.hasPos) {
    rows.push(['Высота', `от ${fmtNum(tr.altMin, 2)} до ${fmtNum(tr.altMax, 2)} м, в конце ${fmtNum(tr.alt[n - 1], 2)} м`]);
    rows.push(['Подъём / спуск', `${fmtNum(tr.climb, 2)} м / ${fmtNum(tr.descent, 2)} м`]);
  }
  if (tr.hasYaw) {
    const h = tr.h[n - 1];
    rows.push(['Повернул за смену', Math.abs(h) < 1 ? 'курс как на старте' : `на ${fmtNum(Math.abs(h), 0)}° ${h > 0 ? 'влево' : 'вправо'}`]);
  }
  const dl = $('routeStats');
  dl.innerHTML = '';
  for (const [k, v] of rows) {
    const d = document.createElement('div');
    d.innerHTML = '<dt></dt><dd></dd>';
    d.children[0].textContent = k; d.children[1].textContent = v;
    dl.appendChild(d);
  }
  $('lblProfile').textContent = tr.hasPos ? `${fmtNum(tr.altMin, 2)}…${fmtNum(tr.altMax, 2)} м` : 'нет данных о высоте';
}

/* ---------- итог смены: оценка, сводка по нарушениям, разбор ---------- */

const ADVICE = [
  (th) => `Крен: косогор проезжайте поперёк склона или в объезд; держите крен меньше ${fmtNum(th.light, 0)}°, опрокидывание — у ${'{ROLL}'}°.`,
  (th) => `Тангаж: подъёмы и спуски берите под углом к склону, круче ${fmtNum(th.light, 0)}° — только в объезд.`,
  (th) => `Разгон: добавляйте газ плавно, не резче ${fmtNum(th.light, 2)} g — на реголите колёса срываются в пробуксовку.`,
  (th) => `Торможение: сбрасывайте скорость заранее, не резче ${fmtNum(th.light, 2)} g — на Луне тормозной путь в 6 раз длиннее земного.`,
  (th) => `Рывки: не дёргайте ручку газа, меняйте ускорение медленнее ${fmtNum(th.light, 1)} g/с — это бережёт груз и редукторы.`,
];

function channelTotals(shift) {
  return CHANNELS.map((c) => {
    const ev = shift.events.filter((e) => e.ch === c.id);
    const light = ev.filter((e) => e.sev === 2).length, crit = ev.filter((e) => e.sev >= 3).length;
    let peak = NaN;
    for (const e of ev) if (!(Math.abs(e.peak) <= Math.abs(peak))) peak = e.peak;
    return {
      c, light, crit, n: ev.length,
      dur: ev.reduce((s, e) => s + e.dur, 0),
      pen: ev.reduce((s, e) => s + e.penalty, 0),
      peak,
      reported: shift.summary?.counts?.[c.id],
    };
  });
}

function renderReport(shift) {
  const box = $('reportBody');
  $('report').hidden = shift.empty;
  if (shift.empty) return;
  const s = shift.summary;
  const score = s ? s.score : shift.liveScore ?? scoreAt(shift, shift.tEnd);
  const prelim = !s;
  const grade = s ? s.grade
    : score >= shift.cfg.excellentMin ? 'Отлично' : score >= shift.cfg.okMin ? 'Удовлетворительно' : 'Отстранён от управления';
  const bad = s ? s.gradeCode === 'OTSTRANEN' : score < shift.cfg.okMin;
  $('reportTitle').textContent = prelim ? 'Итог смены (предварительно: смена не завершена)' : 'Итог смены';
  const tot = channelTotals(shift);
  const totalPen = tot.reduce((a, x) => a + x.pen, 0);
  const tr = shift.track;
  const esc = (v) => String(v).replace(/[&<>]/g, (ch) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;' }[ch]));
  let h = `<div class="report__top">
    <div class="report__grade${bad ? ' is-bad' : ''}"><span class="label">Оценка</span><strong>${esc(grade)}</strong>
      <span class="report__score mono">${score} из ${shift.cfg.startScore}</span>
      <span class="muted small">«Отлично» от ${shift.cfg.excellentMin}, «Удовлетворительно» от ${shift.cfg.okMin}, ниже — отстранение</span></div>
    <dl class="report__facts">
      <div><dt>Длительность</dt><dd class="mono">${fmtTime(shift.tEnd - shift.tStart)}</dd></div>
      <div><dt>Нарушений</dt><dd class="mono">${shift.events.length}${tot.some((x) => x.crit) ? `, критичных ${tot.reduce((a, x) => a + x.crit, 0)}` : ''}</dd></div>
      <div><dt>Снято баллов</dt><dd class="mono">${s ? shift.cfg.startScore - s.score : totalPen}</dd></div>
      <div><dt>Пройдено</dt><dd class="mono">${tr ? `${fmtNum(tr.total, 1)} м` : '—'}</dd></div>
      <div><dt>Дальше всего от старта</dt><dd class="mono">${tr ? `${fmtNum(tr.maxR, 1)} м` : '—'}</dd></div>
      <div><dt>Планета</dt><dd>${esc(shift.cfg.planet)}, g = ${fmtNum(shift.cfg.g, 2)} м/с²</dd></div>
    </dl></div>`;
  if (s?.overturned) h += '<p class="report__alarm">Ровер опрокинулся: смена закрыта автоматически, оценка — «Отстранён от управления».</p>';
  h += `<div class="table-wrap"><table class="sumtab"><thead><tr><th>Нарушение</th><th class="r">Лёгких</th><th class="r">Критичных</th>
    <th class="r">В зоне, с</th><th class="r">Худший пик</th><th class="r">Порог: лёгкое / критичное</th><th class="r">Штраф</th></tr></thead><tbody>`;
  for (const x of tot) {
    const th = shift.th[x.c.id];
    const peak = Number.isFinite(x.peak) ? withUnit(fmtNum(x.peak, x.c.digits), x.c.unit) : '—';
    const thr = th ? withUnit(`${fmtNum(th.light, x.c.digits)} / ${fmtNum(th.crit, x.c.digits)}`, x.c.unit) : '—';
    const miss = Number.isFinite(x.reported) && x.reported > x.n ? ` <span class="muted">(в журнале ${x.n} из ${x.reported})</span>` : '';
    h += `<tr class="${x.crit ? 'is-crit' : x.n ? '' : 'is-zero'}"><td class="txt">${x.c.event}${miss}</td><td class="r">${x.light}</td><td class="r">${x.crit}</td>
      <td class="r">${x.n ? fmtNum(x.dur / 1000, 1) : '—'}</td><td class="r">${peak}</td><td class="r">${thr}</td><td class="r">${x.pen ? `−${x.pen}` : '0'}</td></tr>`;
  }
  h += `</tbody><tfoot><tr><td class="txt">Итого</td><td class="r">${tot.reduce((a, x) => a + x.light, 0)}</td><td class="r">${tot.reduce((a, x) => a + x.crit, 0)}</td>
    <td class="r">${fmtNum(tot.reduce((a, x) => a + x.dur, 0) / 1000, 1)}</td><td></td><td></td><td class="r">−${totalPen}</td></tr></tfoot></table></div>`;
  // разбор: что исправить, по самым дорогим нарушениям
  const tips = tot.filter((x) => x.n).sort((a, b) => b.pen - a.pen)
    .map((x) => ADVICE[x.c.id](shift.th[x.c.id] || { light: NaN }).replace('{ROLL}', fmtNum(shift.cfg.rolloverRoll, 0)));
  h += '<div class="report__advice"><span class="label">Разбор замечаний</span>';
  if (tips.length) h += `<ol>${tips.map((t) => `<li>${esc(t)}</li>`).join('')}</ol>`;
  else h += '<p>Замечаний нет: смена пройдена без нарушений.</p>';
  h += '</div>';
  box.innerHTML = h;
}

/* ---------- плеер ---------- */

function activeEvent(shift, t) {
  const sel = shift.events[state.selEv];
  if (sel && t >= sel.t - 1500 && t <= sel.t + sel.dur + 2500) return sel;
  state.selEv = -1;
  let best = null;
  for (const e of shift.events) {
    if (t >= e.t - 1500 && t <= e.t + e.dur + 2500) best = e;
  }
  return best;
}

function setReadout(id, v, digits, unit, th, thNeg) {
  const el = $(id);
  el.textContent = `${fmtNum(v, digits)}${unit}`;
  const t = v < 0 && thNeg ? thNeg : th;
  const a = Math.abs(v);
  el.classList.toggle('is-crit', !!t && a >= t.crit);
  el.classList.toggle('is-light', !!t && a >= t.light && a < t.crit);
  el.classList.toggle('is-warn', !!t && a >= t.warn && a < t.light);
}

function onScreen(el) {
  if (!el || !el.offsetParent) return false;
  const r = el.getBoundingClientRect();
  return r.bottom > 0 && r.top < innerHeight;
}

// Светофор над сценой: худший канал прямо сейчас. Уровни как на борту: 1 — предупреждение
// (жёлтый, короткий писк), 2 — лёгкое нарушение, 3 — критическое.
const STATUS_TXT = ['Норма', 'Внимание', 'Нарушение', 'Критично'];
const STATUS_CH = ['крен', 'тангаж', 'разгон', 'торможение', 'рывок'];
function levelOf(shift, vals) {
  let lvl = 0, ch = -1;
  vals.forEach((v, i) => {
    const id = i < 2 ? i : i === 2 ? (v < 0 ? 3 : 2) : 4;
    const th = shift.th[id];
    if (!th || !Number.isFinite(v)) return;
    const a = Math.abs(v);
    const l = a >= th.crit ? 3 : a >= th.light ? 2 : a >= th.warn ? 1 : 0;
    if (l > lvl) { lvl = l; ch = id; }
  });
  return { lvl, ch };
}
function setStatus(shift, vals) {
  const { lvl, ch } = levelOf(shift, vals);
  const el = $('status');
  el.className = `status-pill lvl-${lvl}`;
  el.textContent = lvl ? `${STATUS_TXT[lvl]}: ${STATUS_CH[ch]}` : STATUS_TXT[0];
  if (lvl > (state.lastLvl || 0) && state.playing) beep(lvl);
  state.lastLvl = lvl;
}

// Звук как у зуммера на ровере: предупреждение — короткий писк, нарушение — двойной, критично — длинный
let audio = null;
function beep(lvl) {
  if (!state.sound) return;
  try {
    audio = audio || new (window.AudioContext || window.webkitAudioContext)();
    const now = audio.currentTime;
    const parts = lvl >= 3 ? [[0, 0.45]] : lvl === 2 ? [[0, 0.09], [0.16, 0.09]] : [[0, 0.06]];
    for (const [d, len] of parts) {
      const o = audio.createOscillator(), g = audio.createGain();
      o.type = 'square';
      o.frequency.value = lvl >= 3 ? 1800 : lvl === 2 ? 2200 : 2600;
      g.gain.setValueAtTime(0.0001, now + d);
      g.gain.exponentialRampToValueAtTime(0.06, now + d + 0.01);
      g.gain.exponentialRampToValueAtTime(0.0001, now + d + len);
      o.connect(g).connect(audio.destination);
      o.start(now + d); o.stop(now + d + len + 0.02);
    }
  } catch { /* без звука */ }
}

function update() {
  const shift = state.cur;
  if (!shift) return;
  const t = state.t;
  const roll = valueAt(shift, 'roll', t), pitch = valueAt(shift, 'pitch', t);
  const acc = valueAt(shift, 'acc', t), jerk = valueAt(shift, 'jerk', t);
  setReadout('rRoll', roll, 1, '°', shift.th[0]);
  setReadout('rPitch', pitch, 1, '°', shift.th[1]);
  setReadout('rAcc', acc, 2, ' g', shift.th[2], shift.th[3]);
  setReadout('rJerk', jerk, 1, ' g/с', shift.th[4]);
  const score = scoreAt(shift, t);
  $('rScore').textContent = score;
  $('rScore').classList.toggle('is-crit', score < shift.cfg.okMin);

  const ev = activeEvent(shift, t);
  const card = $('eventCard');
  if (ev) {
    card.hidden = false;
    card.className = 'event-card' + (isCrit(ev) ? ' is-crit' : '');
    card.innerHTML = '<span class="t"></span><span class="row-t"><strong></strong><span class="pen"></span></span><span class="muted"></span>';
    card.children[0].textContent = `Нарушение ${ev.n}, ${fmtTime(ev.t - shift.tStart, true)}`;
    card.querySelector('strong').textContent = evName(ev);
    card.querySelector('.pen').textContent = `−${ev.penalty}`;
    card.children[2].textContent = `${SEVERITY[ev.sev] || ''}, пик ${evPeak(ev)}, ${fmtNum(ev.dur / 1000, 1)} с`;
  } else card.hidden = true;
  const inWindow = ev && t >= ev.t && t <= ev.t + ev.dur + 1500;
  rover.setPose(roll, pitch, inWindow ? ev : null);
  const mo = trackAt(shift, shift.track, t);
  const air = rover.setMotion(mo);
  $('rMove').textContent = mo.v < -0.005
    ? `назад ${fmtNum(-mo.v, 2)} м/с, ${fmtNum(mo.s, 1)} м`
    : `${fmtNum(mo.v, 2)} м/с, ${fmtNum(mo.s, 1)} м`;

  if (shift.track) {
    $('rHome').textContent = `${fmtNum(mo.r ?? Math.hypot(mo.x, mo.z), 1)} м · ${fmtNum(bearingDeg(mo.x, mo.z), 0)}°`;
    $('rAlt').textContent = !shift.track.hasPos ? '—'
      : `${mo.alt >= 0 ? '+' : ''}${fmtNum(mo.alt, 2)} м${air > 0.03 ? ' · поднят' : ''}`;
  }

  $('overturned').hidden = !(Math.abs(roll) >= shift.cfg.rolloverRoll || Math.abs(pitch) >= shift.cfg.rolloverPitch);
  setStatus(shift, [roll, pitch, acc, jerk]);

  drawMap($('minimap'), shift, t, false);
  if (onScreen($('routeMap'))) drawMap($('routeMap'), shift, t, true);
  if (onScreen($('routeProfile'))) drawProfile($('routeProfile'), shift, t);

  const k = xOf(shift, t) / 1000;
  $('cursor').style.left = `${k * 100}%`;
  const scrub = $('scrub');
  if (document.activeElement !== scrub || state.playing) scrub.value = Math.round(k * 1000);
  scrub.setAttribute('aria-valuetext', `${fmtTime(t - shift.tStart)} из ${fmtTime(shift.tEnd - shift.tStart)}`);
  $('clock').textContent = `${fmtTime(t - shift.tStart)} / ${fmtTime(shift.tEnd - shift.tStart)}`;

  const nowIdx = ev ? shift.events.indexOf(ev) : -1;
  document.querySelectorAll('.side-item').forEach((b) => b.classList.toggle('is-now', +b.dataset.i === nowIdx));
  document.querySelectorAll('#eventRows tr').forEach((r) => r.classList.toggle('is-now', +r.dataset.i === nowIdx));
  updateChartCursors(shift);
}

function seek(t) {
  const s = state.cur;
  if (!s) return;
  if (s.live && state.playing) setPlaying(false); // перемотка в живой смене: остаёмся там, куда перемотали
  state.t = Math.min(s.tEnd, Math.max(s.tStart, t));
  update();
}

function seekEvent(i) {
  const e = state.cur?.events[i];
  if (!e) return;
  state.selEv = i;
  seek(e.t - 1000);
}

function stepEvent(dir) {
  const s = state.cur;
  if (!s?.events.length) return;
  if (state.selEv >= 0) {
    const j = state.selEv + dir;
    if (j >= 0 && j < s.events.length) seekEvent(j);
    return;
  }
  const cur = state.t + 1000;
  const list = s.events.map((e, i) => [e.t, i]);
  const found = dir > 0 ? list.find(([t]) => t > cur + 50) : [...list].reverse().find(([t]) => t < cur - 50);
  if (found) seekEvent(found[1]);
}

const ICON_PLAY = '<path d="M8 5.5v13l10.5-6.5z" fill="currentColor"/>';
const ICON_PAUSE = '<path d="M8 5.5v13M16 5.5v13" stroke="currentColor" stroke-width="3" stroke-linecap="round"/>';

function setPlaying(on) {
  const s = state.cur;
  if (on && s?.live && !live.ended) { state.follow = true; state.t = Math.max(state.t, s.tEnd - 2000); }
  else if (on && s && state.t >= s.tEnd - 1) state.t = s.tStart;
  state.playing = on && !!s;
  state.lastFrame = performance.now();
  $('playIcon').innerHTML = state.playing ? ICON_PAUSE : ICON_PLAY;
  $('play').setAttribute('aria-label', state.playing ? 'Пауза' : 'Воспроизвести');
}

function loop(now) {
  if (state.playing && state.cur) {
    const cur = state.cur;
    if (cur.live && state.follow) {
      // живая смена: идём в реальном времени чуть позади последнего отсчёта, сильно отстали — догоняем
      state.t += now - state.lastFrame;
      if (cur.tEnd - state.t > 2000) state.t = cur.tEnd - LIVE_LAG;
      if (state.t > cur.tEnd) state.t = cur.tEnd;
      if (live.ended && state.t >= cur.tEnd) setPlaying(false);
    } else {
      state.t += (now - state.lastFrame) * state.speed;
      if (state.t >= cur.tEnd) { state.t = cur.tEnd; setPlaying(false); }
    }
    update();
  }
  state.lastFrame = now;
  flushChartQueue();
  rover.frame();
  requestAnimationFrame(loop);
}

function bindPlayer() {
  $('play').addEventListener('click', () => setPlaying(!state.playing));
  $('prevEv').addEventListener('click', () => stepEvent(-1));
  $('nextEv').addEventListener('click', () => stepEvent(1));
  $('scrub').addEventListener('input', (e) => {
    state.selEv = -1;
    const s = state.cur;
    if (s) seek(s.tStart + (e.target.value / 1000) * (s.tEnd - s.tStart));
  });
  document.querySelectorAll('[data-speed]').forEach((b) => b.addEventListener('click', () => {
    state.speed = +b.dataset.speed;
    document.querySelectorAll('[data-speed]').forEach((x) => { x.classList.toggle('is-on', x === b); x.setAttribute('aria-pressed', String(x === b)); });
  }));
  document.querySelectorAll('[data-view]').forEach((b) => b.addEventListener('click', () => {
    rover.setView(b.dataset.view);
    document.querySelectorAll('[data-view]').forEach((x) => { x.classList.toggle('is-on', x === b); x.setAttribute('aria-pressed', String(x === b)); });
  }));
  $('soundBtn').addEventListener('click', (e) => {
    state.sound = !state.sound;
    e.currentTarget.classList.toggle('is-on', state.sound);
    e.currentTarget.setAttribute('aria-pressed', String(state.sound));
    if (state.sound) beep(1); // заодно браузер разрешает звук после жеста пользователя
  });
  $('printBtn').addEventListener('click', () => window.print());
  for (const id of ['minimap', 'routeMap']) $(id).addEventListener('click', (e) => mapSeek(e.currentTarget, e));
  $('resetZoom').addEventListener('click', resetZoom);
  $('charts').addEventListener('dblclick', () => { clearTimeout(state.clickTimer); resetZoom(); });
  const toggleShow = () => {
    const th = $('theater');
    if (document.fullscreenElement) document.exitFullscreen();
    else if (th.requestFullscreen) th.requestFullscreen().catch((e) => showError(`Браузер не дал открыть на весь экран: ${e.message}`));
  };
  $('showBtn').addEventListener('click', toggleShow);
  document.addEventListener('fullscreenchange', () => {
    $('showBtn').textContent = document.fullscreenElement ? 'Выйти из показа' : 'На весь экран';
    requestAnimationFrame(update);
  });
  $('toggleCharts').addEventListener('click', (e) => {
    const box = $('charts');
    box.hidden = !box.hidden;
    e.target.textContent = box.hidden ? 'Развернуть' : 'Свернуть';
    e.target.setAttribute('aria-expanded', String(!box.hidden));
    if (!box.hidden) requestAnimationFrame(update);
  });
  // фокус на кнопке после клика мышью не должен перехватывать пробел у плеера
  document.addEventListener('pointerdown', () => { state.viaPointer = true; }, true);
  document.addEventListener('keydown', (e) => {
    if (!state.cur || e.target.closest('textarea, dialog')) return;
    // пробел всегда пуск/пауза, кроме кнопки, на которую перешли с клавиатуры
    if (e.key === 'Tab') state.viaPointer = false;
    const kbBtn = e.target instanceof HTMLButtonElement && !state.viaPointer && e.target.id !== 'play';
    if (e.code === 'Space' && !kbBtn) { e.preventDefault(); setPlaying(!state.playing); }
    if ((e.key === 'f' || e.key === 'F' || e.key === 'а' || e.key === 'А') && !e.ctrlKey && !e.metaKey) { e.preventDefault(); toggleShow(); }
    if (e.key === 'ArrowRight') { e.preventDefault(); state.selEv = -1; seek(state.t + (e.shiftKey ? 10000 : 1000)); }
    if (e.key === 'ArrowLeft') { e.preventDefault(); state.selEv = -1; seek(state.t - (e.shiftKey ? 10000 : 1000)); }
  });
  window.addEventListener('resize', () => requestAnimationFrame(update));
  // карта маршрута и профиль рисуются, только когда на экране: доскроллили — дорисовать
  let scrollRaf = 0;
  window.addEventListener('scroll', () => {
    if (state.playing || scrollRaf) return;
    scrollRaf = requestAnimationFrame(() => { scrollRaf = 0; update(); });
  }, { passive: true, capture: true });
}

if (!('serial' in navigator)) document.querySelectorAll('[data-action="serial"]').forEach((b) => { b.hidden = true; });
bindLoaders();
bindPlayer();
renderShiftList();
requestAnimationFrame(loop);
if (new URLSearchParams(location.search).has('demo')) loadDemo(new URLSearchParams(location.search).get('demo'));
const espParam = new URLSearchParams(location.search).get('esp');
if (espParam) connectEsp(espParam); else { live.autoOpen = true; pollShifts(); pollLive(); }
