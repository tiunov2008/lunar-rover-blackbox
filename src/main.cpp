// =====================================================================
//  «Лунный автопилот» — бортовой чёрный ящик ровера
//  Плата: STM32 Nucleo-C031C6 (Arduino / STM32duino), датчик MPU6050
//
//  Подключение (как в diagram.json):
//    MPU6050  SDA → D14 (PB9), SCL → D15 (PB8), адрес 0x68
//    LCD1602 I2C (PCF8574, адрес 0x27) на той же шине
//    Кнопка «Завершить смену»  D2 → GND   (в Wokwi также клавиша E)
//    Кнопка «Новая смена»      D3 → GND   (в Wokwi также клавиша N)
//    Светодиоды: зелёный D5, жёлтый D6, красный D7 (через 220 Ом)
//    Зуммер D9
//    Serial 115200 (USART2, PA2/PA3) — журнал и отчёт
//
//  Команды в Serial: e — завершить смену, n — новая смена,
//                    t — вкл/выкл телеметрию для веб-интерфейса, h — помощь
//
//  ВСЕ ПОРОГИ — в include/config.h
// =====================================================================
#include <Arduino.h>
#include <Wire.h>
#include <math.h>
#include "config.h"
#include "blackbox.h"

// ---------- Пины ----------
const uint8_t PIN_BTN_END = D2;
const uint8_t PIN_BTN_NEW = D3;
const uint8_t PIN_LED_G   = D5;
const uint8_t PIN_LED_Y   = D6;
const uint8_t PIN_LED_R   = D7;
const uint8_t PIN_BUZZER  = D9;

const uint8_t MPU_ADDR = 0x68;
const uint8_t LCD_ADDR = 0x27;

// ---------- Вывод в Serial через интерфейс Out ----------
struct SerialOut : Out {
  void str(const char* s) override { Serial.print(s); }
} serialOut;

BlackBox box;

// =====================================================================
//  Мини-драйвер LCD1602 через PCF8574 (без сторонних библиотек)
//  P0=RS P1=RW P2=EN P3=подсветка P4..P7=D4..D7
// =====================================================================
struct Lcd {
  bool ok = false;
  void raw(uint8_t v) {
    Wire.beginTransmission(LCD_ADDR);
    Wire.write(v | 0x08);  // подсветка
    Wire.endTransmission();
  }
  void nibble(uint8_t n, uint8_t rs) {
    uint8_t v = (n & 0xF0) | rs;
    raw(v | 0x04);
    delayMicroseconds(1);
    raw(v);
    delayMicroseconds(40);
  }
  void send(uint8_t b, uint8_t rs) { nibble(b & 0xF0, rs); nibble(uint8_t(b << 4), rs); }
  void cmd(uint8_t c) { send(c, 0); if (c < 4) delay(2); }
  void begin() {
    Wire.beginTransmission(LCD_ADDR);
    ok = (Wire.endTransmission() == 0);
    if (!ok) return;
    delay(50);
    nibble(0x30, 0); delay(5);
    nibble(0x30, 0); delayMicroseconds(150);
    nibble(0x30, 0);
    nibble(0x20, 0);           // 4-битный режим
    cmd(0x28);                 // 2 строки, 5x8
    cmd(0x0C);                 // дисплей вкл, курсор выкл
    cmd(0x06);                 // автосдвиг вправо
    cmd(0x01);                 // очистка
  }
  // печать строки ровно 16 символов (дополняется пробелами)
  void line(uint8_t row, const char* s) {
    if (!ok) return;
    cmd(0x80 | (row ? 0x40 : 0x00));
    for (uint8_t i = 0; i < 16; i++) {
      char c = *s ? *s++ : ' ';
      send((uint8_t)c, 1);
    }
  }
} lcd;

// =====================================================================
//  MPU6050
// =====================================================================
struct Imu {
  float a[3];   // ускорение, g (сырые оси датчика)
  float w[3];   // угловая скорость, °/с
};

