# Explicit inverter profiles with menu recommendations

User choice: select the inverter type/register map once manually and retain it;
opening the configuration menu offers a recommendation without changing it.

## Behavior

- Store `profile` and numeric `variant` per inverter. `deye_hybrid/0` is
  single-phase; `deye_p3/0` is three-phase LV; `deye_p3/1` is three-phase HV.
  Custom JSON maps use variant 0. Empty profile/variant -1 means unconfigured.
- Load the saved selection from LittleFS on every boot, even if RS485 is offline.
  No boot, periodic, reconnect or parameter-write auto-selection/probing.
- On entry to System, read device type register 0 once for each saved address
  using the shared UART mutex. An explicit Check again button can repeat it.
  A recommendation is read-only and never changes settings, profiles or rules.
  Use recommendation changes only the draft; Save and reboot persists it.
- Unknown/unresponsive devices leave manual selection available. Probe draft
  addresses on demand with the currently saved UART configuration.
- Old Auto and p3-without-variant configurations become unconfigured, requiring
  one explicit choice. Explicit single-phase/custom maps retain variant 0.
  Do not guess the former LV/HV variant or silently persist a recommendation.
- Retain Home Assistant raw Modbus TCP behavior and C3 Lite behavior.

## Delivery

The new menu must reach application-only Full updates without overwriting user
LittleFS data. Generate deterministic gzip-compressed web assets at build time
and serve those embedded assets from application flash. Keep the existing www
build output for local UI testing and first-install filesystem images.

## Verification

Actual Settings persistence/legacy normalization, engine zero-probe boot/ticks,
independent mixed selections, non-mutating/unknown/busy recommendations and raw
TCP coexistence. Browser checks prove the saved selection survives a different
recommendation, explicit adoption/save, menu-only probes and offline use. Verify
embedded assets match built UI, all host suites, profile definitions and S3 build.
