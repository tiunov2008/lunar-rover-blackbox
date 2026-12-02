// Тест моторов L298N на пинах D25/D26/D27/D14 (ESP32 DevKit V1).
// IN1 = GPIO25 — ШИМ 200/255, IN2 = GPIO26 — LOW  → мотор на OUT1/OUT2 крутится
// IN3 = GPIO27 — ШИМ 200/255, IN4 = GPIO14 — LOW  → мотор на OUT3/OUT4 крутится
// ШИМ 1 кГц, 8 бит. ENA/ENB и 5V EN на L298N — перемычки надеты. Раз в секунду строка в Serial 115200.
#include <Arduino.h>

const uint8_t IN1 = 25, IN2 = 26, IN3 = 27, IN4 = 14;
const int SPEED = 200;

void setup() {
  Serial.begin(115200);
  pinMode(IN2, OUTPUT); digitalWrite(IN2, LOW);
  pinMode(IN4, OUTPUT); digitalWrite(IN4, LOW);
  ledcAttach(IN1, 1000, 8); ledcWrite(IN1, SPEED);
  ledcAttach(IN3, 1000, 8); ledcWrite(IN3, SPEED);
  Serial.println("\r\nТест моторов: IN1=D25 ШИМ, IN2=D26 LOW, IN3=D27 ШИМ, IN4=D14 LOW");
}

void loop() {
  Serial.printf("[%6.0f с] IN1=D25 ШИМ %d/255, IN2=D26 0, IN3=D27 ШИМ %d/255, IN4=D14 0\r\n",
                millis() / 1000.0f, SPEED, SPEED);
  delay(1000);
}
