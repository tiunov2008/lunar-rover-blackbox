// Сгенерировано tools/make_online.py из src/main.cpp — правьте исходник в репозитории.
// =====================================================================
//  «Лунный автопилот» — бортовой чёрный ящик ровера
//  Плата: ESP32 DevKit v1 (основная) или STM32F103C8 «Blue Pill» — одна и та же прошивка,
//  платозависимые места помечены #ifdef ARDUINO_ARCH_ESP32. Датчик MPU6050.
//
//  ESP32 (diagram.json): SDA 21, SCL 22, кнопки «Завершить» 32 / «Новая» 33,
//    светодиоды 25 / 26 / 27, зуммер 14, Serial — USB. Wi-Fi и хранение смен — src/modem.cpp.
//
//  Blue Pill (diagram-bluepill.json):
//    MPU6050  SDA → PB7, SCL → PB6 (I2C1), адрес 0x68, питание 3.3 В
//    Кнопка «Завершить смену»  PA0 → GND   (в Wokwi также клавиша E)
//    Кнопка «Новая смена»      PA1 → GND   (в Wokwi также клавиша N)
//    Светодиоды: зелёный PB12, жёлтый PB13, красный PB14 (через 220 Ом)
//    Зуммер PB0 (ШИМ TIM3)
//    USART1 PA9/PA10 115200 — журнал, отчёт, команды (USB-UART / STLINK VCP)
//    USART2 PA2/PA3  115200 — то же самое для радиомодема ESP32
//                    (PA2 → ESP32 GPIO16 RX2, PA3 ← ESP32 GPIO17 TX2, общий GND)
//
//  Команды: e — завершить смену, n — новая смена, d — выгрузить запись (после завершения),
//           l — живой поток для страницы вкл/выкл, h — помощь. С радиомодема — с префиксом: #e, #n, #d
//
//  ВСЕ ПОРОГИ — в include/config.h
// =====================================================================
#include <Arduino.h>
#include <Wire.h>
#include <math.h>
#include "config.h"
#include "blackbox.h"
#include "fastmath.h"
#include "recorder.h"

// ---------- Пины ----------
#ifdef ARDUINO_ARCH_ESP32
const uint32_t PIN_BTN_END = 32;
const uint32_t PIN_BTN_NEW = 33;
const uint32_t PIN_LED_G   = 25;
const uint32_t PIN_LED_Y   = 26;
const uint32_t PIN_LED_R   = 27;
const uint32_t PIN_BUZZER  = 14;
const uint32_t PIN_SDA     = 21;
const uint32_t PIN_SCL     = 22;
#else
const uint32_t PIN_BTN_END = PA0;
const uint32_t PIN_BTN_NEW = PA1;
const uint32_t PIN_LED_G   = PB12;
const uint32_t PIN_LED_Y   = PB13;
const uint32_t PIN_LED_R   = PB14;
const uint32_t PIN_BUZZER  = PB0;
const uint32_t PIN_SDA     = PB7;
const uint32_t PIN_SCL     = PB6;
#endif

const uint8_t MPU_ADDR = 0x68;

// Второй порт — для радиомодема ESP32. В онлайн-Wokwi (wokwi.com) флага сборки нет — работаем без него.
#ifdef ENABLE_HWSERIAL2
#define Radio Serial2          // USART2: PA2 = TX, PA3 = RX (включён флагом ENABLE_HWSERIAL2 в platformio.ini)
#define BB_HAVE_RADIO 1
#else
#define BB_HAVE_RADIO 0
#endif

// ---------- Вывод в Serial через интерфейс Out ----------
// Всё, что печатает ящик, уходит в оба порта: USB и радиомодем
struct SerialOut : Out {
  void str(const char* s) override {
    Serial.print(s);
#if BB_HAVE_RADIO
    Radio.print(s);
#endif
  }
} serialOut;

BlackBox box;
Recorder rec;      // бортовой самописец (команда d — выгрузка)

