// Real saved-rule loading, expression evaluation and HV write validation.
// Only the physical peripherals and UART action boundary are replaced.
#include "Automation.h"
#include "ModbusEngine.h"
#include "Codec.h"
#include "Devices.h"
#include "GpioInputs.h"
#include <fstream>
#include <iostream>
#include <iterator>

#define CHECK(condition) do { if (!(condition)) { \
  std::cerr << __func__ << ':' << __LINE__ << ": " << #condition << '\n'; \
  std::exit(1); } } while (false)

namespace {
uint32_t now = 0;
std::vector<std::vector<uint16_t>> writes;
const char* rulesPath = "artifacts/host_tests/automation-profile.json";
const char* savedRule = R"JSON([{"name":"HV charge","inv":0,
  "expression":"battery_voltage_sensor > 300",
  "on_true":[{"type":"write","inv":0,"key":"battery_absorption_number","value":400}]}])JSON";

void writeFixture(const char* json) { std::ofstream(rulesPath) << json; }
std::string readFixture() {
  std::ifstream input(rulesPath);
  return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
}

ModbusEngine engine;
Devices devices;
GpioInputs inputs;
uint32_t millis() { return now; }

bool ModbusEngine::begin() {
  _invs.clear();
  _invs.emplace_back();
  _invs[0].cfg.profile = "deye_p3";
  _invs[0].cfg.variant = 1;
  return true;
}
bool ModbusEngine::writeItem(size_t index, const String& key, JsonVariant value, String& error) {
  auto* rt = inv(index);
  auto* item = rt ? rt->profile.find(key) : nullptr;
  if (!item) return false;
  std::vector<uint16_t> words;
  if (!codec::encode(*item, value, words, error)) return false;
  writes.push_back(words);
  return true;
}
Device* Devices::find(const String&) { return nullptr; }
bool Devices::setState(const String&, bool, String&) { return false; }
GpioInput* GpioInputs::find(const String&) { return nullptr; }

int main() {
  // A saved manual HV profile is immediately available even with no live RTU
  // connection. Saved actions validate now and wait for real sensor data.
  CHECK(engine.begin());
  CHECK(engine.inv(0)->profile.load("deye_p3", 1));
  writeFixture(savedRule);
  Automation offline;
  CHECK(offline.begin() && offline.rules.size() == 1);
  now = 1000;
  offline.tick();
  CHECK(writes.empty() && offline.rules[0].state == -1);

  CHECK(engine.begin());
  writeFixture(savedRule);
  // Missing schema keeps the rule as a disabled "broken" entry, never rewrites
  // the saved file, and retries validation periodically.
  Automation delayed;
  delayed.begin();
  CHECK(delayed.rules.size() == 1 && delayed.rules[0].broken);
  CHECK(delayed.rules[0].brokenError.length());
  now = 6000;
  delayed.tick();
  CHECK(delayed.rules.size() == 1 && delayed.rules[0].broken && writes.empty());
  CHECK(readFixture() == savedRule);
  {
    // The UI sends a reported broken rule back unchanged: it stays stored.
    JsonDocument shown;
    delayed.toJson(shown.to<JsonArray>());
    CHECK(shown[0]["error"].is<const char*>() && shown[0]["phase"] == "INVALID");
    String error;
    CHECK(delayed.applyJson(shown.as<JsonArray>(), error));
    CHECK(delayed.rules.size() == 1 && delayed.rules[0].broken);
    JsonDocument stored;
    CHECK(!deserializeJson(stored, readFixture()));
    CHECK(stored[0]["error"].isNull() && stored[0]["expression"] == "battery_voltage_sensor > 300");
    // A new invalid rule (no "error" from the firmware) is still rejected.
    shown[0].remove("error");
    CHECK(!delayed.applyJson(shown.as<JsonArray>(), error));
  }

  // Supply an explicit HV schema. Retried rules must use its 400 V write
  // limits; this test does not invoke or model automatic identity detection.
  auto* rt = engine.inv(0);
  CHECK(rt->profile.load("deye_p3", 1));
  rt->online = true;
  auto* voltage = rt->profile.find("battery_voltage_sensor");
  CHECK(voltage);
  voltage->valid = true;
  voltage->value = 400;
  now += 6000;
  delayed.tick();
  CHECK(delayed.rules.size() == 1 && !delayed.rules[0].broken);
  CHECK(writes.empty());  // initial TRUE establishes the safe baseline
  voltage->value = 200;
  ++now;
  delayed.tick();
  voltage->value = 400;
  ++now;
  delayed.tick();
  CHECK(writes.size() == 1 && writes[0] == std::vector<uint16_t>{4000});

  // Explicitly replacing pending rules is final: a retry must not resurrect
  // the previous saved rule after a user saved an empty rule list.
  CHECK(engine.begin());
  writeFixture(savedRule);
  Automation replaced;
  replaced.begin();
  JsonDocument empty;
  String error;
  CHECK(replaced.applyJson(empty.to<JsonArray>(), error));
  CHECK(engine.inv(0)->profile.load("deye_p3", 1));
  now += 6000;
  replaced.tick();
  CHECK(replaced.rules.empty() && readFixture() == "[]");
  std::remove(rulesPath);
  std::cout << "Saved automation validation with explicit HV profiles passed\n";
}
