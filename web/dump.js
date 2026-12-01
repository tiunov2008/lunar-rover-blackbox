// Разбор выгрузки самописца (формат v1, см. README «Выгрузка самописца»).
// Принимает любой текст: файл из tools/wokwi_dump.py, лог Serial Monitor целиком
// или ответ платы. Берётся последний полный блок DUMP,BEGIN … DUMP,END.

export const CHANNELS = [
  { id: 0, key: 'roll',  name: 'Крен',        event: 'Опасный крен',       unit: '°',   digits: 1 },
  { id: 1, key: 'pitch', name: 'Тангаж',      event: 'Опасный тангаж',     unit: '°',   digits: 1 },
  { id: 2, key: 'acc',   name: 'Разгон',      event: 'Резкий разгон',      unit: 'g',   digits: 2 },
  { id: 3, key: 'brake', name: 'Торможение',  event: 'Резкое торможение',  unit: 'g',   digits: 2 },
  { id: 4, key: 'jerk',  name: 'Рывок',       event: 'Рывок педалью',      unit: 'g/с', digits: 1 },
];

export const GRADES = {
  OTLICHNO: 'Отлично',
  'UDOVL.': 'Удовлетворительно',
  UDOVL: 'Удовлетворительно',
  OTSTRANEN: 'Отстранён от управления',
};

export const SEVERITY = { 2: 'лёгкое', 3: 'критичное' };

export class DumpError extends Error {}

const num = (s) => {
  const v = Number(s);
  return Number.isFinite(v) ? v : NaN;
};

export function parseDump(text) {
  const lines = String(text).replace(/\r/g, '').split('\n').map((l) => l.trim());
  let end = -1;
  for (let i = lines.length - 1; i >= 0; i--) if (lines[i] === 'DUMP,END') { end = i; break; }
  if (end < 0) throw new DumpError('Не найдена строка DUMP,END. Нужна полная выгрузка: команда d после завершения смены.');
  let begin = -1;
  for (let i = end; i >= 0; i--) if (lines[i].startsWith('DUMP,BEGIN')) { begin = i; break; }
  if (begin < 0) throw new DumpError('Не найдена строка DUMP,BEGIN перед DUMP,END.');

  const version = num(lines[begin].split(',')[2] || '1');
  if (version !== 1) throw new DumpError(`Версия формата ${version} не поддерживается, нужна 1.`);

  const shift = {
    version,
    cfg: null,
    th: [],
    hz: 10, nSamples: 0, tFirst: 0, tEnd: 0, ended: false,
    empty: false,
    t: [], roll: [], pitch: [], acc: [], jerk: [], yaw: [], dist: [], dir: [],
    events: [],
    summary: null,
    warnings: [],
  };

  for (let i = begin + 1; i < end; i++) {
    const line = lines[i];
    if (!line) continue;
    const f = line.split(',');
    switch (f[0]) {
      case 'CFG':
        shift.cfg = {
          startScore: num(f[1]), planet: f[2], g: num(f[3]),
          rolloverRoll: num(f[4]), rolloverPitch: num(f[5]),
          excellentMin: num(f[6]), okMin: num(f[7]),
        };
        break;
      case 'TH':
        shift.th[num(f[1])] = { warn: num(f[2]), light: num(f[3]), crit: num(f[4]) };
        break;
      case 'H':
        shift.hz = num(f[1]); shift.nSamples = num(f[2]);
        shift.tFirst = num(f[3]); shift.tEnd = num(f[4]); shift.ended = f[5] === '1';
        break;
      case 'DUMP':
        if (f[1] === 'EMPTY') shift.empty = true;
        break;
      case 'D': {
        const t = num(f[1]);
        if (!Number.isFinite(t)) { shift.warnings.push(`Строка ${i + 1}: не прочитано время`); break; }
        shift.t.push(t); shift.roll.push(num(f[2])); shift.pitch.push(num(f[3]));
        shift.acc.push(num(f[4])); shift.jerk.push(num(f[5]));
        // необязательные поля: курс, ° (+ против часовой сверху) и пройденный путь, мм
        shift.yaw.push(f.length > 6 && f[6] !== '' ? num(f[6]) : NaN);
        shift.dist.push(f.length > 7 && f[7] !== '' ? num(f[7]) : NaN);
        shift.dir.push(f.length > 8 && f[8] !== '' ? num(f[8]) : NaN); // 1 вперёд, -1 назад, 0 стоит
        break;
      }
      case 'E':
        shift.events.push({
          n: num(f[1]), t: num(f[2]), ch: num(f[3]), sev: num(f[4]),
          penalty: num(f[5]), scoreAfter: num(f[6]), dur: num(f[7]), peak: num(f[8]),
          ax: num(f[9]), ay: num(f[10]), az: num(f[11]),
        });
        break;
      case 'S':
        shift.summary = {
          score: num(f[1]), gradeCode: f[2], grade: GRADES[f[2]] || f[2],
          counts: [3, 4, 5, 6, 7].map((k) => num(f[k])),
          overturned: f[8] === '1',
        };
        break;
      default:
        shift.warnings.push(`Строка ${i + 1}: неизвестная метка «${f[0]}»`);
    }
  }

  if (!shift.cfg) throw new DumpError('В выгрузке нет строки CFG с настройками смены.');
  if (shift.th.length < 5) shift.warnings.push('Не все пороги TH на месте.');
  if (shift.empty || shift.t.length === 0) shift.empty = true;
  if (shift.nSamples && shift.t.length !== shift.nSamples) {
    shift.warnings.push(`Заголовок обещает ${shift.nSamples} отсчётов, пришло ${shift.t.length}.`);
  }
  if (!shift.tEnd && shift.t.length) shift.tEnd = shift.t[shift.t.length - 1];
  shift.tStart = shift.t.length ? shift.t[0] : shift.tFirst;
  shift.events.sort((a, b) => a.t - b.t);

  // Балл по времени: в отсчёты он не пишется, восстанавливаем по «балл после» из E.
  // Штраф копится, пока идёт эпизод, поэтому ступенька ставится на конец эпизода.
  const steps = [{ t: shift.tStart, score: shift.cfg.startScore }];
  // Балл за смену только убывает. Если эпизоды разных каналов перекрываются, «балл после»
  // раньше закончившегося эпизода может быть старше штрафа соседнего канала: берём минимум,
  // чтобы ступенька не прыгала вверх.
  let cur = shift.cfg.startScore;
  for (const e of [...shift.events].sort((a, b) => (a.t + a.dur) - (b.t + b.dur))) {
    if (Number.isFinite(e.scoreAfter)) cur = Math.min(cur, e.scoreAfter);
    steps.push({ t: e.t + e.dur, score: cur });
  }
  // При опрокидывании отдельной строки E нет: балл 0 только в S. Ставим ступеньку на последний отсчёт.
  if (shift.summary?.overturned) {
    const tLast = shift.t.length ? shift.t[shift.t.length - 1] : shift.tEnd;
    shift.overturnAt = tLast;
    steps.push({ t: tLast, score: 0 });
  }
  shift.scoreSteps = steps;
  shift.raw = lines.slice(begin, end + 1).join('\r\n') + '\r\n';
  return shift;
}

