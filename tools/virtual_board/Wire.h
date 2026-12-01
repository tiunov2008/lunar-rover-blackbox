// I2C для виртуальной платы: на шине один MPU6050 (0x68), его регистры эмулирует vboard.cpp
#pragma once
#include "Arduino.h"

class TwoWire {
 public:
  bool begin(int sda = -1, int scl = -1);
  void setClock(uint32_t) {}
  void beginTransmission(uint8_t addr);
  size_t write(uint8_t v);
  uint8_t endTransmission();
  uint8_t requestFrom(uint8_t addr, uint8_t n);
  int read();
};
extern TwoWire Wire;