// ---------- Модем (Wi-Fi, хранение смен) — реализуется в src/modem.cpp ----------
// Здесь пустые «слабые» версии: без modem.cpp прошивка собирается и работает как раньше.
__attribute__((weak)) void modemSetup() {}
__attribute__((weak)) void modemLoop() {}     // вызывается в каждом loop(), не должен блокировать
__attribute__((weak)) void modemShiftEnded(const BlackBox&, const Recorder&, uint32_t) {}
__attribute__((weak)) bool modemDumpSaved(Print&) { return false; }   // последняя смена из флеша
__attribute__((weak)) void modemSample(const BlackBox&, const Sample&) {}
// Ходовая и радиопульт — src/drive.cpp (без него ровер работает как раньше, только ящик)
__attribute__((weak)) void driveSetup() {}
__attribute__((weak)) void driveLoop() {}    // каждый loop(), не блокирует
__attribute__((weak)) void driveStop() {}
__attribute__((weak)) void driveTest(char) {}  // пробная езда с клавиатуры: 8 2 4 6, 5 — стоп  // каждый отсчёт 50 Гц (живой режим по Wi-Fi)
void boxCommand(char c);                      // для модема: 'e' — завершить смену, 'n' — новая

// =====================================================================
//  I2C через стандартную библиотеку Wire (I2C1: PB7 = SDA, PB6 = SCL)
// =====================================================================
bool i2cBegin() {
#ifdef ARDUINO_ARCH_ESP32
  bool ok = Wire.begin(PIN_SDA, PIN_SCL);
  Wire.setClock(100000);
  return ok;
#else
  Wire.setSDA(PIN_SDA);
  Wire.setSCL(PIN_SCL);
  Wire.begin();
  Wire.setClock(100000);
  return true;
#endif
}
bool i2cWriteReg(uint8_t addr, uint8_t reg, uint8_t v) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  Wire.write(v);
  return Wire.endTransmission() == 0;
}
bool i2cReadRegs(uint8_t addr, uint8_t reg, uint8_t* buf, uint16_t n) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  // STOP, затем отдельное чтение (без повторного старта): MPU6050 помнит адрес регистра,
  // а эмулятор Blue Pill в Wokwi плохо переносит repeated start
  if (Wire.endTransmission() != 0) return false;
  if (Wire.requestFrom(addr, (uint8_t)n) != n) return false;
  for (uint16_t i = 0; i < n; i++) buf[i] = Wire.read();
  return true;
}

#ifdef ARDUINO_ARCH_ESP32
// =====================================================================
//  Зуммер на ESP32: tone() ядра (аппаратный LEDC)
// =====================================================================
static uint32_t bzUntil = 0;      // 0 — звучит, пока не выключат
bool buzzerBegin(uint32_t) { return true; }
void buzzOff() { noTone(PIN_BUZZER); bzUntil = 0; }
void buzz(uint32_t f, uint32_t ms = 0) {
  tone(PIN_BUZZER, f);
  bzUntil = ms ? millis() + ms : 0;
}
#else
// =====================================================================
//  Зуммер: аппаратный ШИМ таймера на пине зуммера, без tone().
//  Таймер и канал находятся по таблице пинов ядра (PinMap_TIM).
// =====================================================================
static TIM_TypeDef* bzTim = nullptr;
static uint8_t bzCh = 1;
static bool bzInv = false;
static uint32_t bzUntil = 0;      // 0 — звучит, пока не выключат

bool buzzerBegin(uint32_t pin) {
  PinName pn = digitalPinToPinName(pin);
  bzTim = (TIM_TypeDef*)pinmap_peripheral(pn, PinMap_TIM);
  if (!bzTim) return false;
  uint32_t fn = pinmap_function(pn, PinMap_TIM);
  bzCh = STM_PIN_CHANNEL(fn);
  bzInv = STM_PIN_INVERTED(fn);
  enableTimerClock(bzTim);          // из ядра STM32duino (timer.h)
  pinmap_pinout(pn, PinMap_TIM);
  volatile uint32_t* ccmr = (bzCh <= 2) ? &bzTim->CCMR1 : &bzTim->CCMR2;
  uint32_t sh = ((bzCh - 1) & 1) * 8;
  *ccmr = (*ccmr & ~((0xFFu << sh) | (1u << (16 + sh)))) | ((6u << 4 | 1u << 3) << sh);  // ШИМ1
#if defined(IS_TIM_BREAK_INSTANCE)
  if (IS_TIM_BREAK_INSTANCE(bzTim)) bzTim->BDTR |= TIM_BDTR_MOE;
#else
  if (bzTim == TIM1) bzTim->BDTR |= TIM_BDTR_MOE;
#endif
  bzTim->PSC = SystemCoreClock / 1000000 - 1;   // счёт 1 МГц
  return true;
}

void buzzOff() {
  if (!bzTim) return;
  bzTim->CCER &= ~(5u << (4 * (bzCh - 1)));
  bzUntil = 0;
}

