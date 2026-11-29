# JSON profile format

Profiles in `firmware/data/profiles/*.json` are produced from solarman-style
YAML definitions by `tools/yaml2profile.py` and parsed by `firmware/src/Profile.cpp`.

```json
{
  "name": "deye_hybrid",
  "manufacturer": "Deye",
  "default_interval": 5,
  "flow": { "pv": ["pv_power_sensor"], "battery": ["battery_power_sensor"],
            "grid": ["grid_power_sensor"], "load": ["load_power_sensor"],
            "soc": ["battery_sensor"] },
  "items": [ ... ]
}
```

## flow

Keys of the items feeding the dashboard energy-flow card. `pv_parts` is used
as a fallback when there is no total-PV item. Sign convention (Deye):
battery > 0 = discharging, grid > 0 = importing.

## item

| field      | meaning |
|------------|---------|
| `key`      | slugified `name + platform`, unique in the profile |
| `name`     | display name |
| `group`    | UI group (PV, Battery, Work Mode, …) |
| `platform` | `sensor` / `binary_sensor` (read-only) or `number` / `select` / `switch` / `time` / `datetime` (writable) |
| `rule`     | decode rule: 1/3 unsigned, 2/4 signed, 5 ASCII, 6 bits, 7 version, 8 datetime, 9 time |
| `regs`     | register addresses (little-endian 16-bit words) |
| `scale` / `offset` / `divide` | value transforms, same semantics as solarman |
| `uom` / `cls` / `icon` | display metadata |
| `interval` | poll interval, seconds |
| `lookup`   | `[{"k": 0, "v": "Disabled"}, {"bit": 0, "or": true, "v": "Enabled"}]` — entries with `k` are valid `select` options, `bit` entries are display-only |
| `range`    | `{min, max, step}` — write validation for `number`/`time` (UI units = range × scale) |
| `config`   | `{min, max, step}` in displayed units; used for UI and validated numeric writes before checking the raw `range` |
| `on`/`off` | raw codes for `switch` |
| `parts`    | composite sensor: `[{"regs": [...], "op": "sub|mul|div", "signed": true, "scale": 0.1}]` (default op = sum) |
| `hex` / `dec` | rule 7/9 formatting |
| `signed` / `magnitude` / `inverted` | signed-number variants |
| `mask` / `bit` / `bitmask` | bitfield extraction |
| `writable` | derived from platform; read-only items can never be written (enforced in firmware) |

## Adding a new inverter

1. Drop the solarman YAML next to the others.
2. `python3 tools/yaml2profile.py new_model.yaml`
3. Upload `firmware/data/profiles/new_model.json` to the gateway
   (`pio run -t uploadfs`) — no firmware rebuild needed.
4. Select the profile in the UI (Система → Инверторы).

## Built-in Deye model variants

`deye_p3` uses model 0 for LV device codes `0x0005/0x0500` and model 1 for HV
codes `0x0006/0x0007/0x0600/0x0008/0x0601`. The engine reads register 0 even
when `deye_p3` was selected explicitly. An unavailable/unknown p3 family remains
pending and is retried; phase count alone is not enough to select LV/HV limits.

The base JSON remains model 0. `ProfileVariants.generated.h` embeds per-item
model 1 deltas, applied during `Profile::load(name, variant)`. This lets existing
devices gain HV support with an app-only update, preserving their LittleFS.
All consumers of the loaded profile (codec, REST/UI and automation) use the same
resolved coefficients, raw `range` and displayed `config` limits/steps.

Regenerate both base profiles and the compiled deltas after changing the canonical
YAML references:

```bash
python3 tools/yaml2profile.py reference/solarman/deye_hybrid.yaml reference/solarman/deye_p3.yaml --variants-header firmware/src/ProfileVariants.generated.h
python3 tools/verify_profiles.py
```

Variant resolution selects `scale/min/max/default/step` lists, nested register
variants, and composite sensor parts. A variant beyond a list's length uses its
last entry, as in ha-solarman. Lookup aliases and ordinary register lists remain
lists. Embedded deltas require an application rebuild. Custom base-only profiles
still need only their JSON installed.
