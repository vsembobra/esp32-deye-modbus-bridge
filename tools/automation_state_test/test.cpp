// "Keep state" and "event" rule modes with the real Automation, Expression,
// Profile and Codec. Only the relay/inverter action boundary is simulated.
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
struct Write { String key; uint16_t value; };
std::vector<Write> attempts, transmissions;
std::vector<bool> relayCommands;
std::map<std::string, uint16_t> remote;
String failKey;
int failures = 0;
int relayFailures = 0;
const char* high = R"([{"type":"write","key":"battery_absorption_number","value":400}])";
const char* low = R"([{"type":"write","key":"battery_absorption_number","value":500}])";

void setup(bool level = true, bool online = true) {
  now = 0; attempts.clear(); transmissions.clear(); remote.clear(); relayCommands.clear();
  failKey = ""; failures = 0; relayFailures = 0; hostTimeKnown = false;
  CHECK(engine.begin());
  CHECK(engine.inv(0)->profile.load("deye_p3", 1));
  engine.inv(0)->online = online;
  inputs.list.clear();
  GpioInput input;
  input.id = "gpio_4"; input.known = true; input.state = level;
  inputs.list.push_back(input);
  devices.list.clear();
  Device relay; relay.id = "relay"; devices.list.push_back(relay);
}

std::string ruleJson(const char* expr, const char* yes, const char* no, const char* mode,
                     uint32_t hold, uint32_t release, uint32_t cooldown, const char* extra) {
  std::string json = std::string("{\"name\":\"") + expr + "\",\"expression\":\"" + expr +
      "\",\"on_true\":" + yes + ",\"on_false\":" + no;
  if (*mode) json += std::string(",\"mode\":\"") + mode + "\"";
  json += ",\"hold_s\":" + std::to_string(hold) + ",\"release_s\":" + std::to_string(release) +
      ",\"cooldown_s\":" + std::to_string(cooldown) + extra + "}";
  return json;
}

bool applyRules(Automation& tested, const std::string& rulesJson, std::vector<String>* warnings = nullptr,
           String* errorOut = nullptr) {
  JsonDocument doc;
  CHECK(!deserializeJson(doc, rulesJson));
  String error;
  bool ok = tested.applyJson(doc.as<JsonArray>(), error, warnings);
  if (errorOut) *errorOut = error;
  return ok;
}

void rule(Automation& tested, const char* expr = "gpio_4", const char* yes = high,
          const char* no = low, uint32_t hold = 0, uint32_t release = 0,
          uint32_t cooldown = 0, const char* extra = "", const char* mode = "state") {
  CHECK(applyRules(tested, "[" + ruleJson(expr, yes, no, mode, hold, release, cooldown, extra) + "]"));
}

void tick(Automation& tested, uint32_t time) { now = time; tested.tick(); }
bool pending(const Automation& tested) { return tested.rules[0].reconciler.applyPending(); }
String phase(const Automation& tested) {
  JsonDocument doc;
  tested.toJson(doc.to<JsonArray>());
  return doc[0]["phase"].as<String>();
}

void appliesInitialStateOnce() {
  setup(true, true); Automation tested; rule(tested);
  tick(tested, 0);
  CHECK(attempts.size() == 1 && attempts[0].value == 4000 && !pending(tested));
  for (uint32_t t = 100; t < 200000; t += 1000) tick(tested, t);
  CHECK(attempts.size() == 1);
}

void waitsForInverterThenApplies() {
  setup(true, false); Automation tested; rule(tested);
  tick(tested, 0); tick(tested, 2000);
  CHECK(attempts.empty() && pending(tested) && phase(tested) == "WAITING_FOR_INVERTER");
  engine.inv(0)->online = true;
  tick(tested, 2001);
  CHECK(attempts.size() == 1 && attempts[0].value == 4000 && !pending(tested));
  for (uint32_t t = 2002; t < 10000; t += 100) tick(tested, t);
  CHECK(attempts.size() == 1);
}

