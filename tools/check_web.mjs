// Проверка страницы web/ без браузера (CI, workflow web.yml):
//   node tools/check_web.mjs
// 1) синтаксис всех своих .js-модулей; 2) все локальные файлы из index.html на месте;
// 3) демо-смена web/samples/shift_demo.csv разбирается dump.js и по ней строится трек.
import { readFileSync, existsSync, readdirSync } from 'node:fs';
import { execFileSync } from 'node:child_process';
import { join, dirname } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const WEB = join(dirname(fileURLToPath(import.meta.url)), '..', 'web');
let bad = 0;
const fail = (msg) => { console.error('ОШИБКА: ' + msg); bad++; };

// 1. синтаксис (vendor/ — чужие сжатые библиотеки, их не проверяем)
for (const f of readdirSync(WEB).filter((n) => n.endsWith('.js'))) {
  try {
    execFileSync(process.execPath, ['--input-type=module', '--check'], { input: readFileSync(join(WEB, f)) });
    console.log('синтаксис ok: ' + f);
  } catch (e) { fail(`синтаксис ${f}: ${e.stderr || e.message}`); }
}

// 2. ссылки index.html на локальные файлы (src/href и importmap)
const html = readFileSync(join(WEB, 'index.html'), 'utf8');
const refs = new Set();
for (const m of html.matchAll(/\b(?:src|href)="([^"#?]+)"/g)) refs.add(m[1]);
const im = html.match(/<script type="importmap">([\s\S]*?)<\/script>/);
if (im) for (const v of Object.values(JSON.parse(im[1]).imports || {})) refs.add(v);
for (const r of refs) {
  if (/^(https?:|data:|mailto:)/.test(r)) continue;
  if (!existsSync(join(WEB, r))) fail('index.html ссылается на отсутствующий файл ' + r);
}
console.log(`ссылок index.html проверено: ${refs.size}`);

// 3. демо-смена разбирается
const dump = await import(pathToFileURL(join(WEB, 'dump.js')).href);
try {
  const shift = dump.parseDump(readFileSync(join(WEB, 'samples', 'shift_demo.csv'), 'utf8'));
  const track = dump.buildTrack(shift);
  if (!shift.t || shift.t.length < 10) fail('в демо-смене меньше 10 отсчётов');
  if (!track) fail('по демо-смене не строится трек');
  console.log(`демо-смена ok: ${shift.t.length} отсчётов, ${shift.events.length} нарушений`);
} catch (e) { fail('демо-смена не разбирается: ' + e.message); }

if (bad) { console.error(`Ошибок: ${bad}`); process.exit(1); }
console.log('web/ в порядке');
