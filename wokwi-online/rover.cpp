// Сгенерировано tools/make_online.py из src/main.cpp — правьте исходник в репозитории.
// =====================================================================
//  «Лунный автопилот» — бортовой чёрный ящик ровера
//  Плата: ESP32 DevKit v1. Датчик MPU6050 (или HW-290 / GY-87 — на нём тот же MPU6050).
//  На плате — только то, что нужно во время езды: крен, тангаж, ускорение, рывок, штрафы,
//  светофор, пищалка, журнал нарушений и отчёт. Во флеш пишутся сырые показания датчика
//  (lib/blackbox/rawlog.h); графики, маршрут и высоту ноутбук пересчитывает тем же кодом
//  (lib/blackbox/pipeline.cpp, tools/replay).
//
//  Пины (diagram.json): SDA 21, SCL 22, кнопки «Завершить» 32 / «Новая» 33,
//    светодиоды 25 / 26 / 27, зуммер 14, Serial — USB. Wi-Fi и хранение смен — src/modem.cpp,
//    ходовая и радиопульт — src/drive.cpp. Версия для STM32 Blue Pill — в ветке bluepill.
//
//  Команды: e — завершить смену, n — новая смена, d — выгрузить последнюю смену (сырая запись),
//           l — живой поток для страницы, 8/2/4/6/5 — пробная езда, h — помощь
//
//  ВСЕ ПОРОГИ — в include/config.h
// =====================================================================
#include <Arduino.h>
#include <Wire.h>
#include <math.h>
#include "config.h"
#include "blackbox.h"
#include "pipeline.h"
#include "rawlog.h"

// ---------- Пины ----------
const uint32_t PIN_BTN_END = 32;
const uint32_t PIN_BTN_NEW = 33;
const uint32_t PIN_LED_G   = 16;   // RX2
const uint32_t PIN_LED_Y   = 17;   // TX2
const uint32_t PIN_LED_R   = 18;
const uint32_t PIN_BUZZER  = 19;
const uint32_t PIN_SDA     = 21;
const uint32_t PIN_SCL     = 22;

const uint8_t MPU_ADDR = 0x68;

// ---------- Вывод в Serial через интерфейс Out ----------
struct SerialOut : Out {
  void str(const char* s) override { Serial.print(s); }
} serialOut;

BlackBox box;
Pipeline proc;     // датчик → крен, тангаж, ускорение, рывок (lib/blackbox/pipeline.cpp)

// ---------- Модем (Wi-Fi, хранение смен) — реализуется в src/modem.cpp ----------
// Здесь пустые «слабые» версии: без modem.cpp прошивка собирается и работает как раньше.
__attribute__((weak)) void modemSetup() {}
__attribute__((weak)) void modemLoop() {}     // вызывается в каждом loop(), не должен блокировать
// Плата хранит только сырые показания датчика (lib/blackbox/rawlog.h) и журнал нарушений с итогом:
// всё остальное ноутбук пересчитывает тем же кодом (tools/replay)
// Виртуальная плата (tools/virtual_board, -DVBOARD) хранит смену в памяти и задаёт эти четыре сама:
// переопределять «слабые» функции в Windows (MinGW) ненадёжно
#ifndef VBOARD
__attribute__((weak)) void modemShiftStart(const RawHeader&) {}
__attribute__((weak)) void modemRaw(const RawRec&) {}         // каждый отсчёт 50 Гц
__attribute__((weak)) void modemShiftEnded(const BlackBox&, uint32_t) {}
__attribute__((weak)) bool modemDumpSaved(Print&) { return false; }   // последняя смена из флеша
#else
void modemShiftStart(const RawHeader&);
void modemRaw(const RawRec&);
void modemShiftEnded(const BlackBox&, uint32_t);
bool modemDumpSaved(Print&);
#endif
__attribute__((weak)) void modemSample(const BlackBox&, const Sample&) {}
// Ходовая и радиопульт — src/drive.cpp (без него ровер работает как раньше, только ящик)
__attribute__((weak)) void driveSetup() {}
__attribute__((weak)) void driveLoop() {}    // каждый loop(), не блокирует
__attribute__((weak)) void driveStop() {}
__attribute__((weak)) void driveTest(char) {}  // пробная езда с клавиатуры: 8 2 4 6, 5 — стоп
// подсказка навигации: знак газа на пульте (−1/0/+1) или NAV_HINT_NONE, если пульта нет
__attribute__((weak)) int8_t driveHint() { return NAV_HINT_NONE; }
void boxCommand(char c);                      // для модема: 'e' — завершить смену, 'n' — новая

