#!/usr/bin/env python3
"""Check the linked C3 Lite executable has no firmware-upload handler."""
import argparse
import os
from pathlib import Path
import subprocess


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path, help="Directory containing firmware.elf")
    args = parser.parse_args()
    core = Path(os.environ.get("PLATFORMIO_CORE_DIR", Path.home() / ".platformio"))
    names = ("riscv32-esp-elf-nm", "riscv32-esp-elf-nm.exe")
    candidates = [p for name in names for p in (core / "packages").glob(f"toolchain-riscv32-esp*/bin/{name}")]
    if not candidates:
        parser.error("C3 toolchain not found; set PLATFORMIO_CORE_DIR to the build's core directory")
    symbols = subprocess.check_output([str(candidates[0]), "-C", "--defined-only",
                                       str(args.build / "firmware.elf")], text=True)
    if "OTARequestHandler" in symbols:
        raise SystemExit("FAIL: Lite includes a firmware upload handler")
    if "ModbusBridgeComponent" not in symbols or "CaptivePortal" not in symbols:
        raise SystemExit("FAIL: Lite is missing the Modbus bridge or provisioning portal")
    print("PASS: linked C3 Lite includes Modbus and captive portal, without OTA upload handler")


if __name__ == "__main__":
    main()