void reconnectReappliesWithoutRewriting() {
  setup(false, true); Automation tested; rule(tested);
  tick(tested, 0);
  CHECK(attempts.size() == 1 && attempts[0].value == 5000 && transmissions.size() == 1);
  engine.inv(0)->online = false; tick(tested, 1);
  engine.inv(0)->online = true; tick(tested, 6000);
  CHECK(attempts.size() == 2 && attempts[1].value == 5000);
  CHECK(transmissions.size() == 1);  // an already applied value needs no physical rewrite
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

void failuresBackOff() {
  setup(true, true); Automation tested; rule(tested);
  failKey = "battery_absorption_number"; failures = 3;
  tick(tested, 0); CHECK(attempts.size() == 1 && pending(tested));
  CHECK(tested.rules[0].lastError.length() && phase(tested) == "RETRY");
  tick(tested, 4999); CHECK(attempts.size() == 1);
  tick(tested, 5000); CHECK(attempts.size() == 2);
  tick(tested, 19999); CHECK(attempts.size() == 2);
  tick(tested, 20000); CHECK(attempts.size() == 3);
  tick(tested, 79999); CHECK(attempts.size() == 3);
  tick(tested, 80000); CHECK(attempts.size() == 4 && !pending(tested));
  CHECK(tested.rules[0].lastError.isEmpty());

  // A new confirmed state replaces the failing one at once.
  setup(true, true); Automation changed; rule(changed);
  failKey = "battery_absorption_number"; failures = 1;
  tick(changed, 0);
  inputs.list[0].state = false; tick(changed, 100);
  CHECK(attempts.size() == 2 && attempts.back().value == 5000 && !pending(changed));
}

void retrySurvivesMillisRollover() {
  setup(true, true); Automation tested; rule(tested);
  failKey = "battery_absorption_number"; failures = 1;
  tick(tested, UINT32_MAX - 2000); CHECK(attempts.size() == 1);
  tick(tested, 2998); CHECK(attempts.size() == 1);
  tick(tested, 2999); CHECK(attempts.size() == 2);
}

void holdsReleaseAndCooldown() {
  setup(true, true); Automation tested; rule(tested, "gpio_4", high, low, 2, 3, 0);
  tick(tested, 0); tick(tested, 1999); CHECK(attempts.empty());
  tick(tested, 2000); CHECK(attempts.size() == 1 && attempts[0].value == 4000);
  inputs.list[0].state = false; tick(tested, 3000);
  inputs.list[0].state = true; tick(tested, 4000);   // flapped back: nothing
  inputs.list[0].state = false; tick(tested, 5000);
  tick(tested, 7999); CHECK(attempts.size() == 1);
  tick(tested, 8000); CHECK(attempts.size() == 2 && attempts[1].value == 5000);

  setup(true, true); Automation cooled; rule(cooled, "gpio_4", high, low, 0, 0, 10);
  tick(cooled, 0); CHECK(attempts.size() == 1);
  inputs.list[0].state = false; tick(cooled, 100);
  CHECK(phase(cooled) == "COOLDOWN");
  tick(cooled, 9999); CHECK(attempts.size() == 1);
  tick(cooled, 10000); CHECK(attempts.size() == 2 && attempts[1].value == 5000);
}

void unknownKeepsLastState() {
  setup(true, true); Automation tested; rule(tested);
  tick(tested, 0); CHECK(attempts.size() == 1);
  inputs.list[0].known = false; tick(tested, 1000);
  CHECK(phase(tested) == "WAITING_FOR_DATA" && tested.rules[0].confirmedState() == 1);
  for (uint32_t t = 2000; t < 60000; t += 1000) tick(tested, t);
  CHECK(attempts.size() == 1);
  inputs.list[0].known = true; tick(tested, 61000);
  CHECK(attempts.size() == 1);  // same state as before: nothing to re-apply

  // Unknown from the start dispatches nothing.
  setup(true, true); inputs.list[0].known = false;
  Automation blind; rule(blind);
  for (uint32_t t = 0; t < 20000; t += 1000) tick(blind, t);
  CHECK(attempts.empty());
}

void windowIsPartOfTheCondition() {
  setup(true, true); Automation tested;
  rule(tested, "gpio_4", high, low, 0, 0, 0, ",\"window\":{\"from\":\"12:00\",\"to\":\"13:00\"}");
  tick(tested, 0); CHECK(attempts.empty());              // clock unknown -> UNKNOWN
  hostTimeKnown = true; hostLocalTime.tm_hour = 11;
  tick(tested, 1000);
  CHECK(attempts.size() == 1 && attempts[0].value == 5000);  // outside -> FALSE branch
  hostLocalTime.tm_hour = 12; tick(tested, 2000);
  CHECK(attempts.size() == 2 && attempts[1].value == 4000);
  hostLocalTime.tm_hour = 13; tick(tested, 3000);
  CHECK(attempts.size() == 3 && attempts[2].value == 5000);
}

void periodicReconcile() {
  setup(true, true); Automation tested; rule(tested);
  tick(tested, 0); CHECK(attempts.size() == 1);
  tick(tested, 299999); CHECK(attempts.size() == 1);
  tick(tested, 300000); CHECK(attempts.size() == 2 && attempts[1].value == 4000);
  CHECK(transmissions.size() == 1);
}

void relaysAreKeptToo() {
  const char* withRelay = R"([{"type":"device","id":"relay","on":true},
      {"type":"write","key":"battery_absorption_number","value":400}])";
  setup(true, true); Automation tested; rule(tested, "gpio_4", withRelay, low);
  tick(tested, 0);
  CHECK(relayCommands.size() == 1 && relayCommands[0] && attempts.size() == 1);
  // An unreachable relay stops the branch and is retried with backoff.
  inputs.list[0].state = false; tick(tested, 100);
  inputs.list[0].state = true; relayFailures = 1; tick(tested, 200);
  CHECK(relayCommands.size() == 2 && pending(tested) && attempts.size() == 2);
  tick(tested, 5200);
  CHECK(relayCommands.size() == 3 && attempts.size() == 3 && !pending(tested));

  // Relay-only branches do not depend on the inverter link.
  setup(true, false); Automation relayOnly;
  rule(relayOnly, "gpio_4", R"([{"type":"device","id":"relay","on":true}])", "[]");
  tick(relayOnly, 0); CHECK(relayCommands.size() == 1);
}

