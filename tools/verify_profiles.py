#!/usr/bin/env python3
"""Verify generated gateway profiles against the local solarman YAML reference.

The check covers every converted parameter: identity, registers, decode rule,
scaling, masks, lookups, polling interval, write limits, switch encoding and
composite sensors. Info attributes are included; duplicate BMS attributes and
disabled items are intentionally excluded, exactly as in yaml2profile.py.
"""
import json
import math
import re
import sys
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
from yaml2profile import WRITABLE_PLATFORMS, slugify  # noqa: E402

YAMLS = {
    "deye_hybrid": ROOT / "reference/solarman/deye_hybrid.yaml",
    "deye_p3": ROOT / "reference/solarman/deye_p3.yaml",
}
errors = 0


def err(msg):
    global errors
    errors += 1
    print("  MISMATCH:", msg)


def scalar(value, default=None, variant=0):
    """Independently select a numeric model value like ha-solarman unwrap()."""
    if isinstance(value, list):
        value = value[min(variant, len(value) - 1)] if value else None
    if isinstance(value, bool) or value is None:
        return default
    return value


def registers(item, variant=0):
    regs = item if isinstance(item, list) else item.get("registers")
    if isinstance(regs, list) and regs and not isinstance(regs[0], (int, float, str)):
        return registers(regs[min(variant, len(regs) - 1)], variant)
    if isinstance(regs, int):
        return [regs]
    return regs or []


def same(actual, expected):
    if isinstance(expected, (int, float)) and isinstance(actual, (int, float)):
        return math.isclose(actual, expected, rel_tol=1e-7, abs_tol=1e-7)
    return actual == expected


def expect_field(key, actual, field, expected, default=None):
    expected = default if expected is None else expected
    if not same(actual.get(field, default), expected):
        err(f"{key}: {field}={actual.get(field, default)!r}, expected {expected!r}")


def expected_items(profile):
    result = []
    seen = set()
    defaults = profile.get("default", {}) or {}
    for group in profile.get("parameters", []):
        for item in group.get("items", []):
            if item.get("disabled"):
                continue
            if "attribute" in item and group.get("group") != "Info":
                continue
            rule = item.get("rule")
            if not rule or not isinstance(rule, int):
                continue
            platform = item.get("platform")
            if not platform:
                platform = "number" if "configurable" in item else "sensor"
            name = str(item.get("name", "")).strip()
            key = slugify(f"{name}_{platform}")
            if key in seen:
                key = slugify(group.get("group", "Other")) + "_" + key
                n = 2
                while key in seen:
                    key = f"{key}_{n}"
                    n += 1
            seen.add(key)
            result.append((key, name, group, defaults, item, platform))
    return result


