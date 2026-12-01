#pragma once
#include "../profile_test/Arduino.h"
constexpr int HIGH = 1, LOW = 0, OUTPUT = 1, SERIAL_8N1 = 0, pdTRUE = 1;
constexpr uint32_t pdMS_TO_TICKS(uint32_t value) { return value; }
class HardwareSerial {
public:
  explicit HardwareSerial(int) {}
  void setRxBufferSize(size_t) {}
  void begin(uint32_t, int, int, int) {}
  int available();
  int read();
  size_t write(const uint8_t*, size_t);
  void flush(bool = true);
};
struct Esp { unsigned getFreeHeap() { return 100000; } };
extern Esp ESP;
void pinMode(int, int);
void digitalWrite(int, int);
void delay(uint32_t);
SemaphoreHandle_t xSemaphoreCreateMutex();
int xSemaphoreTake(SemaphoreHandle_t, uint32_t);
void xSemaphoreGive(SemaphoreHandle_t);
