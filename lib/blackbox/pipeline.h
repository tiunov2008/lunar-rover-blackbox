// =====================================================================
//  pipeline.h — обработка одного отсчёта датчика: сырые показания MPU6050 →
//  крен, тангаж, продольное ускорение, рывок, курс (и положение) → Sample для BlackBox.
//
//  Один и тот же код работает на плате (src/main.cpp) и на ноутбуке
//  (tools/replay: пересчёт смены из сырой записи). Поэтому плата хранит только
//  сырые показания (lib/blackbox/rawlog.h), а всё производное ноутбук считает
//  заново тем же кодом.
// =====================================================================
#pragma once
#include <stdint.h>
#include "config.h"
#include "blackbox.h"
#include "nav.h"

static const float MPU_ACC_LSB  = 8192.0f;   // ±4 g
static const float MPU_GYRO_LSB = 65.5f;     // ±500 °/с

// Калибровка установки датчика (делается в начале смены)
struct Calib {
  float R[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};   // оси датчика → оси ровера
  float gLocal = 1.0f;                                  // модуль g при калибровке, «g датчика»
  float gyroBias[3] = {0, 0, 0};                        // смещение гироскопа, °/с
};

class Pipeline {
 public:
  Calib cal;
  Nav nav;
  void reset();   // новая смена (калибровку не трогает)
  // raw: ax, ay, az, gx, gy, gz — регистры MPU6050 как есть; dt — с; hint — газ пульта (nav.h).
  // Заполняет всё в s, кроме t_ms
  void step(const int16_t raw[6], float dt, int8_t hint, Sample& s);

 private:
  void mul(const float v[3], float out[3]) const;
  float accF_ = 0;
  float accHist_[16];
  int   accIdx_ = 0;
};
