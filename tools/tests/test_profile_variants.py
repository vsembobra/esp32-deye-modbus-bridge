"""Regressions for automatic Deye HV profiles and application-only upgrades."""
import json
from pathlib import Path
import re
import tempfile
import unittest

from tools import yaml2profile

ROOT = Path(__file__).resolve().parents[2]
REFERENCE = ROOT / "reference/solarman"


class ProfileVariantsTest(unittest.TestCase):
    def item(self, profile, key):
        return next(i for i in profile["items"] if i["key"] == key)

    def test_hv_coefficients_and_writable_limits(self):
        hv = yaml2profile.convert(REFERENCE / "deye_p3.yaml", variant=1)
        self.assertEqual(self.item(hv, "battery_voltage_sensor")["scale"], 0.1)
        self.assertEqual(self.item(hv, "battery_power_sensor")["scale"], 10)
        self.assertEqual(self.item(hv, "pv1_power_sensor")["scale"], 10)
        absorption = self.item(hv, "battery_absorption_number")
        self.assertEqual(absorption["scale"], 0.1)
        self.assertEqual(absorption["config"]["max"], 800)
        self.assertEqual(absorption["range"]["max"], 8000)

    def test_base_profiles_remain_compatible_with_existing_filesystem(self):
        for name in ("deye_hybrid", "deye_p3"):
            with self.subTest(profile=name):
                base = yaml2profile.convert(REFERENCE / f"{name}.yaml")
                stored = json.loads((ROOT / f"firmware/data/profiles/{name}.json").read_text())
                self.assertEqual(base, stored)

    def test_nested_register_variants_and_shared_short_lists(self):
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "example.yaml"
            source.write_text('''parameters:
  - group: Test
    items:
      - name: Composite
        rule: 1
        scale: [1, 10]
        sensors:
          - registers: [1]
          - registers: [[], [536]]
            scale: [0.1]
      - name: Voltage
        rule: 1
        registers: [[10], [11, 12]]
        scale: [0.01, 0.1]
''')
            lv = yaml2profile.convert(source)
            hv = yaml2profile.convert(source, variant=1)
            self.assertEqual(lv["items"][0]["parts"], [{"regs": [1]}])
            self.assertEqual(hv["items"][0]["parts"],
                             [{"regs": [1]}, {"regs": [536], "scale": 0.1}])
            self.assertEqual(hv["items"][1]["regs"], [11, 12])

    def test_embedded_overrides_reconstruct_every_hv_item(self):
        header = ROOT / "firmware/src/ProfileVariants.generated.h"
        self.assertTrue(header.exists(), "missing embedded HV overrides")
        match = re.search(r'"deye_p3".*?R"PROFILE\((.*?)\)PROFILE"', header.read_text(), re.S)
        self.assertIsNotNone(match)
        overrides = json.loads(match[1])
        base = yaml2profile.convert(REFERENCE / "deye_p3.yaml")
        hv = yaml2profile.convert(REFERENCE / "deye_p3.yaml", variant=1)
        reconstructed = []
        for item in base["items"]:
            reconstructed.append(item | overrides.get(item["key"], {}))
        self.assertEqual(reconstructed, hv["items"])

    def test_generated_overrides_are_current(self):
        paths = [REFERENCE / f"{name}.yaml" for name in ("deye_hybrid", "deye_p3")]
        self.assertEqual(yaml2profile.variants_header(paths),
                         (ROOT / "firmware/src/ProfileVariants.generated.h").read_text())

    def test_single_register_scalar_remains_supported(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "scalar.yaml"
            path.write_text("parameters:\n  - items:\n      - name: Value\n        rule: 1\n        registers: 12\n")
            self.assertEqual(yaml2profile.convert(path, variant=1)["items"][0]["regs"], [12])


if __name__ == "__main__":
    unittest.main()
