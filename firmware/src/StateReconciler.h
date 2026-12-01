#pragma once
// "Keep state" rule logic: while the condition is confirmed TRUE the on_true
// actions describe the desired state, while FALSE the on_false actions do.
// The desired branch is (re)applied
//   - when the confirmed state changes (after hold/release),
//   - on the first confirmed state after boot or after enabling the rule,
//   - when the inverter comes back online (it may have rebooted),
//   - after a failure, with growing backoff (5 s, 15 s, 60 s, 5 min),
//   - periodically (every 5 min) to undo manual changes made elsewhere.
// UNKNOWN keeps the last confirmed/applied state and never dispatches.
// Actions are idempotent: inverter writes skip equal values, relays get the
// same ON/OFF again. No Arduino dependencies, so it is host-testable.
#include <cstdint>
#include "RuleStateMachine.h"

class StateReconciler {
public:
  static constexpr uint32_t RECONCILE_MS = 300000;

  StateReconciler() { reset(); }

  void reset() {
    sample_ = RuleSample::Unknown;
    confirmed_ = -1;
    pending_ = false;
    pendingState_ = 0;
    pendingSince_ = 0;
    applyPending_ = false;
    failures_ = 0;
    nextAttemptAt_ = 0;
    hasRun_ = false;
    lastRunAt_ = 0;
    hasSucceeded_ = false;
    lastSuccessAt_ = 0;
    targetsReady_ = true;
    dispatched_ = -1;
  }

  // trueReady/falseReady: every target of that branch can be reached (the
  // inverter is online when the branch writes to it). reconnected: the
  // inverter link was restored since the previous tick.
  RuleAction update(RuleSample sample, uint32_t now, const RuleTiming& timing,
                    bool hasTrueActions, bool hasFalseActions,
                    bool trueReady, bool falseReady, bool reconnected) {
    sample_ = sample;
    if (sample != RuleSample::Unknown) {
      const int target = sample == RuleSample::True ? 1 : 0;
      if (target != confirmed_) {
        if (!pending_ || pendingState_ != target) {
          pending_ = true;
          pendingState_ = target;
          pendingSince_ = now;
        }
        const uint32_t stableFor = target ? timing.holdMs : timing.releaseMs;
        if ((uint32_t)(now - pendingSince_) >= stableFor) {
          confirmed_ = target;
          pending_ = false;
          applyPending_ = true;
          failures_ = 0;
          nextAttemptAt_ = now;
        }
      } else {
        pending_ = false;  // flapped back before hold/release elapsed
      }
    } else {
      pending_ = false;  // an unobserved interval must not count as stable time
    }
    if (confirmed_ < 0) return RuleAction::None;
    const bool targetsReady = confirmed_ ? trueReady : falseReady;
    targetsReady_ = targetsReady;

    if (reconnected && !applyPending_) {
      applyPending_ = true;
      failures_ = 0;
      nextAttemptAt_ = now;
    }
    if (!applyPending_ && hasSucceeded_ && (uint32_t)(now - lastSuccessAt_) >= RECONCILE_MS) {
      applyPending_ = true;
      nextAttemptAt_ = now;
    }
    const bool hasActions = confirmed_ ? hasTrueActions : hasFalseActions;
    if (applyPending_ && !hasActions) {
      // Nothing describes this state: it is trivially applied.
      applyPending_ = false;
      failures_ = 0;
      hasSucceeded_ = true;
      lastSuccessAt_ = now;
      return RuleAction::None;
    }
    if (sample == RuleSample::Unknown || !applyPending_ || pending_ || !targetsReady ||
        (int32_t)(now - nextAttemptAt_) < 0 || !cooldownElapsed(now, timing.cooldownMs))
      return RuleAction::None;
    hasRun_ = true;
    lastRunAt_ = now;
    dispatched_ = confirmed_;
    return confirmed_ ? RuleAction::OnTrue : RuleAction::OnFalse;
  }

  // Report the outcome of the actions returned by the latest update().
  void finish(bool ok, uint32_t now) {
    if (dispatched_ < 0) return;
    const bool current = dispatched_ == confirmed_;
    dispatched_ = -1;
    if (!current) return;  // superseded; the new state is already pending
    if (ok) {
      applyPending_ = false;
      failures_ = 0;
      hasSucceeded_ = true;
      lastSuccessAt_ = now;
      return;
    }
    static constexpr uint32_t BACKOFF_MS[] = {5000, 15000, 60000, 300000};
    const uint8_t index = failures_ < 3 ? failures_ : 3;
    if (failures_ < 255) failures_++;
    nextAttemptAt_ = now + BACKOFF_MS[index];
  }

  RulePhase phase(uint32_t now, const RuleTiming& timing) const {
    if (sample_ == RuleSample::Unknown) return confirmed_ < 0 ? RulePhase::Baseline : RulePhase::Unknown;
    if (pending_) return pendingState_ ? RulePhase::PendingTrue : RulePhase::PendingFalse;
    if (confirmed_ < 0) return RulePhase::Baseline;
    if (applyPending_) {
      if (failures_ && (int32_t)(now - nextAttemptAt_) < 0) return RulePhase::Retry;
      if (!targetsReady_) return RulePhase::WaitingTarget;
      if (!cooldownElapsed(now, timing.cooldownMs)) return RulePhase::Cooldown;
    }
    return confirmed_ ? RulePhase::Active : RulePhase::Idle;
  }

  uint32_t remainingMs(uint32_t now, const RuleTiming& timing) const {
    if (pending_) {
      const uint32_t required = pendingState_ ? timing.holdMs : timing.releaseMs;
      const uint32_t elapsed = now - pendingSince_;
      return elapsed < required ? required - elapsed : 0;
    }
    if (applyPending_ && failures_ && (int32_t)(now - nextAttemptAt_) < 0)
      return nextAttemptAt_ - now;
    if (applyPending_ && hasRun_) {
      const uint32_t elapsed = now - lastRunAt_;
      return elapsed < timing.cooldownMs ? timing.cooldownMs - elapsed : 0;
    }
    return 0;
  }

  int confirmedState() const { return confirmed_; }
  bool applyPending() const { return applyPending_; }
  uint8_t failures() const { return failures_; }

private:
  bool cooldownElapsed(uint32_t now, uint32_t cooldownMs) const {
    return !hasRun_ || (uint32_t)(now - lastRunAt_) >= cooldownMs;
  }

  RuleSample sample_;
  int confirmed_;
  bool pending_;
  int pendingState_;
  uint32_t pendingSince_;
  bool applyPending_;
  uint8_t failures_;
  uint32_t nextAttemptAt_;
  bool hasRun_;
  uint32_t lastRunAt_;
  bool hasSucceeded_;
  uint32_t lastSuccessAt_;
  bool targetsReady_;
  int dispatched_;
};
