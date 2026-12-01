// =====================================================================
//  sim_shift.cpp — генератор демо-смены для веб-панели (web/samples/shift_demo.csv).
//  Симулятор ровера (test/rover_sim.h) едет по лунному маршруту с нарушениями; его «показания
//  датчика» проходят тот же путь, что на плате: регистры MPU6050 → калибровка → Pipeline
//  (навигация, ФНЧ ускорения, рывок) → BlackBox (штрафы) — и одновременно пишутся в сырую запись.
//  Выгрузка — пересчёт этой сырой записи (tools/replay/replay_core.h), то есть ровно то, что получит
//  ноутбук после команды «d» на настоящем ровере. Заодно проверка: пересчёт обязан совпасть
//  с расчётом «на ходу» байт в байт, иначе программа падает.
//
//   g++ -std=c++17 -O1 -ffp-contract=off -DREC_SAMPLES=4000 -Iinclude -Ilib/blackbox test/sim_shift.cpp
//       lib/blackbox/blackbox.cpp lib/blackbox/recorder.cpp lib/blackbox/nav.cpp
//       lib/blackbox/pipeline.cpp lib/blackbox/rawlog.cpp -o sim_shift
//   ./sim_shift web/samples/shift_demo.csv [lift] [-v] [--raw smena.raw]
// =====================================================================
#include <cstdio>
#include <string>
#include <cstring>
#include "blackbox.h"
#include "nav.h"
#include "recorder.h"
#include "rover_sim.h"
#include "../tools/replay/replay_core.h"

struct NullOut : Out {
  void str(const char*) override {}
};

