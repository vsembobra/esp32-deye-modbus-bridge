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
void commonNamesAndTime() {
  setup(true, true);
  auto* soc = engine.inv(0)->profile.find("battery_sensor");
  soc->valid = true; soc->value = 30; soc->lastRead = 0;
  Automation tested; rule(tested, "soc < 40 && pv_power - load_power < 100000");
  tick(tested, 0);
  CHECK(tested.rules[0].state == -1);  // TRUE && (pv/load without data) is UNKNOWN
  for (const char* key : {"pv_power_sensor", "load_power_sensor"}) {
    auto* item = engine.inv(0)->profile.find(key);
    item->valid = true; item->value = 1000; item->lastRead = 1000;
  }
  tick(tested, 1000);
  CHECK(tested.rules[0].state == 1 && attempts.size() == 1);

  Automation clock; rule(clock, "hour >= 12 && weekday <= 5");
  tick(clock, 2000); CHECK(clock.rules[0].state == -1);  // no clock at all
  hostTimeKnown = true; hostLocalTime.tm_hour = 12; hostLocalTime.tm_wday = 0;  // Sunday
  tick(clock, 3000); CHECK(clock.rules[0].state == 0);
  hostLocalTime.tm_wday = 2;
  tick(clock, 4000); CHECK(clock.rules[0].state == 1);
  CHECK(std::string(automationTimeSource()) == "ntp");

  String error;
  CHECK(!applyRules(clock, "[" + ruleJson("socc < 40", high, low, "state", 0, 0, 0, "") + "]",
                    nullptr, &error));
  CHECK(error.indexOf("socc") >= 0);
}

void inverterClockFallback() {
  setup(true, true);
  auto* clockItem = engine.inv(0)->profile.find(INVERTER_CLOCK_KEY);
  CHECK(clockItem);
  clockItem->valid = true; clockItem->text = "2026-12-01 23:59:30"; clockItem->lastRead = 0;
  Automation tested;
  rule(tested, "weekday == 3", high, low, 0, 0, 0, ",\"window\":{\"from\":\"00:00\",\"to\":\"01:00\"}");
  tick(tested, 0);
  CHECK(std::string(automationTimeSource()) == "inverter");
  CHECK(tested.rules[0].state == 0 && attempts.size() == 1 && attempts[0].value == 5000);
  tick(tested, 40000);  // 00:00:10 on Wednesday, 2026-12-02
  CHECK(tested.rules[0].state == 1 && attempts.size() == 2 && attempts[1].value == 4000);
  clockItem->valid = false; tick(tested, 41000);
  CHECK(tested.rules[0].state == -1 && std::string(automationTimeSource()) == "none");
}

void dryRunDescribesActions() {
  setup(true, false); Automation tested;
  JsonDocument doc, out;
  CHECK(!deserializeJson(doc, ruleJson("gpio_4", high,
      R"([{"type":"device","id":"relay","on":false}])", "state", 0, 0, 0, "")));
  String error;
  CHECK(tested.validate(doc.as<JsonObject>(), out.to<JsonObject>(), error));
  CHECK(out["mode"] == "state" && out["actions"].size() == 2);
  CHECK(out["actions"][0]["key"] == "battery_absorption_number");
  CHECK(out["actions"][0]["raw"][0] == 4000 && out["actions"][0]["current"].isNull());
  CHECK(out["actions"][1]["type"] == "device" && out["actions"][1]["branch"] == "false");
  CHECK(tested.rules.empty() && attempts.empty());  // nothing saved or written

  CHECK(!deserializeJson(doc, ruleJson("gpio_4",
      R"([{"type":"write","key":"grid_peak_shaving_number","value":5005}])", "[]", "state", 0, 0, 0, "")));
  CHECK(!tested.validate(doc.as<JsonObject>(), out.to<JsonObject>(), error));
  CHECK(error.indexOf("multiple of 10") >= 0);
}

