#pragma once
// Configurable 3.3 V digital inputs. They are expression variables, not relays.
#include <Arduino.h>
#include <ArduinoJson.h>
#include <functional>
#include <vector>

struct GpioInput {
  String id;                 // expression name, for example gpio_4
  String name;
  int pin = -1;
  bool activeLow = false;
  String pull = "none";     // none | up | down

  bool known = false;        // becomes true after the initial debounce period
  bool state = false;        // logical state after activeLow is applied
  int candidate = -1;        // raw level currently being debounced
  int stable = -1;           // last debounced raw level
  uint32_t changedAt = 0;
};

class GpioInputs {
public:
  bool begin() { return load(); }
  bool load();
  bool save() const;
  bool applyJson(JsonArray in, String& err);
  void toJson(JsonArray out) const;
  void tick();

  GpioInput* find(const String& id);
  bool pinUsed(int pin) const;

  std::vector<GpioInput> list;
  std::function<void(const GpioInput&)> onChange;
};

extern GpioInputs inputs;
