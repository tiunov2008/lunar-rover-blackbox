// Разбор смены ровера: загрузка выгрузки, 3D-вид, плеер, графики, таблица.
import * as THREE from 'three';
import { OrbitControls } from './vendor/OrbitControls.js';
import { GLTFLoader } from './vendor/GLTFLoader.js';
import { CHANNELS, SEVERITY, DumpError, parseDump, scoreAt, indexAt, valueAt, fmtTime, fmtNum, buildTrack, trackAt } from './dump.js';

const $ = (id) => document.getElementById(id);
const C = {
  ink: '#eff0f1', ink2: '#c9cbce', muted: '#9c9ea3', line: '#2c2e32', surface: '#222427',
  bg: '#18191b', accent: '#ff4a1f',
};

const state = {
  shifts: [], cur: null, t: 0, playing: false, speed: 1, lastFrame: 0,
  charts: [], hoverIdx: -1, zoomedAt: 0, csvUrl: null,
};

/* ---------- загрузка ---------- */

function shiftName(fileName, n) {
  const sm = /smena_0*(\d+)/i.exec(fileName || ''); // у ESP32 нет часов: смены по номерам
  if (sm) return `№ ${sm[1]}`;
  const m = /(\d{4})(\d{2})(\d{2})_(\d{2})(\d{2})(\d{2})/.exec(fileName || '');
  if (m) return `${m[3]}.${m[2]} ${m[4]}:${m[5]}`;
  return fileName ? fileName.replace(/\.(csv|txt)$/i, '') : `вставка ${n}`;
}

