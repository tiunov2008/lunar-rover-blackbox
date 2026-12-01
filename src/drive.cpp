// =====================================================================
//  drive.cpp — ходовая ровера: приём команд радиопульта (ESP-NOW) и моторы
//
//  Моторы TT 1:90, драйверы L9110S (или DRV8833 — те же входы IN1/IN2), три группы:
//    левый передний   IA → GPIO16, IB → GPIO17   (драйвер 1, канал A)
//    правый передний  IA → GPIO18, IB → GPIO19   (драйвер 1, канал B)
//    средняя + задняя IA → GPIO23, IB → GPIO2    (драйвер 2: каналы A и B входами параллельно,
//                                                  у каждого мотора свой канал)
//  Питание драйверов VCC — от батареи 4×AA (4,8 В), GND общий с ESP32.
//  Поворот передними колёсами: левое и правое переднее крутятся с разной скоростью,
//  на месте — в разные стороны.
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
#include "rc_proto.h"

extern BlackBox box;
void boxCommand(char c);

#ifndef DRIVE_ENABLE
#define DRIVE_ENABLE 1
#endif

namespace {
const uint8_t MOT_PINS[3][2] = {{16, 17}, {18, 19}, {23, 2}};   // левый пер., правый пер., задние (GPIO13 — одометрия KY-010, GPIO4 — датчик удара KY-002)
const uint32_t PWM_HZ = 1000;      // TT-моторы на низкой частоте тянут лучше
const int MIN_DUTY = 90;           // ниже ~35% мотор TT не трогается: малый газ сразу отсюда (из 255)
const float STEER_GAIN = 0.8f;     // насколько руль разводит скорости передних колёс

volatile bool     rxNew = false;
volatile uint32_t rxAt = 0;        // millis() последней команды (0 — ещё не было)
RcCmd             rx;              // последняя команда (копируется в колбэке)
portMUX_TYPE      rxMux = portMUX_INITIALIZER_UNLOCKED;
bool              haveCounters = false;
uint8_t           lastNew = 0, lastEnd = 0;
bool              linkUp = false;
const uint8_t     BCAST[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
bool              nowOk = false;

void motor(int i, int v) {         // v: −255…255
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
  portEXIT_CRITICAL(&rxMux);
}
}  // namespace

void driveStop() {
  for (int i = 0; i < 3; i++) motor(i, 0);
}

void driveSetup() {
#if DRIVE_ENABLE
  for (int i = 0; i < 3; i++)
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

void driveLoop() {
  if (!nowOk) return;
  uint32_t now = millis();
  RcCmd c;
  bool fresh;
  uint32_t at;
  portENTER_CRITICAL(&rxMux);
  c = rx; fresh = rxNew; rxNew = false; at = rxAt;
  portEXIT_CRITICAL(&rxMux);

  bool alive = at && now - at <= RC_TIMEOUT_MS;
  if (alive != linkUp) {
    linkUp = alive;
    Serial.println(alive ? "[пульт] связь есть" : "[пульт] связь потеряна — стоп");
  }
  if (!alive || box.overturned()) { driveStop(); return; }
  if (!fresh) return;

  // ответ пульту: он горит «СВЯЗЬ» и знает балл
  RcAck a{RC_MAGIC, RC_ID, c.seq, (uint8_t)box.score(), (uint8_t)box.alert(), (uint8_t)box.ended()};
  esp_now_send(BCAST, (const uint8_t*)&a, sizeof(a));

  // кнопки «Н» и «К»: реагируем на изменение счётчика
  if (!haveCounters) { lastNew = c.nNew; lastEnd = c.nEnd; haveCounters = true; }
  if (c.nEnd != lastEnd) { lastEnd = c.nEnd; boxCommand('e'); }
  if (c.nNew != lastNew) { lastNew = c.nNew; driveStop(); boxCommand('n'); return; }

  float k = (c.flags & RC_FAST) ? 1.0f : 0.5f;
  float t = c.thr / 100.0f * k, s = c.steer / 100.0f * k * STEER_GAIN;
  motor(0, duty(t + s));     // левый передний
  motor(1, duty(t - s));     // правый передний
  motor(2, duty(t));         // задние оси
}
#endif