// =====================================================================
//  I2C через стандартную библиотеку Wire (SDA 21, SCL 22)
// =====================================================================
bool i2cBegin() {
  bool ok = Wire.begin(PIN_SDA, PIN_SCL);
  Wire.setClock(100000);
  return ok;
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
  // STOP, затем отдельное чтение (без повторного старта): MPU6050 помнит адрес регистра
  if (Wire.endTransmission() != 0) return false;
  if (Wire.requestFrom(addr, (uint8_t)n) != n) return false;
  for (uint16_t i = 0; i < n; i++) buf[i] = Wire.read();
  return true;
}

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

void buzzTick(uint32_t now) {
  if (bzUntil && (int32_t)(now - bzUntil) >= 0) buzzOff();
}

// =====================================================================
//  MPU6050
// =====================================================================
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

// raw: ax, ay, az, gx, gy, gz — регистры как есть (их же пишет сырая запись смены)
bool mpuRead(int16_t raw[6]) {
  uint8_t b[14];
  if (!i2cReadRegs(MPU_ADDR, 0x3B, b, 14)) return false;
  int16_t r[7];
  for (int i = 0; i < 7; i++) r[i] = (int16_t)((b[2 * i] << 8) | b[2 * i + 1]);
  for (int i = 0; i < 3; i++) { raw[i] = r[i]; raw[3 + i] = r[4 + i]; }   // r[3] — температура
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
// калибровка смены живёт в proc.cal (её же пишет заголовок сырой записи)
float (&R)[3][3] = proc.cal.R;
float& gLocal = proc.cal.gLocal;
float (&gyroBias)[3] = proc.cal.gyroBias;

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
    int16_t r[6];
    if (mpuRead(r)) {
      for (int i = 0; i < 3; i++) { sa[i] += r[i] / MPU_ACC_LSB; sw[i] += r[3 + i] / MPU_GYRO_LSB; }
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

uint32_t lastRecT = 0;      // t_ms прошлого отсчёта в сырой записи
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
    serialOut.str(","); serialOut.num(s.dir);
    serialOut.str(","); serialOut.num(lroundf(s.x * 1000));   // положение от старта, мм
    serialOut.str(","); serialOut.num(lroundf(s.y * 1000));
    serialOut.str(","); serialOut.num(lroundf(s.z * 1000));
    serialOut.str(","); serialOut.num(lroundf(s.v * 1000));   // скорость, мм/с
    serialOut.str("\r\n");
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
  proc.reset();
  box.reset();
  serialOut.str(ok ? "Калибровка OK. Местное g = " : "Калибровка не удалась, оси датчика как есть. g = ");
  serialOut.fix(gLocal, 3);
  serialOut.str(" (в земных g)\r\n");
  box.printConfig();
  serialOut.str("Смена началась. Старт: ");
  serialOut.num(START_SCORE);
  serialOut.str(" баллов\r\n");
  shiftStart = millis();
  lastSampleT = 0;
  lastRecT = 0;
  RawHeader h;
  memcpy(h.magic, LRR_MAGIC, 4);
  h.version = 1; h.hz = SAMPLE_HZ; h.gLocal = gLocal;
  for (int i = 0; i < 9; i++) h.R[i] = R[i / 3][i % 3];
  for (int i = 0; i < 3; i++) h.gyroBias[i] = gyroBias[i];
  h.reserved = 0;
  modemShiftStart(h);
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
  modemShiftEnded(box, endT);       // ESP32: сырая запись + журнал во флеш; графики и маршрут считает ноутбук
}

void help();

void command(char c) {
  if (c == 'e' || c == 'E') endShift();
  else if (c == 'n' || c == 'N') newShift();
  else if (c == 'd' || c == 'D' || c == 'f' || c == 'F') {
    // последняя сохранённая смена: сырая запись в base64 + журнал платы (RAW,BEGIN…RAW,END),
    // ноутбук пересчитывает её тем же кодом (tools/replay). Выгрузка занимает секунды —
    // во время смены она сорвала бы отсчёты
    if (!box.ended()) serialOut.str("Выгрузка доступна после завершения смены: сначала e (кнопка «Завершить смену»), потом d\r\n");
    else if (!modemDumpSaved(Serial)) serialOut.str("Во флеше нет сохранённых смен\r\n");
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
  serialOut.str("Команды: e — завершить смену, n — новая смена, d — выгрузить последнюю смену (пересчёт на ноутбуке), l — живой поток вкл/выкл, 8/2/4/6/5 — пробная езда 1 с (вперёд/назад/влево/вправо/стоп), h — помощь\r\n");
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
bool mpuOk = false;   // MPU6050 ответил (без него ящик ждёт датчик, а Wi-Fi работает)
void mpuMissing() {
  serialOut.str("ОШИБКА: MPU6050 не отвечает по адресу 0x68 — проверьте SDA 21, SCL 22, питание 3V3 и GND. "
                "Красный мигает, пробую раз в секунду; Wi-Fi работает\r\n");
}

void setup() {
  Serial.begin(115200);
  pinMode(PIN_BTN_END, INPUT_PULLUP);
  pinMode(PIN_BTN_NEW, INPUT_PULLUP);
  pinMode(PIN_LED_G, OUTPUT);
  pinMode(PIN_LED_Y, OUTPUT);
  pinMode(PIN_LED_R, OUTPUT);

  if (!i2cBegin()) serialOut.str("ОШИБКА: не удалось запустить I2C\r\n");
  if (!buzzerBegin(PIN_BUZZER)) serialOut.str("(на пине зуммера нет таймера — работаем без звука)\r\n");

  box.begin(&serialOut);

  serialOut.str("\r\n##### ЛУННЫЙ АВТОПИЛОТ — бортовой чёрный ящик #####\r\n");
  // Wi-Fi и пульт поднимаются всегда, даже без датчика: по Wi-Fi видно, что плата жива,
  // а сохранённые смены можно забрать
  modemSetup();
  driveSetup();                     // после modemSetup: ESP-NOW работает поверх уже поднятого Wi-Fi
  help();
  mpuOk = mpuBegin();
  if (mpuOk) newShift();
  else mpuMissing();
}

void loop() {
  static uint32_t next = 0;
  uint32_t now = millis();
  buzzTick(now);
  modemLoop();
  driveLoop();

  // Датчика не было при включении: пробуем раз в секунду, нашёлся — сразу новая смена
  if (!mpuOk) {
    while (Serial.available()) Serial.read();
    static uint32_t retryAt = 0;
    if ((int32_t)(now - retryAt) >= 0) {
      retryAt = now + 1000;
      static bool blink = false;
      blink = !blink;
      digitalWrite(PIN_LED_R, blink);                     // мигает красный: датчика нет
      if (mpuBegin()) {
        mpuOk = true;
        digitalWrite(PIN_LED_R, LOW);
        serialOut.str("MPU6050 найден\r\n");
        newShift();
      }
    }
    return;
  }

  // Команды с компьютера — одной буквой
  while (Serial.available()) command(Serial.read());
  if (btnEnd.pressed(now)) endShift();
  if (btnNew.pressed(now)) { newShift(); return; }

  if (box.ended()) return;
  if ((int32_t)(now - next) < 0) return;
  next = now + 1000 / SAMPLE_HZ;

  int16_t raw[6];
  static uint16_t readFails = 0;
  if (!mpuRead(raw)) {
    if (++readFails == SAMPLE_HZ) serialOut.str("ОШИБКА: MPU6050 не читается уже 1 с — проверьте провода SDA/SCL\r\n");
    return;
  }
  readFails = 0;
  float dt = lastSampleT ? (now - lastSampleT) / 1000.0f : 1.0f / SAMPLE_HZ;
  if (dt > 0.1f) dt = 1.0f / SAMPLE_HZ;     // пропуск (новая смена, сбой чтения) — не интегрируем паузу
  lastSampleT = now;

  Sample s;
  s.t_ms = now - shiftStart;
  int8_t hint = driveHint();
  proc.step(raw, dt, hint, s);
  box.update(s);
  // сырая запись: ровно то, из чего ноутбук пересчитает этот отсчёт (tools/replay)
  RawRec rr;
  for (int i = 0; i < 6; i++) rr.raw[i] = raw[i];
  rr.dms = (uint16_t)(s.t_ms - lastRecT < 65000 ? s.t_ms - lastRecT : 65000);
  rr.hint = hint; rr.flags = 0;
  lastRecT = s.t_ms;
  modemRaw(rr);
  modemSample(box, s);              // ESP32: живой режим по Wi-Fi (src/modem.cpp)
  liveSample(s);                    // живой поток в Serial (команда l)
  // Опрокидывание обнуляет балл, но смену не закрывает и управление не отбирает:
  // ровер можно поставить на колёса и ехать дальше, смена заканчивается только кнопкой «К»
  indicate(box.alert(), now);
}