void emptyBranchDoesNotLoop() {
  setup(true, false); Automation tested; rule(tested, "gpio_4", high, "[]");
  tick(tested, 0); inputs.list[0].state = false; tick(tested, 100);
  CHECK(!pending(tested));
  engine.inv(0)->online = true;
  for (uint32_t t = 1000; t < 20000; t += 1000) tick(tested, t);
  CHECK(attempts.empty());
}

void disableAndEnable() {
  setup(true, true); Automation tested; rule(tested);
  tick(tested, 0); CHECK(attempts.size() == 1);
  tested.rules[0].enabled = false; tick(tested, 1000);
  inputs.list[0].state = false; tick(tested, 2000);
  CHECK(attempts.size() == 1);
  tested.rules[0].enabled = true; tick(tested, 3000);
  CHECK(attempts.size() == 2 && attempts[1].value == 5000);
}

void staleValuesAreUnknown() {
  setup(true, true);
  auto* voltage = engine.inv(0)->profile.find("battery_voltage_sensor");
  voltage->valid = true; voltage->value = 400; voltage->lastRead = 0;
  Automation tested; rule(tested, "battery_voltage_sensor > 300");
  tick(tested, 0); CHECK(attempts.size() == 1 && tested.rules[0].state == 1);
  tick(tested, 30000); CHECK(tested.rules[0].state == 1);    // 3 x 5 s, at least 30 s
  tick(tested, 30001); CHECK(tested.rules[0].state == -1);
  voltage->value = 100;  // a stale change must not trigger anything
  for (uint32_t t = 31000; t < 60000; t += 1000) tick(tested, t);
  CHECK(attempts.size() == 1);
  voltage->lastRead = 60000; tick(tested, 60000);
  CHECK(tested.rules[0].state == 0 && attempts.size() == 2 && attempts[1].value == 5000);
}

void eventModeKeepsItsBaseline() {
  for (const char* expr : {"battery_voltage_sensor > 300", "gpio_4 && battery_voltage_sensor > 300"}) {
    setup(true, true); auto* voltage = engine.inv(0)->profile.find("battery_voltage_sensor");
    voltage->valid = true; voltage->value = 400;
    Automation tested; rule(tested, expr, high, low, 0, 0, 0, "", "event");
    tick(tested, 0);
    CHECK(attempts.empty());
    engine.inv(0)->online = false; tick(tested, 1);
    engine.inv(0)->online = true; tick(tested, 6000);
    CHECK(attempts.empty());
    voltage->value = 200; tick(tested, 6001);
    voltage->value = 400; tick(tested, 6002);
    CHECK(attempts.size() == 2);  // normal FALSE/TRUE edges remain intact
    failKey = "battery_absorption_number"; failures = 1;
    voltage->value = 200; tick(tested, 6003);
    for (uint32_t t = 7000; t < 400000; t += 5000) tick(tested, t);
    CHECK(attempts.size() == 3);  // event mode never retries
  }
}

