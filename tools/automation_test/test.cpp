#include <cstdlib>
#include <iostream>
#include <string>
#include "RuleStateMachine.h"

int failures = 0;

void check(bool ok, const std::string& name) {
  std::cout << (ok ? "PASS " : "FAIL ") << name << "\n";
  if (!ok) failures++;
}

RuleAction step(RuleStateMachine& machine, RuleSample sample, uint32_t now,
                const RuleTiming& timing, bool suppressInitial = true,
                bool hasTrue = true, bool hasFalse = true) {
  return machine.update(sample, now, timing, hasTrue, hasFalse, suppressInitial);
}

void cancelledTrueDoesNotRunFalse() {
  RuleStateMachine machine;
  RuleTiming timing{1000, 0, 0};
  check(step(machine, RuleSample::False, 0, timing) == RuleAction::None,
        "baseline false is silent");
  check(step(machine, RuleSample::True, 100, timing) == RuleAction::None,
        "true starts hold");
  check(step(machine, RuleSample::False, 500, timing) == RuleAction::None,
        "cancelled true does not run onFalse");
  check(machine.confirmedState() == 0, "cancelled true keeps confirmed false");
}

void trueHoldMustBeContinuous() {
  RuleStateMachine machine;
  RuleTiming timing{1000, 0, 0};
  step(machine, RuleSample::False, 0, timing);
  step(machine, RuleSample::True, 100, timing);
  step(machine, RuleSample::False, 500, timing);
  check(step(machine, RuleSample::True, 600, timing) == RuleAction::None,
        "new true restarts hold");
  check(step(machine, RuleSample::True, 1599, timing) == RuleAction::None,
        "true does not fire early");
  check(step(machine, RuleSample::True, 1600, timing) == RuleAction::OnTrue,
        "true fires after continuous hold");
  check(step(machine, RuleSample::True, 1601, timing) == RuleAction::None,
        "confirmed true does not repeat");
}

void falseHoldMustBeContinuous() {
  RuleStateMachine machine;
  RuleTiming timing{0, 1000, 0};
  step(machine, RuleSample::False, 0, timing);
  check(step(machine, RuleSample::True, 10, timing) == RuleAction::OnTrue,
        "zero true hold is immediate");
  check(step(machine, RuleSample::False, 100, timing) == RuleAction::None,
        "false starts release hold");
  check(step(machine, RuleSample::True, 500, timing) == RuleAction::None,
        "short false is rejected");
  check(step(machine, RuleSample::False, 600, timing) == RuleAction::None,
        "new false restarts release hold");
  check(step(machine, RuleSample::False, 1599, timing) == RuleAction::None,
        "false does not fire early");
  check(step(machine, RuleSample::False, 1600, timing) == RuleAction::OnFalse,
        "false fires after continuous release hold");
}

void cooldownPostponesCurrentState() {
  RuleStateMachine machine;
  RuleTiming timing{0, 0, 10000};
  step(machine, RuleSample::False, 0, timing);
  check(step(machine, RuleSample::True, 100, timing) == RuleAction::OnTrue,
        "cooldown test initial true");
  check(step(machine, RuleSample::False, 200, timing) == RuleAction::None,
        "false waits for cooldown");
  check(machine.phase(200, timing) == RulePhase::Cooldown &&
        machine.remainingMs(200, timing) == 9900,
        "cooldown phase and remaining time");
  check(step(machine, RuleSample::False, 10099, timing) == RuleAction::None,
        "cooldown does not fire early");
  check(step(machine, RuleSample::False, 10100, timing) == RuleAction::OnFalse,
        "cooldown releases pending false");
}

void cooldownKeepsOnlyLatestState() {
  RuleStateMachine machine;
  RuleTiming timing{0, 0, 1000};
  step(machine, RuleSample::False, 0, timing);
  step(machine, RuleSample::True, 10, timing);
  check(step(machine, RuleSample::False, 20, timing) == RuleAction::None,
        "latest-state test false is deferred");
  check(step(machine, RuleSample::True, 30, timing) == RuleAction::None,
        "latest-state test true replaces false");
  check(step(machine, RuleSample::True, 1010, timing) == RuleAction::OnTrue,
        "cooldown emits latest state, not obsolete false");
}

