// Actual Automation/Expression/Profile/Codec, controlled GPIO/UART boundaries.
#include "Automation.h"
#include "ModbusEngine.h"
#include "Codec.h"
#include "Devices.h"
#include "GpioInputs.h"
#include <iostream>
#include <map>

#define CHECK(condition) do { if (!(condition)) { \
  std::cerr << __func__ << ':' << __LINE__ << ": " << #condition << '\n'; \
  std::exit(1); } } while (false)

namespace {
uint32_t now = 0;
struct Write { size_t inv; String key; uint16_t value; };
std::vector<Write> attempts, transmissions;
std::vector<bool> relayCommands;
std::map<std::pair<size_t, std::string>, uint16_t> remote;
String failKey;
int failures = 0;
bool commitFailedWrite = false;
const char* high = R"([{"type":"write","inv":0,"key":"battery_absorption_number","value":400}])";
const char* low = R"([{"type":"write","inv":0,"key":"battery_absorption_number","value":500}])";

void setup(bool level = true, bool online = false) {
  now = 0; attempts.clear(); transmissions.clear(); remote.clear(); relayCommands.clear();
  failKey = ""; failures = 0; commitFailedWrite = false; hostTimeKnown = false;
  CHECK(engine.begin());
  for (size_t i = 0; i < engine.count(); ++i) {
    CHECK(engine.inv(i)->profile.load("deye_p3", 1));
    engine.inv(i)->online = online;
  }
  inputs.list.clear();
  GpioInput input;
  input.id = "gpio_4"; input.known = true; input.state = level;
  inputs.list.push_back(input);
  devices.list.clear();
  Device relay; relay.id = "relay"; devices.list.push_back(relay);
}

void rule(Automation& tested, const char* expr = "gpio_4", const char* yes = high,
          const char* no = low, uint32_t hold = 0, uint32_t release = 0,
          uint32_t cooldown = 0, const char* window = "") {
  std::string json = std::string("[{\"name\":\"GPIO mode\",\"inv\":0,\"expression\":\"") + expr +
      "\",\"on_true\":" + yes + ",\"on_false\":" + no +
      ",\"hold_s\":" + std::to_string(hold) + ",\"release_s\":" + std::to_string(release) +
      ",\"cooldown_s\":" + std::to_string(cooldown) + window + "}]";
  JsonDocument doc;
  CHECK(!deserializeJson(doc, json));
  String error;
  CHECK(tested.applyJson(doc.as<JsonArray>(), error));
}

bool pending(const Automation& tested) {
  JsonDocument doc;
  tested.toJson(doc.to<JsonArray>());
  return doc[0]["restore_pending"].as<bool>();
}

void tick(Automation& tested, uint32_t time) { now = time; tested.tick(); }

void offlineHighRecoversOnce() {
  setup(); Automation tested; rule(tested);
  tick(tested, 0); tick(tested, 2000);
  CHECK(attempts.empty());
  CHECK(pending(tested));
  engine.inv(0)->online = true;
  tick(tested, 2001);
  CHECK(attempts.size() == 1 && attempts[0].value == 4000);
  CHECK(!pending(tested));
  for (uint32_t t = 2002; t < 10000; t += 100) tick(tested, t);
  CHECK(attempts.size() == 1);
}

void initialLowAndUnchangedReconnect() {
  setup(false, true); Automation tested; rule(tested);
  tick(tested, 0);
  CHECK(attempts.size() == 1 && attempts[0].value == 5000);
  engine.inv(0)->online = false; tick(tested, 1);
  CHECK(pending(tested));
  engine.inv(0)->online = true; tick(tested, 6000);
  CHECK(attempts.size() == 2 && attempts[1].value == 5000);
  CHECK(transmissions.size() == 1);  // existing desired value needs no physical rewrite
}

void onlyLatestOfflineLevelIsApplied() {
  setup(false, true); Automation tested; rule(tested); tick(tested, 0);
  attempts.clear(); transmissions.clear(); engine.inv(0)->online = false;
  inputs.list[0].state = true; tick(tested, 10);
  inputs.list[0].state = false; tick(tested, 20);
  inputs.list[0].state = true; tick(tested, 30);
  CHECK(attempts.empty());
  engine.inv(0)->online = true; tick(tested, 6000);
  CHECK(attempts.size() == 1 && attempts[0].value == 4000);
}

void failedWritesAreBoundedAndCurrent() {
  setup(true, true); Automation tested; rule(tested);
  failKey = "battery_absorption_number"; failures = 2;
  tick(tested, 0); CHECK(attempts.size() == 1 && pending(tested));
  CHECK(tested.rules[0].lastError.length());
  tick(tested, 4999); CHECK(attempts.size() == 1);
  tick(tested, 5000); CHECK(attempts.size() == 2);
  tick(tested, 9999); CHECK(attempts.size() == 2);
  tick(tested, 10000); CHECK(attempts.size() == 3 && !pending(tested));
  CHECK(tested.rules[0].lastError.isEmpty());

  setup(true, true); Automation changed; rule(changed);
  failKey = "battery_absorption_number"; failures = 1;
  tick(changed, 0);
  inputs.list[0].state = false; tick(changed, 100);
  CHECK(attempts.size() == 2 && attempts.back().value == 5000);
  tick(changed, 6000); CHECK(attempts.size() == 2);
}

void holdsAndCooldownArePreserved() {
  setup(true, false); Automation tested; rule(tested, "gpio_4", high, low, 2, 3, 5);
  tick(tested, 0); engine.inv(0)->online = true;
  tick(tested, 1999); CHECK(attempts.empty());
  tick(tested, 2000); CHECK(attempts.size() == 1);
  engine.inv(0)->online = false; tick(tested, 2100);
  inputs.list[0].state = false; tick(tested, 3000);
  engine.inv(0)->online = true; tick(tested, 4000);
  tick(tested, 6000); CHECK(attempts.size() == 1);
  tick(tested, 6999); CHECK(attempts.size() == 1);
  tick(tested, 7000); CHECK(attempts.size() == 2 && attempts.back().value == 5000);

  setup(true, true); Automation retry; rule(retry, "gpio_4", high, low, 0, 0, 10);
  failKey = "battery_absorption_number"; failures = 1;
  tick(retry, 0); tick(retry, 5000); CHECK(attempts.size() == 1);
  tick(retry, 10000); CHECK(attempts.size() == 2);
  engine.inv(0)->online = false; tick(retry, 11000);
  engine.inv(0)->online = true; tick(retry, 15000); CHECK(attempts.size() == 2);
  tick(retry, 20000); CHECK(attempts.size() == 3);
  inputs.list[0].state = false; tick(retry, 21000);
  tick(retry, 29999); CHECK(attempts.size() == 3);
  tick(retry, 30000); CHECK(attempts.size() == 4 && attempts.back().value == 5000);
}

void unknownDisabledAndWindowBlockWrites() {
  setup(true, true); inputs.list[0].known = false;
  Automation tested; rule(tested, "gpio_4", high, low, 1);
  tick(tested, 0); CHECK(attempts.empty());
  inputs.list[0].known = true;
  tick(tested, 100); tick(tested, 1099); CHECK(attempts.empty());
  tick(tested, 1100); CHECK(attempts.size() == 1);
  tested.rules[0].enabled = false;
  engine.inv(0)->online = false; tick(tested, 2000);
  engine.inv(0)->online = true; tick(tested, 8000);
  CHECK(attempts.size() == 1 && !pending(tested));
  tested.rules[0].enabled = true; tick(tested, 9000);
  tick(tested, 10000); CHECK(attempts.size() == 2);

  setup(true, true); Automation windowed;
  rule(windowed, "gpio_4", high, low, 1, 0, 0,
       ",\"window\":{\"from\":\"12:00\",\"to\":\"13:00\"}");
  tick(windowed, 0); CHECK(attempts.empty());
  hostTimeKnown = true; hostLocalTime.tm_hour = 11;
  tick(windowed, 1000); CHECK(attempts.empty());
  hostLocalTime.tm_hour = 12; tick(windowed, 2000);
  tick(windowed, 2999); CHECK(attempts.empty());
  tick(windowed, 3000); CHECK(attempts.size() == 1);
}

void partialWritesDoNotReplayRelays() {
  const char* multiple = R"([{"type":"write","key":"battery_absorption_number","value":400},
      {"type":"write","key":"battery_float_number","value":500}])";
  setup(true, true); Automation partial; rule(partial, "gpio_4", multiple);
  failKey = "battery_float_number"; failures = 1; commitFailedWrite = true;
  tick(partial, 0); CHECK(attempts.size() == 2 && pending(partial));
  tick(partial, 5000); CHECK(attempts.size() == 4 && !pending(partial));
  CHECK(transmissions.size() == 2);  // lost acknowledgement cannot duplicate already applied values

  const char* withRelay = R"([{"type":"device","id":"relay","on":true},
      {"type":"write","key":"battery_absorption_number","value":400}])";
  setup(false, true); Automation mixed; rule(mixed, "gpio_4", withRelay); tick(mixed, 0);
  engine.inv(0)->online = false; inputs.list[0].state = true; tick(mixed, 100);
  CHECK(relayCommands.size() == 1 && relayCommands[0]);
  engine.inv(0)->online = true; tick(mixed, 6000);
  CHECK(attempts.back().value == 4000 && relayCommands.size() == 1);
}

