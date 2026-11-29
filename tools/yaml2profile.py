#!/usr/bin/env python3
"""Convert solarman-style inverter YAML definitions into compact JSON profiles
for the ESP32-S3 gateway firmware.

Usage:
    python3 tools/yaml2profile.py reference/solarman/deye_hybrid.yaml \
        reference/solarman/deye_p3.yaml --variants-header firmware/src/ProfileVariants.generated.h

The JSON schema is documented in docs/PROFILE_FORMAT.md (and Profile.cpp).
Key points:
  - items keep: key, name, group, platform, rule, regs, scale/offset/divide,
    uom, cls, interval, lookup, range (write validation), composite parts
  - `writable` is derived from platform (number/select/switch/time/datetime)
  - attribute-only items and disabled items are skipped
"""

import argparse
import json
import re
import unicodedata
from pathlib import Path

import yaml

# ---------------------------------------------------------------------------
# Energy-flow hints per profile: which item names feed the flow diagram.
# First match wins; UI sums listed keys.
# ---------------------------------------------------------------------------
FLOW_MAP = {
    "default": {
        "pv": ["PV Power"],
        "pv_parts": ["PV1 Power", "PV2 Power", "PV3 Power", "PV4 Power",
                      "PV5 Power", "PV6 Power", "PV7 Power", "PV8 Power"],
        "battery": ["Battery Power"],
        "grid": ["Grid Power"],
        "load": ["Load Power"],
        "soc": ["Battery", "Battery BMS SOC"],
        "generator": ["Generator Power"],
    }
}

WRITABLE_PLATFORMS = {"number", "select", "switch", "time", "datetime"}

# ---------------------------------------------------------------------------
# Settings pages, mirroring the inverter's own LCD menu structure.
# Pages reference item keys; missing keys are skipped per profile.
# "locked" pages require the UI password (like Grid Setting on the LCD).
# "tou" renders the coupled Time-of-Use table instead of plain rows.
# ---------------------------------------------------------------------------
def _program_keys(suffix_fmt):
    return [suffix_fmt.format(i) for i in range(1, 7)]

SETTINGS_LAYOUT = [
    {"title": "Battery Setting-1", "items": [
        "battery_control_mode_select", "battery_capacity_number",
        "battery_empty_number", "battery_resistance_number",
        "battery_charging_efficiency_number"]},
    {"title": "Battery Setting-2", "items": [
        "battery_max_charging_current_number", "battery_max_discharging_current_number",
        "battery_shutdown_soc_number", "battery_low_soc_number",
        "battery_restart_soc_number", "battery_wake_up_switch",
        "battery_operation_mode_select"]},
    {"title": "Battery Setting-3", "items": [
        "battery_grid_charging_switch", "battery_generator_charging_switch",
        "charging_signal_select",
        "battery_grid_charging_start_number", "battery_grid_charging_current_number",
        "battery_generator_charging_start_number", "battery_generator_charging_current_number"]},
    {"title": "System Work Mode-1", "items": [
        "work_mode_select", "export_surplus_switch", "time_of_use_select",
        "export_surplus_power_number", "pv_power_number",
        "energy_pattern_select", "zero_export_power_number"]},
    {"title": "System Work Mode-2", "tou": {
        "time": _program_keys("program_{}_time_time"),
        "power": _program_keys("program_{}_power_number"),
        "soc": _program_keys("program_{}_soc_number"),
        "charging": _program_keys("program_{}_charging_select"),
        "days": "time_of_use_select"}},
    {"title": "SmartLoad Setup", "items": [
        "io_mode_select", "generator_on_grid_switch", "generator_grid_side_switch",
        "smartload_on_number", "smartload_off_number",
        "smartload_on_voltage_number", "smartload_off_voltage_number"]},
    {"title": "Basic Setting", "items": ["date_time_datetime"]},
    {"title": "Meter Settings", "items": ["meter_switch", "ac_coupling_select"]},
    {"title": "Grid Setting", "locked": True, "items": [
        "grid_frequency_select",
        "grid_voltage_protection_high_number", "grid_voltage_protection_low_number",
        "grid_frequency_protection_high_number", "grid_frequency_protection_low_number",
        "grid_reconnection_time_number", "off_grid_switch"]},
    {"title": "Advanced Function", "locked": True, "items": [
        "generator_peak_shaving_switch", "generator_peak_shaving_number",
        "grid_peak_shaving_switch", "grid_peak_shaving_number",
        "microinverter_export_cut_off_switch"]},
]


