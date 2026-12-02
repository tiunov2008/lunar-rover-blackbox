// =====================================================================
//  drive.cpp — ходовая ровера: приём команд радиопульта (ESP-NOW) и моторы
//
//  Пока только передний привод: 2 мотора TT 1:90 на передних колёсах, драйвер L298N.
//    левый передний   IN1 → GPIO16, IN2 → GPIO17   (выход OUT1/OUT2)
//    правый передний  IN3 → GPIO18, IN4 → GPIO19   (выход OUT3/OUT4)
//    ENA и ENB — на перемычках (всегда включены), скорость задаёт ШИМ на IN.
//  Средние и задние колёса катятся свободно. Подключение и питание L298N — в remote/README.md.
//  Поворот: левое и правое переднее крутятся с разной скоростью, на месте — в разные стороны.
//  Те же входы у L9110S и DRV8833 — прошивка подходит и для них.
//  Связь пропала дольше RC_TIMEOUT_MS — моторы стоп. Во время калибровки и после
//  опрокидывания моторы тоже стоят.
// =====================================================================
#ifdef ARDUINO_ARCH_ESP32
#include <Arduino.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include "config.h"
#include "blackbox.h"
#include "nav.h"
#include "rc_proto.h"

extern BlackBox box;
void boxCommand(char c);

#ifndef DRIVE_ENABLE
#define DRIVE_ENABLE 1
#endif