void unknownCancelsPendingAndDefersAction() {
  RuleStateMachine machine;
  RuleTiming timing{100, 0, 1000};
  step(machine, RuleSample::False, 0, timing);
  step(machine, RuleSample::True, 10, timing);
  check(step(machine, RuleSample::Unknown, 50, timing) == RuleAction::None,
        "unknown cancels pending true");
  check(step(machine, RuleSample::True, 60, timing) == RuleAction::None,
        "true after unknown restarts hold");
  check(step(machine, RuleSample::True, 160, timing) == RuleAction::OnTrue,
        "true after unknown completes full hold");
  step(machine, RuleSample::False, 200, timing);
  check(step(machine, RuleSample::Unknown, 300, timing) == RuleAction::None,
        "unknown does not run deferred false");
  check(step(machine, RuleSample::Unknown, 1200, timing) == RuleAction::None,
        "unknown still waits after cooldown");
  check(step(machine, RuleSample::False, 1201, timing) == RuleAction::OnFalse,
        "valid current state runs after unknown");
}

void baselineAndLegacyCompatibility() {
  RuleTiming timing{100, 0, 0};
  RuleStateMachine expression;
  check(step(expression, RuleSample::True, 0, timing) == RuleAction::None,
        "initial expression true is baseline only");
  check(step(expression, RuleSample::False, 100, timing) == RuleAction::OnFalse,
        "false after initial true is a real confirmed edge");

  RuleStateMachine legacy;
  check(step(legacy, RuleSample::True, 0, timing, false) == RuleAction::None,
        "legacy initial true waits for hold");
  check(step(legacy, RuleSample::True, 99, timing, false) == RuleAction::None,
        "legacy initial true does not fire early");
  check(step(legacy, RuleSample::True, 100, timing, false) == RuleAction::OnTrue,
        "legacy initial true preserves old behavior");
}

void zeroTimersAndReset() {
  RuleStateMachine machine;
  RuleTiming timing{0, 0, 0};
  step(machine, RuleSample::False, 0, timing);
  check(step(machine, RuleSample::True, 1, timing) == RuleAction::OnTrue,
        "zero timers fire true immediately");
  check(step(machine, RuleSample::False, 2, timing) == RuleAction::OnFalse,
        "zero timers fire false immediately");
  step(machine, RuleSample::True, 3, timing);
  machine.reset();
  check(step(machine, RuleSample::False, 4, timing) == RuleAction::None,
        "reset suppresses actions until a new baseline");
}

void millisRollover() {
  RuleStateMachine machine;
  RuleTiming timing{200, 0, 0};
  const uint32_t start = UINT32_MAX - 500;
  step(machine, RuleSample::False, start, timing);
  step(machine, RuleSample::True, start + 400, timing);
  check(step(machine, RuleSample::True, 99, timing) == RuleAction::OnTrue,
        "hold is safe across millis rollover");
}

void staleCooldownWaitsForCurrentLevel() {
  RuleStateMachine machine;
  RuleTiming timing{0, 100, 1000};
  step(machine, RuleSample::False, 0, timing);
  check(step(machine, RuleSample::True, 1, timing) == RuleAction::OnTrue,
        "initial confirmed edge runs");
  step(machine, RuleSample::False, 2, timing);
  step(machine, RuleSample::False, 102, timing);
  timing.holdMs = 200;
  step(machine, RuleSample::True, 990, timing);
  check(step(machine, RuleSample::True, 1001, timing) == RuleAction::None,
        "expired cooldown never dispatches old FALSE while TRUE is pending");
  check(step(machine, RuleSample::True, 1190, timing) == RuleAction::OnTrue,
        "only the current qualified level runs after its hold");
}

int main() {
  cancelledTrueDoesNotRunFalse();
  trueHoldMustBeContinuous();
  falseHoldMustBeContinuous();
  cooldownPostponesCurrentState();
  cooldownKeepsOnlyLatestState();
  unknownCancelsPendingAndDefersAction();
  baselineAndLegacyCompatibility();
  zeroTimersAndReset();
  millisRollover();
  staleCooldownWaitsForCurrentLevel();
  std::cout << (failures ? "FAILED" : "ALL AUTOMATION TESTS PASSED") << "\n";
  return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