def check_item(key, name, group, defaults, src, platform, actual, variant=0):
    expect_field(key, actual, "name", name, "")
    expect_field(key, actual, "group", group.get("group", "Other"))
    expect_field(key, actual, "platform", platform)
    expect_field(key, actual, "rule", src["rule"])
    expect_field(key, actual, "regs", registers(src, variant), [])
    for field in ("scale", "offset", "divide"):
        default = 1 if field == "scale" else (0 if field == "divide" else None)
        value = scalar(src.get(field), default, variant)
        if field == "scale" and value is None:
            value = 1
        if value is not None:
            expect_field(key, actual, field, value, default)
        elif field in actual:
            err(f"{key}: unexpected {field}={actual[field]!r}")
    for source, target in (("uom", "uom"), ("class", "cls")):
        if source in src:
            expect_field(key, actual, target, str(src[source]))
    for field in ("mask", "bit", "bitmask"):
        if src.get(field) is not None:
            expect_field(key, actual, field, src[field])
    for source, target in (("magnitude", "magnitude"), ("inverted", "inverted"),
                           ("hex", "hex"), ("reverse_bytes", "reverseBytes")):
        expect_field(key, actual, target, source in src, False)
    expect_field(key, actual, "signed", src["rule"] in (2, 4), False)
    if "dec" in src:
        expect_field(key, actual, "dec", int(src["dec"]))
    if isinstance(src.get("delimiter"), str):
        expect_field(key, actual, "delim", src["delimiter"])
    if src.get("remove"):
        expect_field(key, actual, "remove", str(src["remove"]))

    interval = int(src.get("update_interval", group.get(
        "update_interval", defaults.get("update_interval", 60))))
    if platform == "binary_sensor":
        interval = min(interval, 5)
    expect_field(key, actual, "interval", interval)
    expect_field(key, actual, "writable", platform in WRITABLE_PLATFORMS, False)

    expected_lookup = []
    for entry in src.get("lookup") or []:
        out = {}
        if "bit" in entry:
            out["bit"] = entry["bit"]
            if entry.get("mode") == "|":
                out["or"] = True
        elif "key" in entry:
            out["k"] = entry["key"]
        else:
            continue
        out["v"] = str(entry.get("value", ""))
        expected_lookup.append(out)
    expect_field(key, actual, "lookup", expected_lookup, [])

    for source, target in (("range", "range"), ("configurable", "config")):
        limits = src.get(source)
        expected_limits = {}
        if limits and platform in WRITABLE_PLATFORMS:
            for field in ("min", "max", "step"):
                value = scalar(limits.get(field), variant=variant)
                if value is not None:
                    expected_limits[field] = value
        expect_field(key, actual, target, expected_limits, {})

    if platform == "switch":
        value = src.get("value") or {}
        expect_field(key, actual, "on", value.get("on", 1), 1)
        expect_field(key, actual, "off", value.get("off", 0), 0)
        expect_field(key, actual, "swBit", value.get("bit", -1), -1)

    expected_parts = []
    for part in src.get("sensors") or []:
        regs = registers(part, variant)
        if not regs:
            continue
        out = {"regs": regs}
        op = {"subtract": "sub", "multiply": "mul", "divide": "div"}.get(part.get("operator"))
        if op:
            out["op"] = op
        if part.get("rule") in (2, 4) or "signed" in part:
            out["signed"] = True
        if part.get("scale") is not None:
            out["scale"] = scalar(part["scale"], 1, variant)
        expected_parts.append(out)
    expect_field(key, actual, "parts", expected_parts, [])


def check(profile_name, variant=0):
    profile = yaml.safe_load(YAMLS[profile_name].read_text())
    generated = json.loads((ROOT / "firmware/data/profiles" / f"{profile_name}.json").read_text())
    actual_items = generated["items"]
    if variant:
        header = (ROOT / "firmware/src/ProfileVariants.generated.h").read_text()
        match = re.search(rf'"{re.escape(profile_name)}".*?R"PROFILE\((.*?)\)PROFILE"', header, re.S)
        if not match:
            err(f"{profile_name}: no embedded variant {variant}")
            return
        overrides = json.loads(match[1])
        actual_items = [item | overrides.get(item["key"], {}) for item in actual_items]
    expected = expected_items(profile)
    print(f"{profile_name} variant={variant}: {len(actual_items)} JSON items, {len(expected)} YAML items expected")
    if len(actual_items) != len(expected):
        err(f"item count {len(actual_items)} != {len(expected)}")
    actual_by_key = {item["key"]: item for item in actual_items}
    for key, name, group, defaults, src, platform in expected:
        actual = actual_by_key.get(key)
        if actual is None:
            err(f"{key}: missing from JSON")
            continue
        check_item(key, name, group, defaults, src, platform, actual, variant)
    expected_keys = {entry[0] for entry in expected}
    for key in actual_by_key.keys() - expected_keys:
        err(f"{key}: unexpected JSON item")

    item_keys = set(actual_by_key)
    for slot, keys in generated.get("flow", {}).items():
        for key in keys:
            if key not in item_keys:
                err(f"flow.{slot}: unknown item {key}")
    for page in generated.get("layout", []):
        keys = page.get("items", [])
        for slot in ("time", "power", "soc", "charging"):
            keys += page.get("tou", {}).get(slot, [])
        if page.get("tou", {}).get("days"):
            keys.append(page["tou"]["days"])
        for key in keys:
            if key not in item_keys:
                err(f"layout {page.get('title')}: unknown item {key}")
            elif not actual_by_key[key].get("writable"):
                err(f"layout {page.get('title')}: read-only item {key}")


for name in (sys.argv[1:] or list(YAMLS)):
    check(name)
    if name == "deye_p3":
        check(name, variant=1)
print("DONE,", errors, "mismatches")
sys.exit(1 if errors else 0)
