#include "Automation.h"

#include <LittleFS.h>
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
const char* OPS[] = {"<", "<=", ">", ">=", "==", "!="};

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
  json["inv"] = c.inv;
  json["key"] = c.key;
  json["op"] = c.op;
  if (c.svalue.length()) json["value"] = c.svalue;
  else json["value"] = c.value;
}

void actionToJson(const Action& action, JsonObject json) {
  if (action.write) {
    json["type"] = "write";
    json["inv"] = action.inv;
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
    action.key = json["key"] | "";
    serializeJson(json["value"], action.value);
    InverterRuntime* rt = engine.inv(action.inv);
    Item* item = rt ? rt->profile.find(action.key) : nullptr;
    if (!item || !item->writable || json["value"].isNull()) {
      err = "unknown or read-only write target";
      return false;
    }
    std::vector<uint16_t> words;
    String codecError;
    if (!codec::encode(*item, json["value"], words, codecError)) {
      err = "invalid action value: " + codecError;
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

bool resolveValue(size_t inv, const String& name, Value& out) {
  if (GpioInput* input = inputs.find(name)) {
    out = input->known ? Value::boolean(input->state) : Value::unknown();
    return true;
  }
  InverterRuntime* rt = engine.inv(inv);
  Item* item = rt ? rt->profile.find(name) : nullptr;
  if (!item) return false;
  if (!rt->online || !item->valid) out = Value::unknown();
  else if (item->text.length()) out = Value::string(item->text);
  else out = Value::num(item->value);
  return true;
}

bool compileExpression(size_t inv, const String& source, Expression& expression, String& err) {
  if (!expression.compile(source, err)) return false;
  if (!engine.inv(inv)) {
    err = "unknown inverter";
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

void configureGpioLevel(Rule& rule) {
  if (!rule.expressionRule) return;
  const auto variables = rule.expression.variables();
  if (variables.empty()) return;
  for (const auto& variable : variables) if (!inputs.find(variable)) return;
  for (const auto* actions : {&rule.onTrue, &rule.onFalse}) {
    for (const auto& action : *actions) {
      if (!action.write) continue;
      bool present = false;
      for (const auto& link : rule.targetLinks) if (link.inv == action.inv) present = true;
      if (!present) {
        Rule::TargetLink link;
        link.inv = action.inv;
        rule.targetLinks.push_back(link);
      }
    }
  }
  rule.gpioLevel = !rule.targetLinks.empty();
  rule.restorePending = rule.gpioLevel;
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

bool inWindow(const Rule& rule) {
  if (!rule.from.length() || !rule.to.length()) return true;
  struct tm time;
  if (!getLocalTime(&time, 0)) return false;
  int from, to;
  if (!parseClock(rule.from, from) || !parseClock(rule.to, to)) return false;
  int now = time.tm_hour * 60 + time.tm_min;
  if (from < to) return now >= from && now < to;
  return now >= from || now < to;
}

bool conditionMet(const Condition& c) {
  InverterRuntime* rt = engine.inv(c.inv);
  if (!rt || !rt->online) return false;
  Item* item = rt->profile.find(c.key);
  if (!item || !item->valid) return false;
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
  if (!inWindow(rule) || rule.when.empty()) return false;
  if (rule.anyOf) {
    for (const auto& condition : rule.when) if (conditionMet(condition)) return true;
    return false;
  }
  for (const auto& condition : rule.when) if (!conditionMet(condition)) return false;
  return true;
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
bool executeActions(const String& ruleName, const std::vector<Action>& actions,
                    bool writesOnly, bool gpioLevel, String& error) {
  for (const auto& action : actions) {
    if (writesOnly && !action.write) continue;
    String err;
    bool available = true;
    if (gpioLevel && action.write) {
      auto* target = engine.inv(action.inv);
      available = target && target->online;
      if (!available) err = "inverter unavailable; waiting to apply current GPIO state";
    }
    if (!available || !runAction(action, err)) {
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
  "confirmed_state", "last_run_s", "last_error", "error",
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
      InverterRuntime* rt = engine.inv(condition.inv);
      if (!rt || !rt->profile.find(condition.key)) {
        err = "unknown condition key in rule: " + rule.name;
        return false;
      }
    }
  }
  configureGpioLevel(rule);
  return true;
}

constexpr uint32_t REVALIDATE_MS = 10000;

}  // namespace

const char* automationPhaseName(RulePhase phase) { return phaseName(phase); }

void Automation::toJson(JsonArray out, bool runtime) const {
  StateLock lock;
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
    if (rule.expressionRule) {
      json["inv"] = rule.inv;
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
    json["gpio_level"] = rule.gpioLevel;
    json["restore_pending"] = rule.enabled && rule.restorePending;
    json["phase"] = rule.enabled
        ? phaseName(rule.machine.phase(millis(), rule.timing())) : "DISABLED";
    json["remaining_s"] = (rule.machine.remainingMs(millis(), rule.timing()) + 999) / 1000;
    json["confirmed_state"] = stateName(rule.machine.confirmedState());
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
  _restoreCursor = 0;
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

bool Automation::applyJson(JsonArray in, String& err) {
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
        err = ruleError;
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
  _restoreCursor = 0;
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

bool Automation::pollsWrite(size_t inv, const String& key) const {
  StateLock lock;
  for (const auto& rule : rules) {
    if (!rule.enabled || !rule.gpioLevel) continue;
    for (const auto* actions : {&rule.onTrue, &rule.onFalse})
      for (const auto& action : *actions)
        if (action.write && action.inv == inv && action.key == key) return true;
  }
  return false;
}

void Automation::tick() {
  StateLock lock;
  uint32_t now = millis();
  bool restored = false;
  revalidateBroken(now);

  // Runs actions with the state lock released. Returns false if the rule list
  // was replaced meanwhile: the caller must then stop touching `rules`.
  auto run = [&](size_t index, const std::vector<Action>& actions,
                 bool writesOnly, bool& ok) -> bool {
    const std::vector<Action> copy = actions;
    const String name = rules[index].name;
    const bool gpioLevel = rules[index].gpioLevel;
    const uint32_t generation = _generation;
    String error;
    lock.unlock();
    ok = executeActions(name, copy, writesOnly, gpioLevel, error);
    lock.lock();
    if (generation != _generation) return false;
    rules[index].lastError = ok ? "" : error;
    return true;
  };

  for (size_t index = 0; index < rules.size(); index++) {
    Rule& rule = rules[index];
    const int oldState = rule.state;
    const bool oldRestore = rule.restorePending;
    if (rule.broken) continue;
    if (!rule.enabled) {
      rule.machine.reset();
      rule.state = -1;
      rule.gpioSample = -1;
      rule.actionAttempted = false;
      rule.restorePending = rule.gpioLevel;
      if (oldState != -1 || rule.notifiedPhase != -2) {
        if (onRule) onRule(index, rule);
        rule.notifiedPhase = -2;
        rule.lastNotify = now;
      }
      continue;
    }

    RuleSample sample = RuleSample::Unknown;
    if (rule.expressionRule) {
      uint8_t expressionInv = rule.inv;
      Value value = rule.expression.evaluate([expressionInv](const String& name, Value& out) {
        return resolveValue(expressionInv, name, out);
      });
      if (value.type != ValueType::Unknown && inWindow(rule))
        sample = value.number != 0 ? RuleSample::True : RuleSample::False;
    } else {
      sample = legacyRuleMet(rule) ? RuleSample::True : RuleSample::False;
    }
    rule.state = sample == RuleSample::True ? 1 : sample == RuleSample::False ? 0 : -1;

    if (rule.gpioLevel) {
      for (auto& link : rule.targetLinks) {
        auto* target = engine.inv(link.inv);
        bool online = target && target->online;
        if (online != link.online) rule.restorePending = true;
        link.online = online;
      }
      if (rule.gpioSample != rule.state) {
        rule.gpioSample = rule.state;
        rule.gpioSince = now;
      }
      if (rule.state < 0) rule.restorePending = true;
    }

    const bool hasTrueActions = rule.expressionRule ? !rule.onTrue.empty() : true;
    const bool hasFalseActions = rule.expressionRule && !rule.onFalse.empty();
    const uint32_t qualificationMs = (rule.state > 0 ? rule.holdS : rule.releaseS) * 1000U;
    const bool qualified = !rule.gpioLevel ||
        (rule.state >= 0 && now - rule.gpioSince >= qualificationMs);
    RuleAction action = rule.machine.update(sample, now, rule.timing(),
        hasTrueActions, hasFalseActions, rule.expressionRule, qualified);
    bool attempted = false;
    if (action == RuleAction::OnTrue || action == RuleAction::OnFalse) {
      rule.lastRunAt = now;
      attempted = rule.actionAttempted = true;
      const bool onTrue = action == RuleAction::OnTrue;
      const std::vector<Action> single = {rule.then};
      const auto& actions = !onTrue ? rule.onFalse : rule.expressionRule ? rule.onTrue : single;
      bool ok = false;
      if (!run(index, actions, false, ok)) return;  // rules replaced meanwhile
      Rule& current = rules[index];
      if (current.gpioLevel) current.restorePending = !ok && hasWrites(actions);
    }

    Rule& current = rules[index];
    // Reconcile only the latest stable GPIO level. Successful normal edges
    // already applied their writes; recovery never repeats relay commands.
    if (current.gpioLevel && current.restorePending && !attempted && current.state >= 0) {
      const auto phase = current.machine.phase(now, current.timing());
      const uint32_t stableMs = (current.state ? current.holdS : current.releaseS) * 1000U;
      bool stable = now - current.gpioSince >= stableMs &&
          current.machine.confirmedState() == current.state &&
          phase != RulePhase::PendingTrue && phase != RulePhase::PendingFalse &&
          phase != RulePhase::Cooldown;
      const auto& actions = current.state ? current.onTrue : current.onFalse;
      if (stable && !hasWrites(actions)) {
        current.restorePending = false;
        current.lastError = "";
      } else if (stable) {
        bool online = true;
        for (const auto& item : actions) {
          if (!item.write) continue;
          auto* target = engine.inv(item.inv);
          if (!target || !target->online) online = false;
        }
        const uint32_t interval = current.cooldownS > 5 ? current.cooldownS * 1000U : 5000U;
        if (online && !restored && index >= _restoreCursor &&
            (!current.actionAttempted || now - current.lastRunAt >= interval)) {
          bool ok = false;
          if (!run(index, actions, true, ok)) return;  // rules replaced meanwhile
          Rule& after = rules[index];
          after.restorePending = !ok;
          after.lastRunAt = now;
          attempted = after.actionAttempted = true;
          after.machine.recordRun(now);
          restored = true;
          _restoreCursor = (index + 1) % rules.size();
        }
      }
    }

    Rule& notified = rules[index];
    const RulePhase phase = notified.machine.phase(now, notified.timing());
    const bool changing = phase == RulePhase::PendingTrue ||
        phase == RulePhase::PendingFalse || phase == RulePhase::Cooldown;
    if (attempted || oldRestore != notified.restorePending || oldState != notified.state ||
        notified.notifiedPhase != (int)phase ||
        (changing && (uint32_t)(now - notified.lastNotify) >= 1000)) {
      if (onRule) onRule(index, notified);
      notified.notifiedPhase = (int)phase;
      notified.lastNotify = now;
    }
  }
  if (!restored) _restoreCursor = 0;
}