def build_layout(items):
    """Keep only pages/items that exist in this profile."""
    have = {it["key"] for it in items}
    pages = []
    for page in SETTINGS_LAYOUT:
        p = {"title": page["title"]}
        if page.get("locked"):
            p["locked"] = True
        if "tou" in page:
            tou = {}
            for slot, keys in page["tou"].items():
                if slot == "days":
                    if keys in have:
                        tou["days"] = keys
                else:
                    present = [k for k in keys if k in have]
                    if present:
                        tou[slot] = present
            if "time" in tou:
                p["tou"] = tou
        else:
            present = [k for k in page["items"] if k in have]
            if not present:
                continue
            p["items"] = present
        pages.append(p)
    return pages


def slugify(text: str) -> str:
    text = unicodedata.normalize("NFKD", str(text)).lower()
    text = re.sub(r"[^a-z0-9]+", "_", text)
    return text.strip("_")


def first(value):
    """Unwrap solarman multi-model lists: take the first variant."""
    if isinstance(value, list) and value and not isinstance(value[0], (int, float, str)):
        return first(value[0])
    if isinstance(value, list) and len(value) == 1:
        return value[0]
    return value


def num(value, default=None):
    # Model-specific fields are selected before conversion. Keep base-model
    # behavior for callers that convert an individual unprocessed item.
    if isinstance(value, list):
        value = value[0] if value else None
    value = first(value)
    if isinstance(value, bool) or value is None:
        return default
    if isinstance(value, (int, float)):
        return value
    try:
        return float(value)
    except (TypeError, ValueError):
        return default


def convert_lookup(lookup):
    out = []
    for entry in lookup or []:
        item = {}
        if "bit" in entry:
            item["bit"] = entry["bit"]
            if entry.get("mode") == "|":
                item["or"] = True
        elif "key" in entry:
            k = entry["key"]
            item["k"] = k if isinstance(k, list) else k
        else:
            continue
        item["v"] = str(entry.get("value", ""))
        out.append(item)
    return out


def convert_sub_sensors(sensors):
    parts = []
    for s in sensors or []:
        regs = first(s.get("registers"))
        if not regs:
            continue
        if isinstance(regs, int):
            regs = [regs]
        part = {"regs": regs}
        op = s.get("operator")
        if op == "subtract":
            part["op"] = "sub"
        elif op == "multiply":
            part["op"] = "mul"
        elif op == "divide":
            part["op"] = "div"
        if s.get("rule") in (2, 4) or "signed" in s:
            part["signed"] = True
        if s.get("scale") is not None:
            part["scale"] = num(s["scale"], 1)
        parts.append(part)
    return parts


def convert_item(item, group, defaults):
    if item.get("disabled"):
        return None
    if "attribute" in item and group.get("group") != "Info":
        return None  # BMS attributes duplicate the parent sensor in other groups
    rule = item.get("rule")
    if not rule or not isinstance(rule, int):
        return None

    platform = item.get("platform")
    if not platform:
        platform = "number" if "configurable" in item else "sensor"

    name = str(item.get("name", "")).strip()
    out = {
        "key": slugify(f"{name}_{platform}"),
        "name": name,
        "group": group.get("group", "Other"),
        "platform": platform,
        "rule": rule,
    }

    regs = first(item.get("registers"))
    if isinstance(regs, int):
        regs = [regs]
    if regs:
        out["regs"] = regs

    for src, dst in (("scale", "scale"), ("offset", "offset"), ("divide", "divide")):
        v = num(item.get(src))
        if v is not None:
            out[dst] = v

    if "uom" in item:
        out["uom"] = str(item["uom"])
    if "class" in item:
        out["cls"] = str(item["class"])
    if item.get("icon"):
        out["icon"] = str(item["icon"])
    if rule in (2, 4):
        out["signed"] = True
    if item.get("magnitude"):
        out["magnitude"] = True
    if item.get("inverted"):
        out["inverted"] = True
    if "hex" in item:
        out["hex"] = True
    if "reverse_bytes" in item:
        out["reverseBytes"] = True
    if "dec" in item:
        out["dec"] = int(item["dec"])
    if item.get("delimiter") is not None and isinstance(item.get("delimiter"), str):
        out["delim"] = item["delimiter"]
    if item.get("remove"):
        out["remove"] = str(item["remove"])
    for f in ("mask", "bit", "bitmask"):
        if item.get(f) is not None:
            out[f] = item[f]

    interval = item.get("update_interval",
                        group.get("update_interval",
                                  defaults.get("update_interval", 60)))
    interval = int(interval)
    # binary_sensor values (grid presence, faults) drive automations —
    # 30-60 s latency is too slow for grid-loss reactions; clamp to 5 s.
    if platform == "binary_sensor":
        interval = min(interval, 5)
    out["interval"] = interval

    lookup = convert_lookup(item.get("lookup"))
    if lookup:
        out["lookup"] = lookup

    # Solarman distinguishes RAW register validation ("range") from the
    # displayed/write limits ("configurable", already in scaled units).
    # Keeping them separate is essential: 45 V may be stored as raw 4500.
    if platform in WRITABLE_PLATFORMS:
        for source, target in (("range", "range"), ("configurable", "config")):
            limits = item.get(source)
            if not limits:
                continue
            converted = {}
            for k in ("min", "max", "step"):
                v = num(limits.get(k))
                if v is not None:
                    converted[k] = v
            if converted:
                out[target] = converted
    if platform == "switch":
        val = item.get("value") or {}
        out["on"] = val.get("on", 1)
        out["off"] = val.get("off", 0)
        if val.get("bit") is not None:
            out["swBit"] = val["bit"]

    # Composite sensors (sum/subtract of several registers)
    if "sensors" in item:
        parts = convert_sub_sensors(item["sensors"])
        if parts:
            out["parts"] = parts

    out["writable"] = platform in WRITABLE_PLATFORMS
    return out


