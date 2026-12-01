import hashlib
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
from types import SimpleNamespace

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))

from tools.flash_config import LitePins, validate_target, lite_config, validate_pins
from tools.flash_device import (LEGACY_FULL, Partition, Image, SerialDevice, flash_plan, parse_partitions,
                                flash_device, is_legacy_full, migrate_plan)


def table_bytes(entries):
    data = b"".join(struct.pack("<HBBII16sI", 0x50AA, e.kind, e.subtype,
                                e.offset, e.size, e.label.encode(), 0) for e in entries)
    return data + b"\xeb\xeb" + b"\xff" * 14 + hashlib.md5(data).digest()


class ConfigTests(unittest.TestCase):
    def test_lite_has_only_router_setup_and_modbus(self):
        cfg = lite_config(ROOT, ROOT / "artifacts/test build", LitePins(6, 7, 5, 5), 9600)
        self.assertEqual(cfg["esp32"]["variant"], "esp32c3")
        self.assertEqual(cfg["uart"]["tx_pin"], "GPIO6")
        self.assertEqual(cfg["uart"]["rx_pin"], "GPIO7")
        self.assertEqual(cfg["modbus_bridge"]["tcp_port"], 502)
        self.assertEqual(cfg["modbus_bridge"]["re_pin"], "GPIO5")
        self.assertIn("captive_portal", cfg)
        self.assertEqual(cfg["captive_portal"], {"wifi_only": True})
        for key in ("api", "web_server", "ota"):
            self.assertNotIn(key, cfg)
        self.assertNotIn("ssid", cfg["wifi"])
        self.assertNotIn("password", cfg["wifi"])
        self.assertEqual(cfg["logger"]["baud_rate"], 0)
        self.assertEqual(cfg["external_components"][0]["source"]["path"], str(ROOT / "components"))

    def test_auto_direction_omits_control_pins(self):
        cfg = lite_config(ROOT, ROOT / "artifacts/test", LitePins(4, 10, None, None), 2400)
        self.assertNotIn("de_pin", cfg["modbus_bridge"])
        self.assertNotIn("re_pin", cfg["modbus_bridge"])
        self.assertGreater(cfg["modbus_bridge"]["rtu_response_timeout"], 1000)

    def test_separate_control_pins_and_gpio_zero_are_valid(self):
        validate_pins(LitePins(0, 1, 5, 7))

    def test_invalid_or_conflicting_pins_fail(self):
        for pins in [LitePins(6, 6, 5, 5), LitePins(6, 7, 6, 6),
                     LitePins(12, 7, 5, 5), LitePins(18, 7, 5, 5),
                     LitePins(-1, 7, 5, 5), LitePins(22, 7, 5, 5),
                     LitePins(6, 7, None, 5)]:
            with self.subTest(pins=pins), self.assertRaises(ValueError):
                validate_pins(pins)

    def test_incompatible_controller_and_firmware_fail(self):
        validate_target("esp32c3", "lite")
        validate_target("esp32s3", "full")
        with self.assertRaises(ValueError):
            validate_target("esp32c3", "full")

    def test_full_checks_embedded_psram_and_requires_external_memory_declaration(self):
        from tools.flash_device import validate_full_memory
        validate_full_memory(1, False)
        validate_full_memory(0, True)
        with self.assertRaises(ValueError):
            validate_full_memory(2, True)
        with self.assertRaises(ValueError):
            validate_full_memory(0, False)


FULL = (Partition("nvs", 1, 2, 0x9000, 0x6000),
        Partition("phy_init", 1, 1, 0xF000, 0x1000),
        Partition("app0", 0, 0x10, 0x10000, 0x280000),
        Partition("otadata", 1, 0, 0x290000, 0x2000),
        Partition("app1", 0, 0x11, 0x2A0000, 0x280000),
        Partition("spiffs", 1, 0x82, 0x520000, 0x2E0000))
LITE = (Partition("nvs", 1, 2, 0x9000, 0x5000),
        Partition("otadata", 1, 0, 0xE000, 0x2000),
        Partition("app0", 0, 0x10, 0x10000, 0x1C0000),
        Partition("app1", 0, 0x11, 0x1D0000, 0x1C0000),
        Partition("eeprom", 1, 0x99, 0x390000, 0x1000),
        Partition("spiffs", 1, 0x82, 0x391000, 0xF000))


class PlanningTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.app = self.root / "firmware.bin"
        self.app.write_bytes(b"app-data" * 20)

    def test_partition_decoder_checks_checksum(self):
        data = table_bytes(FULL)
        self.assertEqual(parse_partitions(data), FULL)
        with self.assertRaises(ValueError):
            parse_partitions(data[:-1] + bytes([data[-1] ^ 1]))

    def test_partition_decoder_rejects_corrupt_record_magic_and_trailing_records(self):
        data = table_bytes(FULL)
        corrupt = bytearray(data)
        corrupt[len(FULL) * 32] ^= 1
        for invalid in (bytes(corrupt), data + table_bytes(FULL), data[:-32]):
            with self.subTest(data=invalid[-32:].hex()), self.assertRaises(ValueError):
                parse_partitions(invalid)

    def test_full_update_writes_application_and_resets_ota_selection(self):
        plan = flash_plan("full", "update", self.root, FULL, FULL)
        self.assertEqual([i.offset for i in plan], [0x10000, 0x290000])
        self.assertEqual(plan[0].path.name, "firmware.bin")
        self.assertEqual(plan[1].path.read_bytes(), b"\xff" * 0x2000)

    def test_repository_partition_table_matches_the_planned_layout(self):
        import csv
        rows = [r for r in csv.reader((ROOT / "firmware/partitions.csv").read_text().splitlines())
                if r and not r[0].startswith("#")]
        offsets = [(r[0].strip(), int(r[3], 16), int(r[4], 16)) for r in rows]
        self.assertEqual(offsets, [(p.label, p.offset, p.size) for p in FULL])
        self.assertEqual(sum(size for _, _, size in offsets[-1:]) + offsets[-1][1], 8 * 1024 * 1024)

    def test_legacy_layout_is_recognized_and_migrated_without_bootloader(self):
        for name in ("partitions.bin", "littlefs.bin"):
            (self.root / name).write_bytes(b"image")
        self.assertTrue(is_legacy_full(LEGACY_FULL))
        self.assertFalse(is_legacy_full(FULL))
        plan = migrate_plan(self.root, FULL)
        self.assertEqual([i.offset for i in plan], [0x8000, 0x10000, 0x290000, 0x520000])
        self.assertEqual(plan[2].path.read_bytes(), b"\xff" * 0x2000)
        # The normal update refuses the legacy layout instead of guessing.
        with self.assertRaises(ValueError):
            flash_plan("full", "update", self.root, FULL, LEGACY_FULL)

    def test_lite_update_resets_ota_selection_and_preserves_preferences(self):
        factory = bytearray(b"\xff" * (0x10000 + 200))
        factory[0xE000:0xE004] = b"boot"
        (self.root / "firmware.factory.bin").write_bytes(factory)
        plan = flash_plan("lite", "update", self.root, LITE, LITE)
        self.assertEqual([i.offset for i in plan], [0xE000, 0x10000])
        self.assertEqual(plan[0].path.read_bytes()[:4], b"boot")
        for i in plan:
            self.assertFalse(i.offset < 0xE000 and i.offset + i.path.stat().st_size > 0x9000)

    def test_update_refuses_wrong_layout(self):
        with self.assertRaises(ValueError):
            flash_plan("full", "update", self.root, FULL, LITE)

    def test_full_install_contains_filesystem(self):
        for name in ("bootloader.bin", "partitions.bin", "littlefs.bin"):
            (self.root / name).write_bytes(b"image")
        plan = flash_plan("full", "install", self.root, FULL, ())
        self.assertEqual([i.offset for i in plan], [0, 0x8000, 0x10000, 0x290000, 0x520000])

    def test_lite_install_uses_factory_image(self):
        (self.root / "firmware.factory.bin").write_bytes(b"image")
        plan = flash_plan("lite", "install", self.root, LITE, ())
        self.assertEqual([i.offset for i in plan], [0])

    def test_app_that_does_not_fit_is_rejected(self):
        small = tuple(Partition(p.label, p.kind, p.subtype, p.offset, 8 if p.kind == 0 else p.size) for p in FULL)
        with self.assertRaises(ValueError):
            flash_plan("full", "update", self.root, small, small)

    def test_wrong_chip_never_writes(self):
        class Device:
            chip = "esp32c3"
            capacity = 4 * 1024 * 1024
            def write(self, images):
                raise AssertionError("must not write")
        with self.assertRaises(ValueError):
            flash_device(Device(), "esp32s3", [Image(0x10000, self.app)], FULL, "update")

    def test_update_cannot_write_bootloader_even_if_plan_is_wrong(self):
        class Device:
            chip = "esp32s3"
            capacity = 8 * 1024 * 1024
            def digest(self, offset, size):
                return "unchanged"
            def write(self, images):
                raise AssertionError("must not write")
        with self.assertRaises(ValueError):
            flash_device(Device(), "esp32s3", [Image(0, self.app)], FULL, "update")

    def test_update_checks_settings_integrity(self):
        class Device:
            chip = "esp32s3"
            capacity = 8 * 1024 * 1024
            written = False
            def digest(self, offset, size):
                return "changed" if self.written and offset == 0x520000 else "original"
            def write(self, images):
                self.written = True
        with self.assertRaisesRegex(RuntimeError, "spiffs"):
            flash_device(Device(), "esp32s3", [Image(0x10000, self.app)], FULL, "update")

    def test_migration_keeps_nvs_and_never_writes_the_bootloader(self):
        class Device:
            chip = "esp32s3"
            capacity = 8 * 1024 * 1024
            written = False
            def digest(self, offset, size):
                return "changed" if self.written and offset == 0x9000 else "original"
            def write(self, images):
                self.written = True
        with self.assertRaises(ValueError):
            flash_device(Device(), "esp32s3", [Image(0, self.app)], FULL, "migrate")
        with self.assertRaisesRegex(RuntimeError, "nvs"):
            flash_device(Device(), "esp32s3", [Image(0x10000, self.app)], FULL, "migrate")

    def test_lite_update_preserves_active_app1_until_app0_is_verified(self):
        selector = self.root / "selector.bin"
        selector.write_bytes(b"new selector")
        class Device:
            chip = "esp32c3"
            capacity = 4 * 1024 * 1024
            selected = "app1"
            def digest(self, offset, size):
                return "unchanged"
            def write(self, images):
                for image in sorted(images, key=lambda i: i.offset):
                    if image.offset == 0xE000:
                        self.selected = "app0"
                    else:
                        raise OSError("power lost during application write")
        device = Device()
        with self.assertRaises(OSError):
            flash_device(device, "esp32c3", [Image(0xE000, selector), Image(0x10000, self.app)], LITE, "update")
        self.assertEqual(device.selected, "app1")


