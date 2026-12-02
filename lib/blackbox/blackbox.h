// =====================================================================
//  blackbox.h — логика «чёрного ящика»: нарушения, штрафы, журнал, отчёт.
//  Без зависимостей от Arduino: тот же код проверяется тестом на ПК
//  (test/host_test.cpp) и работает на ESP32.
// =====================================================================
#pragma once
#include <stdint.h>
#include "config.h"

// Куда печатать текст (Serial на плате, stdout в тесте)
struct Out {
  virtual void str(const char* s) = 0;
  void num(long v);                       // целое
  void fix(float v, int decimals);        // число с фиксированной точкой
  void time(uint32_t ms);                 // мм:сс
  void pad(const char* s, int width);     // строка, дополненная пробелами
  virtual ~Out() {}
};

// Каналы контроля
enum Channel : uint8_t { CH_ROLL, CH_PITCH, CH_ACCEL, CH_BRAKE, CH_JERK, CH_COUNT };

// Уровни: 0 норма, 1 предупреждение, 2 лёгкое нарушение, 3 критическое
enum Level : uint8_t { LV_OK = 0, LV_WARN = 1, LV_LIGHT = 2, LV_CRIT = 3 };

// Один отсчёт после фильтрации
struct Sample {
  uint32_t t_ms;   // время от начала смены
  float roll;      // крен, градусы
  float pitch;     // тангаж, градусы (+ нос вверх)
  float acc;       // продольное ускорение без гравитации, доли g (+ разгон, − торможение)
  float jerk;      // рывок, g/с
  float ax = 0, ay = 0, az = 1;  // вектор ускорения в осях ровера, доли g (для направления толчка)
  float yaw = 0;       // курс, градусы, без заворачивания (+ против часовой сверху)
  float dist_mm = 0;   // пройденный путь, мм (инерциальная навигация, lib/blackbox/nav.cpp)
  int8_t dir = 0;      // направление движения: +1 вперёд, −1 назад, 0 стоит
  // положение относительно точки старта смены, м: X — куда смотрел нос на старте, Y — влево, Z — высота
  float x = 0, y = 0, z = 0;
  float v = 0;         // продольная скорость, м/с (назад — минус)
};

// Запись журнала: один эпизод нарушения
struct Event {
  uint32_t t_ms;     // начало эпизода
  uint32_t dur_ms;   // длительность (в зоне нарушения)
  float    peak;     // худшее значение
  uint8_t  ch;       // канал
  uint8_t  sev;      // LV_LIGHT / LV_CRIT (худший за эпизод)
  uint16_t penalty;  // сколько снято баллов за эпизод
  int16_t  scoreAfter; // балл после последнего штрафа эпизода
  int8_t   vx, vy, vz; // вектор ускорения в момент пика, 0.01 g (направление толчка)
};

class BlackBox {
 public:
  // Журнал платы — запасной: 100 эпизодов. Полный журнал без ограничения строит ноутбук (tools/replay
  // собирается с -DBB_MAX_EVENTS=10000). Сводка по типам и балл считают все эпизоды при любом размере.
#ifndef BB_MAX_EVENTS
#define BB_MAX_EVENTS 100
#endif
  static const int MAX_EVENTS = BB_MAX_EVENTS;

  void begin(Out* out);
  void reset();                        // новая смена
  void update(const Sample& s);        // вызывать с частотой SAMPLE_HZ
  void endShift(uint32_t t_ms);        // «Завершить смену»: печатает отчёт

  int   score() const { return score_; }
  Level alert() const;                 // худший уровень среди каналов (для светофора)
  bool  ended() const { return ended_; }
  bool  overturned() const { return overturned_; }
  const char* gradeText() const;       // «Отлично» / ...
  const char* gradeAscii() const;      // для LCD: OTLICHNO / UDOVL / OTSTRANEN
  int   eventCount() const { return nEvents_; }
  const Event& event(int i) const { return events_[i]; }

  static float rollOverDeg();          // геометрический угол опрокидывания по крену
  static float pitchOverDeg();         // ... по тангажу
  static const char* channelName(uint8_t ch);
  void printConfig();                  // печать порогов при старте
  void printConfigCsv(Out& o) const;   // пороги строками CFG/TH (для веба)
  void printEventCsv(Out& o, int i) const;  // строка E,... (для веба)
  void printSummaryCsv(Out& o) const;  // строка S,... (для веба)
  int  channelCount(uint8_t ch) const;

 private:
  struct ChState {
    uint8_t  level;        // текущий уровень с гистерезисом
    int16_t  ev;           // индекс события текущего эпизода (-1 если нет)
    uint32_t zoneStart;    // начало эпизода
    uint32_t lastTick;     // для штрафа за длительность
    float    peak;
    uint16_t pen;          // штраф текущего эпизода
    uint8_t  sev;
    float    vx, vy, vz;   // вектор в пике
  };
  // итоги по каналу (не теряются, даже если журнал переполнен)
  struct ChTotal {
    uint16_t light, crit;
    uint32_t dur_ms;
    uint16_t penalty;
    float    peak;
  };

  float value(uint8_t ch, const Sample& s) const;
  public:
  void  thresholds(uint8_t ch, float th[4]) const;
  private:
  void  penalize(uint8_t ch, int pts, uint32_t t_ms, const char* why);
  void  openEpisode(uint8_t ch, uint8_t sev, float v, uint32_t t);
  void  closeEpisode(uint8_t ch, uint32_t t);

  Out*    out_ = nullptr;
  int     score_ = START_SCORE;
  bool    ended_ = false;
  bool    overturned_ = false;
  uint32_t lastT_ = 0;
  ChState st_[CH_COUNT];
  ChTotal tot_[CH_COUNT];
  Event   events_[MAX_EVENTS];
  int     nEvents_ = 0;
  int     lost_ = 0;   // эпизодов, не поместившихся в журнал
};
