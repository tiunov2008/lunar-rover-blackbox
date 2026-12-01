// Минимальная замена ядра Arduino для виртуальной платы (tools/virtual_board/vboard.cpp):
// ровно то, что использует src/main.cpp. Реализация — в vboard.cpp.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <math.h>

#define HIGH 1
#define LOW 0
#define INPUT 0
#define OUTPUT 1
#define INPUT_PULLUP 2

uint32_t millis();
void delay(uint32_t ms);
void pinMode(uint32_t pin, int mode);
void digitalWrite(uint32_t pin, int v);
int digitalRead(uint32_t pin);
void tone(uint32_t pin, uint32_t f);
void noTone(uint32_t pin);

class Print {
 public:
  virtual size_t write(uint8_t c) = 0;
  virtual size_t write(const uint8_t* b, size_t n) { for (size_t i = 0; i < n; i++) write(b[i]); return n; }
  size_t print(const char* s) { return write((const uint8_t*)s, strlen(s)); }
  virtual ~Print() {}
};

class HardwareSerial : public Print {
 public:
  void begin(unsigned long) {}
  size_t write(uint8_t c) override { return write(&c, 1); }
  size_t write(const uint8_t* b, size_t n) override;
  int available();
  int read();
};
extern HardwareSerial Serial;