// частота f Гц на ms миллисекунд (0 — без ограничения)
void buzz(uint32_t f, uint32_t ms = 0) {
  if (!bzTim) return;
  uint32_t arr = 1000000 / f - 1;
  bzTim->ARR = arr;
  (&bzTim->CCR1)[bzCh - 1] = arr / 2;
  bzTim->EGR = TIM_EGR_UG;
  bzTim->CCER |= (bzInv ? 4u : 1u) << (4 * (bzCh - 1));
  bzTim->CR1 |= TIM_CR1_CEN;
  bzUntil = ms ? millis() + ms : 0;
}

#endif

void buzzTick(uint32_t now) {
  if (bzUntil && (int32_t)(now - bzUntil) >= 0) buzzOff();
}

// =====================================================================
//  MPU6050
// =====================================================================
struct Imu {
  float a[3];   // ускорение, g (сырые оси датчика)
  float w[3];   // угловая скорость, °/с
};

bool mpuWrite(uint8_t reg, uint8_t val) {
  return i2cWriteReg(MPU_ADDR, reg, val);
}

bool mpuBegin() {
  if (!mpuWrite(0x6B, 0x00)) return false;  // PWR_MGMT_1: разбудить
  mpuWrite(0x1A, 0x05);                     // CONFIG: цифровой ФНЧ ~10 Гц (срезает толчки грунтозацепов ~15 Гц)
  mpuWrite(0x1B, 0x08);                     // GYRO_CONFIG: ±500 °/с  (65.5 LSB/°/с)
  mpuWrite(0x1C, 0x08);                     // ACCEL_CONFIG: ±4 g     (8192 LSB/g)
  return true;
}

bool mpuRead(Imu& m) {
  uint8_t b[14];
  if (!i2cReadRegs(MPU_ADDR, 0x3B, b, 14)) return false;
  int16_t r[7];
  for (int i = 0; i < 7; i++) r[i] = (int16_t)((b[2 * i] << 8) | b[2 * i + 1]);
  for (int i = 0; i < 3; i++) {
    m.a[i] = r[i] / 8192.0f;
    m.w[i] = r[4 + i] / 65.5f;   // r[3] — температура
  }
  return true;
}

