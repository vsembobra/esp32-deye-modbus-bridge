#pragma once
// Automation rules: legacy conditions or safe expressions.
// Expression form:
//   {"name":"...","enabled":true,"mode":"state",
//    "expression":"battery_sensor < 30 && !inverter_grid",
//    "hold_s":30,"release_s":5,"cooldown_s":60,
//    "window":{"from":"22:00","to":"06:00"},
//    "on_true":[{"type":"device","id":"boiler","on":false}],
//    "on_false":[{"type":"write","key":"...","value":8000}]}
//
// Modes:
//   state — keep the state described by the confirmed branch (see
//           StateReconciler.h): applied after boot, reconnection, failures
//           (with backoff) and every 5 minutes. Default for new rules.
//   event — run a branch once per confirmed change; the first state after
//           boot only sets the baseline. Legacy {when, then} rules use it.
// A time window is part of the condition: outside it the rule is FALSE,
// without a valid clock it is UNKNOWN. The clock is NTP or, without
// internet, the inverter's own clock (date_time_datetime).
//
// Besides profile item keys and GPIO input ids, expressions may use
//   soc, pv_power, grid_power, load_power, battery_power, generator_power
//     — the same on every Deye profile (taken from its energy-flow map),
//   hour (0-23), minute (0-59), weekday (1 = Monday ... 7 = Sunday).
//
// One gateway serves one inverter, so "inv" is always 0.
#include <Arduino.h>
#include <ArduinoJson.h>
#include <functional>
#include <vector>
#include "Expression.h"
#include "RuleStateMachine.h"
#include "StateReconciler.h"

class Profile;

// Polled in the background as the fallback clock for windows/time variables.
constexpr const char* INVERTER_CLOCK_KEY = "date_time_datetime";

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

enum class RuleMode : uint8_t { Event, State };

struct Rule {
  String name;
  bool enabled = true;
  // A saved rule that no longer validates (missing device, changed profile...)
  // is kept verbatim and never runs. It is retried periodically and is shown
  // in the UI with its error instead of silently disappearing.
  bool broken = false;
  String brokenError;
  String brokenJson;
  RuleMode mode = RuleMode::Event;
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

  RuleStateMachine machine;    // event mode
  StateReconciler reconciler;  // state mode
  bool lastOnline = false;     // state mode: detects inverter reconnection
  int state = -1;              // latest evaluated sample: -1 UNKNOWN, 0 FALSE, 1 TRUE
  int notifiedPhase = -1;
  uint32_t lastNotify = 0;
  uint32_t lastRunAt = 0;      // millis of the latest action run, zero if none
  String lastError;

  RuleTiming timing() const {
    return {holdS * 1000U, releaseS * 1000U, cooldownS * 1000U};
  }
  RulePhase phase(uint32_t now) const {
    return mode == RuleMode::State ? reconciler.phase(now, timing())
                                   : machine.phase(now, timing());
  }
  uint32_t remainingMs(uint32_t now) const {
    return mode == RuleMode::State ? reconciler.remainingMs(now, timing())
                                   : machine.remainingMs(now, timing());
  }
  int confirmedState() const {
    return mode == RuleMode::State ? reconciler.confirmedState() : machine.confirmedState();
  }
};

// Thread safety: every public method takes StateLock itself. tick() releases
// it while actions talk to relays or the inverter.
class Automation {
public:
  bool begin() { return load(); }
  // Loads rules one by one. Never rewrites the file: invalid rules are kept
  // as disabled "broken" entries so a later save cannot erase them.
  bool load();
  bool save() const;
  // User replacement. New rules must validate; rules that the UI received as
  // broken (they carry "error") may be stored again unchanged. Non-fatal
  // findings (two rules driving one parameter or relay) go to `warnings`.
  bool applyJson(JsonArray in, String& err, std::vector<String>* warnings = nullptr);
  void toJson(JsonArray out, bool runtime = true) const;
  void tick();
  bool preview(size_t inv, const String& source, Value& result, String& err) const;
  bool usesDevice(const String& id) const;
  bool usesInput(const String& id) const;
  bool pollsWrite(size_t inv, const String& key) const;

  // Dry run for the editor: validates one rule without saving it and
  // describes every action (encoded registers, current value, change).
  bool validate(JsonObject rule, JsonObject out, String& err) const;
  // Item keys the saved rules refer to, plus the energy-flow keys used by
  // the common names. A candidate profile only needs these items loaded.
  std::vector<String> referencedKeys() const;
  // Re-validates every saved rule against another (not active) profile and
  // reports [{name, ok, error}]. Changes nothing.
  void checkProfile(Profile& candidate, JsonArray report) const;

  std::vector<Rule> rules;
  std::function<void(size_t index, const Rule&)> onRule;

private:
  void revalidateBroken(uint32_t now);
  uint32_t _generation = 0;    // bumped whenever `rules` is replaced
  uint32_t _lastRevalidate = 0;
};

const char* automationPhaseName(RulePhase phase);
const char* automationModeName(RuleMode mode);
// "ntp", "inverter" or "none": where windows and time variables get the time.
const char* automationTimeSource();

extern Automation automation;
