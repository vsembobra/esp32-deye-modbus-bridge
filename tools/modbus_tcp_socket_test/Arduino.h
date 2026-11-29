#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

class String {
public:
  String() = default;
  String(const char* value) : _value(value) {}
  bool isEmpty() const { return _value.empty(); }
  const char* c_str() const { return _value.c_str(); }
private:
  std::string _value;
};

using SemaphoreHandle_t = void*;
using TaskHandle_t = void*;
constexpr int pdPASS = 1;
constexpr uint32_t pdMS_TO_TICKS(uint32_t ms) { return ms; }
inline uint32_t millis() { return 0; }
inline void vTaskDelay(uint32_t) {}
inline int xTaskCreate(void (*)(void*), const char*, uint32_t, void*, int, TaskHandle_t* task) {
  *task = reinterpret_cast<void*>(1);
  return pdPASS;
}
struct Logger {
  void println(const char*) {}
  template<class... Args> void printf(const char*, Args...) {}
};
extern Logger Serial;
