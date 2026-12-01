// =====================================================================
//  pipeline.cpp — см. pipeline.h
// =====================================================================
#include "pipeline.h"
#include <math.h>

static const int JW = (int)(JERK_WINDOW_S * SAMPLE_HZ + 0.5f);   // окно рывка, отсчётов

void Pipeline::reset() {
  nav.reset();
  accF_ = 0;
  for (float& v : accHist_) v = 0;
  accIdx_ = 0;
}

void Pipeline::mul(const float v[3], float out[3]) const {
  for (int i = 0; i < 3; i++)
    out[i] = cal.R[i][0] * v[0] + cal.R[i][1] * v[1] + cal.R[i][2] * v[2];
}

// Оси ровера: X — вперёд, Y — влево, Z — вверх.
// Крен + : левый борт выше. Тангаж + : нос вверх.
void Pipeline::step(const int16_t raw[6], float dt, int8_t hint, Sample& s) {
  float ma[3], mw[3];
  for (int i = 0; i < 3; i++) {
    ma[i] = raw[i] / MPU_ACC_LSB;
    mw[i] = raw[3 + i] / MPU_GYRO_LSB - cal.gyroBias[i];
  }
  float a[3], w[3];
  mul(ma, a);                                   // в «g датчика», оси ровера
  mul(mw, w);

  nav.update(a, w, dt, cal.gLocal, hint);

  // ФНЧ первого порядка, срез ACC_LPF_HZ: манёвр водителя длится доли секунды и дольше,
  // а дрожь от грунтозацепов (~15 Гц) — это рельеф, за неё не штрафуем
  static const float accAlpha = 1.0f - expf(-2.0f * 3.14159265f * ACC_LPF_HZ / SAMPLE_HZ);
  accF_ += accAlpha * (nav.accFwd() - accF_);

  // Рывок: изменение ускорения за окно JERK_WINDOW_S
  float old = accHist_[accIdx_];
  accHist_[accIdx_] = accF_;
  accIdx_ = (accIdx_ + 1) % JW;

  s.roll = nav.roll();
  s.pitch = nav.pitch();
  s.acc = accF_;
  s.jerk = (accF_ - old) / JERK_WINDOW_S;
  for (int i = 0; i < 3; i++) a[i] /= cal.gLocal;  // вектор толчка — в долях местного g
  s.ax = a[0]; s.ay = a[1]; s.az = a[2];
  s.yaw = nav.yaw();
  s.dist_mm = nav.dist() * 1000.0f;
  s.dir = nav.dir();
  s.x = nav.x(); s.y = nav.y(); s.z = nav.z();
  s.v = nav.speed();
}