bool mpuWrite(uint8_t reg, uint8_t val) {
  Wire.beginTransmission(MPU_ADDR);
  Wire.write(reg);
  Wire.write(val);
  return Wire.endTransmission() == 0;
}

bool mpuBegin() {
  if (!mpuWrite(0x6B, 0x00)) return false;  // PWR_MGMT_1: разбудить
  mpuWrite(0x1A, 0x03);                     // CONFIG: цифровой ФНЧ ~44 Гц
  mpuWrite(0x1B, 0x08);                     // GYRO_CONFIG: ±500 °/с  (65.5 LSB/°/с)
  mpuWrite(0x1C, 0x08);                     // ACCEL_CONFIG: ±4 g     (8192 LSB/g)
  return true;
}

bool mpuRead(Imu& m) {
  Wire.beginTransmission(MPU_ADDR);
  Wire.write(0x3B);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((int)MPU_ADDR, 14) != 14) return false;
  int16_t r[7];
  for (int i = 0; i < 7; i++) {
    uint8_t hi = Wire.read(), lo = Wire.read();
    r[i] = (int16_t)((hi << 8) | lo);
  }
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

bool calibrate() {
  float sa[3] = {0, 0, 0}, sw[3] = {0, 0, 0};
  int n = 0;
  for (int k = 0; k < CALIB_SAMPLES; k++) {
    Imu m;
    if (mpuRead(m)) {
      for (int i = 0; i < 3; i++) { sa[i] += m.a[i]; sw[i] += m.w[i]; }
      n++;
    }
    delay(1000 / SAMPLE_HZ);
  }
  if (n == 0) return false;
  float g0[3];
  for (int i = 0; i < 3; i++) { g0[i] = sa[i] / n; gyroBias[i] = sw[i] / n; }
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
float accF = 0;                   // сглаженное продольное ускорение, доли g
const int JW = (int)(JERK_WINDOW_S * SAMPLE_HZ + 0.5f);   // окно рывка, отсчётов
float accHist[16];
int   accIdx = 0;
float jerk = 0;
float lastAx = 0, lastAy = 0, lastAz = 1;

void resetFilter() {
  roll = pitch = accF = jerk = 0;
  for (float& v : accHist) v = 0;
  accIdx = 0;
}

// Оси ровера: X — вперёд, Y — влево, Z — вверх.
// Крен + : левый борт выше. Тангаж + : нос вверх.
void process(const Imu& m, float dt, Sample& s) {
  float a[3], wRaw[3], w[3];
  mul(m.a, a);
  for (int i = 0; i < 3; i++) wRaw[i] = m.w[i] - gyroBias[i];
  mul(wRaw, w);
  for (int i = 0; i < 3; i++) a[i] /= gLocal;    // теперь в долях местного g
  lastAx = a[0]; lastAy = a[1]; lastAz = a[2];

  // Углы по акселерометру (вектор «вверх» в осях ровера)
  float accRoll  = atan2f(a[1], a[2]) * DEG;
  float accPitch = atan2f(a[0], sqrtf(a[1] * a[1] + a[2] * a[2])) * DEG;

  // Комплементарный фильтр: гироскоп быстро, акселерометр медленно
  // поправляет дрейф. Если |a| далеко от 1 g (ровер разгоняется/трясётся),
  // акселерометру доверяем меньше.
  float norm = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
  float trust = 1.0f - fabsf(norm - 1.0f) / TILT_GATE_G;
  if (trust < 0) trust = 0;
  float k = dt / (TILT_FILTER_TAU_S + dt) * trust;
  roll  += w[0] * dt;            // вращение вокруг X
  pitch += -w[1] * dt;           // вращение вокруг Y (+ опускает нос)
  roll  += k * (accRoll - roll);
  pitch += k * (accPitch - pitch);

  // Продольное ускорение без гравитации: a_x = a_лин + sin(тангаж)
  float accLin = a[0] - sinf(pitch / DEG);
  accF += 0.5f * (accLin - accF);    // лёгкое сглаживание от дребезга

  // Рывок: изменение ускорения за окно JERK_WINDOW_S
  float old = accHist[accIdx];
  accHist[accIdx] = accF;
  accIdx = (accIdx + 1) % JW;
  jerk = (accF - old) / JERK_WINDOW_S;

  s.roll = roll;
  s.pitch = pitch;
  s.acc = accF;
  s.jerk = jerk;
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
  if (lv != last) { noTone(PIN_BUZZER); beepAt = 0; last = lv; }
  switch (lv) {
    case LV_OK: break;
    case LV_WARN:                       // редкий короткий писк — «подходишь к пределу»
      if (now >= beepAt) { tone(PIN_BUZZER, 1500, 40); beepAt = now + 700; }
      break;
    case LV_LIGHT:                      // частый писк — нарушение
      if (now >= beepAt) { tone(PIN_BUZZER, 2200, 80); beepAt = now + 250; }
      break;
    case LV_CRIT:                       // непрерывный сигнал
      if (beepAt == 0) { tone(PIN_BUZZER, 3000); beepAt = 1; }
      break;
  }
}

// Итог: светофор показывает оценку
void showGrade() {
  noTone(PIN_BUZZER);
  int sc = box.score();
  bool bad = box.overturned() || sc < GRADE_OK_MIN;
  digitalWrite(PIN_LED_G, !bad && sc >= GRADE_EXCELLENT_MIN);
  digitalWrite(PIN_LED_Y, !bad && sc < GRADE_EXCELLENT_MIN);
  digitalWrite(PIN_LED_R, bad);
  tone(PIN_BUZZER, bad ? 400 : 1800, 300);
}

// =====================================================================
//  Экран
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

void drawLcd(const Sample& s) {
  char l1[20], l2[20], *p;
  p = l1;
  putStr(p, "SCORE");
  putNum(p, box.score(), 4, false);
  static const char* tag[] = {"   OK", " WARN", " VIOL", " CRIT"};
  putStr(p, box.overturned() ? " FLIP" : tag[box.alert()]);
  p = l2;
  putStr(p, "R");  putNum(p, lroundf(s.roll), 3, true);
  putStr(p, " P"); putNum(p, lroundf(s.pitch), 3, true);
  putStr(p, " A"); putNum(p, lroundf(s.acc * 100), 4, true);   // сотые доли g
  lcd.line(0, l1);
  lcd.line(1, l2);
}

void drawLcdResult() {
  char l1[20], l2[20], *p;
  p = l1;
  putStr(p, "ITOG ");
  putNum(p, box.score(), 3, false);
  putStr(p, "/100");
  p = l2;
  putStr(p, box.gradeAscii());
  putStr(p, " E:");
  putNum(p, box.eventCount(), 2, false);
  lcd.line(0, l1);
  lcd.line(1, l2);
}

// =====================================================================
//  Смена
// =====================================================================
uint32_t shiftStart = 0;
bool telemetry = false;

void newShift() {
  noTone(PIN_BUZZER);
  digitalWrite(PIN_LED_G, LOW);
  digitalWrite(PIN_LED_Y, HIGH);
  digitalWrite(PIN_LED_R, LOW);
  lcd.line(0, "KALIBROVKA...");
  lcd.line(1, "rover rovno!");
  Serial.print("\r\n=== НОВАЯ СМЕНА: калибровка 1 с, ровер должен стоять ровно ===\r\n");
  bool ok = calibrate();
  resetFilter();
  box.reset();
  Serial.print(ok ? "Калибровка OK. Местное g = " : "Калибровка не удалась, оси датчика как есть. g = ");
  serialOut.fix(gLocal, 3);
  Serial.print(" (в земных g)\r\n");
  box.printConfig();
  Serial.print("Смена началась. Старт: ");
  Serial.print(START_SCORE);
  Serial.print(" баллов\r\n");
  shiftStart = millis();
}

void endShift() {
  if (box.ended()) return;
  box.endShift(millis() - shiftStart);
  showGrade();
  drawLcdResult();
}

void help() {
  Serial.print("Команды: e — завершить смену, n — новая смена, t — телеметрия вкл/выкл, h — помощь\r\n");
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
  pinMode(PIN_BTN_END, INPUT_PULLUP);
  pinMode(PIN_BTN_NEW, INPUT_PULLUP);
  pinMode(PIN_LED_G, OUTPUT);
  pinMode(PIN_LED_Y, OUTPUT);
  pinMode(PIN_LED_R, OUTPUT);
  pinMode(PIN_BUZZER, OUTPUT);

  Wire.setSDA(PB9);
  Wire.setSCL(PB8);
  Wire.begin();
  Wire.setClock(400000);

  box.begin(&serialOut);
  lcd.begin();
  lcd.line(0, "LUNNYI AVTOPILOT");
  lcd.line(1, "black box v1");

  Serial.print("\r\n##### ЛУННЫЙ АВТОПИЛОТ — бортовой чёрный ящик #####\r\n");
  if (!mpuBegin()) {
    Serial.print("ОШИБКА: MPU6050 не отвечает по адресу 0x68\r\n");
    lcd.line(0, "MPU6050 ERROR");
    digitalWrite(PIN_LED_R, HIGH);
    while (true) delay(100);
  }
  if (!lcd.ok) Serial.print("(экран LCD 0x27 не найден — работаем без него)\r\n");
  help();
  newShift();
}

void loop() {
  static uint32_t next = 0, lastLcd = 0, lastTel = 0, lastT = 0;
  uint32_t now = millis();

  // Команды из Serial
  while (Serial.available()) {
    char c = Serial.read();
    if (c == 'e' || c == 'E') endShift();
    else if (c == 'n' || c == 'N') newShift();
    else if (c == 't' || c == 'T') { telemetry = !telemetry; Serial.print(telemetry ? "Телеметрия ВКЛ\r\n" : "Телеметрия ВЫКЛ\r\n"); }
    else if (c == 'h' || c == 'H' || c == '?') help();
  }
  if (btnEnd.pressed(now)) endShift();
  if (btnNew.pressed(now)) { newShift(); return; }

  if (box.ended()) return;
  if ((int32_t)(now - next) < 0) return;
  next = now + 1000 / SAMPLE_HZ;

  Imu m;
  if (!mpuRead(m)) return;
  float dt = lastT ? (now - lastT) / 1000.0f : 1.0f / SAMPLE_HZ;
  lastT = now;

  Sample s;
  s.t_ms = now - shiftStart;
  process(m, dt, s);
  box.update(s);
  indicate(box.alert(), now);

  if (now - lastLcd >= 250) { lastLcd = now; drawLcd(s); }

  // Телеметрия для веб-интерфейса, 10 Гц:
  // T,время_мс,крен°,тангаж°,ускорение_g,рывок_g/с,балл,уровень,ax,ay,az
  if (telemetry && now - lastTel >= 100) {
    lastTel = now;
    Serial.print("T,");
    Serial.print(s.t_ms); Serial.print(',');
    serialOut.fix(s.roll, 1); Serial.print(',');
    serialOut.fix(s.pitch, 1); Serial.print(',');
    serialOut.fix(s.acc, 3); Serial.print(',');
    serialOut.fix(s.jerk, 2); Serial.print(',');
    Serial.print(box.score()); Serial.print(',');
    Serial.print((int)box.alert()); Serial.print(',');
    serialOut.fix(lastAx, 3); Serial.print(',');
    serialOut.fix(lastAy, 3); Serial.print(',');
    serialOut.fix(lastAz, 3);
    Serial.print("\r\n");
  }
}
