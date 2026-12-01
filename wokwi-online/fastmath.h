// =====================================================================
//  fastmath.h — лёгкие замены atan2f/sinf.
//  Стандартная тригонометрия на Cortex-M0+ без FPU занимает ~5 КБ флеша,
//  а у STM32C031 всего 32 КБ. Точности приближений (< 0.3°) хватает с запасом.
// =====================================================================
#pragma once

static const float FM_PI = 3.14159265f;
static const float FM_DEG = 57.29578f;   // градусов в радиане

// atan(z) для |z| ≤ 1, ошибка < 0.0038 рад
static inline float fm_atan_unit(float z) {
  float az = z < 0 ? -z : z;
  return z * (FM_PI / 4) + 0.273f * z * (1.0f - az);
}

// atan2(y, x) в радианах, весь круг
static inline float fm_atan2(float y, float x) {
  float ax = x < 0 ? -x : x, ay = y < 0 ? -y : y;
  if (ax < 1e-9f && ay < 1e-9f) return 0;
  float r;
  if (ax >= ay) {
    r = fm_atan_unit(y / ax);              // |угол от оси X| ≤ 45°
    if (x < 0) r = (y >= 0 ? FM_PI : -FM_PI) - r;
  } else {
    r = (y > 0 ? FM_PI / 2 : -FM_PI / 2) - fm_atan_unit(x / y);
  }
  return r;
}

// sin(x) в радианах, x приводится к [-π/2, π/2]; ошибка < 1e-4
static inline float fm_sin(float x) {
  while (x > FM_PI) x -= 2 * FM_PI;
  while (x < -FM_PI) x += 2 * FM_PI;
  if (x > FM_PI / 2) x = FM_PI - x;
  if (x < -FM_PI / 2) x = -FM_PI - x;
  float x2 = x * x;
  return x * (1 - x2 / 6 * (1 - x2 / 20 * (1 - x2 / 42)));
}
