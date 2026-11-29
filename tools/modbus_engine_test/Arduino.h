#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

constexpr int HIGH = 1;
constexpr int LOW = 0;
constexpr int OUTPUT = 1;
constexpr int HEX = 16;
constexpr int SERIAL_8N1 = 0;

class String {
public:
  String() = default;
  String(const char* value) : value_(value) {}
  String(uint8_t value, int base);

  size_t length() const { return value_.length(); }
  bool isEmpty() const { return value_.empty(); }
  const char* c_str() const { return value_.c_str(); }
  bool operator==(const String& other) const { return value_ == other.value_; }
  bool operator!=(const String& other) const { return !(*this == other); }
  String& operator+=(const String& other) { value_ += other.value_; return *this; }
  friend String operator+(String a, const String& b) { return a += b; }

private:
  std::string value_;
};

class HardwareSerial {
public:
  explicit HardwareSerial(int) {}
  void setRxBufferSize(size_t) {}
  void begin(uint32_t, int, int, int) {}
  int available();
  int read();
  size_t write(const uint8_t* data, size_t size);
  void flush(bool txOnly = true);
};

struct LogSerial {
  template <class... Args> void printf(const char*, Args...) {}
  void print(const char*) {}
  void println() {}
};
extern LogSerial Serial;

struct Esp {
  unsigned getFreeHeap() { return 0; }
};
extern Esp ESP;

void pinMode(int, int);
void digitalWrite(int, int);
uint32_t millis();
void delay(uint32_t ms);

struct TestMutex;
using SemaphoreHandle_t = TestMutex*;
constexpr int pdTRUE = 1;
constexpr uint32_t pdMS_TO_TICKS(uint32_t ms) { return ms; }
SemaphoreHandle_t xSemaphoreCreateMutex();
int xSemaphoreTake(SemaphoreHandle_t mutex, uint32_t timeout);
void xSemaphoreGive(SemaphoreHandle_t mutex);
