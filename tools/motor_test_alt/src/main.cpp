// Тест моторов L298N: полный ход вперёд на оба мотора, БЕЗ ШИМ — постоянные уровни HIGH/LOW.
// Пины как в основной прошивке: левый IN1 = D25, IN2 = D26; правый IN3 = D27, IN4 = D14.
// Левый мотор развёрнут так же, как в прошивке (MOT_DIR = -1): вперёд для него — IN1 LOW, IN2 HIGH.
// ENA/ENB и 5V EN на L298N — перемычки надеты. Раз в секунду строка в Serial 115200.
#include <Arduino.h>

const uint8_t IN1 = 25, IN2 = 26, IN3 = 27, IN4 = 14;

void setup() {
  Serial.begin(115200);
  pinMode(IN1, OUTPUT); pinMode(IN2, OUTPUT); pinMode(IN3, OUTPUT); pinMode(IN4, OUTPUT);
  digitalWrite(IN1, LOW);  digitalWrite(IN2, HIGH);   // левый вперёд (развёрнут)
  digitalWrite(IN3, HIGH); digitalWrite(IN4, LOW);    // правый вперёд
}

void loop() {
  Serial.printf("[%6.0f с] полный ход: D25=0 D26=1 (левый), D27=1 D14=0 (правый)\r\n", millis() / 1000.0f);
  delay(1000);
}
