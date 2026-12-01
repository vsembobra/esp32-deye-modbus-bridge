#include "Automation.h"

#include <LittleFS.h>
#include <algorithm>
#include <map>
#include "Codec.h"
#include "Devices.h"
#include "FsUtil.h"
#include "GpioInputs.h"
#include "ModbusEngine.h"
#include "StateLock.h"

Automation automation;

namespace {

constexpr const char* RULES_PATH = "/automation.json";
constexpr const char* RULES_BACKUP_PATH = "/automation.bad.json";
constexpr size_t MAX_RULES = 24;
constexpr size_t MAX_ACTIONS = 8;
constexpr uint32_t REVALIDATE_MS = 10000;
// A decoded value older than this many poll intervals counts as UNKNOWN:
// one register block may fail for long while the inverter stays "online".
constexpr uint32_t STALE_INTERVALS = 3;
constexpr uint32_t MIN_STALE_MS = 30000;
const char* OPS[] = {"<", "<=", ">", ">=", "==", "!="};
const char* SINGLE_INVERTER = "this gateway controls one inverter: \"inv\" must be 0";

bool validOp(const String& op) {
  for (const char* candidate : OPS) if (op == candidate) return true;
  return false;
}

Condition conditionFromJson(JsonObject json, bool& ok) {
  Condition c;
  c.inv = json["inv"] | 0;
  c.key = json["key"] | "";
  c.op = json["op"] | ">";
  if (json["value"].is<const char*>()) c.svalue = json["value"].as<const char*>();
  else c.value = json["value"] | 0.0;
  ok = c.key.length() > 0 && validOp(c.op);
  return c;
}

void conditionToJson(const Condition& c, JsonObject json) {
  json["key"] = c.key;
  json["op"] = c.op;
  if (c.svalue.length()) json["value"] = c.svalue;
  else json["value"] = c.value;
}

void actionToJson(const Action& action, JsonObject json) {
  if (action.write) {
    json["type"] = "write";
    json["key"] = action.key;
    JsonDocument value;
    if (!deserializeJson(value, action.value)) json["value"] = value.as<JsonVariant>();
  } else {
    json["type"] = "device";
    json["id"] = action.deviceId;
    json["on"] = action.deviceOn;
  }
}

bool parseAction(JsonObject json, Action& action, String& err) {
  const char* type = json["type"] | "device";
  action.write = !strcmp(type, "write");
  if (action.write) {
    action.inv = json["inv"] | 0;
    if (action.inv != 0) {
      err = SINGLE_INVERTER;
      return false;
    }
    action.key = json["key"] | "";
    serializeJson(json["value"], action.value);
    InverterRuntime* rt = engine.inv(action.inv);
    Item* item = rt ? rt->profile.find(action.key) : nullptr;
    if (!item || !item->writable || json["value"].isNull()) {
      err = "unknown or read-only write target: " + action.key;
      return false;
    }
    std::vector<uint16_t> words;
    String codecError;
    if (!codec::encode(*item, json["value"], words, codecError)) {
      err = action.key + ": " + codecError;
      return false;
    }
  } else {
    if (strcmp(type, "device")) {
      err = "action type must be device or write";
      return false;
    }
    action.deviceId = json["id"] | "";
    action.deviceOn = json["on"] | false;
    if (!devices.find(action.deviceId)) {
      err = "unknown device: " + action.deviceId;
      return false;
    }
  }
  return true;
}

bool parseActions(JsonVariant json, std::vector<Action>& actions, String& err) {
  if (json.isNull()) return true;
  JsonArray list = json.as<JsonArray>();
  if (list.isNull() || list.size() > MAX_ACTIONS) {
    err = "on_true/on_false must be arrays with at most 8 actions";
    return false;
  }
  for (JsonObject item : list) {
    Action action;
    if (!parseAction(item, action, err)) return false;
    actions.push_back(std::move(action));
  }
  return true;
}

bool fresh(const Item& item) {
  const uint32_t limit = std::max<uint32_t>(item.interval * 1000U * STALE_INTERVALS, MIN_STALE_MS);
  return (uint32_t)(millis() - item.lastRead) <= limit;
}

bool resolveValue(size_t inv, const String& name, Value& out) {
  if (GpioInput* input = inputs.find(name)) {
    out = input->known ? Value::boolean(input->state) : Value::unknown();
    return true;
  }
  InverterRuntime* rt = engine.inv(inv);
  Item* item = rt ? rt->profile.find(name) : nullptr;
  if (!item) return false;
  if (!rt->online || !item->valid || !fresh(*item)) out = Value::unknown();
  else if (item->text.length()) out = Value::string(item->text);
  else out = Value::num(item->value);
  return true;
}

bool compileExpression(size_t inv, const String& source, Expression& expression, String& err) {
  if (!expression.compile(source, err)) return false;
  if (!engine.inv(inv)) {
    err = "no inverter configured";
    return false;
  }
  for (const String& variable : expression.variables()) {
    Value ignored;
    if (!resolveValue(inv, variable, ignored)) {
      err = "unknown variable: " + variable;
      return false;
    }
  }
  return true;
}

bool hasWrites(const std::vector<Action>& actions) {
  for (const auto& action : actions) if (action.write) return true;
  return false;
}

// Rules saved before modes existed: GPIO-only expressions that write to the
// inverter already behaved as "keep state" (GPIO level recovery).
RuleMode legacyMode(const Rule& rule) {
  if (!rule.expressionRule) return RuleMode::Event;
  const auto variables = rule.expression.variables();
  if (variables.empty()) return RuleMode::Event;
  for (const auto& variable : variables) if (!inputs.find(variable)) return RuleMode::Event;
  return hasWrites(rule.onTrue) || hasWrites(rule.onFalse) ? RuleMode::State : RuleMode::Event;
}

const char* stateName(int state) {
  if (state > 0) return "TRUE";
  if (state == 0) return "FALSE";
  return "UNKNOWN";
}

const char* phaseName(RulePhase phase) {
  switch (phase) {
    case RulePhase::Baseline: return "BASELINE";
    case RulePhase::Unknown: return "WAITING_FOR_DATA";
    case RulePhase::Idle: return "IDLE";
    case RulePhase::Active: return "ACTIVE";
    case RulePhase::PendingTrue: return "PENDING_TRUE";
    case RulePhase::PendingFalse: return "PENDING_FALSE";
    case RulePhase::Cooldown: return "COOLDOWN";
    case RulePhase::Retry: return "RETRY";
    case RulePhase::WaitingTarget: return "WAITING_FOR_INVERTER";
  }
  return "UNKNOWN";
}

bool parseClock(const String& text, int& minutes) {
  int hour, minute;
  char trailing;
  if (text.length() != 5 || text[2] != ':' ||
      sscanf(text.c_str(), "%d:%d%c", &hour, &minute, &trailing) != 2 ||
      hour < 0 || hour > 23 || minute < 0 || minute > 59) return false;
  minutes = hour * 60 + minute;
  return true;
}

// 1 inside the window (or no window), 0 outside, -1 when the clock is unknown.
int windowState(const Rule& rule) {
  if (!rule.from.length() || !rule.to.length()) return 1;
  struct tm time;
  if (!getLocalTime(&time, 0)) return -1;
  int from, to;
  if (!parseClock(rule.from, from) || !parseClock(rule.to, to)) return -1;
  int now = time.tm_hour * 60 + time.tm_min;
  if (from < to) return now >= from && now < to;
  return now >= from || now < to;
}

bool conditionMet(const Condition& c) {
  InverterRuntime* rt = engine.inv(c.inv);
  if (!rt || !rt->online) return false;
  Item* item = rt->profile.find(c.key);
  if (!item || !item->valid || !fresh(*item)) return false;
  if (c.svalue.length() && (c.op == "==" || c.op == "!=")) {
    bool equal = item->text == c.svalue;
    return c.op == "==" ? equal : !equal;
  }
  double value = item->value;
  if (c.op == "<") return value < c.value;
  if (c.op == "<=") return value <= c.value;
  if (c.op == ">") return value > c.value;
  if (c.op == ">=") return value >= c.value;
  if (c.op == "==") return value == c.value;
  if (c.op == "!=") return value != c.value;
  return false;
}

bool legacyRuleMet(const Rule& rule) {
  if (rule.when.empty()) return false;
  if (rule.anyOf) {
    for (const auto& condition : rule.when) if (conditionMet(condition)) return true;
    return false;
  }
  for (const auto& condition : rule.when) if (!conditionMet(condition)) return false;
  return true;
}

RuleSample evaluate(const Rule& rule) {
  const int window = windowState(rule);
  if (window < 0) return RuleSample::Unknown;
  if (!rule.expressionRule)
    return window && legacyRuleMet(rule) ? RuleSample::True : RuleSample::False;
  const uint8_t inv = rule.inv;
  Value value = rule.expression.evaluate([inv](const String& name, Value& out) {
    return resolveValue(inv, name, out);
  });
  if (value.type == ValueType::Unknown) {
    // Outside the window the rule is FALSE whatever the data says.
    return window ? RuleSample::Unknown : RuleSample::False;
  }
  return window && value.number != 0 ? RuleSample::True : RuleSample::False;
}

bool runAction(const Action& action, String& err) {
  if (!action.write) return devices.setState(action.deviceId, action.deviceOn, err);
  JsonDocument value;
  if (deserializeJson(value, action.value)) {
    err = "bad stored action value";
    return false;
  }
  return engine.writeItem(action.inv, action.key, value.as<JsonVariant>(), err);
}

// Runs a rule's actions in order and stops at the first failure. Called
// WITHOUT the state lock: relay HTTP and inverter writes can take seconds.
bool executeActions(const String& ruleName, const std::vector<Action>& actions, String& error) {
  for (const auto& action : actions) {
    String err;
    if (!runAction(action, err)) {
      error = err;
      Serial.printf("[automation] rule '%s' action failed: %s\n",
                    ruleName.c_str(), err.c_str());
      return false;  // do not run later actions after a failed write/command
    }
  }
  Serial.printf("[automation] rule '%s' actions completed\n", ruleName.c_str());
  return true;
}

// Runtime-only fields that the UI sends back with a rule; never stored.
const char* const RUNTIME_KEYS[] = {
  "state", "gpio_level", "restore_pending", "phase", "remaining_s",
  "confirmed_state", "last_run_s", "last_error", "error", "failures",
};

Rule brokenRule(JsonObjectConst json, const String& error) {
  Rule rule;
  rule.broken = true;
  rule.brokenError = error;
  rule.name = json["name"] | "rule";
  rule.enabled = json["enabled"] | true;
  JsonDocument copy;
  JsonObject stored = copy.to<JsonObject>();
  for (JsonPairConst pair : json) {
    bool runtime = false;
    for (const char* key : RUNTIME_KEYS) if (pair.key() == key) runtime = true;
    if (!runtime) stored[pair.key()] = pair.value();
  }
  serializeJson(copy, rule.brokenJson);
  return rule;
}

bool parseRule(JsonObject json, Rule& rule, String& err) {
  rule = Rule{};
  rule.name = json["name"] | "rule";
  rule.enabled = json["enabled"] | true;
  for (const char* key : {"hold_s", "release_s", "cooldown_s"}) {
    if (!json[key].isNull() && !json[key].is<uint32_t>()) {
      err = String(key) + " must be a non-negative integer";
      return false;
    }
  }
  rule.holdS = json["hold_s"] | 0;
  rule.releaseS = json["release_s"] | 0;
  rule.cooldownS = json["cooldown_s"] | 0;
  rule.from = json["window"]["from"] | "";
  rule.to = json["window"]["to"] | "";
  int fromMinutes = 0, toMinutes = 0;
  bool windowPresent = rule.from.length() && rule.to.length();
  bool windowValid = !windowPresent ||
      (parseClock(rule.from, fromMinutes) && parseClock(rule.to, toMinutes) &&
       fromMinutes != toMinutes);
  if (!rule.name.length() || rule.name.length() > 80 ||
      (rule.from.length() != rule.to.length()) || !windowValid ||
      rule.holdS > 86400 || rule.releaseS > 86400 || rule.cooldownS > 86400) {
    err = "invalid rule name, timing (maximum 86400 s) or time window";
    return false;
  }

  rule.expressionRule = json["expression"].is<const char*>();
  if (rule.expressionRule) {
    rule.inv = json["inv"] | 0;
    if (rule.inv != 0) {
      err = SINGLE_INVERTER;
      return false;
    }
    if (!compileExpression(rule.inv, json["expression"].as<const char*>(),
                           rule.expression, err)) return false;
    if (!parseActions(json["on_true"], rule.onTrue, err) ||
        !parseActions(json["on_false"], rule.onFalse, err)) return false;
    if (rule.onTrue.empty() && rule.onFalse.empty()) {
      err = "add at least one on_true or on_false action";
      return false;
    }
  } else {
    JsonObject when = json["when"];
    rule.anyOf = !when["all"].isNull() ? false : !when["any"].isNull();
    JsonArray conditions = when[rule.anyOf ? "any" : "all"].as<JsonArray>();
    if (conditions.isNull()) {
      bool ok;
      Condition condition = conditionFromJson(when, ok);
      if (!ok) { err = "bad condition in rule: " + rule.name; return false; }
      rule.when.push_back(condition);
    } else {
      if (conditions.size() == 0) { err = "empty condition list"; return false; }
      for (JsonObject item : conditions) {
        bool ok;
        Condition condition = conditionFromJson(item, ok);
        if (!ok) { err = "bad condition in rule: " + rule.name; return false; }
        rule.when.push_back(condition);
      }
    }
    if (!parseAction(json["then"], rule.then, err)) return false;
    for (const auto& condition : rule.when) {
      if (condition.inv != 0) {
        err = SINGLE_INVERTER;
        return false;
      }
      InverterRuntime* rt = engine.inv(condition.inv);
      if (!rt || !rt->profile.find(condition.key)) {
        err = "unknown condition key in rule: " + rule.name;
        return false;
      }
    }
  }

  const char* mode = json["mode"] | "";
  if (!strcmp(mode, "state")) {
    if (!rule.expressionRule) {
      err = "keep-state mode needs an expression rule";
      return false;
    }
    rule.mode = RuleMode::State;
  } else if (!strcmp(mode, "event")) {
    rule.mode = RuleMode::Event;
  } else if (!*mode) {
    rule.mode = legacyMode(rule);
  } else {
    err = "mode must be state or event";
    return false;
  }
  return true;
}

// Two enabled rules driving the same parameter or relay fight each other.
void findConflicts(const std::vector<Rule>& rules, std::vector<String>& warnings) {
  std::map<std::string, std::vector<String>> targets;
  for (const auto& rule : rules) {
    if (rule.broken || !rule.enabled) continue;
    std::vector<std::string> seen;
    auto add = [&](const Action& action) {
      std::string target = action.write ? std::string("parameter ") + action.key.c_str()
                                        : std::string("relay ") + action.deviceId.c_str();
      for (const auto& previous : seen) if (previous == target) return;
      seen.push_back(target);
      targets[target].push_back(rule.name);
    };
    if (!rule.expressionRule) add(rule.then);
    for (const auto& action : rule.onTrue) add(action);
    for (const auto& action : rule.onFalse) add(action);
  }
  for (const auto& entry : targets) {
    if (entry.second.size() < 2) continue;
    String names;
    for (const auto& name : entry.second) {
      if (names.length()) names += ", ";
      names += name;
    }
    warnings.push_back(String(entry.first.c_str()) + " is controlled by several rules: " + names);
  }
}

}  // namespace