// =====================================================================
//  Калибровка установки датчика — матрица поворота (линейная алгебра)
//
//  Датчик в ровере стоит не идеально ровно. На ровной площадке измеряем
//  вектор «вверх» g0 в осях датчика и строим матрицу поворота R, которая
//  переводит g0 в ось Z ровера (формула Родрига):
//      v = g0 × z,  c = g0 · z,  R = I + [v]× + [v]×² · 1/(1+c)
//  Дальше каждое измерение умножается на R — получаем оси ровера.
//  Заодно |g0| — местное g (на Луне датчик покажет ≈0.165 земного):
//  все ускорения делятся на него, поэтому пороги в долях g универсальны.
// =====================================================================
float R[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
float gLocal = 1.0f;          // модуль g при калибровке, в «земных g» датчика
float gyroBias[3] = {0, 0, 0};

void mul(const float v[3], float out[3]) {
  for (int i = 0; i < 3; i++)
    out[i] = R[i][0] * v[0] + R[i][1] * v[1] + R[i][2] * v[2];
}

// Мелодия на время калибровки (≈1 с): играет без задержек, по тикам из цикла калибровки
struct Note { uint16_t f, ms; };   // f = 0 — пауза
const Note CALIB_MELODY[] = {{523, 110}, {659, 110}, {784, 110}, {1047, 220}, {0, 90}, {784, 110}, {1047, 260}};
const int CALIB_MELODY_N = sizeof(CALIB_MELODY) / sizeof(CALIB_MELODY[0]);
int      melIdx = -1;             // −1 — не играет
uint32_t melNext = 0;

void melodyStart() { melIdx = 0; melNext = 0; }
void melodyStop()  { melIdx = -1; buzzOff(); }
void melodyTick(uint32_t now) {
  if (melIdx < 0 || (int32_t)(now - melNext) < 0) return;
  if (melIdx >= CALIB_MELODY_N) { melodyStop(); return; }
  const Note& n = CALIB_MELODY[melIdx++];
  if (n.f) buzz(n.f, n.ms - 15); else buzzOff();   // 15 мс тишины между нотами — звучит раздельно
  melNext = now + n.ms;
}

bool calibrate() {
  float sa[3] = {0, 0, 0}, sw[3] = {0, 0, 0};
  int n = 0;
  melodyStart();
  for (int k = 0; k < CALIB_SAMPLES; k++) {
    uint32_t t0 = millis();
    melodyTick(t0);
    buzzTick(t0);
    Imu m;
    if (mpuRead(m)) {
      for (int i = 0; i < 3; i++) { sa[i] += m.a[i]; sw[i] += m.w[i]; }
      n++;
    }
    while (millis() - t0 < 1000 / SAMPLE_HZ) { melodyTick(millis()); buzzTick(millis()); delay(1); }
  }
  // доигрываем хвост мелодии (замеры уже сделаны)
  while (melIdx >= 0) { uint32_t t = millis(); melodyTick(t); buzzTick(t); delay(1); }
  if (n == 0) { serialOut.str("ОШИБКА: при калибровке MPU6050 не прочитан ни разу\r\n"); return false; }
  float g0[3];
  for (int i = 0; i < 3; i++) { g0[i] = sa[i] / n; gyroBias[i] = sw[i] / n; }
  // Смещение нуля настоящего MPU6050 — единицы °/с. Если при калибровке гироскоп показал
  // больше GYRO_BIAS_MAX_DPS, ровер в этот момент вращался (или в Wokwi стоят ползунки ROTATION):
  // такое «смещение» не вычитаем, иначе после остановки фильтр сам «опрокинет» ровер.
  for (int i = 0; i < 3; i++) {
    if (fabsf(gyroBias[i]) > GYRO_BIAS_MAX_DPS) {
      serialOut.str("ВНИМАНИЕ: при калибровке ровер вращался (гироскоп ");
      serialOut.fix(gyroBias[i], 0);
      serialOut.str(" °/с) — смещение гироскопа не учтено. Поставьте ровер неподвижно и нажмите «Новая смена».\r\n");
      gyroBias[0] = gyroBias[1] = gyroBias[2] = 0;
      break;
    }
  }
  float len = sqrtf(g0[0] * g0[0] + g0[1] * g0[1] + g0[2] * g0[2]);
  if (len < 0.05f) {           // датчик «невесом» — оставляем как есть
    gLocal = 1.0f;
    return false;
  }
  gLocal = len;
  float u[3] = {g0[0] / len, g0[1] / len, g0[2] / len};
  // v = u × z = (u_y, -u_x, 0),  c = u_z
  float vx = u[1], vy = -u[0], c = u[2];
  if (c < -0.99f) {            // датчик вверх ногами: поворот на 180° вокруг X
    float F[3][3] = {{1, 0, 0}, {0, -1, 0}, {0, 0, -1}};
    memcpy(R, F, sizeof(R));
    return true;
  }
  float k = 1.0f / (1.0f + c);
  // [v]× = [[0,0,vy],[0,0,-vx],[-vy,vx,0]]
  // [v]×² = [[-vy², vx·vy, 0],[vx·vy, -vx², 0],[0, 0, -(vx²+vy²)]]
  R[0][0] = 1 - vy * vy * k;  R[0][1] = vx * vy * k;      R[0][2] = vy;
  R[1][0] = vx * vy * k;      R[1][1] = 1 - vx * vx * k;  R[1][2] = -vx;
  R[2][0] = -vy;              R[2][1] = vx;               R[2][2] = 1 - (vx * vx + vy * vy) * k;
  return true;
}

// =====================================================================
//  Фильтр ориентации и вычисление ускорения и рывка
// =====================================================================
const float DEG = 57.29578f;
float roll = 0, pitch = 0;        // градусы
float yaw = 0;                    // курс, градусы, без заворачивания
float accF = 0;                   // сглаженное продольное ускорение, доли g
const int JW = (int)(JERK_WINDOW_S * SAMPLE_HZ + 0.5f);   // окно рывка, отсчётов
float accHist[16];
int   accIdx = 0;
float jerk = 0;
// Направление движения (эвристика): см. DIR_* в config.h
int8_t   moveDir = 0;             // +1 вперёд, −1 назад, 0 стоит
float    speedEst = 0;            // оценка скорости, м/с (интеграл ускорения с утечкой)
uint32_t quietMs = 0;             // сколько подряд ровер «тихий»

// угол в диапазон −180…180°
float wrap180(float a) {
  while (a > 180) a -= 360;
  while (a < -180) a += 360;
  return a;
}

void resetFilter() {
  roll = pitch = yaw = accF = jerk = 0;
  moveDir = 0; speedEst = 0; quietMs = 0;
  for (float& v : accHist) v = 0;
  accIdx = 0;
}

// Направление движения без одометрии.
// Ровер стоит, если ≥ DIR_STOP_MS подряд нет вращения, тряски и продольного ускорения,
// а оценка скорости почти ноль. Со стоянки знак первого заметного ускорения задаёт
// направление: + вперёд, − назад. Дальше направление держится до следующей стоянки,
// поэтому торможение при езде вперёд не превращается в «назад».
// Ограничения: долгая ровная езда без тряски и с постоянной скоростью может быть принята
// за стоянку (скорость из акселерометра «утекает»), и тогда следующее торможение будет
// прочитано как трогание назад. Точное направление и путь даст только датчик оборотов колеса.
int8_t direction(const float a[3], const float w[3], float dt) {
  float g = gLocal * 9.80665f;                 // местное g, м/с²
  speedEst += accF * g * dt;
  speedEst -= speedEst * dt / DIR_SPEED_TAU_S;
  float norm = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
  bool quiet = fabsf(w[0]) < DIR_STOP_GYRO_DPS && fabsf(w[1]) < DIR_STOP_GYRO_DPS &&
               fabsf(w[2]) < DIR_STOP_GYRO_DPS && fabsf(norm - 1.0f) < DIR_STOP_VIB_G &&
               fabsf(accF) < DIR_STOP_ACC_G && fabsf(speedEst) < DIR_STOP_SPEED_MS;
  quietMs = quiet ? quietMs + (uint32_t)(dt * 1000 + 0.5f) : 0;
  if (quietMs >= DIR_STOP_MS) { moveDir = 0; speedEst = 0; }
  if (moveDir == 0 && fabsf(accF) >= DIR_START_G) moveDir = accF > 0 ? 1 : -1;
  return moveDir;
}

// Оси ровера: X — вперёд, Y — влево, Z — вверх.
// Крен + : левый борт выше. Тангаж + : нос вверх.
void process(const Imu& m, float dt, Sample& s) {
  float a[3], wRaw[3], w[3];
  mul(m.a, a);
  for (int i = 0; i < 3; i++) wRaw[i] = m.w[i] - gyroBias[i];
  mul(wRaw, w);
  for (int i = 0; i < 3; i++) a[i] /= gLocal;    // теперь в долях местного g

  // Углы по акселерометру (вектор «вверх» в осях ровера)
  float accRoll  = fm_atan2(a[1], a[2]) * DEG;
  float accPitch = fm_atan2(a[0], sqrtf(a[1] * a[1] + a[2] * a[2])) * DEG;

  // Комплементарный фильтр: гироскоп быстро, акселерометр медленно
  // поправляет дрейф. Если |a| далеко от 1 g (ровер разгоняется/трясётся),
  // акселерометру доверяем меньше.
  float norm = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
  float trust = 1.0f - fabsf(norm - 1.0f) / TILT_GATE_G;
  if (trust < 0) trust = 0;
  float k = dt / (TILT_FILTER_TAU_S + dt) * trust;
  // Курс (для проигрывания маршрута в вебе): скорость поворота вокруг вертикали мира
  // из угловых скоростей в осях ровера (кинематика углов Эйлера), без заворачивания
  float cr = cosf(roll / DEG), sr = sinf(roll / DEG), cp = cosf(pitch / DEG);
  if (cp > 0.1f) yaw += (w[1] * sr + w[2] * cr) / cp * dt;
  roll  += w[0] * dt;            // вращение вокруг X
  pitch += -w[1] * dt;           // вращение вокруг Y (+ опускает нос)
  roll  += k * wrap180(accRoll - roll);
  pitch += k * (accPitch - pitch);
  roll = wrap180(roll);                       // крен в диапазоне −180…180°
  if (pitch > 90) pitch = 90;                 // тангаж не больше ±90°
  if (pitch < -90) pitch = -90;

  // Продольное ускорение без гравитации: a_x = a_лин + sin(тангаж)
  float accLin = a[0] - fm_sin(pitch / DEG);
  // ФНЧ первого порядка, срез ACC_LPF_HZ: манёвр водителя длится доли секунды и дольше,
  // а дрожь от грунтозацепов (~15 Гц) — это рельеф, за неё не штрафуем
  static const float accAlpha = 1.0f - expf(-2.0f * 3.14159265f * ACC_LPF_HZ / SAMPLE_HZ);
  accF += accAlpha * (accLin - accF);

  // Рывок: изменение ускорения за окно JERK_WINDOW_S
  float old = accHist[accIdx];
  accHist[accIdx] = accF;
  accIdx = (accIdx + 1) % JW;
  jerk = (accF - old) / JERK_WINDOW_S;

  s.roll = roll;
  s.pitch = pitch;
  s.acc = accF;
  s.jerk = jerk;
  s.ax = a[0]; s.ay = a[1]; s.az = a[2];
  s.yaw = yaw;
  s.dist_mm = 0;                 // путь не считаем (одометрии на ровере нет), поле оставлено для формата выгрузки
  s.dir = direction(a, w, dt);
}

// =====================================================================
//  Светофор и зуммер
// =====================================================================
void indicate(Level lv, uint32_t now) {
  digitalWrite(PIN_LED_G, lv == LV_OK);
  digitalWrite(PIN_LED_Y, lv == LV_WARN || lv == LV_LIGHT);
  digitalWrite(PIN_LED_R, lv >= LV_LIGHT);

  static uint32_t beepAt = 0;
  static Level last = LV_OK;
  if (lv != last) { buzzOff(); beepAt = 0; last = lv; }
  switch (lv) {
    case LV_OK: break;
    case LV_WARN:                       // редкий короткий писк — «подходишь к пределу»
      if (now >= beepAt) { buzz(1500, 40); beepAt = now + 700; }
      break;
    case LV_LIGHT:                      // частый писк — нарушение
      if (now >= beepAt) { buzz(2200, 80); beepAt = now + 250; }
      break;
    case LV_CRIT:                       // непрерывный сигнал
      if (beepAt == 0) { buzz(3000); beepAt = 1; }
      break;
  }
}

// Итог: светофор показывает оценку
void showGrade() {
  buzzOff();
  int sc = box.score();
  bool bad = box.overturned() || sc < GRADE_OK_MIN;
  digitalWrite(PIN_LED_G, !bad && sc >= GRADE_EXCELLENT_MIN);
  digitalWrite(PIN_LED_Y, !bad && sc < GRADE_EXCELLENT_MIN);
  digitalWrite(PIN_LED_R, bad);
  buzz(bad ? 400 : 1800, 300);
}

// =====================================================================
void putNum(char*& p, long v, int width, bool sign) {
  char b[12];
  int i = 11;
  b[i] = 0;
  bool neg = v < 0;
  unsigned long u = neg ? -v : v;
  do { b[--i] = '0' + u % 10; u /= 10; } while (u);
  if (neg) b[--i] = '-'; else if (sign) b[--i] = '+';
  int len = 11 - i;
  for (; len < width; len++) *p++ = ' ';
  for (char* q = b + i; *q; q++) *p++ = *q;
  *p = 0;
}
void putStr(char*& p, const char* s) { while (*s) *p++ = *s++; *p = 0; }

// =====================================================================
//  Смена
// =====================================================================
uint32_t shiftStart = 0;
uint32_t endT = 0;   // длительность завершённой смены

uint32_t lastSampleT = 0;   // время прошлого отсчёта датчика (0 — смена только началась)

// =====================================================================
//  Живой поток в Serial (команда l): страница показывает смену по ходу, без завершения.
//  Строки те же, что в выгрузке, плюс заголовок L раз в секунду:
//    L,<сессия>,<смена закрыта 0/1>,<балл>,<время смены, мс>
//    CFG, TH         — при включении и в начале каждой смены
//    D,...           — 10 раз в секунду (крен и тангаж с десятыми)
//    E,...           — новое нарушение или изменение штрафа/тяжести; тот же номер может прийти повторно
//    S,...           — смена закрыта (печатается всегда)
// =====================================================================
bool     liveOn = false;
uint16_t liveSession = 0;         // номер смены с момента включения платы
uint32_t liveNextD = 0, liveNextL = 0;
int      liveSent = 0;            // сколько событий журнала уже отправлено
uint16_t liveSentPen[BlackBox::MAX_EVENTS];
uint8_t  liveSentSev[BlackBox::MAX_EVENTS];
uint32_t liveSentDur[BlackBox::MAX_EVENTS];

void liveHeader(uint32_t t) {
  serialOut.str("L,"); serialOut.num(liveSession);
  serialOut.str(","); serialOut.num(box.ended());
  serialOut.str(","); serialOut.num(box.score());
  serialOut.str(","); serialOut.num((long)t); serialOut.str("\r\n");
}

void liveStart() {                // начало потока или новой смены
  liveSent = 0; liveNextD = 0; liveNextL = 0;
  liveHeader(box.ended() ? endT : 0);
  box.printConfigCsv(serialOut);
}

// durToo: заодно отправить события, у которых выросла длительность (раз в секунду и в конце)
void liveEvents(bool durToo) {
  for (int i = 0; i < box.eventCount(); i++) {
    const Event& e = box.event(i);
    bool fresh = i >= liveSent;
    if (fresh || e.penalty != liveSentPen[i] || e.sev != liveSentSev[i] || (durToo && e.dur_ms != liveSentDur[i])) {
      box.printEventCsv(serialOut, i);
      liveSentPen[i] = e.penalty; liveSentSev[i] = e.sev; liveSentDur[i] = e.dur_ms;
    }
  }
  liveSent = box.eventCount();
}

void liveSample(const Sample& s) {
  if (!liveOn) return;
  if (s.t_ms >= liveNextD) {
    liveNextD = s.t_ms - s.t_ms % (1000 / REC_HZ) + 1000 / REC_HZ;
    serialOut.str("D,"); serialOut.num((long)s.t_ms);
    serialOut.str(","); serialOut.fix(s.roll, 1);
    serialOut.str(","); serialOut.fix(s.pitch, 1);
    serialOut.str(","); serialOut.fix(s.acc, 2);
    serialOut.str(","); serialOut.fix(s.jerk, 1);
    serialOut.str(","); serialOut.num(lroundf(s.yaw));
    serialOut.str(","); serialOut.num(lroundf(s.dist_mm));
    serialOut.str(","); serialOut.num(s.dir); serialOut.str("\r\n");
  }
  bool sec = s.t_ms >= liveNextL;
  liveEvents(sec);
  if (sec) { liveNextL = s.t_ms + 1000; liveHeader(s.t_ms); }
}

void newShift() {
  buzzOff();
  digitalWrite(PIN_LED_G, LOW);
  digitalWrite(PIN_LED_Y, HIGH);
  digitalWrite(PIN_LED_R, LOW);
  driveStop();                      // калибровка: ровер должен стоять
  serialOut.str("\r\n=== НОВАЯ СМЕНА: калибровка 1 с, ровер должен стоять ровно ===\r\n");
  bool ok = calibrate();
  resetFilter();
  box.reset();
  rec.reset();
  serialOut.str(ok ? "Калибровка OK. Местное g = " : "Калибровка не удалась, оси датчика как есть. g = ");
  serialOut.fix(gLocal, 3);
  serialOut.str(" (в земных g)\r\n");
  box.printConfig();
  serialOut.str("Смена началась. Старт: ");
  serialOut.num(START_SCORE);
  serialOut.str(" баллов\r\n");
  shiftStart = millis();
  lastSampleT = 0;
  liveSession++;
  if (liveOn) liveStart();
}

void endShift() {
  if (box.ended()) return;
  endT = millis() - shiftStart;
  box.endShift(endT);
  if (liveOn) { liveEvents(true); liveHeader(endT); }
  box.printSummaryCsv(serialOut);   // строка S — сигнал радиомодему, что смена закрыта
  showGrade();
  modemShiftEnded(box, rec, endT);  // ESP32: сохранить смену во флеш для веб-страницы
}

void help();

void command(char c) {
  if (c == 'e' || c == 'E') endShift();
  else if (c == 'n' || c == 'N') newShift();
  else if (c == 'd' || c == 'D') {
    // выгрузка занимает несколько секунд — во время смены она сорвала бы запись отсчётов
    if (box.ended()) rec.dump(serialOut, box, endT);
    else serialOut.str("Выгрузка доступна после завершения смены: сначала e (кнопка «Завершить смену»), потом d\r\n");
  }
  else if (c == 'f' || c == 'F') {
    // последняя сохранённая смена из флеша (ESP32) — после перезагрузки, когда в ОЗУ записи уже нет
    if (!modemDumpSaved(Serial)) serialOut.str("Во флеше нет сохранённых смен\r\n");
  }
  else if (c == '8' || c == '2' || c == '4' || c == '6' || c == '5') driveTest(c);
  else if (c == 'l' || c == 'L') {
    liveOn = !liveOn;
    if (liveOn) {
      liveStart();
      if (box.ended()) box.printSummaryCsv(serialOut);   // смена уже закрыта — сразу итог
    } else serialOut.str("Живой поток выключен\r\n");
  }
  else if (c == 'h' || c == 'H' || c == '?') help();
}

void boxCommand(char c) { command(c); }

void help() {
  serialOut.str("Команды: e — завершить смену, n — новая смена, d — выгрузить запись (после завершения), f — последняя смена из флеша (ESP32), l — живой поток вкл/выкл, 8/2/4/6/5 — пробная езда 1 с (вперёд/назад/влево/вправо/стоп), h — помощь\r\n");
}

// Кнопка с антидребезгом: true в момент нажатия
struct Button {
  uint8_t pin;
  bool last = true;
  uint32_t t = 0;
  bool pressed(uint32_t now) {
    bool v = digitalRead(pin);
    if (v != last && now - t > 30) {
      t = now;
      last = v;
      return v == LOW;
    }
    return false;
  }
};
Button btnEnd{PIN_BTN_END}, btnNew{PIN_BTN_NEW};

// =====================================================================
void setup() {
  Serial.begin(115200);
#if BB_HAVE_RADIO
  Radio.begin(115200);
#endif
  pinMode(PIN_BTN_END, INPUT_PULLUP);
  pinMode(PIN_BTN_NEW, INPUT_PULLUP);
  pinMode(PIN_LED_G, OUTPUT);
  pinMode(PIN_LED_Y, OUTPUT);
  pinMode(PIN_LED_R, OUTPUT);

  if (!i2cBegin()) serialOut.str("ОШИБКА: не удалось запустить I2C\r\n");
  if (!buzzerBegin(PIN_BUZZER)) serialOut.str("(на пине зуммера нет таймера — работаем без звука)\r\n");

  box.begin(&serialOut);

  serialOut.str("\r\n##### ЛУННЫЙ АВТОПИЛОТ — бортовой чёрный ящик #####\r\n");
  if (!mpuBegin()) {
    serialOut.str("ОШИБКА: MPU6050 не отвечает по адресу 0x68\r\n");
    digitalWrite(PIN_LED_R, HIGH);
    while (true) delay(100);
  }
  help();
  newShift();
  modemSetup();
  driveSetup();                     // после modemSetup: ESP-NOW работает поверх уже поднятого Wi-Fi
}

void loop() {
  static uint32_t next = 0;
  uint32_t now = millis();
  buzzTick(now);
  modemLoop();
  driveLoop();

  // Команды: с компьютера — одной буквой, с радиомодема — только с префиксом '#'
  // (свободно висящий RX без ESP32 ловит помехи, и случайный байт не должен закрыть смену)
  while (Serial.available()) command(Serial.read());
#if BB_HAVE_RADIO
  static bool radioPrefix = false;
  while (Radio.available()) {
    char c = Radio.read();
    if (c == '#') { radioPrefix = true; continue; }
    if (radioPrefix) command(c);
    radioPrefix = false;
  }
#endif
  if (btnEnd.pressed(now)) endShift();
  if (btnNew.pressed(now)) { newShift(); return; }

  if (box.ended()) return;
  if ((int32_t)(now - next) < 0) return;
  next = now + 1000 / SAMPLE_HZ;

  Imu m;
  static uint16_t readFails = 0;
  if (!mpuRead(m)) {
    if (++readFails == SAMPLE_HZ) serialOut.str("ОШИБКА: MPU6050 не читается уже 1 с — проверьте провода SDA/SCL\r\n");
    return;
  }
  readFails = 0;
  float dt = lastSampleT ? (now - lastSampleT) / 1000.0f : 1.0f / SAMPLE_HZ;
  if (dt > 0.1f) dt = 1.0f / SAMPLE_HZ;     // пропуск (новая смена, сбой чтения) — не интегрируем паузу
  lastSampleT = now;

  Sample s;
  s.t_ms = now - shiftStart;
  process(m, dt, s);
  box.update(s);
  rec.add(s);
  modemSample(box, s);              // ESP32: живой режим по Wi-Fi (src/modem.cpp)
  liveSample(s);                    // живой поток в Serial (команда l)
  if (box.overturned()) {           // ровер опрокинулся — смена окончена, сразу отчёт
    endShift();
    return;
  }
  indicate(box.alert(), now);
}

