#pragma once
// Timing-only state machine for automation rules. It has no Arduino or I/O
// dependencies, so edge cases can be tested on the host.
#include <cstdint>

enum class RuleSample : int8_t { Unknown = -1, False = 0, True = 1 };
enum class RuleAction : uint8_t { None, OnTrue, OnFalse };
enum class RulePhase : uint8_t {
  Baseline, Unknown, Idle, Active, PendingTrue, PendingFalse, Cooldown,
  Retry,          // state mode: the last apply failed, waiting for backoff
  WaitingTarget,  // state mode: actions need the inverter, which is offline
};

struct RuleTiming {
  RuleTiming(uint32_t hold = 0, uint32_t release = 0, uint32_t cooldown = 0)
      : holdMs(hold), releaseMs(release), cooldownMs(cooldown) {}

  uint32_t holdMs;
  uint32_t releaseMs;
  uint32_t cooldownMs;
};

class RuleStateMachine {
public:
  RuleStateMachine() { reset(); }

  void reset() {
    initialized_ = false;
    confirmed_ = false;
    sample_ = RuleSample::Unknown;
    pending_ = false;
    pendingState_ = false;
    pendingSince_ = 0;
    actionPending_ = false;
    hasRun_ = false;
    lastRunAt_ = 0;
  }

  // Returns at most one action for this tick. During cooldown only the latest
  // confirmed state is remembered; obsolete actions are never queued.
  RuleAction update(RuleSample sample, uint32_t now, const RuleTiming& timing,
                    bool hasTrueActions, bool hasFalseActions,
                    bool suppressInitial = true, bool allowDispatch = true) {
    sample_ = sample;
    if (sample == RuleSample::Unknown) {
      pending_ = false;  // an unobserved interval must not count as stable time
      return RuleAction::None;
    }
    const bool met = sample == RuleSample::True;

    if (!initialized_) {
      initialized_ = true;
      confirmed_ = suppressInitial ? met : false;
      pending_ = false;
      actionPending_ = false;
      if (suppressInitial) return RuleAction::None;
      // Legacy rules historically evaluated TRUE after boot. Start that first
      // transition here, still respecting hold_s.
    }

    if (met != confirmed_) {
      if (!pending_ || pendingState_ != met) {
        pending_ = true;
        pendingState_ = met;
        pendingSince_ = now;
      }
      const uint32_t stableFor = met ? timing.holdMs : timing.releaseMs;
      if ((uint32_t)(now - pendingSince_) >= stableFor) {
        confirmed_ = met;
        pending_ = false;
        actionPending_ = met ? hasTrueActions : hasFalseActions;
      }
    } else if (pending_) {
      // Returned to the confirmed state before the opposite state was held
      // long enough. In particular, this must not emit a spurious onFalse.
      pending_ = false;
    }

    if (actionPending_ && allowDispatch && !pending_ && met == confirmed_ &&
        cooldownElapsed(now, timing.cooldownMs)) {
      actionPending_ = false;
      recordRun(now);
      return confirmed_ ? RuleAction::OnTrue : RuleAction::OnFalse;
    }
    return RuleAction::None;
  }

  RulePhase phase(uint32_t now, const RuleTiming& timing) const {
    if (!initialized_) return RulePhase::Baseline;
    if (sample_ == RuleSample::Unknown) return RulePhase::Unknown;
    if (pending_) return pendingState_ ? RulePhase::PendingTrue : RulePhase::PendingFalse;
    if (actionPending_ && !cooldownElapsed(now, timing.cooldownMs)) return RulePhase::Cooldown;
    return confirmed_ ? RulePhase::Active : RulePhase::Idle;
  }

  uint32_t remainingMs(uint32_t now, const RuleTiming& timing) const {
    if (pending_) {
      const uint32_t required = pendingState_ ? timing.holdMs : timing.releaseMs;
      const uint32_t elapsed = now - pendingSince_;
      return elapsed < required ? required - elapsed : 0;
    }
    if (actionPending_ && hasRun_) {
      const uint32_t elapsed = now - lastRunAt_;
      return elapsed < timing.cooldownMs ? timing.cooldownMs - elapsed : 0;
    }
    return 0;
  }

  int confirmedState() const {
    if (!initialized_) return -1;
    return confirmed_ ? 1 : 0;
  }

  // A recovery attempt must also delay subsequent ordinary edge actions.
  void recordRun(uint32_t now) { hasRun_ = true; lastRunAt_ = now; }

private:
  bool cooldownElapsed(uint32_t now, uint32_t cooldownMs) const {
    return !hasRun_ || (uint32_t)(now - lastRunAt_) >= cooldownMs;
  }

  bool initialized_;
  bool confirmed_;
  RuleSample sample_;
  bool pending_;
  bool pendingState_;
  uint32_t pendingSince_;
  bool actionPending_;
  bool hasRun_;
  uint32_t lastRunAt_;
};