const char* automationPhaseName(RulePhase phase) { return phaseName(phase); }
const char* automationModeName(RuleMode mode) {
  return mode == RuleMode::State ? "state" : "event";
}

void Automation::toJson(JsonArray out, bool runtime) const {
  StateLock lock;
  const uint32_t now = millis();
  for (const auto& rule : rules) {
    JsonObject json = out.add<JsonObject>();
    if (rule.broken) {
      JsonDocument stored;
      if (!deserializeJson(stored, rule.brokenJson))
        for (JsonPair pair : stored.as<JsonObject>()) json[pair.key()] = pair.value();
      if (runtime) {
        json["error"] = rule.brokenError;
        json["state"] = "UNKNOWN";
        json["phase"] = "INVALID";
      }
      continue;
    }
    json["name"] = rule.name;
    json["enabled"] = rule.enabled;
    json["mode"] = automationModeName(rule.mode);
    if (rule.expressionRule) {
      json["expression"] = rule.expression.source();
      JsonArray onTrue = json["on_true"].to<JsonArray>();
      for (const auto& action : rule.onTrue) actionToJson(action, onTrue.add<JsonObject>());
      JsonArray onFalse = json["on_false"].to<JsonArray>();
      for (const auto& action : rule.onFalse) actionToJson(action, onFalse.add<JsonObject>());
    } else {
      JsonObject when = json["when"].to<JsonObject>();
      JsonArray conditions = when[rule.anyOf ? "any" : "all"].to<JsonArray>();
      for (const auto& condition : rule.when)
        conditionToJson(condition, conditions.add<JsonObject>());
      actionToJson(rule.then, json["then"].to<JsonObject>());
    }
    if (rule.holdS) json["hold_s"] = rule.holdS;
    if (rule.releaseS) json["release_s"] = rule.releaseS;
    if (rule.cooldownS) json["cooldown_s"] = rule.cooldownS;
    if (rule.from.length() && rule.to.length()) {
      JsonObject window = json["window"].to<JsonObject>();
      window["from"] = rule.from;
      window["to"] = rule.to;
    }
    if (!runtime) continue;
    json["state"] = stateName(rule.state);
    json["phase"] = rule.enabled ? phaseName(rule.phase(now)) : "DISABLED";
    json["remaining_s"] = (rule.remainingMs(now) + 999) / 1000;
    json["confirmed_state"] = stateName(rule.confirmedState());
    if (rule.mode == RuleMode::State && rule.reconciler.failures())
      json["failures"] = rule.reconciler.failures();
    if (rule.lastRunAt) json["last_run_s"] = rule.lastRunAt / 1000;
    if (rule.lastError.length()) json["last_error"] = rule.lastError;
  }
}

