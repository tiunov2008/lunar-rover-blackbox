// Тест моторов ровера (ESP32 DevKit V1 + L298N).
// Оба мотора крутятся вперёд с момента включения, без остановок. Раз в секунду — строка в Serial 115200.
// Пины те же, что в основной прошивке: левый IN1/IN2 = D25/D26, правый IN3/IN4 = D27/D14, ENA/ENB — перемычки.
// MOT_DIR тот же, что в src/drive.cpp (левый развёрнут): при «вперёд» оба колеса должны ехать вперёд.
// Если какое-то крутится назад — поменяйте его знак здесь и в src/drive.cpp.
#include <Arduino.h>

const uint8_t PINS[2][2] = {{25, 26}, {27, 14}};   // левый, правый
const int8_t  MOT_DIR[2] = {-1, 1};
const int     SPEED = 200;                          // скважность из 255 (TT через L298N трогается от ~110)

void motor(int i, int v) {
  v *= MOT_DIR[i];
  ledcWrite(PINS[i][0], v > 0 ? v : 0);
  ledcWrite(PINS[i][1], v < 0 ? -v : 0);
}

void setup() {
  Serial.begin(115200);
  for (auto& m : PINS)
    for (uint8_t p : m) ledcAttach(p, 1000, 8);    // ШИМ 1 кГц, 8 бит
#ifdef ONLY_RIGHT
  motor(0, 0); motor(1, SPEED);                    // D25 = 0, D26 = 0, D27 = ШИМ, D14 = 0
  Serial.println("\r\nТест моторов: крутится только ПРАВЫЙ (D27 ШИМ, D25/D26/D14 = 0)");
#else
  motor(0, SPEED); motor(1, SPEED);
  Serial.println("\r\nТест моторов: оба крутятся вперёд без остановок");
#endif
}

void loop() {
#ifdef ONLY_RIGHT
  Serial.printf("[%6.0f с] правый вперёд, скважность %d/255\r\n", millis() / 1000.0f, SPEED);
#else
  Serial.printf("[%6.0f с] оба вперёд, скважность %d/255\r\n", millis() / 1000.0f, SPEED);
#endif
  delay(1000);
}
