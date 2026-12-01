#pragma once
// Edge-triggered automation with legacy conditions or safe expressions.
// Expression form:
//   {"name":"...","enabled":true,"inv":0,
//    "expression":"battery_sensor < 30 && !inverter_grid",
//    "hold_s":30,"release_s":5,"cooldown_s":60,
//    "window":{"from":"22:00","to":"06:00"},
//    "on_true":[{"type":"device","id":"boiler","on":false}],
//    "on_false":[{"type":"write","inv":0,"key":"...","value":8000}]}
// Legacy {when:{all/any:[...]},then:{...}} remains fully supported.
#include <Arduino.h>
#include <ArduinoJson.h>
#include <functional>
#include <vector>
#include "Expression.h"
#include "RuleStateMachine.h"

struct Condition {
  uint8_t inv = 0;
  String key, op = ">";
  double value = 0;
  String svalue;
};

struct Action {
  bool write = false;
  String deviceId;
  bool deviceOn = false;
  uint8_t inv = 0;
  String key;
  String value;  // raw JSON fragment, validated by codec::encode before saving
};

struct Rule {
  String name;
  bool enabled = true;
  bool anyOf = false;
  std::vector<Condition> when;
  Action then;                 // legacy rules
  bool expressionRule = false;
  Expression expression;
  uint8_t inv = 0;
  std::vector<Action> onTrue, onFalse;
  uint32_t holdS = 0;
  uint32_t releaseS = 0;
  uint32_t cooldownS = 0;
  String from, to;

  RuleStateMachine machine;
  int state = -1;              // latest evaluated sample: -1 UNKNOWN, 0 FALSE, 1 TRUE
  int notifiedPhase = -1;
  uint32_t lastNotify = 0;
  uint32_t lastRunAt = 0;      // millis of the latest action run, zero if none
  String lastError;

  // Runtime-only GPIO level reconciliation. No historical command queue.
  struct TargetLink { uint8_t inv; bool online = false; };
  bool gpioLevel = false;
  bool restorePending = false;
  int gpioSample = -1;
  uint32_t gpioSince = 0;
  bool actionAttempted = false;
  std::vector<TargetLink> targetLinks;

  RuleTiming timing() const {
    return {holdS * 1000U, releaseS * 1000U, cooldownS * 1000U};
  }
};

class Automation {
public:
  bool begin() { return load(); }
  bool load();
  bool save() const;
  bool applyJson(JsonArray in, String& err);
  void toJson(JsonArray out) const;
  void tick();
  bool preview(size_t inv, const String& source, Value& result, String& err) const;
  bool usesDevice(const String& id) const;
  bool usesInput(const String& id) const;
  bool pollsWrite(size_t inv, const String& key) const;

  std::vector<Rule> rules;
  std::function<void(size_t index, const Rule&)> onRule;

private:
  bool _loadPending = false;
  uint32_t _lastLoadRetry = 0;
  size_t _restoreCursor = 0;
};

const char* automationPhaseName(RulePhase phase);

extern Automation automation;
