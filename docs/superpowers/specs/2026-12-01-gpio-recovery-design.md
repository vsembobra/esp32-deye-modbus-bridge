# GPIO level reconciliation after inverter outages

The user requires current GPIO state to be applied after an inverter becomes
available, without toggling the input again. Apply this automatically to expression
rules whose variables are all configured GPIO inputs and which contain inverter
write actions. Sensor/mixed/legacy rules retain their existing edge behavior.

## Behavior

Eligible rules reconcile their current TRUE/FALSE write actions after first
connection, startup/re-enabling, an observed connection loss/reconnect, or a
failed write. Store one pending intent, never a queue of historical commands.
Re-evaluate GPIOs on every tick. UNKNOWN, disabled rules and inactive time windows
block writes. Continuous hold/release and cooldown still apply. A changed input
or a branch without write actions cancels obsolete intent.

Normal edges preserve existing ordered action execution. Recovery runs only the
current branch's inverter writes, in order; relay actions are not replayed.
Stop on the first failure. Failed writes retry at most every five seconds,
respecting any longer cooldown, and only when current target inverters are
online. Multiple writes can be retried from the start: existing read-before-write
and readback make already applied values idempotent. No new type detection.

Use observed per-target online transitions to arm reconciliation; avoid repeated
arming for a permanently offline target irrelevant to the current branch.
An inverter that has never replied must not be considered online merely because
the normal grace period has not elapsed since boot.

Expose `gpio_level` and `restore_pending` via REST/WebSocket. Keep pending intent
in RAM; after boot infer it afresh from live GPIOs and saved rules. No user setting,
rule-file rewrite loop, physical inverter write, or device flash during this task.

## Verification

Use actual Automation/Expression/Profile/Codec host integration with controlled
GPIO/peripheral boundaries. Exercise startup offline/HIGH and LOW, unchanged
reconnect, flapping input while offline, hold/release/cooldown, delayed retries,
partial writes, multiple targets, windows/UNKNOWN/disabled, relay non-replay,
and unchanged non-GPIO behavior. Add engine regression for false online grace at
boot and state-machine regression for stale cooldown dispatch. Run the whole
host/browser/profile suite, Full build and independent review.