int main(int argc, char** argv) {
  const char* path = argc > 1 ? argv[1] : "shift_demo.csv";
  // Маршрут: {длительность с, скорость м/с, ускорение м/с², курс °/с (+ влево), тангаж °, крен °, скорость наклона °/с}
  // Луна: g = 1.62 м/с², порог «резкого разгона» 0.3 g = 0.49 м/с²
  std::vector<SimSeg> route = {
    {3.0f, 0, 1, 0, 0, 0, 5},             // калибровка (1 с) и стоянка
    {3.0f, 0.40f, 0.15f, 0, 0, 0, 5},     // плавный разгон
    {6.0f, 0.40f, 0.15f, 0, 0, 0, 5},     // прямо
    {0.6f, 0.75f, 0.60f, 0, 0, 0, 5},     // РЕЗКИЙ РАЗГОН (0.37 g)
    {4.0f, 0.75f, 0.60f, 0, 0, 0, 5},
    {3.0f, 0.40f, 0.15f, 0, 0, 0, 5},     // плавно сбросили
    {6.0f, 0.40f, 0.15f, 15, 0, 0, 5},    // поворот налево на 90°
    {5.0f, 0.35f, 0.15f, 0, 14, 0, 4},    // подъём на холм 14° (предупреждение)
    {3.0f, 0.35f, 0.15f, 0, 22, 0, 4},    // круче — 22°: «Опасный тангаж», лёгкое
    {3.0f, 0.35f, 0.15f, 0, 0, 0, 6},     // вершина
    {4.0f, 0.35f, 0.15f, 0, -10, 0, 5},   // спуск
    {2.0f, 0.35f, 0.15f, 0, 0, 0, 5},
    {5.0f, 0.35f, 0.15f, -12, 0, 0, 5},   // поворот направо на 60°
    {4.0f, 0.30f, 0.15f, 0, 0, 20, 6},    // косогор: крен 20° (лёгкое)
    {1.2f, 0.30f, 0.15f, 0, 0, 30, 10},   // крен 30° — КРИТИЧЕСКОЕ
    {3.0f, 0.30f, 0.15f, 0, 0, 0, 8},     // выровнялись
    {1.0f, 0.00f, 0.60f, 0, 0, 0, 5},     // РЕЗКОЕ ТОРМОЖЕНИЕ (0.37 g)
    {3.0f, 0, 1, 0, 0, 0, 5},             // стоим
    {4.0f, -0.25f, 0.15f, 0, 0, 0, 5},    // задний ход
    {2.0f, 0, 0.20f, 0, 0, 0, 5},
    {2.0f, 0, 1, 0, 0, 0, 5},
    {6.0f, 0, 1, 25, 0, 0, 5},            // разворот на месте на 150°
    {2.0f, 0, 1, 0, 0, 0, 5},
    {0.8f, 0.55f, 0.75f, 0, 0, 0, 5},     // РЫВОК с места (0.46 g — резкий разгон и рывок)
    {4.0f, 0.55f, 0.20f, 0, 0, 0, 5},     // обратно к базе
    {0.3f, 0.75f, 0.60f, 0, 0, 0, 5},     // РЫВОК: газ «дёрнули» туда-обратно
    {0.3f, 0.55f, 0.60f, 0, 0, 0, 5},
    {4.4f, 0.55f, 0.20f, 0, 0, 0, 5},
    {6.0f, 0.45f, 0.20f, 8, 3, 0, 3},     // плавная дуга
    {3.0f, 0.00f, 0.20f, 0, 0, 0, 3},     // плавная остановка
    {4.0f, 0, 1, 0, 0, 0, 5},             // стоим — конец смены
  };
  // ./sim_shift файл.csv lift — проверка на столе (Земля): ровер подняли рукой на 0.5 м, подержали,
  // опустили, проехал 1 м, подняли на 0.3 м и поставили. Модель на странице должна подняться и вернуться
  bool lift = argc > 2 && std::string(argv[2]) == "lift";
  // ./sim_shift файл.csv [lift] --raw smena.raw — ещё и сырая запись с журналом платы (smena.raw.journal.csv)
  const char* rawOut = nullptr;
  bool verbose = false;   // -v — сравнение с истиной по ходу
  for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "-v")) verbose = true;
  for (int i = 1; i + 1 < argc; i++) if (!strcmp(argv[i], "--raw")) rawOut = argv[i + 1];
  if (lift) route = {
    {3.0f, 0, 1, 0, 0, 0, 5},
    {1.25f, 0, 0.8f, 0, 0, 0, 5, 0.4f},   // подняли
    {3.0f, 0, 0.8f, 0, 0, 0, 5, 0},       // держат
    {1.25f, 0, 0.8f, 0, 0, 0, 5, -0.4f},  // опускают
    {2.0f, 0, 1, 0, 0, 0, 5},
    {4.0f, 0.3f, 0.3f, 0, 0, 0, 5},       // поехал
    {1.5f, 0, 0.4f, 0, 0, 0, 5},
    {2.0f, 0, 1, 0, 0, 0, 5},
    {1.0f, 0, 0.6f, 0, 0, 0, 5, 0.3f},    // приподняли ещё раз
    {2.0f, 0, 0.6f, 0, 0, 0, 5, 0},
    {1.0f, 0, 0.6f, 0, 0, 0, 5, -0.3f},
    {3.0f, 0, 1, 0, 0, 0, 5},
  };
  RoverSim sim(route, 2026);
  sim.setGravity(lift ? 9.80665 : 1.62);
  // Как на плате: датчик отдаёт целые регистры (±4 g = 8192, ±500 °/с = 65.5 на единицу)
  auto q16 = [](double v) { return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : std::lround(v)); };
  SimCalib cal;
  RawShift rs;
  NullOut quiet;
  static Pipeline pipe;    // «плата»: считает на ходу, как loop() в src/main.cpp
  static BlackBox box;
  static Recorder rec;     // только для сравнения с пересчётом
  uint32_t t = 0;
  SimOut o;
  bool calDone = false, first = true;
  double maxErr = 0;
  while (sim.step(o)) {
    int16_t raw[6];
    for (int i = 0; i < 3; i++) { raw[i] = q16(o.a[i] * MPU_ACC_LSB); raw[3 + i] = q16(o.w[i] * MPU_GYRO_LSB); }
    SimOut oq = o;           // калибровка — тоже по регистрам
    for (int i = 0; i < 3; i++) { oq.a[i] = raw[i] / MPU_ACC_LSB; oq.w[i] = raw[3 + i] / MPU_GYRO_LSB; }
    if (o.t <= 1.0) { cal.add(oq); continue; }   // «Новая смена»: 1 с калибровки на месте
    if (!calDone) {
      cal.finish();
      calDone = true;
      memcpy(rs.h.magic, RAW_MAGIC, 4);
      rs.h.version = 1; rs.h.hz = SAMPLE_HZ; rs.h.gLocal = cal.g0();
      for (int i = 0; i < 9; i++) rs.h.R[i] = cal.R[i / 3][i % 3];
      for (int i = 0; i < 3; i++) rs.h.gyroBias[i] = cal.bias(i);
      pipe.cal.gLocal = rs.h.gLocal;
      memcpy(pipe.cal.R, cal.R, sizeof cal.R);
      for (int i = 0; i < 3; i++) pipe.cal.gyroBias[i] = rs.h.gyroBias[i];
      pipe.reset();
      box.begin(&quiet);
      box.reset();
      rec.reset();
    }
    RawRec rr;
    memcpy(rr.raw, raw, sizeof raw);
    rr.dms = first ? 0 : 1000 / SAMPLE_HZ;
    rr.hint = lift ? NAV_HINT_NONE : (int8_t)o.thr;
    rr.flags = 0;
    rs.recs.push_back(rr);
    Sample s;
    s.t_ms = t;
    pipe.step(raw, 1.0f / SAMPLE_HZ, rr.hint, s);
    box.update(s);
    rec.add(s);
    const Nav& nav = pipe.nav;
    double e = std::hypot(nav.x() - o.x, nav.y() - o.y);
    if (e > maxErr) maxErr = e;
    if (verbose && t % (lift ? 250 : 1000) == 0)
      printf("%5.1f v %.2f/%.2f  d %.2f/%.2f  x %.2f/%.2f  y %.2f/%.2f  z %.2f/%.2f  p %.1f/%.1f r %.1f/%.1f thr %d st %d\n",
             t / 1000.0, o.v, nav.speed(), o.dist, nav.dist(), o.x, nav.x(), o.y, nav.y(), o.z, nav.z(), o.pitch,
             nav.pitch(), o.roll, nav.roll(), o.thr, nav.still());
    first = false;
    t += 1000 / SAMPLE_HZ;
  }
  t -= 1000 / SAMPLE_HZ;   // время последнего отсчёта
  box.endShift(t);
  rs.ended = true;
  rs.endT = t;

  // «Плата» — журнал (что пищало) и выгрузка самописцем на ходу; «ноутбук» — пересчёт из сырой записи
  StrOut journal, online;
  rawPrintMeta(journal, box, t);
  rec.dump(online, box, t);
  std::string w1, w2;
  std::string replayed = rawToDump(rs, "", w1);
  std::string merged = rawToDump(rs, journal.s, w2);
  if (replayed != online.s || merged != online.s || !w2.empty()) {
    fprintf(stderr, "ОШИБКА: пересчёт из сырой записи не совпал с расчётом на ходу\n%s%s", w1.c_str(), w2.c_str());
    return 1;
  }
  FILE* f = fopen(path, "wb");
  if (!f) { perror(path); return 1; }
  fwrite(replayed.data(), 1, replayed.size(), f);
  fclose(f);
  if (rawOut) {   // сырая запись и журнал — как их отдаёт плата (для проверки tools/replay)
    FILE* r = fopen(rawOut, "wb");
    if (!r) { perror(rawOut); return 1; }
    fwrite(&rs.h, sizeof rs.h, 1, r);
    fwrite(rs.recs.data(), sizeof(RawRec), rs.recs.size(), r);
    RawRec e{};
    e.dms = RAW_END;
    e.raw[0] = (int16_t)(t & 0xFFFF);
    e.raw[1] = (int16_t)(t >> 16);
    fwrite(&e, sizeof e, 1, r);
    fclose(r);
    std::string jp = std::string(rawOut) + ".journal.csv";
    FILE* j = fopen(jp.c_str(), "wb");
    if (j) { fwrite(journal.s.data(), 1, journal.s.size(), j); fclose(j); }
  }
  const Nav& nav = pipe.nav;
  printf("%s: %.1f с, %u записей, балл %d (%s), нарушений %d; пересчёт из сырой записи (%u отсчётов) совпал\n", path,
         t / 1000.0, (unsigned)rec.total(), box.score(), box.gradeText(), box.eventCount(), (unsigned)rs.recs.size());
  printf("истина: путь %.2f м, конец (%.2f, %.2f, %.2f); оценка: путь %.2f м, конец (%.2f, %.2f, %.2f); макс. ошибка %.2f м\n",
         o.dist, o.x, o.y, o.z, nav.dist(), nav.x(), nav.y(), nav.z(), maxErr);
  return 0;
}
