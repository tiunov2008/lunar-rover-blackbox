// =====================================================================
//  sim_shift.cpp — генератор демо-смены для веб-панели (web/samples/shift_demo.csv).
//  Симулятор ровера (test/rover_sim.h) едет по лунному маршруту с нарушениями; его «показания
//  датчика» проходят тот же путь, что на плате: калибровка → навигация (nav.cpp) → ФНЧ ускорения
//  и рывок (как process() в src/main.cpp) → BlackBox (штрафы) → Recorder (самописец) → выгрузка.
//  Файл получается точно таким, как команда «d» на настоящем ровере.
//
//   g++ -std=c++17 -O1 -DREC_SAMPLES=4000 -Iinclude -Ilib/blackbox test/sim_shift.cpp \
//       lib/blackbox/blackbox.cpp lib/blackbox/recorder.cpp lib/blackbox/nav.cpp -o sim_shift
//   ./sim_shift web/samples/shift_demo.csv
// =====================================================================
#include <cstdio>
#include <string>
#include "blackbox.h"
#include "nav.h"
#include "recorder.h"
#include "rover_sim.h"

struct FileOut : Out {
  FILE* f;
  explicit FileOut(FILE* file) : f(file) {}
  void str(const char* s) override { fputs(s, f); }
};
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
  SimCalib cal;
  Nav nav;
  nav.reset();
  NullOut quiet;
  BlackBox box;
  box.begin(&quiet);
  box.reset();
  static Recorder rec;   // большой буфер — не на стек
  rec.reset();

  const float accAlpha = 1.0f - expf(-2.0f * 3.14159265f * ACC_LPF_HZ / SAMPLE_HZ);
  const int JW = (int)(JERK_WINDOW_S * SAMPLE_HZ + 0.5f);
  float accHist[16] = {0};
  int accIdx = 0;
  float accF = 0;
  uint32_t t = 0;
  SimOut o;
  bool calDone = false;
  double maxErr = 0;
  while (sim.step(o)) {
    if (o.t <= 1.0) { cal.add(o); continue; }   // «Новая смена»: 1 с калибровки на месте
    if (!calDone) { cal.finish(); calDone = true; }
    float a[3], w[3];
    cal.apply(o, a, w);
    float g0 = cal.g0();
    nav.update(a, w, (float)RoverSim::DT, g0, lift ? NAV_HINT_NONE : (int8_t)o.thr);
    accF += accAlpha * (nav.accFwd() - accF);
    float old = accHist[accIdx];
    accHist[accIdx] = accF;
    accIdx = (accIdx + 1) % JW;
    Sample s;
    s.t_ms = t;
    s.roll = nav.roll();
    s.pitch = nav.pitch();
    s.acc = accF;
    s.jerk = (accF - old) / JERK_WINDOW_S;
    s.ax = a[0] / g0; s.ay = a[1] / g0; s.az = a[2] / g0;
    s.yaw = nav.yaw();
    s.dist_mm = nav.dist() * 1000.0f;
    s.dir = nav.dir();
    s.x = nav.x(); s.y = nav.y(); s.z = nav.z();
    s.v = nav.speed();
    box.update(s);
    rec.add(s);
    double e = std::hypot(nav.x() - o.x, nav.y() - o.y);
    if (e > maxErr) maxErr = e;
    if (argc > 2 && t % (lift ? 250 : 1000) == 0)
      printf("%5.1f v %.2f/%.2f  d %.2f/%.2f  x %.2f/%.2f  y %.2f/%.2f  z %.2f/%.2f  p %.1f/%.1f r %.1f/%.1f thr %d st %d\n",
             t / 1000.0, o.v, nav.speed(), o.dist, nav.dist(), o.x, nav.x(), o.y, nav.y(), o.z, nav.z(), o.pitch,
             nav.pitch(), o.roll, nav.roll(), o.thr, nav.still());
    t +=1000 / SAMPLE_HZ;
  }
  box.endShift(t);
  FILE* f = fopen(path, "wb");
  if (!f) { perror(path); return 1; }
  FileOut fo(f);
  rec.dump(fo, box, t);
  fclose(f);
  printf("%s: %.1f с, %u записей, балл %d (%s), нарушений %d\n", path, t / 1000.0, (unsigned)rec.total(), box.score(),
         box.gradeText(), box.eventCount());
  printf("истина: путь %.2f м, конец (%.2f, %.2f, %.2f); оценка: путь %.2f м, конец (%.2f, %.2f, %.2f); макс. ошибка %.2f м\n",
         o.dist, o.x, o.y, o.z, nav.dist(), nav.x(), nav.y(), nav.z(), maxErr);
  return 0;
}