void targetsAndEmptyBranchesDoNotLoop() {
  const char* both = R"([{"type":"write","inv":0,"key":"battery_absorption_number","value":400},
      {"type":"write","inv":1,"key":"battery_absorption_number","value":400}])";
  setup(true, false); Automation tested; rule(tested, "gpio_4", both); tick(tested, 0);
  engine.inv(0)->online = true; tick(tested, 1000); CHECK(attempts.empty());
  engine.inv(1)->online = true; tick(tested, 2000); CHECK(attempts.size() == 2);
  engine.inv(1)->online = false; inputs.list[0].state = false; tick(tested, 8000);
  CHECK(attempts.size() == 3 && attempts.back().inv == 0 && attempts.back().value == 5000);
  for (uint32_t t = 9000; t < 20000; t += 1000) tick(tested, t);
  CHECK(attempts.size() == 3);

  setup(true, false); Automation noFalse; rule(noFalse, "gpio_4", high, "[]");
  tick(noFalse, 0); inputs.list[0].state = false; tick(noFalse, 100);
  CHECK(!pending(noFalse));
  engine.inv(0)->online = true; tick(noFalse, 10000); CHECK(attempts.empty());

  setup(true, true); Automation cancelled; rule(cancelled, "gpio_4", high, "[]");
  failKey = "battery_absorption_number"; failures = 1;
  tick(cancelled, 0); CHECK(cancelled.rules[0].lastError.length());
  inputs.list[0].state = false; tick(cancelled, 1);
  CHECK(!pending(cancelled) && cancelled.rules[0].lastError.isEmpty());
}

