// Мини-прошивка ровера: радиопульт (ESP-NOW, include/rc_proto.h) → полный ход вперёд.
// Джойстик отклонён больше чем на 15 % в любую сторону или нажата кнопка «Н»/«К» — оба мотора
// вперёд на полную (постоянные уровни, без ШИМ). Отпустил — стоп. Нет пакетов 300 мс — стоп.
// Моторы: левый IN1 = D25, IN2 = D26; правый IN3 = D27, IN4 = D14 (как в основной прошивке,
// левый развёрнут: вперёд — IN1 0, IN2 1). Ровер отвечает пульту, у пульта горит «СВЯЗЬ».
#include <Arduino.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <esp_now.h>
#include "rc_proto.h"

const uint8_t IN1 = 25, IN2 = 26, IN3 = 27, IN4 = 14;
const uint8_t BCAST[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
const uint32_t BTN_HOLD_MS = 1000;   // нажатие кнопки — ехать 1 с

volatile uint32_t rxAt = 0, btnUntil = 0;
volatile bool stick = false;
volatile uint8_t lastNew = 0, lastEnd = 0, lastSeq = 0;
volatile bool haveCnt = false, needAck = false;

void forward(bool on) {
  digitalWrite(IN1, LOW);  digitalWrite(IN2, on ? HIGH : LOW);   // левый (развёрнут)
  digitalWrite(IN3, on ? HIGH : LOW); digitalWrite(IN4, LOW);    // правый
}

void onRecv(const esp_now_recv_info_t*, const uint8_t* data, int len) {
  if (len != sizeof(RcCmd)) return;
  const RcCmd* c = (const RcCmd*)data;
  if (c->magic != RC_MAGIC || c->id != RC_ID) return;
  uint32_t now = millis();
  rxAt = now;
  stick = abs(c->thr) > 15 || abs(c->steer) > 15;
  if (haveCnt && (c->nNew != lastNew || c->nEnd != lastEnd)) btnUntil = now + BTN_HOLD_MS;
  lastNew = c->nNew; lastEnd = c->nEnd; haveCnt = true;
  lastSeq = c->seq; needAck = true;
}

void setup() {
  Serial.begin(115200);
  pinMode(IN1, OUTPUT); pinMode(IN2, OUTPUT); pinMode(IN3, OUTPUT); pinMode(IN4, OUTPUT);
  forward(false);
  WiFi.mode(WIFI_STA);
  esp_wifi_set_channel(RC_CHANNEL, WIFI_SECOND_CHAN_NONE);
  if (esp_now_init() != ESP_OK) { Serial.println("ESP-NOW не запустился"); return; }
  esp_now_register_recv_cb(onRecv);
  esp_now_peer_info_t p = {};
  memcpy(p.peer_addr, BCAST, 6);
  p.channel = 0; p.ifidx = WIFI_IF_STA; p.encrypt = false;
  esp_now_add_peer(&p);
  Serial.println("\r\nМини-прошивка: нажми что-нибудь на пульте — ровер едет вперёд");
}

void loop() {
  uint32_t now = millis();
  bool link = rxAt && now - rxAt <= RC_TIMEOUT_MS;
  bool go = link && (stick || (int32_t)(btnUntil - now) > 0);
  static bool was = false;
  if (go != was) { forward(go); was = go; Serial.println(go ? "ЕДУ вперёд" : "стоп"); }
  if (needAck) {
    needAck = false;
    RcAck a{RC_MAGIC, RC_ID, lastSeq, 100, 0, 0};
    esp_now_send(BCAST, (const uint8_t*)&a, sizeof(a));
  }
  static uint32_t pr = 0;
  if (now - pr >= 1000) { pr = now; Serial.printf("[%5lu с] пульт %s, %s\r\n", now / 1000, link ? "на связи" : "нет связи", go ? "едет" : "стоит"); }
  delay(5);
}