export function scoreAt(shift, t) {
  let s = shift.scoreSteps[0].score;
  for (const st of shift.scoreSteps) { if (st.t <= t) s = st.score; else break; }
  return s;
}

// индекс последнего отсчёта с временем <= t
export function indexAt(shift, t) {
  const a = shift.t;
  let lo = 0, hi = a.length - 1;
  if (hi < 0) return -1;
  if (t <= a[0]) return 0;
  if (t >= a[hi]) return hi;
  while (hi - lo > 1) {
    const mid = (lo + hi) >> 1;
    if (a[mid] <= t) lo = mid; else hi = mid;
  }
  return lo;
}

// значение канала в момент t с линейной интерполяцией
export function valueAt(shift, key, t) {
  const i = indexAt(shift, t);
  if (i < 0) return NaN;
  const a = shift.t, v = shift[key];
  if (i >= a.length - 1 || a[i + 1] === a[i]) return v[i];
  const k = Math.min(1, Math.max(0, (t - a[i]) / (a[i + 1] - a[i])));
  return v[i] + (v[i + 1] - v[i]) * k;
}

export function fmtTime(ms, tenths = false) {
  const neg = ms < 0; ms = Math.abs(ms);
  const m = Math.floor(ms / 60000);
  const s = Math.floor((ms % 60000) / 1000);
  let out = `${String(m).padStart(2, '0')}:${String(s).padStart(2, '0')}`;
  if (tenths) out += ',' + Math.floor((ms % 1000) / 100);
  return (neg ? '−' : '') + out;
}