void recoveryBudgetIsFairAcrossRules() {
  setup(true, true); Automation tested; rule(tested);
  JsonDocument source, configuration;
  tested.toJson(source.to<JsonArray>());
  auto array = configuration.to<JsonArray>();
  for (const char* key : {"battery_absorption_number", "battery_float_number", "battery_equalization_number"}) {
    auto object = array.add<JsonObject>();
    object.set(source[0]);
    object["name"] = key;
    object["on_true"][0]["key"] = key;
  }
  String error;
  CHECK(tested.applyJson(array, error));
  failures = 100; failKey = "";
  tick(tested, 0); CHECK(attempts.size() == 1);
  tick(tested, 1); CHECK(attempts.size() == 2);
  tick(tested, 2); CHECK(attempts.size() == 3);
  tick(tested, 4999); CHECK(attempts.size() == 3);
  tick(tested, 5000); CHECK(attempts.size() == 4);
  tick(tested, 5001); CHECK(attempts.size() == 5);
  tick(tested, 5002); CHECK(attempts.size() == 6);
  CHECK(attempts[0].key == attempts[3].key && attempts[1].key == attempts[4].key &&
        attempts[2].key == attempts[5].key);
}

void nonGpioRulesKeepTheirBaseline() {
  for (const char* expr : {"battery_voltage_sensor > 300", "gpio_4 && battery_voltage_sensor > 300"}) {
    setup(true, true); auto* voltage = engine.inv(0)->profile.find("battery_voltage_sensor");
    voltage->valid = true; voltage->value = 400;
    Automation tested; rule(tested, expr); tick(tested, 0);
    CHECK(attempts.empty());
    engine.inv(0)->online = false; tick(tested, 1);
    engine.inv(0)->online = true; tick(tested, 6000);
    CHECK(attempts.empty());
    voltage->value = 200; tick(tested, 6001);
    voltage->value = 400; tick(tested, 6002);
    CHECK(attempts.size() == 2);  // normal FALSE/TRUE edges remain intact
  }
}

