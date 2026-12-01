#pragma once
// One recursive mutex guards runtime state shared between tasks: automation
// rules, relays, GPIO inputs and decoded inverter values.
//
// Tasks: loopTask (GPIO + automation), modbus (RS485 polling), worker (slow
// relay HTTP / inverter writes / probes) and async_tcp (web handlers).
//
// Rules: hold the lock only for in-memory work and small file saves. Never
// wait for RS485, HTTP or another engine mutex while holding it. The engine
// takes its model/bus mutexes first and this lock last, never the reverse.
#if defined(ESP_PLATFORM)
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

class StateLock {
public:
  StateLock() { lock(); }
  ~StateLock() { unlock(); }
  StateLock(const StateLock&) = delete;
  StateLock& operator=(const StateLock&) = delete;

  void lock() {
    if (locked_) return;
    xSemaphoreTakeRecursive(handle(), portMAX_DELAY);
    locked_ = true;
  }
  void unlock() {
    if (!locked_) return;
    xSemaphoreGiveRecursive(handle());
    locked_ = false;
  }

private:
  static SemaphoreHandle_t handle() {
    static SemaphoreHandle_t mutex = xSemaphoreCreateRecursiveMutex();
    return mutex;
  }
  bool locked_ = false;
};
#else
// Host tests are single-threaded.
class StateLock {
public:
  StateLock() {}
  StateLock(const StateLock&) = delete;
  StateLock& operator=(const StateLock&) = delete;
  void lock() {}
  void unlock() {}
};
#endif