export function fmtNum(v, digits = 1) {
  if (!Number.isFinite(v)) return '—';
  let out = v.toFixed(digits);
  if (/^-0(\.0+)?$/.test(out)) out = out.slice(1);
  return out.replace('.', ',').replace('-', '−');
}

// Траектория для 3D: курс из yaw, путь из dist (одометрия). Если пути нет, скорость
// оценивается интегралом продольного ускорения с утечкой: это картинка, а не измерение.
const TRACK_TAU_S = 10;   // за сколько секунд оценка скорости «забывается»
const TRACK_VMAX = 1.5;   // м/с, потолок оценки

export function buildTrack(shift) {
  const n = shift.t.length;
  const hasYaw = shift.yaw.some(Number.isFinite);
  const hasDist = shift.dist.some((v) => Number.isFinite(v) && v !== 0);
  const hasDir = shift.dir.some(Number.isFinite);
  const x = new Float64Array(n), z = new Float64Array(n), h = new Float64Array(n);
  const v = new Float64Array(n), s = new Float64Array(n), w = new Float64Array(n);
  // acc в долях g, который датчик намерил при калибровке, то есть земного: ровер катают на Земле
  const gms = 9.81;
  let vel = 0, px = 0, pz = 0, path = 0, odo = 0, hd = 0;
  for (let i = 0; i < n; i++) {
    const dt = i ? Math.max(0, (shift.t[i] - shift.t[i - 1]) / 1000) : 0;
    if (hasYaw && Number.isFinite(shift.yaw[i])) hd = shift.yaw[i];
    let ds;
    if (hasDist) {
      const d0 = i ? shift.dist[i - 1] : shift.dist[0];
      // dist со знаком: если убывает, ровер едет назад
      ds = Number.isFinite(shift.dist[i]) && Number.isFinite(d0) ? (shift.dist[i] - d0) / 1000 : 0;
      vel = dt ? ds / dt : 0;
    } else {
      const a = Number.isFinite(shift.acc[i]) ? shift.acc[i] * gms : 0;
      if (hasDir) {
        // направление от платы: модуль скорости копим по ускорению вдоль хода, знак берём из dir,
        // поэтому торможение не уводит скорость в минус, а при dir=0 ровер стоит
        const dir = Math.sign(shift.dir[i] || 0);
        if (!dir) vel = 0;
        else {
          const prev = Math.sign(vel) === dir ? Math.abs(vel) : 0; // сменилось направление: разгон с нуля
          const mag = Math.min(TRACK_VMAX, Math.max(0, (prev + dir * a * dt) * Math.exp(-dt / TRACK_TAU_S)));
          vel = dir * mag;
        }
      } else {
        vel = Math.min(TRACK_VMAX, Math.max(0, (vel + a * dt) * Math.exp(-dt / TRACK_TAU_S)));
      }
      ds = vel * dt;
    }
    const r = (hd * Math.PI) / 180;
    px += Math.sin(r) * ds; pz += Math.cos(r) * ds; path += Math.abs(ds); odo += ds;
    x[i] = px; z[i] = pz; h[i] = hd; v[i] = vel; s[i] = path; w[i] = odo;
  }
  if (hasDist) {
    // путь идёт ступеньками по 1 см, поэтому скорость считаем по окну ±0,5 с
    const t = shift.t;
    let lo = 0, hi = 0;
    for (let i = 0; i < n; i++) {
      while (t[i] - t[lo] > 500) lo++;
      while (hi < n - 1 && t[hi + 1] - t[i] <= 500) hi++;
      const span = (t[hi] - t[lo]) / 1000;
      v[i] = span > 0 ? (w[hi] - w[lo]) / span : 0; // со знаком: назад меньше нуля
    }
  }
  return { x, z, h, v, s, w, hasYaw, hasDist, hasDir, total: path };
}

// положение на траектории в момент t с интерполяцией
export function trackAt(shift, track, t) {
  const i = indexAt(shift, t);
  if (i < 0) return { x: 0, z: 0, h: 0, v: 0, s: 0, w: 0 };
  const j = Math.min(i + 1, shift.t.length - 1);
  const span = shift.t[j] - shift.t[i];
  const k = span > 0 ? Math.min(1, Math.max(0, (t - shift.t[i]) / span)) : 0;
  const L = (a) => a[i] + (a[j] - a[i]) * k;
  return { x: L(track.x), z: L(track.z), h: L(track.h), v: L(track.v), s: L(track.s), w: L(track.w), i };
}