class ConnectionTests(unittest.TestCase):
    def fake_module(self, capacity=0x164068):
        port = SimpleNamespace(closed=False)
        port.close = lambda: setattr(port, "closed", True)
        esp = SimpleNamespace(CHIP_NAME="ESP32-C3", _port=port, running=False, secure_download_mode=False)
        esp.flash_id = lambda: capacity
        esp.run_stub = lambda: esp
        esp.hard_reset = lambda: setattr(esp, "running", True)
        import esptool
        return esp, SimpleNamespace(detect_chip=lambda **kwargs: esp,
                                    detect_flash_size=esptool.detect_flash_size,
                                    flash_size_bytes=esptool.flash_size_bytes)

    def test_esptool_recognized_alternate_flash_density_is_accepted(self):
        esp, module = self.fake_module(capacity=0x364068)
        with patch.dict(sys.modules, esptool=module):
            with SerialDevice("test-port") as device:
                self.assertEqual(device.capacity, 4 * 1024 * 1024)

    def test_prewrite_failure_restarts_original_firmware_and_closes_usb(self):
        esp, module = self.fake_module()
        with patch.dict(sys.modules, esptool=module):
            with self.assertRaises(ValueError):
                with SerialDevice("test-port"):
                    raise ValueError("wrong selected target")
        self.assertTrue(esp.running)
        self.assertTrue(esp._port.closed)

    def test_probe_failure_releases_port(self):
        esp, module = self.fake_module(capacity=0)
        with patch.dict(sys.modules, esptool=module), self.assertRaises(ValueError):
            with SerialDevice("test-port"):
                self.fail("probe must fail")
        self.assertTrue(esp._port.closed)


class CliTests(unittest.TestCase):
    def call(self, *args):
        return subprocess.run([sys.executable, str(ROOT / "flash.py"), *args],
                              cwd=tempfile.gettempdir(), text=True, capture_output=True)

    def test_dry_run_works_outside_repository_without_hardware(self):
        p = self.call("--chip", "esp32c3", "--firmware", "lite", "--tx", "4",
                      "--rx", "10", "--de", "5", "--dry-run")
        self.assertEqual(p.returncode, 0, p.stderr + p.stdout)
        self.assertIn("GPIO4", p.stdout)
        self.assertIn("GPIO10", p.stdout)
        self.assertIn("502", p.stdout)

    def test_dry_run_with_conflicting_pins_is_rejected(self):
        p = self.call("--chip", "esp32c3", "--firmware", "lite", "--tx", "6",
                      "--rx", "6", "--dry-run")
        self.assertNotEqual(p.returncode, 0)
        self.assertNotIn("Traceback", p.stderr)

    def test_full_c3_is_rejected_before_build(self):
        p = self.call("--chip", "esp32c3", "--firmware", "full", "--dry-run")
        self.assertNotEqual(p.returncode, 0)
        self.assertNotIn("Traceback", p.stderr)


class BuildIsolationTests(unittest.TestCase):
    def test_different_gpio_builds_cannot_replace_each_others_configuration(self):
        from tools import flash_tool
        with tempfile.TemporaryDirectory() as temp:
            target = Path(temp)
            with patch.object(flash_tool, "ARTIFACTS", target), \
                 patch.object(flash_tool, "require_modules"), patch.object(flash_tool, "run"):
                first = flash_tool.build("lite", LitePins(6, 7, 5, 5), 9600, "install")
                before = {p: p.read_bytes() for p in target.rglob("*.yaml")}
                second = flash_tool.build("lite", LitePins(4, 10, 5, 5), 9600, "install")
            self.assertNotEqual(first, second)
            for path, content in before.items():
                self.assertEqual(path.read_bytes(), content)


if __name__ == "__main__":
    unittest.main()
