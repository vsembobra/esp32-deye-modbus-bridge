# Manual Inverter Profiles Implementation Plan

> **For agentic workers:** Use superpowers:executing-plans for inline execution.

**Goal:** Persist explicit inverter profiles and provide advisory menu detection.
**Architecture:** Saved profile+variant drive the engine; a read-only probe API
supplies UI hints. Embed built UI assets in the app for preserving-data updates.
**Tech Stack:** Arduino C++/ArduinoJson, Preact, Python, PlatformIO.
**Spec:** `docs/superpowers/specs/2026-11-30-manual-profiles-design.md`.

## Tasks

- [x] RED/GREEN real Settings host tests for profile+variant round trips,
  conservative legacy migration and invalid selections; implement persistence.
- [x] RED/GREEN engine tests for no automatic probes and advisory detection
  without runtime/config mutations; implement `recommendProfile(addr, out, err)`
  and the probe endpoint. Keep transparent TCP routing independent of selection.
- [x] Add manual System selectors and menu-entry/explicit recommendation checks.
  Extend mock and browser checks for recommendation/adoption/offline semantics.
- [x] Generate/serve deterministic gzip assets from app flash; test round trips
  and compile Full. Update docs and run complete host/browser/profile checks.
- [x] Request independent review, address findings and record completion.

## Review focus

Old p3 HV must not silently become LV; recommendations must never save or
replace the profile; selected profiles load with no responding inverter; mixed
addresses retain independent variants; app updates must deliver the new UI
without replacing configuration/rules on LittleFS. Tests above cover these cases.

## Completion — 2026-11-30

Nine C++ suites, 34 Python tests, full browser UI checks, profile verification
(zero mismatches), header freshness and a clean-state S3 build pass. Independent
review has no unresolved findings; strict malformed-variant regressions were
added and pass. Final app build has no warnings and uses 1,204,145 flash bytes.
Evidence and the application binary are listed in `artifacts/manual-profiles-completion.md`.
No board was flashed; changes are left in the working tree for review.
