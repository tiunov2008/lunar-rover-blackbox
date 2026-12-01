// Проверка штрафной логики на ПК (без платы):
//   g++ -std=c++17 -Iinclude -Ilib/blackbox test/host_test.cpp lib/blackbox/blackbox.cpp lib/blackbox/recorder.cpp -o /tmp/bbtest && /tmp/bbtest
#include <cstdio>
#include <cstring>
#include <string>
#include "blackbox.h"
#include "recorder.h"

struct StdOut : Out {
  std::string buf;
  bool echo = true;
  void str(const char* s) override { buf += s; if (echo) fputs(s, stdout); }
} out;

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

// прогон: держим значения dur_ms с шагом 20 мс
static uint32_t T = 0;
static void run(BlackBox& b, float roll, float pitch, float acc, float jerk, uint32_t dur) {
  for (uint32_t t = 0; t < dur; t += 20) {
    Sample s{T, roll, pitch, acc, jerk};
    b.update(s);
    T += 20;
  }
}

int main() {
  BlackBox b;
  b.begin(&out);

  // 1. Спокойная езда — без штрафов
  T = 0;
  run(b, 5, 3, 0.1f, 0.5f, 3000);
  CHECK(b.score() == 100);
  CHECK(b.alert() == LV_OK);

  // 2. Предупреждение по крену — не штраф
  run(b, 14, 0, 0, 0, 1000);
  CHECK(b.alert() == LV_WARN);
  CHECK(b.score() == 100);

  // 3. Лёгкий крен 20° на 2.5 с: −2 и −1 за каждую полную секунду (2) = −4
  run(b, 20, 0, 0, 0, 2500);
  CHECK(b.score() == 96);
  CHECK(b.alert() == LV_LIGHT);
  // гистерезис: 16° (> 0.85·18) — эпизод ещё идёт
  run(b, 16, 0, 0, 0, 200);
  CHECK(b.eventCount() == 1);
  run(b, 0, 0, 0, 0, 200);   // эпизод закончился
  CHECK(b.alert() == LV_OK);
  CHECK(b.event(0).ch == CH_ROLL && b.event(0).sev == LV_LIGHT);
  CHECK(b.event(0).penalty == 4);

  // 4. Резкое торможение 0.35 g, коротко: −3
  run(b, 0, 0, -0.35f, 0, 200);
  run(b, 0, 0, 0, 0, 200);
  CHECK(b.score() == 93);
  CHECK(b.event(1).ch == CH_BRAKE);

  // 5. Торможение лёгкое → критическое в одном эпизоде: −3, затем −7 (итого 10)
  run(b, 0, 0, -0.35f, 0, 100);
  run(b, 0, 0, -0.6f, 0, 100);
  run(b, 0, 0, 0, 0, 200);
  CHECK(b.score() == 83);
  CHECK(b.event(2).sev == LV_CRIT && b.event(2).penalty == 10);

  // 6. Рывок 9 g/с: −5 (сразу критический)
  run(b, 0, 0, 0, 9, 60);
  run(b, 0, 0, 0, 0, 100);
  CHECK(b.score() == 78);

  // 7. Критический крен 30° на 1.5 с: −15, −3 за 1 с = −18
  run(b, 30, 0, 0, 0, 1500);
  run(b, 0, 0, 0, 0, 100);
  CHECK(b.score() == 60);
  CHECK(std::string(b.gradeText()) == "УДОВЛЕТВОРИТЕЛЬНО");

  // 8. Отчёт
  out.buf.clear();
  b.endShift(T);
  CHECK(b.ended());
  CHECK(out.buf.find("ИТОГ СМЕНЫ") != std::string::npos);
  CHECK(out.buf.find("Опасный крен") != std::string::npos);
  CHECK(out.buf.find("Резкое торможение       ×2") == std::string::npos);  // формат выравнивания не ломается
  // после завершения данные не принимаются
  run(b, 40, 0, 0, 0, 500);
  CHECK(b.score() == 60);

  // 9. Новая смена + опрокидывание
  b.reset();
  T = 0;
  run(b, 62, 0, 0, 0, 100);
  CHECK(b.overturned());
  CHECK(b.score() == 0);
  CHECK(std::string(b.gradeAscii()) == "OTSTRANEN");
  b.endShift(T);

  // 10. Отличная смена
  b.reset();
  T = 0;
  run(b, 19, 0, 0, 0, 500);   // −2
  run(b, 0, 0, 0, 0, 200);
  CHECK(b.score() == 98);
  CHECK(std::string(b.gradeText()) == "ОТЛИЧНО");

  // 11. Переполнение журнала: сводка всё равно учитывает всё
  b.reset();
  out.echo = false;
  T = 0;
  for (int i = 0; i < 60; i++) { run(b, 0, 0, 0.35f, 0, 40); run(b, 0, 0, 0, 0, 40); }
  CHECK(b.eventCount() == BlackBox::MAX_EVENTS);
  CHECK(b.score() == 0);
  out.buf.clear();
  b.endShift(T);
  CHECK(out.buf.find("×60") != std::string::npos);
  CHECK(out.buf.find("ещё 20") != std::string::npos);

  // 12. Самописец: запись, выгрузка, кольцо
  {
    static Recorder rec;
    BlackBox b2;
    StdOut o2; o2.echo = false;
    b2.begin(&o2);
    rec.reset();
    o2.buf.clear();
    rec.dump(o2, b2, 0);
    CHECK(o2.buf.find("DUMP,EMPTY") != std::string::npos);
    for (uint32_t t = 0; t < 5000; t += 20) {
      Sample s{t, t > 2000 && t < 3000 ? 22.0f : 1.0f, 2, -0.12f, 0.5f, 0.1f, 0.38f, 0.92f};
      b2.update(s);
      rec.add(s);
    }
    // пишутся только изменения + пульс раз в секунду: 0, 1000, 2000, 2100 (крен 22°), 3100 (крен 1°), 4100
    CHECK(rec.total() == 6);
    o2.buf.clear();
    rec.dump(o2, b2, 5000);
    CHECK(o2.buf.find("DUMP,BEGIN,1\r\nCFG,100,") == 0);
    CHECK(o2.buf.find("H,10,6,0,5000,0") != std::string::npos);
    CHECK(o2.buf.find("D,3100,1,") != std::string::npos);
    CHECK(o2.buf.find("D,1000,1,") != std::string::npos);
    CHECK(o2.buf.find("D,1100,") == std::string::npos);    // тихое окно не записано
    CHECK(o2.buf.find("D,2100,22,2,-0.12,0.5") != std::string::npos);
    CHECK(o2.buf.find("E,1,2020,0,2,") != std::string::npos);
    CHECK(o2.buf.find(",0.10,0.38,0.92\r\n") != std::string::npos);
    CHECK(o2.buf.find("S,") != std::string::npos);
    CHECK(o2.buf.rfind("DUMP,END\r\n") == o2.buf.size() - 10);
    // кольцо: пишем больше REC_SAMPLES
    // кольцо: меняющийся крен, чтобы писалось каждое окно
    for (uint32_t t = 5000; t < 5000 + (REC_SAMPLES + 20) * 100; t += 100) rec.add(Sample{t, (t / 100) % 2 ? 5.0f : 0.0f, 0, 0, 0});
    o2.buf.clear();
    rec.dump(o2, b2, 999999);
    // всего 6 + REC_SAMPLES + 20 записей, остаются последние REC_SAMPLES: 26 старейших вытеснены,
    // из них 6 — до t = 5000, значит самая старая оставшаяся — t = 5000 + 20·100
    uint32_t oldestT = 5000 + 20 * 100;
    std::string h = "H,10," + std::to_string(REC_SAMPLES) + "," + std::to_string(oldestT) + ",";
    CHECK(o2.buf.find(h) != std::string::npos);
    printf("--- пример выгрузки (начало) ---\n%s\n", o2.buf.substr(0, 420).c_str());
  }

  // 13. Самописец хранит пик за 100 мс: одиночный рывок 9.5 g/с и торможение −1.8 g не теряются
  {
    static Recorder rec;
    BlackBox b3;
    StdOut o3; o3.echo = false;
    b3.begin(&o3);
    rec.reset();
    for (uint32_t t = 0; t < 1000; t += 20) {
      bool spike = (t == 540);
      Sample s{t, 1, 0, spike ? -1.8f : 0.0f, spike ? 9.5f : 0.1f};
      s.yaw = t * 0.09f;          // поворот 90°/с
      s.dist_mm = t * 0.4f;       // 0.4 м/с
      s.dir = -1;                 // едет назад
      rec.add(s);
    }
    o3.buf.clear();
    b3.endShift(1000);
    o3.buf.clear();
    rec.dump(o3, b3, 1000);
    CHECK(o3.buf.find("D,600,1,0,-1.80,9.5,54,240,-1\r\n") != std::string::npos);
    CHECK(rec.total() == 10);
  }

  printf("\n%s (%d ошибок)\n", fails ? "ТЕСТЫ НЕ ПРОШЛИ" : "ВСЕ ТЕСТЫ ПРОШЛИ", fails);
  return fails ? 1 : 0;
}