void legacyRulesMigrate() {
  setup(true, true); Automation tested;
  CHECK(applyRules(tested, "[" + ruleJson("gpio_4", high, low, "", 0, 0, 0, "") + "," +
                          ruleJson("battery_voltage_sensor > 300", high, low, "", 0, 0, 0, "") + "]"));
  CHECK(tested.rules[0].mode == RuleMode::State);
  CHECK(tested.rules[1].mode == RuleMode::Event);
  JsonDocument doc;
  tested.toJson(doc.to<JsonArray>(), false);
  CHECK(doc[0]["mode"] == "state" && doc[1]["mode"] == "event");
}

void singleInverterAndConflicts() {
  setup(true, true); Automation tested;
  String error;
  const char* other = R"([{"type":"write","inv":1,"key":"battery_absorption_number","value":400}])";
  CHECK(!applyRules(tested, "[" + ruleJson("gpio_4", other, "[]", "state", 0, 0, 0, "") + "]",
               nullptr, &error));
  CHECK(error.indexOf("one inverter") >= 0);
  CHECK(!applyRules(tested, "[" + ruleJson("gpio_4", high, low, "state", 0, 0, 0, ",\"inv\":1") + "]"));

  std::vector<String> warnings;
  CHECK(applyRules(tested, "[" + ruleJson("gpio_4", high, low, "state", 0, 0, 0, "") + "," +
                          ruleJson("!gpio_4", high, "[]", "state", 0, 0, 0, "") + "]", &warnings));
  CHECK(warnings.size() == 1 && warnings[0].indexOf("battery_absorption_number") >= 0);
  warnings.clear();
  CHECK(applyRules(tested, "[" + ruleJson("gpio_4", high, low, "state", 0, 0, 0, "") + "]", &warnings));
  CHECK(warnings.empty());
}
}  // namespace

ModbusEngine engine;
Devices devices;
GpioInputs inputs;
uint32_t millis() { return now; }
bool ModbusEngine::begin() { _invs.clear(); _invs.resize(1); return true; }
bool ModbusEngine::writeItem(size_t index, const String& key, JsonVariant value, String& error) {
  auto* rt = inv(index); auto* item = rt ? rt->profile.find(key) : nullptr;
  if (!item) { error = "unknown item"; return false; }
  std::vector<uint16_t> words;
  if (!codec::encode(*item, value, words, error)) return false;
  CHECK(words.size() == 1);
  attempts.push_back({key, words[0]});
  if (!rt->online) { error = "offline"; return false; }
  if (failures > 0 && (failKey.isEmpty() || key == failKey)) {
    --failures; error = "simulated missing acknowledgement"; return false;
  }
  auto& previous = remote[key.c_str()];
  if (previous != words[0]) { transmissions.push_back({key, words[0]}); previous = words[0]; }
  return true;
}
Device* Devices::find(const String& id) {
  for (auto& device : list) if (device.id == id) return &device;
  return nullptr;
}
bool Devices::setState(const String&, bool on, String& error) {
  relayCommands.push_back(on);
  if (relayFailures > 0) { --relayFailures; error = "relay unreachable"; return false; }
  return true;
}
GpioInput* GpioInputs::find(const String& id) {
  for (auto& input : list) if (input.id == id) return &input;
  return nullptr;
}

int main() {
  appliesInitialStateOnce(); waitsForInverterThenApplies(); reconnectReappliesWithoutRewriting();
  onlyLatestOfflineLevelIsApplied(); failuresBackOff(); retrySurvivesMillisRollover();
  holdsReleaseAndCooldown(); unknownKeepsLastState(); windowIsPartOfTheCondition();
  periodicReconcile(); relaysAreKeptToo(); emptyBranchDoesNotLoop(); disableAndEnable();
  staleValuesAreUnknown(); eventModeKeepsItsBaseline(); legacyRulesMigrate();
  singleInverterAndConflicts();
  std::remove("artifacts/host_tests/automation-profile.json");
  std::cout << "Automation keep-state/event mode integration tests passed\n";
}