def select_variant(source, variant):
    """Resolve ha-solarman model lists without changing lookup/register lists."""
    if isinstance(source, list):
        return [select_variant(value, variant) for value in source]
    if not isinstance(source, dict):
        return source
    result = {}
    for key, value in source.items():
        model_list = isinstance(value, list) and (
            key in ("scale", "min", "max", "default", "step") or
            (key == "registers" and value and isinstance(value[0], list)))
        if model_list:
            value = value[min(variant, len(value) - 1)] if value else None
        result[key] = select_variant(value, variant)
    return result


def convert(path: Path, variant=0):
    if not isinstance(variant, int) or variant < 0:
        raise ValueError("variant must be a non-negative integer")
    profile = select_variant(yaml.safe_load(path.read_text()), variant)
    defaults = profile.get("default", {}) or {}
    name = path.stem

    items = []
    seen = set()
    for group in profile.get("parameters", []):
        for raw in group.get("items", []):
            item = convert_item(raw, group, defaults)
            if not item:
                continue
            key = item["key"]
            if key in seen:  # disambiguate, e.g. repeated names across groups
                key = slugify(item["group"]) + "_" + key
                n = 2
                while key in seen:
                    key = f"{key}_{n}"
                    n += 1
                item["key"] = key
            seen.add(key)
            items.append(item)

    flow = {}
    by_name = {}
    for it in items:  # prefer plain sensors over writable items with same name
        if it["name"] not in by_name or by_name[it["name"]][1] != "sensor":
            by_name[it["name"]] = (it["key"], it["platform"])
    by_name = {n: k for n, (k, _) in by_name.items()}
    for k, candidates in FLOW_MAP["default"].items():
        keys = [by_name[c] for c in candidates if c in by_name]
        if keys:
            flow[k] = keys

    return {
        "name": name,
        "manufacturer": (profile.get("info") or {}).get("manufacturer", ""),
        "default_interval": int(defaults.get("update_interval", 60)),
        "flow": flow,
        "layout": build_layout(items),
        "items": items,
    }


def variants_header(paths):
    """Embed only changed fields so existing base JSON works after app updates."""
    lines = ["// Generated by tools/yaml2profile.py --variants-header; do not edit.",
             "#pragma once", "#include <cstring>", "namespace profileVariants {",
             "inline const char* overrides(const char* name, unsigned variant) {"]
    for path in paths:
        base = {item["key"]: item for item in convert(path)["items"]}
        hv = {item["key"]: item for item in convert(path, variant=1)["items"]}
        if base.keys() != hv.keys():
            raise ValueError(f"{path}: model variants must preserve item identities")
        overrides = {}
        for key, item in hv.items():
            changes = {field: item.get(field) for field in sorted(item.keys() | base[key].keys())
                       if item.get(field) != base[key].get(field)}
            if changes:
                overrides[key] = changes
        if overrides:
            payload = json.dumps(overrides, separators=(",", ":"), ensure_ascii=False)
            lines += [f'  if (!std::strcmp(name, "{path.stem}") && variant == 1)',
                      f'    return R"PROFILE({payload})PROFILE";']
    lines += ["  return nullptr;", "}", "}  // namespace profileVariants", ""]
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sources", nargs="+", type=Path)
    parser.add_argument("-o", default="firmware/data/profiles", type=Path)
    parser.add_argument("--variants-header", type=Path)
    args = parser.parse_args()
    outdir = args.o
    outdir.mkdir(parents=True, exist_ok=True)
    for p in args.sources:
        prof = convert(p)
        dst = outdir / (p.stem + ".json")
        dst.write_text(json.dumps(prof, separators=(",", ":"), ensure_ascii=False))
        n_w = sum(1 for i in prof["items"] if i["writable"])
        print(f"{p.name}: {len(prof['items'])} items ({n_w} writable) -> {dst} "
              f"({dst.stat().st_size // 1024} KB)")
    if args.variants_header:
        args.variants_header.write_text(variants_header(args.sources))


if __name__ == "__main__":
    main()