bool Automation::save() const {
  JsonDocument doc;
  toJson(doc.to<JsonArray>(), false);
  return saveJsonAtomic(RULES_PATH, doc);
}

bool Automation::load() {
  StateLock lock;
  rules.clear();
  ++_generation;
  File file = LittleFS.open(RULES_PATH, "r");
  if (!file) return true;
  JsonDocument doc;
  DeserializationError error = deserializeJson(doc, file);
  file.close();
  if (error || !doc.is<JsonArray>()) {
    // Keep the unreadable original for diagnosis; the next save starts fresh.
    LittleFS.remove(RULES_BACKUP_PATH);
    LittleFS.rename(RULES_PATH, RULES_BACKUP_PATH);
    Serial.printf("[automation] %s unreadable, moved to %s\n", RULES_PATH, RULES_BACKUP_PATH);
    return false;
  }
  size_t broken = 0;
  for (JsonObject json : doc.as<JsonArray>()) {
    if (rules.size() >= MAX_RULES) break;
    Rule rule;
    String err;
    if (!parseRule(json, rule, err)) {
      rule = brokenRule(json, err);
      ++broken;
      Serial.printf("[automation] rule '%s' kept disabled: %s\n",
                    rule.name.c_str(), err.c_str());
    }
    rules.push_back(std::move(rule));
  }
  Serial.printf("[automation] %u rule(s) loaded, %u invalid\n",
                (unsigned)rules.size(), (unsigned)broken);
  return true;
}

