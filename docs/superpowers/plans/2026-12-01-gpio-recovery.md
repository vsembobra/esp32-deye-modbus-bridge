# GPIO Recovery Implementation Plan

> **For agentic workers:** Use superpowers:executing-plans inline.

**Goal:** Restore inverter parameters from the present GPIO level after outages.
**Architecture:** Infer eligible GPIO rules; track current stable level, pending
write reconciliation and observed target links. Reuse existing write validation
and timings, with bounded retries and pending status in the current UI.
**Tech Stack:** Arduino C++, Preact, existing host/Chrome checks.
**Spec:** `docs/superpowers/specs/2026-12-01-gpio-recovery-design.md`.

## Tasks

- [ ] RED/GREEN boot-offline engine regression; require a real successful reply
  before granting online grace. RED/GREEN stale cooldown state-machine test and
  add optional strict current-sample dispatch plus a recordRun hook for retries.
- [ ] RED/GREEN actual automation integration for GPIO reconciliation, latest
  state, timings, error retries, partial writes, offline/unknown/windows/disable,
  multiple targets and relay non-replay; retain existing baseline suites.
- [ ] Add REST/WebSocket/UI pending status and docs; test UI status, build assets,
  run all host/browser/profile checks and Full app build.
- [ ] Independent review, fixes, final artifact/evidence. No hardware writes.

## Review focus

No old branch while a new level is unconfirmed; no retry loop per tick; no startup
online inference without a reply; no repeated relay commands on recovery; no loss
of pending mode on unknown/offline/partial failure. These are tested above.
