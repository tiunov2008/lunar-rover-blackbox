// =====================================================================
//  recorder.h — бортовой самописец: запись смены в ОЗУ и выгрузка.
//  12 байт на отсчёт: номер окна 100 мс, крен (°), тангаж (°), ускорение (0.01 g), рывок (0.1 g/с), курс (°),
//  путь (см, 14 бит — до 163 м) и направление движения (2 бита).
//  В отсчёт за 100 мс пишется пик по модулю каждого канала, а не случайная точка:
//  короткий рывок или толчок не теряется при прореживании 50 → 10 Гц.
//  Пишутся только изменения: окно, где все каналы в «мёртвой зоне» от последней записи,
//  пропускается, но не дольше REC_KEEPALIVE_MS (пульс — плеер видит, что запись идёт).
//  Стоящий ровер почти не тратит память. Время каждой записи хранится (номер окна 100 мс).
//  Буфер кольцевой: при переполнении хранятся последние REC_SAMPLES отсчётов,
//  а журнал нарушений хранится целиком в BlackBox.
// =====================================================================
#pragma once
#include <stdint.h>
#include "config.h"
#include "blackbox.h"

class Recorder {
 public:
  void reset() { count_ = 0; head_ = 0; lastT_ = 0; started_ = false; has_ = false; }
  // вызывать на каждом отсчёте: сам прореживает до REC_HZ
  void add(const Sample& s);
  // выгрузка: заголовок, отсчёты, журнал нарушений, итог
  void dump(Out& o, const BlackBox& box, uint32_t now_ms) const;
  uint32_t total() const { return count_; }

 private:
  // dirc: 0 — стоит/неизвестно, 1 — вперёд, 2 — назад. Упаковано в слово пути, чтобы запись осталась 12 байт
  struct Rec { uint16_t tick; int8_t roll, pitch; int16_t acc, jerk, yaw; uint16_t dist_cm : 14, dirc : 2; };
  static_assert(sizeof(Rec) == 12, "запись самописца должна быть 12 байт");
  static int8_t clamp8(float v);
  static int16_t clamp16(float v);
  static void keepPeak(int8_t& cur, int8_t v);
  static void keepPeak(int16_t& cur, int16_t v);
  void flush();
  bool same(const Rec& a, const Rec& b) const;   // в мёртвой зоне?
  Rec      buf_[REC_SAMPLES];
  Rec      pend_{};            // пики текущего окна 100 мс
  Rec      last_{};            // последняя записанная
  bool     has_ = false;
  uint32_t count_ = 0;     // сколько записано всего (может быть > REC_SAMPLES)
  uint16_t head_ = 0;      // куда пишем следующий
  uint32_t lastT_ = 0;     // время последней записи
  bool     started_ = false;
};