void retrySurvivesMillisRollover() {
  setup(true, true); Automation tested; rule(tested);
  failKey = "battery_absorption_number"; failures = 1;
  tick(tested, UINT32_MAX - 2000); CHECK(attempts.size() == 1);
  tick(tested, 2998); CHECK(attempts.size() == 1);
  tick(tested, 2999); CHECK(attempts.size() == 2);
}

void unknownRestartsQualificationBeforeQueuedDispatch() {
  for (bool window : {false, true}) {
    setup(false, true); Automation tested;
    rule(tested, "gpio_4", high, low, 2, 0, 10,
         window ? ",\"window\":{\"from\":\"12:00\",\"to\":\"13:00\"}" : "");
    hostTimeKnown = true; hostLocalTime.tm_hour = 12;
    tick(tested, 0); CHECK(attempts.size() == 1);
    inputs.list[0].state = true; tick(tested, 100); tick(tested, 2100);
    if (window) hostLocalTime.tm_hour = 11;
    else inputs.list[0].known = false;
    tick(tested, 3000);
    hostLocalTime.tm_hour = 12; inputs.list[0].known = true;
    tick(tested, 10000); CHECK(attempts.size() == 1);
    tick(tested, 11999); CHECK(attempts.size() == 1);
    tick(tested, 12000); CHECK(attempts.size() == 2 && attempts.back().value == 4000);
  }
}
}  // namespace

ModbusEngine engine;
Devices devices;
GpioInputs inputs;
uint32_t millis() { return now; }
bool ModbusEngine::begin() { _invs.clear(); _invs.resize(2); return true; }
bool ModbusEngine::writeItem(size_t index, const String& key, JsonVariant value, String& error) {
  auto* rt = inv(index); auto* item = rt ? rt->profile.find(key) : nullptr;
  if (!item) { error = "unknown item"; return false; }
  std::vector<uint16_t> words;
  if (!codec::encode(*item, value, words, error)) return false;
  CHECK(words.size() == 1);
  attempts.push_back({index, key, words[0]});
  if (!rt->online) { error = "offline"; return false; }
  const bool failing = failures > 0 && (failKey.isEmpty() || key == failKey);
  if (!failing || commitFailedWrite) {
    auto& previous = remote[{index, key.c_str()}];
    if (previous != words[0]) { transmissions.push_back({index, key, words[0]}); previous = words[0]; }
  }
  if (failing) { --failures; error = "simulated missing acknowledgement"; return false; }
  return true;
}
Device* Devices::find(const String& id) {
  for (auto& device : list) if (device.id == id) return &device;
  return nullptr;
}
bool Devices::setState(const String&, bool on, String&) { relayCommands.push_back(on); return true; }
GpioInput* GpioInputs::find(const String& id) {
  for (auto& input : list) if (input.id == id) return &input;
  return nullptr;
}

int main() {
  offlineHighRecoversOnce(); initialLowAndUnchangedReconnect(); onlyLatestOfflineLevelIsApplied();
  failedWritesAreBoundedAndCurrent(); holdsAndCooldownArePreserved();
  unknownDisabledAndWindowBlockWrites(); partialWritesDoNotReplayRelays();
  targetsAndEmptyBranchesDoNotLoop(); nonGpioRulesKeepTheirBaseline(); retrySurvivesMillisRollover();
  recoveryBudgetIsFairAcrossRules();
  unknownRestartsQualificationBeforeQueuedDispatch();
  std::remove("artifacts/host_tests/automation-profile.json");
  std::cout << "GPIO current-state recovery integration tests passed\n";
}
