// =====================================================================
//  Радиопульт лунного ровера — ESP32 DevKit V1, джойстик KY-023, ESP-NOW
//
//  Подключение:
//    KY-023  VRx → GPIO34, VRy → GPIO35, SW → GPIO32, +5V → 3V3 (!), GND → GND
//    Кнопка «Н» (новая смена)  KY-004  S → GPIO33, − → GND
//    Кнопка «К» (конец смены)  KY-004  S → GPIO25, − → GND
//    Светодиод «СВЯЗЬ» GPIO26 → 220 Ом → анод, катод → GND
//  Питание — пауэрбанк в USB платы.
//
//  Джойстик: вперёд/назад — газ, влево/вправо — руль. Нажатие на джойстик — медленно/быстро.
//  «СВЯЗЬ»: горит — ровер отвечает; мигает часто — у ровера сейчас нарушение;
//  мигает редко — смена завершена; не горит — связи нет (ровер сам остановится через 0,3 с).
//
//  Джойстик в корпусе стоит штырями назад, оси могут быть повёрнуты. Проверка: Serial 115200,
//  пульт раз в 0,5 с печатает сырые значения и итоговые газ/руль. Если газ на «вперёд»
//  отрицательный или руль перепутан с газом — поправьте SWAP_XY / INV_THR / INV_STEER ниже.
// =====================================================================
#include <Arduino.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include "rc_proto.h"

// ---------- Настройка осей джойстика ----------
#define SWAP_XY    1     // 1 — газ берётся с VRx, руль с VRy (джойстик повёрнут на 90°)
#define INV_THR    0     // 1 — перевернуть газ
#define INV_STEER  0     // 1 — перевернуть руль
#define DEADZONE   0.08f // мёртвая зона у центра (доля хода)

const int PIN_VRX = 34, PIN_VRY = 35, PIN_SW = 32;
const int PIN_BTN_NEW = 33, PIN_BTN_END = 25, PIN_LED = 26;

const uint8_t BCAST[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
int cx = 2048, cy = 2048;          // центр джойстика (меряется при включении)
volatile uint32_t ackAt = 0;
volatile uint8_t ackAlert = 0, ackEnded = 0, ackScore = 100;
uint8_t seq = 0, nNew = 0, nEnd = 0;
bool fast = false;

struct Btn {                       // кнопка с антидребезгом, true в момент нажатия
  int pin; bool last = true; uint32_t t = 0;
  bool pressed(uint32_t now) {
    bool v = digitalRead(pin);
    if (v != last && now - t > 30) { t = now; last = v; return v == LOW; }
    return false;
  }
};
Btn bNew{PIN_BTN_NEW}, bEnd{PIN_BTN_END}, bSw{PIN_SW};

void onRecv(const esp_now_recv_info_t*, const uint8_t* data, int len) {
  if (len != sizeof(RcAck)) return;
  const RcAck* a = (const RcAck*)data;
  if (a->magic != RC_MAGIC || a->id != RC_ID) return;
  ackScore = a->score; ackAlert = a->alert; ackEnded = a->ended;
  ackAt = millis();
}

int readAvg(int pin) {
  long s = 0;
  for (int i = 0; i < 8; i++) s += analogRead(pin);
  return s / 8;
}

// сырое значение → −1…1 с мёртвой зоной; ход в каждую сторону от центра свой
float axis(int raw, int center) {
  float v = raw >= center ? (raw - center) / float(4095 - center) : (raw - center) / float(center);
  if (fabsf(v) < DEADZONE) return 0;
  v = (fabsf(v) - DEADZONE) / (1 - DEADZONE) * (v > 0 ? 1 : -1);
  return v > 1 ? 1 : v < -1 ? -1 : v;
}

void setup() {
  Serial.begin(115200);
  pinMode(PIN_SW, INPUT_PULLUP);
  pinMode(PIN_BTN_NEW, INPUT_PULLUP);
  pinMode(PIN_BTN_END, INPUT_PULLUP);
  pinMode(PIN_LED, OUTPUT);
  analogReadResolution(12);
  // центр джойстика: не трогайте его 0,3 с после включения
  long sx = 0, sy = 0;
  for (int i = 0; i < 16; i++) { sx += readAvg(PIN_VRX); sy += readAvg(PIN_VRY); delay(20); }
  cx = sx / 16; cy = sy / 16;
  if (cx < 1000 || cx > 3100) cx = 2048;   // джойстик отклонён при включении — берём середину
  if (cy < 1000 || cy > 3100) cy = 2048;

  WiFi.mode(WIFI_STA);
  esp_wifi_set_channel(RC_CHANNEL, WIFI_SECOND_CHAN_NONE);
  if (esp_now_init() != ESP_OK) {
    Serial.println("ESP-NOW не запустился");
    while (true) { digitalWrite(PIN_LED, millis() / 100 % 2); delay(10); }
  }
  esp_now_register_recv_cb(onRecv);
  esp_now_peer_info_t p = {};
  memcpy(p.peer_addr, BCAST, 6);
  p.channel = 0;
  p.ifidx = WIFI_IF_STA;
  esp_now_add_peer(&p);
  Serial.printf("Пульт ровера №%d, канал %d. Центр джойстика %d / %d\r\n", RC_ID, RC_CHANNEL, cx, cy);
}

void loop() {
  static uint32_t next = 0, nextLog = 0;
  uint32_t now = millis();
  if (bNew.pressed(now)) nNew++;
  if (bEnd.pressed(now)) nEnd++;
  if (bSw.pressed(now)) { fast = !fast; Serial.println(fast ? "Быстрый режим" : "Медленный режим"); }

  // светодиод «СВЯЗЬ»
  bool link = ackAt && now - ackAt <= RC_TIMEOUT_MS;
  bool led = link;
  if (link && ackAlert >= 2) led = now / 100 % 2;        // нарушение — часто
  else if (link && ackEnded) led = now / 500 % 2;        // смена завершена — редко
  digitalWrite(PIN_LED, led);

  if ((int32_t)(now - next) < 0) return;
  next = now + RC_PERIOD_MS;

  int rx = readAvg(PIN_VRX), ry = readAvg(PIN_VRY);
  float ax = axis(rx, cx), ay = axis(ry, cy);
  float thr = SWAP_XY ? ax : ay, steer = SWAP_XY ? ay : ax;
  if (INV_THR) thr = -thr;
  if (INV_STEER) steer = -steer;

  RcCmd c{RC_MAGIC, RC_ID, seq++, (int8_t)lroundf(thr * 100), (int8_t)lroundf(steer * 100),
          (uint8_t)(fast ? RC_FAST : 0), nNew, nEnd};
  esp_now_send(BCAST, (const uint8_t*)&c, sizeof(c));

  if ((int32_t)(now - nextLog) >= 0) {
    nextLog = now + 500;
    Serial.printf("VRx %4d VRy %4d → газ %+4d руль %+4d %s | ровер: %s, балл %d\r\n", rx, ry, c.thr, c.steer,
                  fast ? "быстро" : "медленно", link ? "связь" : "НЕТ СВЯЗИ", ackScore);
  }
}