bool Automation::applyJson(JsonArray in, String& err, std::vector<String>* warnings) {
  StateLock lock;
  if (in.size() > MAX_RULES) {
    err = "too many rules (maximum 24)";
    return false;
  }
  std::vector<Rule> next;
  for (JsonObject json : in) {
    Rule rule;
    String ruleError;
    if (!parseRule(json, rule, ruleError)) {
      // Only a rule the firmware itself reported as broken may stay broken.
      if (json["error"].isNull()) {
        err = String(json["name"] | "rule") + ": " + ruleError;
        return false;
      }
      rule = brokenRule(json, ruleError);
    }
    next.push_back(std::move(rule));
  }
  std::vector<Rule> previous = std::move(rules);
  rules = std::move(next);
  if (!save()) {
    rules = std::move(previous);
    err = "failed to write rules file";
    return false;
  }
  ++_generation;
  if (warnings) findConflicts(rules, *warnings);
  return true;
}

void Automation::revalidateBroken(uint32_t now) {
  if (now - _lastRevalidate < REVALIDATE_MS) return;
  _lastRevalidate = now;
  for (auto& rule : rules) {
    if (!rule.broken) continue;
    JsonDocument doc;
    if (deserializeJson(doc, rule.brokenJson)) continue;
    Rule parsed;
    String err;
    if (parseRule(doc.as<JsonObject>(), parsed, err)) {
      Serial.printf("[automation] rule '%s' is valid again\n", parsed.name.c_str());
      rule = std::move(parsed);
    } else {
      rule.brokenError = err;
    }
  }
}

