#!/usr/bin/env python3
"""Compile and run host-side gateway tests."""
import os
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "artifacts" / "host_tests"
CXX = os.environ.get("CXX", "clang++")


def run(name: str, sources: list[Path], *includes: Path) -> None:
    compiler = shutil.which(CXX)
    if not compiler:
        raise RuntimeError(f"C++ compiler not found: {CXX}")
    BUILD.mkdir(parents=True, exist_ok=True)
    output = BUILD / name
    subprocess.run(
        [compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
         *(f"-I{include}" for include in includes), *map(str, sources),
         "-o", str(output)],
        cwd=ROOT,
        check=True,
    )
    subprocess.run([str(output)], cwd=ROOT, check=True)


def main() -> int:
    firmware = ROOT / "firmware/src"
    protocol = firmware / "ModbusTcpProtocol.cpp"
    tests = (
        ("expression_test", [firmware / "Expression.cpp"], ROOT / "tools/expression_test", firmware),
        ("automation_test", [], firmware),
        ("modbus_tcp_test", [protocol], firmware),
        ("modbus_tcp_server_test", [protocol], firmware),
        ("modbus_tcp_socket_test", [protocol], ROOT / "tools/modbus_tcp_socket_test", firmware),
        ("modbus_engine_test", [firmware / "ModbusEngine.cpp"], ROOT / "tools/modbus_engine_test", firmware),
        ("profile_test", [firmware / "Profile.cpp", firmware / "Codec.cpp"],
         ROOT / "tools/profile_test", firmware,
         ROOT / "firmware/.pio/libdeps/esp32-s3-gateway/ArduinoJson/src"),
        ("automation_profile_test", [firmware / "Automation.cpp", firmware / "Expression.cpp",
         firmware / "Profile.cpp", firmware / "Codec.cpp"],
         ROOT / "tools/profile_test", firmware,
         ROOT / "firmware/.pio/libdeps/esp32-s3-gateway/ArduinoJson/src"),
        ("ota_test", [firmware / "OtaCore.cpp"], ROOT / "tools/profile_test", firmware,
         ROOT / "firmware/.pio/libdeps/esp32-s3-gateway/ArduinoJson/src"),
        ("auth_test", [firmware / "AuthCore.cpp"], ROOT / "tools/profile_test", firmware,
         ROOT / "firmware/.pio/libdeps/esp32-s3-gateway/ArduinoJson/src"),
        ("settings_test", [firmware / "Settings.cpp"], ROOT / "tools/profile_test", firmware,
         ROOT / "firmware/.pio/libdeps/esp32-s3-gateway/ArduinoJson/src"),
        ("automation_state_test", [firmware / "Automation.cpp", firmware / "Expression.cpp",
         firmware / "Profile.cpp", firmware / "Codec.cpp"], ROOT / "tools/profile_test", firmware,
         ROOT / "firmware/.pio/libdeps/esp32-s3-gateway/ArduinoJson/src"),
        ("gpio_engine_test", [firmware / "ModbusEngine.cpp", firmware / "Automation.cpp",
         firmware / "Expression.cpp", firmware / "Profile.cpp", firmware / "Codec.cpp"],
         ROOT / "tools/gpio_engine_test", firmware,
         ROOT / "firmware/.pio/libdeps/esp32-s3-gateway/ArduinoJson/src"),
    )
    result = 0
    for name, sources, *includes in tests:
        try:
            run(name, [ROOT / f"tools/{name}/test.cpp", *sources], *includes)
        except (RuntimeError, subprocess.CalledProcessError) as error:
            print(f"Host tests failed ({name}): {error}", file=sys.stderr)
            result = 1
    try:
        subprocess.run([sys.executable, "-m", "unittest", "discover", "-s",
                        str(ROOT / "tools/tests"), "-v"], cwd=ROOT, check=True)
    except subprocess.CalledProcessError as error:
        print(f"Flasher tests failed: {error}", file=sys.stderr)
        result = 1
    return result


if __name__ == "__main__":
    raise SystemExit(main())