namespace {
const int N_MOT = 2;
const uint8_t MOT_PINS[N_MOT][2] = {{16, 17}, {18, 19}};   // левый передний, правый передний
// Направление моторов: −1 — мотор подключён «наоборот» (на этом ровере левый). Перепутан мотор —
// поменяйте знак здесь или два провода на клеммах OUT L298N
const int8_t MOT_DIR[N_MOT] = {-1, 1};
const uint32_t PWM_HZ = 1000;      // TT-моторы на низкой частоте тянут лучше
const int MIN_DUTY = 110;          // ниже ~45% мотор TT через L298N (падение ~2 В) не трогается: малый газ сразу отсюда (из 255)
const float STEER_GAIN = 0.8f;     // насколько руль разводит скорости передних колёс

volatile bool     rxNew = false;
volatile bool     rxWeb = false;   // последняя команда пришла с телефона (веб-пульт), а не по ESP-NOW
volatile uint32_t rxAt = 0;        // millis() последней команды (0 — ещё не было)
RcCmd             rx;              // последняя команда (копируется в колбэке)
portMUX_TYPE      rxMux = portMUX_INITIALIZER_UNLOCKED;
bool              haveCounters = false;
uint8_t           lastNew = 0, lastEnd = 0;
bool              linkUp = false;
const uint8_t     BCAST[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
bool              nowOk = false;
volatile int8_t   thrSign = 0;     // газ последней команды, −100…100 % (для навигации)

void motor(int i, int v) {         // v: −255…255
  v *= MOT_DIR[i];
  int a = v > 0 ? v : 0, b = v < 0 ? -v : 0;
  ledcWrite(MOT_PINS[i][0], a);
  ledcWrite(MOT_PINS[i][1], b);
}

int duty(float x) {                // x: −1…1 → скважность с учётом порога трогания
  if (x > 1) x = 1;
  if (x < -1) x = -1;
  if (fabsf(x) < 0.02f) return 0;
  int d = MIN_DUTY + (int)((255 - MIN_DUTY) * fabsf(x));
  return x > 0 ? d : -d;
}

void onRecv(const esp_now_recv_info_t*, const uint8_t* data, int len) {
  if (len != sizeof(RcCmd)) return;
  const RcCmd* c = (const RcCmd*)data;
  if (c->magic != RC_MAGIC || c->id != RC_ID) return;
  portENTER_CRITICAL(&rxMux);
  rx = *c;
  rxAt = millis();
  rxNew = true;
  rxWeb = false;
  portEXIT_CRITICAL(&rxMux);
}
}  // namespace

// Команда с телефона (веб-пульт в src/modem.cpp): кладётся туда же, куда пакет радиопульта,
// и дальше идёт тем же путём: смешение газа и руля, тайм-аут RC_TIMEOUT_MS, стоп при опрокидывании.
// Счётчики «Н»/«К» не трогаем: кнопки смены телефон шлёт отдельно (boxCommand).
void driveWeb(int8_t thr, int8_t steer, uint8_t flags) {
  portENTER_CRITICAL(&rxMux);
  rx.magic = RC_MAGIC; rx.id = RC_ID;
  rx.thr = thr; rx.steer = steer; rx.flags = flags;
  rx.seq++;
  rxAt = millis();
  rxNew = true;
  rxWeb = true;
  portEXIT_CRITICAL(&rxMux);
}

void driveStop() {
  for (int i = 0; i < N_MOT; i++) motor(i, 0);
  thrSign = 0;
}

// Подсказка инерциальной навигации (lib/blackbox/nav.cpp): пульт или телефон на связи — газ в %
// (0 — моторы стоят, редуктор 1:48 держит ровер; знак — направление), без пульта — подсказки нет
int8_t driveHint() {
  if (!linkUp) return NAV_HINT_NONE;
  return thrSign;
}

void driveSetup() {
#if DRIVE_ENABLE
  for (int i = 0; i < N_MOT; i++)
    for (int k = 0; k < 2; k++) ledcAttach(MOT_PINS[i][k], PWM_HZ, 8);
  driveStop();
  if (WiFi.getMode() == WIFI_OFF) WiFi.mode(WIFI_STA);    // Wi-Fi-точка выключена (WIFI_ENABLE 0)
  if (WiFi.getMode() == WIFI_STA) esp_wifi_set_channel(RC_CHANNEL, WIFI_SECOND_CHAN_NONE);
  if (esp_now_init() != ESP_OK) { Serial.println("[пульт] ESP-NOW не запустился — управление недоступно"); return; }
  esp_now_register_recv_cb(onRecv);
  esp_now_peer_info_t p = {};
  memcpy(p.peer_addr, BCAST, 6);
  p.channel = 0;                                          // текущий канал
  p.ifidx = (WiFi.getMode() & WIFI_AP) ? WIFI_IF_AP : WIFI_IF_STA;
  p.encrypt = false;
  esp_now_add_peer(&p);
  nowOk = true;
  Serial.printf("[пульт] жду пульт №%d на канале %d (ESP-NOW)\r\n", RC_ID, RC_CHANNEL);
#endif
}

// газ и руль −1…1 → два передних мотора
void mix(float t, float s) {
  s *= STEER_GAIN;
  motor(0, duty(t + s));     // левый передний
  motor(1, duty(t - s));     // правый передний
}

// Пробная езда без пульта (Wokwi, проверка проводки): команды в Serial
// 8 — вперёд, 2 — назад, 4 — влево на месте, 6 — вправо на месте, 5 — стоп. Каждая длится 1 с.
uint32_t testUntil = 0;
float testT = 0, testS = 0;

void driveTest(char k) {
  testT = testS = 0;
  switch (k) {
    case '8': testT = 0.6f; break;
    case '2': testT = -0.6f; break;
    case '4': testS = -0.8f; break;
    case '6': testS = 0.8f; break;
    default: testUntil = 0; driveStop(); Serial.println("[ходовая] стоп"); return;
  }
  testUntil = millis() + 1000;
  if (testUntil == 0) testUntil = 1;
  Serial.printf("[ходовая] проба 1 с: газ %+.1f, руль %+.1f\r\n", testT, testS);
}

void driveLoop() {
  uint32_t now = millis();
  if (testUntil) {                                         // идёт пробная езда с клавиатуры
    if ((int32_t)(now - testUntil) >= 0) { testUntil = 0; driveStop(); }
    else { mix(testT, testS); return; }
  }
  RcCmd c;
  bool fresh, web;
  uint32_t at;
  portENTER_CRITICAL(&rxMux);
  c = rx; fresh = rxNew; rxNew = false; at = rxAt; web = rxWeb;
  portEXIT_CRITICAL(&rxMux);

  bool alive = at && now - at <= RC_TIMEOUT_MS;
  if (alive != linkUp) {
    linkUp = alive;
    Serial.println(alive ? (web ? "[пульт] телефон на связи" : "[пульт] связь есть") : "[пульт] связь потеряна — стоп");
  }
  if (!alive) { driveStop(); return; }
  if (!fresh) return;

  // ответ пульту: он горит «СВЯЗЬ» и знает балл
  if (!web) {
    if (nowOk) {
      RcAck a{RC_MAGIC, RC_ID, c.seq, (uint8_t)box.score(), (uint8_t)box.alert(), (uint8_t)box.ended()};
      esp_now_send(BCAST, (const uint8_t*)&a, sizeof(a));
    }
    // кнопки «Н» и «К»: реагируем на изменение счётчика
    if (!haveCounters) { lastNew = c.nNew; lastEnd = c.nEnd; haveCounters = true; }
    if (c.nEnd != lastEnd) { lastEnd = c.nEnd; boxCommand('e'); }
    if (c.nNew != lastNew) { lastNew = c.nNew; driveStop(); boxCommand('n'); return; }
  }

  float k = (c.flags & RC_FAST) ? 1.0f : 0.5f;
  float t = c.thr / 100.0f * k, s = c.steer / 100.0f * k;
  mix(t, s);
  // газ для навигации, %: поворот на месте (газ 0) — продольной скорости нет
  thrSign = duty(t) == 0 ? 0 : (int8_t)constrain(lroundf(t * 100), -100, 100);
}
#endif
