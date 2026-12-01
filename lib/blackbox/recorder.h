// =====================================================================
//  recorder.h — бортовой самописец: запись смены в ОЗУ и выгрузка.
//  4 байта на отсчёт: крен (°), тангаж (°), ускорение (0.01 g), рывок (0.1 g/с).
//  Буфер кольцевой: при переполнении хранятся последние REC_SAMPLES отсчётов,
//  а журнал нарушений хранится целиком в BlackBox.
// =====================================================================
#pragma once
#include <stdint.h>
#include "config.h"
#include "blackbox.h"

class Recorder {
 public:
  void reset() { count_ = 0; head_ = 0; lastT_ = 0; started_ = false; }
  // вызывать на каждом отсчёте: сам прореживает до REC_HZ
  void add(const Sample& s);
  // выгрузка: заголовок, отсчёты, журнал нарушений, итог
  void dump(Out& o, const BlackBox& box, uint32_t now_ms) const;
  uint32_t total() const { return count_; }

 private:
  struct Rec { int8_t roll, pitch, acc, jerk; };
  static int8_t clamp8(float v);
  Rec      buf_[REC_SAMPLES];
  uint32_t count_ = 0;     // сколько записано всего (может быть > REC_SAMPLES)
  uint16_t head_ = 0;      // куда пишем следующий
  uint32_t lastT_ = 0;     // время последней записи
  bool     started_ = false;
};