void profileCompatibility() {
  setup(true, true); Automation tested;
  const char* peak = R"([{"type":"write","key":"grid_peak_shaving_switch","value":true},
      {"type":"write","key":"grid_peak_shaving_number","value":5000}])";
  const char* big = R"([{"type":"write","key":"grid_peak_shaving_number","value":30000}])";
  const char* threePhase = R"([{"type":"write","key":"grid_max_export_power_number","value":3000}])";
  CHECK(applyRules(tested, "[" + ruleJson("soc < 30", peak, "[]", "state", 0, 0, 0, "") + "," +
      ruleJson("gpio_4", big, "[]", "state", 0, 0, 0, "") + "," +
      ruleJson("!gpio_4", threePhase, "[]", "state", 0, 0, 0, "") + "]"));
  const auto keys = tested.referencedKeys();
  auto has = [&keys](const char* key) {
    for (const auto& k : keys) if (k == key) return true;
    return false;
  };
  CHECK(has("battery_sensor") && has("grid_peak_shaving_number") &&
        has("grid_max_export_power_number") && has(INVERTER_CLOCK_KEY) && !has("gpio_4"));

  Profile single;
  CHECK(single.load("deye_hybrid", 0, &keys));
  JsonDocument report;
  tested.checkProfile(single, report.to<JsonArray>());
  CHECK(report.size() == 3);
  CHECK(report[0]["ok"] == true);
  CHECK(report[1]["ok"] == false && report[1]["error"].as<String>().indexOf("22000") >= 0);
  CHECK(report[2]["ok"] == false &&
        report[2]["error"].as<String>().indexOf("grid_max_export_power_number") >= 0);
  // The active profile is untouched by the check.
  CHECK(engine.inv(0)->profile.find("grid_max_export_power_number"));
  tick(tested, 0);
  CHECK(attempts.size() >= 1);

  Profile lv;
  CHECK(lv.load("deye_p3", 0, &keys));
  tested.checkProfile(lv, report.to<JsonArray>());
  CHECK(report[0]["ok"] == true && report[1]["ok"] == true && report[2]["ok"] == true);
}
// The user's setup: one rule switches peak shaving on with gpio4, a second
// one switches it off with !gpio4 (both keep state, switch item with swBit).
void onOffRulePair() {
  setup(false, true);
  inputs.list[0].id = "gpio4";
  Automation tested;
  const char* on = R"([{"type":"write","key":"grid_peak_shaving_switch","value":true}])";
  const char* off = R"([{"type":"write","key":"grid_peak_shaving_switch","value":false}])";
  std::vector<String> warnings;
  CHECK(applyRules(tested, "[" + ruleJson("gpio4", on, "[]", "state", 0, 0, 0, "") + "," +
      ruleJson("!gpio4", off, "[]", "state", 0, 0, 0, "") + "]", &warnings));
  CHECK(warnings.size() == 1);
  tick(tested, 0);
  CHECK(attempts.size() == 1 && attempts[0].value == 0);   // off rule applies at boot
  inputs.list[0].state = true; tick(tested, 1000);
  CHECK(attempts.size() == 2 && attempts[1].value == 1);
  inputs.list[0].state = false; tick(tested, 2000);
  CHECK(attempts.size() == 3 && attempts[2].value == 0);
  inputs.list[0].state = true; tick(tested, 3000);
  inputs.list[0].state = false; tick(tested, 4000);
  CHECK(attempts.size() == 5 && attempts[4].value == 0);

  // Only the "on" rule enabled: nothing describes the OFF state.
  tested.rules[1].enabled = false;
  inputs.list[0].state = true; tick(tested, 5000);
  inputs.list[0].state = false; tick(tested, 6000);
  CHECK(attempts.size() == 6 && attempts[5].value == 1);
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
  singleInverterAndConflicts(); commonNamesAndTime(); inverterClockFallback();
  dryRunDescribesActions(); profileCompatibility(); onOffRulePair();
  std::remove("artifacts/host_tests/automation-profile.json");
  std::cout << "Automation keep-state/event mode integration tests passed\n";
}