bool Automation::preview(size_t inv, const String& source, Value& result, String& err) const {
  StateLock lock;
  Expression expression;
  if (!compileExpression(inv, source, expression, err)) return false;
  result = expression.evaluate([inv](const String& name, Value& value) {
    return resolveValue(inv, name, value);
  });
  return true;
}

bool Automation::usesDevice(const String& id) const {
  StateLock lock;
  for (const auto& rule : rules) {
    if (!rule.expressionRule && !rule.then.write && rule.then.deviceId == id) return true;
    for (const auto* actions : {&rule.onTrue, &rule.onFalse}) {
      for (const auto& action : *actions)
        if (!action.write && action.deviceId == id) return true;
    }
  }
  return false;
}

bool Automation::usesInput(const String& id) const {
  StateLock lock;
  for (const auto& rule : rules) {
    if (!rule.expressionRule) continue;
    for (const String& variable : rule.expression.variables())
      if (variable == id) return true;
  }
  return false;
}

// Keep-state targets are polled every few seconds: they also prove that the
// inverter link is alive for maps without energy-flow sensors.
bool Automation::pollsWrite(size_t inv, const String& key) const {
  StateLock lock;
  for (const auto& rule : rules) {
    if (rule.broken || !rule.enabled || rule.mode != RuleMode::State) continue;
    for (const auto* actions : {&rule.onTrue, &rule.onFalse})
      for (const auto& action : *actions)
        if (action.write && action.inv == inv && action.key == key) return true;
  }
  return false;
}

