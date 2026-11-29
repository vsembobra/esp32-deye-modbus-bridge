# Automatic Deye LV/HV profiles

The user approved automatic selection equivalent to ha-solarman. ESP32-S3 Full
must select model variant 0 for LV families 0x0005/0x0500 and variant 1 for HV
families 0x0006/0x0007/0x0600/0x0008/0x0601, separately per inverter. This applies
to both `auto` and explicitly configured `deye_p3`. Single-phase and custom
profiles retain their behavior. TCP 502 continues to forward unscaled registers.

## Approach

Generate compact per-item overrides from the existing YAML with the same variant
selection semantics as ha-solarman: select `scale`, `min`, `max`, `default`,
`step`, nested register variants, and composite sensor variants. Compile the
overrides into the application and apply them while loading the existing base
JSON. This supports an application-only update that preserves LittleFS and its
configuration. Separate HV files would require a filesystem update; a manual
LV/HV setting would duplicate information available from register 0.

Use the selected profile for decoding, automation and validated writes, including
raw ranges, displayed limits and steps. Do not guess LV when a p3 inverter is not
answering or returns an unknown family. Retry detection before local polling or
local writes; TCP forwarding remains available for configured addresses.

Saved automations that cannot validate before a profile is resolved retain their
file and retry loading every five seconds. Validate saved action values against
the resolved model before resuming; an explicit successful rule replacement
cancels pending startup reloads. Existing expression baseline behavior remains.

Existing LV JSON must remain byte-for-byte reproducible. Changing the YAML must
also regenerate the embedded overrides with a documented command. Repeated loads
must reset flow/layout/items and must never leak HV overrides to an LV inverter.

## Verification

Regression tests cover real generated YAML variants, legacy JSON loaded through
the actual C++ profile loader and codec, HV voltage and power, writable voltage
encoding and limits, variant-only composite registers, mixed inverters, explicit
p3 profiles, delayed replies and unknown families. Run all host tests, profile
verification, and the S3 application build. Hardware HV verification requires an
actual HV inverter and is outside this software-only change.
