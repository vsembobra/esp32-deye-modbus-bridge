#include "GpioInputs.h"

#include <LittleFS.h>
#include "Devices.h"
#include "GpioPins.h"
#include "Settings.h"

GpioInputs inputs;

namespace {

constexpr const char* INPUTS_PATH = "/inputs.json";
constexpr uint32_t DEBOUNCE_MS = 80;
constexpr size_t MAX_INPUTS = 16;

bool validId(const String& id) {
  if (!id.length() || id.length() > 40) return false;
  if (!isalpha((unsigned char)id[0]) && id[0] != '_') return false;
  for (size_t i = 1; i < id.length(); i++)
    if (!isalnum((unsigned char)id[i]) && id[i] != '_') return false;
  return true;
}

bool safePin(int pin) {
  if (!usableGpioPin(pin, settings.rs485.tx, settings.rs485.rx, settings.rs485.de))
    return false;
  for (const auto& device : devices.list)
    if (device.type == "gpio" && device.pin == pin) return false;
  return true;
}

uint8_t pullMode(const String& pull) {
  if (pull == "up") return INPUT_PULLUP;
  if (pull == "down") return INPUT_PULLDOWN;
  return INPUT;
}

}  // namespace

GpioInput* GpioInputs::find(const String& id) {
  for (auto& input : list) if (input.id == id) return &input;
  return nullptr;
}

bool GpioInputs::pinUsed(int pin) const {
  for (const auto& input : list) if (input.pin == pin) return true;
  return false;
}

void GpioInputs::toJson(JsonArray out) const {
  for (const auto& input : list) {
    JsonObject o = out.add<JsonObject>();
    o["id"] = input.id;
    o["name"] = input.name;
    o["pin"] = input.pin;
    o["activeLow"] = input.activeLow;
    o["pull"] = input.pull;
    o["known"] = input.known;
    if (input.known) o["state"] = input.state;
  }
}

bool GpioInputs::save() const {
  JsonDocument doc;
  JsonArray arr = doc.to<JsonArray>();
  for (const auto& input : list) {
    JsonObject o = arr.add<JsonObject>();
    o["id"] = input.id;
    o["name"] = input.name;
    o["pin"] = input.pin;
    o["activeLow"] = input.activeLow;
    o["pull"] = input.pull;
  }
  File file = LittleFS.open(INPUTS_PATH, "w");
  if (!file) return false;
  serializeJson(doc, file);
  file.close();
  return true;
}

bool GpioInputs::applyJson(JsonArray in, String& err) {
  if (in.size() > MAX_INPUTS) {
    err = "too many GPIO inputs (maximum 16)";
    return false;
  }
  std::vector<GpioInput> next;
  for (JsonObject o : in) {
    GpioInput input;
    input.id = o["id"] | "";
    input.name = o["name"] | input.id;
    input.pin = o["pin"] | -1;
    input.activeLow = o["activeLow"] | false;
    input.pull = o["pull"] | "none";
    if (!validId(input.id)) {
      err = "GPIO id must be a valid expression name";
      return false;
    }
    if (input.name.length() > 60 || !safePin(input.pin)) {
      err = "unsafe or busy GPIO pin: " + String(input.pin);
      return false;
    }
    if (input.pull != "none" && input.pull != "up" && input.pull != "down") {
      err = "pull must be none, up or down";
      return false;
    }
    for (const auto& existing : next) {
      if (existing.id == input.id || existing.pin == input.pin) {
        err = "GPIO ids and pins must be unique";
        return false;
      }
    }
    GpioInput* old = find(input.id);
    if (old && old->pin == input.pin && old->activeLow == input.activeLow) {
      input.known = old->known;
      input.state = old->state;
      input.candidate = old->candidate;
      input.stable = old->stable;
      input.changedAt = old->changedAt;
    }
    next.push_back(std::move(input));
  }
  list = std::move(next);
  for (auto& input : list) {
    pinMode(input.pin, pullMode(input.pull));
    input.candidate = digitalRead(input.pin);
    input.changedAt = millis();
    if (input.stable < 0) input.known = false;
  }
  if (!save()) {
    err = "failed to save /inputs.json";
    return false;
  }
  return true;
}

bool GpioInputs::load() {
  list.clear();
  File file = LittleFS.open(INPUTS_PATH, "r");
  if (!file) return true;
  JsonDocument doc;
  DeserializationError error = deserializeJson(doc, file);
  file.close();
  if (error || !doc.is<JsonArray>()) return false;
  String err;
  return applyJson(doc.as<JsonArray>(), err);
}

void GpioInputs::tick() {
  uint32_t now = millis();
  for (auto& input : list) {
    int raw = digitalRead(input.pin);
    if (raw != input.candidate) {
      input.candidate = raw;
      input.changedAt = now;
    }
    if (input.known && input.stable == input.candidate) continue;
    if ((uint32_t)(now - input.changedAt) < DEBOUNCE_MS) continue;
    input.stable = input.candidate;
    input.known = true;
    bool state = input.activeLow ? input.stable == LOW : input.stable == HIGH;
    if (state == input.state) continue;
    input.state = state;
    if (onChange) onChange(input);
  }
}