void Automation::tick() {
  StateLock lock;
  const uint32_t now = millis();
  revalidateBroken(now);

  for (size_t index = 0; index < rules.size(); index++) {
    Rule& rule = rules[index];
    if (rule.broken) continue;
    const int oldState = rule.state;
    if (!rule.enabled) {
      rule.machine.reset();
      rule.reconciler.reset();
      rule.lastOnline = false;
      rule.state = -1;
      if (oldState != -1 || rule.notifiedPhase != -2) {
        if (onRule) onRule(index, rule);
        rule.notifiedPhase = -2;
        rule.lastNotify = now;
      }
      continue;
    }

    const RuleSample sample = evaluate(rule);
    rule.state = sample == RuleSample::True ? 1 : sample == RuleSample::False ? 0 : -1;

    RuleAction action;
    if (rule.mode == RuleMode::State) {
      const auto* rt = engine.inv(rule.inv);
      const bool online = rt && rt->online;
      const bool writes = hasWrites(rule.onTrue) || hasWrites(rule.onFalse);
      const bool reconnected = writes && online && !rule.lastOnline;
      rule.lastOnline = online;
      action = rule.reconciler.update(sample, now, rule.timing(),
          !rule.onTrue.empty(), !rule.onFalse.empty(),
          online || !hasWrites(rule.onTrue), online || !hasWrites(rule.onFalse), reconnected);
    } else {
      const bool hasTrue = rule.expressionRule ? !rule.onTrue.empty() : true;
      const bool hasFalse = rule.expressionRule && !rule.onFalse.empty();
      action = rule.machine.update(sample, now, rule.timing(), hasTrue, hasFalse,
                                   rule.expressionRule);
    }

    bool attempted = false;
    if (action == RuleAction::OnTrue || action == RuleAction::OnFalse) {
      attempted = true;
      rule.lastRunAt = now;
      const std::vector<Action> actions = action == RuleAction::OnFalse ? rule.onFalse
          : rule.expressionRule ? rule.onTrue : std::vector<Action>{rule.then};
      const String name = rule.name;
      const uint32_t generation = _generation;
      String error;
      lock.unlock();
      const bool ok = executeActions(name, actions, error);
      lock.lock();
      if (generation != _generation) return;  // rules replaced meanwhile
      Rule& done = rules[index];
      done.lastError = ok ? "" : error;
      if (done.mode == RuleMode::State) done.reconciler.finish(ok, millis());
    }

    Rule& current = rules[index];
    const RulePhase phase = current.phase(now);
    const bool changing = phase == RulePhase::PendingTrue || phase == RulePhase::PendingFalse ||
        phase == RulePhase::Cooldown || phase == RulePhase::Retry;
    if (attempted || oldState != current.state || current.notifiedPhase != (int)phase ||
        (changing && (uint32_t)(now - current.lastNotify) >= 1000)) {
      if (onRule) onRule(index, current);
      current.notifiedPhase = (int)phase;
      current.lastNotify = now;
    }
  }
}