function addShift(text, fileName) {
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

async function loadDemo() {
  try {
    const r = await fetch('samples/shift_demo.csv');
    if (!r.ok) throw new Error(`HTTP ${r.status}`);
    addShift(await r.text(), 'демо');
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
  if (!remote.base) { el.hidden = true; $('espCmds').hidden = true; return; }
  el.hidden = false;
  const host = remote.base.replace(/^https?:\/\//, '').replace(/\/$/, '');
  el.textContent = remote.ok ? `ESP32 ${host}: на связи` : remote.first ? `ESP32 ${host}: подключаюсь…` : `ESP32 ${host}: нет связи`;
  el.classList.toggle('is-bad', !remote.ok);
  $('espCmds').hidden = !remote.ok;
}

async function espCmd(c) {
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
    if (auto && state.cur?.live) return; // пока качали, открылась живая смена: она важнее
    addShift(await r.text(), id);
  } catch (e) {
    showError(`Смена ${id} не загрузилась: ${e.message}`);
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
  rover.setTrack(shift.track);
  const now = performance.now();
  if (now - live.chartsAt > 3000 || live.ended) { live.chartsAt = now; renderCharts(shift); }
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
  if (shift.empty) warns.unshift('В выгрузке нет отсчётов: смена не записывалась.');
  if (s?.overturned) warns.unshift('По итогам смены ровер опрокинулся.');
  $('warnings').hidden = !warns.length;
  $('warnings').textContent = warns.join(' ');

  renderSide(shift);
  renderTable(shift);
  renderTrack(shift);
  renderCharts(shift);
  rover.setThresholds(shift);
  shift.track = shift.track || buildTrack(shift);
  rover.setTrack(shift.track);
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
  if (shift.empty) {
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
  }
  html += row('Балл', scoreAt(shift, t));
  const ev = shift.events.find((e) => t >= e.t && t <= e.t + e.dur);
  if (ev) html += `<div class="row"><span class="bad">${evName(ev)}</span><span class="v bad">−${ev.penalty}</span></div>`;
  return html + '</div>';
}

function renderCharts(shift) {
  state.charts.forEach((c) => c.chart.destroy());
  state.charts = [];
  $('resetZoom').hidden = true;
  document.querySelectorAll('.chart__now').forEach((n) => n.remove());
  if (shift.empty) return;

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
  $('boxYaw').hidden = !tr.hasYaw;
  if (tr.hasYaw) $('lblYaw').textContent = `итог ${fmtNum(tr.h[tr.h.length - 1], 0)}°`;
  $('lblScore').textContent = `итог ${shift.summary ? shift.summary.score : scoreAt(shift, shift.tEnd)}`;

  for (const [id, h, extra] of defs) {
    const el = $(id);
    el.innerHTML = '';
    const ch = new ApexCharts(el, base(id, h, extra));
    ch.render();
    const now = document.createElement('div');
    now.className = 'chart__now';
    el.appendChild(now);
    state.charts.push({ chart: ch, el, now });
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

const rover = (() => {
  const host = $('three');
  const renderer = new THREE.WebGLRenderer({ antialias: true, alpha: true });
  renderer.setPixelRatio(Math.min(2, window.devicePixelRatio));
  host.appendChild(renderer.domElement);
  const scene = new THREE.Scene();
  const camera = new THREE.PerspectiveCamera(32, 1, 0.1, 100);
  const controls = new OrbitControls(camera, renderer.domElement);
  controls.enableDamping = true;
  controls.enablePan = false;
  controls.minDistance = 3;
  controls.maxDistance = 90;
  controls.target.set(0, 0.6, 0);

  scene.add(new THREE.HemisphereLight(0xffffff, 0x303236, 1.6));
  const sun = new THREE.DirectionalLight(0xffffff, 2.2);
  sun.position.set(3, 6, 4);
  scene.add(sun);

  // грунт: тёмная плоскость с сеткой, едет за ровером; туман прячет край
  scene.fog = new THREE.Fog(0x222427, 16, 46);
  const ground = new THREE.Mesh(new THREE.PlaneGeometry(200, 200), new THREE.MeshBasicMaterial({ color: 0x222427 }));
  ground.rotation.x = -Math.PI / 2;
  scene.add(ground);
  const grid = new THREE.GridHelper(80, 80, 0x34373b, 0x34373b);
  grid.position.y = 0.002;
  scene.add(grid);

  // след ровера: вся траектория смены, видна пройденная часть
  const trailGeo = new THREE.BufferGeometry();
  const trail = new THREE.Line(trailGeo, new THREE.LineBasicMaterial({ color: 0x9c9ea3 }));
  trail.position.y = 0.01;
  trail.frustumCulled = false;
  scene.add(trail);

  // rig: положение и курс ровера на грунте; внутри наклоны и лучи порогов
  const rig = new THREE.Group();
  scene.add(rig);

  // размеры из config.h: колея 120 мм, база 150 мм; у заготовки 1 ед. = 100 мм
  const track = 1.2, base = 1.5;
  let unitsPerM = 10;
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
      if (modelWheels.length) wheels = modelWheels;
      rebuildTrail();
      if (lastMotion) setMotion(lastMotion);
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

  let curTrack = null, lastMotion = null;
  function setTrack(tr) { curTrack = tr; rebuildTrail(); }
  function rebuildTrail() {
    if (!curTrack) return;
    const n = curTrack.x.length;
    const pos = new Float32Array(n * 3);
    for (let i = 0; i < n; i++) {
      pos[i * 3] = curTrack.x[i] * unitsPerM;
      pos[i * 3 + 2] = curTrack.z[i] * unitsPerM;
    }
    trailGeo.setAttribute('position', new THREE.BufferAttribute(pos, 3));
    trailGeo.setDrawRange(0, 0);
  }

  // виды: смещение камеры от ровера; спереди и сбоку крутятся вместе с курсом, сверху и свободно нет
  const views = {
    back: { off: [0, 1.6, -7.2], follow: true }, // по умолчанию смотрим роверу в спину
    side: { off: [7.2, 1.5, 0], follow: true },
    top: { off: [0, 28, 0.01], follow: false },
    free: { off: [4.6, 3.2, 5.2], follow: false },
  };
  let view = 'back';
  const tmp = new THREE.Vector3();
  function setView(v) {
    view = v;
    const target = rig.position.clone().add(new THREE.Vector3(0, 0.6, 0));
    const o = new THREE.Vector3(...views[v].off);
    if (views[v].follow) o.applyAxisAngle(new THREE.Vector3(0, 1, 0), rig.rotation.y);
    camera.position.copy(target).add(o);
    controls.target.copy(target);
    controls.enableRotate = v === 'free';
    controls.enableZoom = true;
    scene.fog.far = v === 'top' ? 160 : 46; // сверху виден весь след
    fan.visible = needle.visible = v === 'back'; // лучи порогов крена читаются только сзади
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

  // положение на траектории: x, z в метрах, h курс в градусах, s пройденный путь в метрах
  function setMotion(mo) {
    lastMotion = mo;
    rig.position.set(mo.x * unitsPerM, 0, mo.z * unitsPerM);
    rig.rotation.y = THREE.MathUtils.degToRad(mo.h);
    for (const w of wheels) w.obj.rotation[w.axis] = (w.sign * (mo.w ?? mo.s)) / w.r; // w со знаком: назад колёса крутятся обратно
    // сетка и грунт перескакивают на целую клетку, поэтому выглядят бесконечными
    grid.position.set(Math.round(rig.position.x), 0.002, Math.round(rig.position.z));
    ground.position.set(rig.position.x, 0, rig.position.z);
    if (Number.isFinite(mo.i)) trailGeo.setDrawRange(0, mo.i + 1);
  }

  function frame() {
    const target = tmp.copy(rig.position).add(new THREE.Vector3(0, 0.6, 0));
    const vw = views[view];
    if (vw.follow) {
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
  return { setThresholds, setTrack, setView, setPose, setMotion, frame };
})();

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
  el.classList.toggle('is-crit', !!t && Math.abs(v) >= t.crit);
  el.classList.toggle('is-light', !!t && Math.abs(v) >= t.light && Math.abs(v) < t.crit);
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
  rover.setMotion(mo);
  $('rMove').textContent = mo.v < -0.005
    ? `назад ${fmtNum(-mo.v, 2)} м/с, ${fmtNum(mo.s, 1)} м`
    : `${fmtNum(mo.v, 2)} м/с, ${fmtNum(mo.s, 1)} м`;

  $('overturned').hidden = !(Math.abs(roll) >= shift.cfg.rolloverRoll || Math.abs(pitch) >= shift.cfg.rolloverPitch);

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
}

if (!('serial' in navigator)) document.querySelectorAll('[data-action="serial"]').forEach((b) => { b.hidden = true; });
bindLoaders();
bindPlayer();
renderShiftList();
requestAnimationFrame(loop);
if (new URLSearchParams(location.search).has('demo')) loadDemo();
const espParam = new URLSearchParams(location.search).get('esp');
if (espParam) connectEsp(espParam); else { live.autoOpen = true; pollShifts(); pollLive(); }
