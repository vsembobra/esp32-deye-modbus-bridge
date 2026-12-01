"""Interactive selection, build-only workflow and USB flashing coordinator."""
import argparse
import importlib.util
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile

from tools.flash_config import BAUD_RATES, LitePins, TARGETS, lite_config, parse_pin, validate_target
from tools.flash_device import (SerialDevice, flash_device, flash_plan, is_legacy_full, migrate_plan,
                                parse_partitions, validate_full_memory)

ROOT = Path(__file__).resolve().parents[1]
ARTIFACTS = ROOT / "artifacts/flasher"


def prompt(label, default):
    value = input(f"{label} [{default}]: ").strip()
    return value or str(default)


def choose_port(requested=None):
    if requested:
        return requested
    from serial.tools import list_ports
    ports = [p for p in list_ports.comports() if p.vid is not None or "usb" in p.device.lower()]
    if not ports:
        raise ValueError("No USB board found. Connect the ESP32 with a data cable or pass --port.")
    for n, p in enumerate(ports, 1):
        print(f"  {n}. {p.device} — {p.description}")
    if len(ports) == 1:
        return ports[0].device
    if not sys.stdin.isatty():
        raise ValueError("Several USB ports found; pass --port.")
    selection = int(prompt("USB port number", 1))
    if not 1 <= selection <= len(ports):
        raise ValueError("Invalid USB port number.")
    return ports[selection - 1].device


def require_modules(*modules):
    missing = [m for m in modules if importlib.util.find_spec(m) is None]
    if missing:
        command = shlex.join([sys.executable, "-m", "pip", "install", "-r", str(ROOT / "requirements-flasher.txt")])
        raise ValueError("Missing modules: " + ", ".join(missing) +
                         f". Run: {command}")


def run(command, env):
    print("\n$ " + shlex.join(map(str, command)), flush=True)
    subprocess.run(list(map(str, command)), cwd=ROOT, env=env, check=True)


def build(flavor, pins, baud, mode):
    env = os.environ.copy()
    env["PLATFORMIO_DISABLE_UPGRADE_CHECK"] = "true"
    ARTIFACTS.mkdir(parents=True, exist_ok=True)
    workspace = Path(tempfile.mkdtemp(prefix=f"{flavor}-", dir=ARTIFACTS))
    if flavor == "lite":
        require_modules("esphome", "yaml")
        import yaml
        # Reuse dependency sources; generated configuration and all compiler
        # outputs remain private to this invocation.
        env["PLATFORMIO_LIBDEPS_DIR"] = str(ARTIFACTS / "libdeps/lite")
        cfg = lite_config(ROOT, workspace / "build", pins, baud)
        config_path = workspace / "lite-c3.yaml"
        config_path.write_text(yaml.safe_dump(cfg, sort_keys=False, allow_unicode=True))
        run([sys.executable, "-m", "esphome", "compile", config_path], env)
        return workspace / "build/.pioenvs/modbus-bridge-c3"
    require_modules("platformio")
    env["PLATFORMIO_BUILD_DIR"] = str(workspace / "build")
    run([sys.executable, "-m", "platformio", "run", "-d", ROOT / "firmware"], env)
    if mode == "install":
        run([sys.executable, "-m", "platformio", "run", "-d", ROOT / "firmware", "-t", "buildfs"], env)
    return workspace / "build/esp32-s3-gateway"


def build_fs(output: Path, data_dir: Path):
    """LittleFS image from data_dir into the same build directory as the app."""
    env = os.environ.copy()
    env["PLATFORMIO_DISABLE_UPGRADE_CHECK"] = "true"
    env["PLATFORMIO_BUILD_DIR"] = str(output.parent)
    env["PLATFORMIO_DATA_DIR"] = str(data_dir)
    run([sys.executable, "-m", "platformio", "run", "-d", ROOT / "firmware", "-t", "buildfs"], env)


def prepare_migration(device, output: Path, current, expected):
    """Old single-app layout -> OTA layout, keeping settings and rules."""
    from tools.fs_migrate import prepare_data_dir, read_user_files
    old_fs = next(p for p in current if p.label == "spiffs")
    print("\nThe board uses the old layout without a second firmware slot. To allow network")
    print("updates the layout is replaced; settings, rules, relays and the login are kept.")
    files, _ = read_user_files(device, old_fs.offset, old_fs.size)
    if not files:
        print("No user files found: the gateway will start with default settings.")
    else:
        print("Carried over: " + ", ".join(sorted(files)))
    backup = output.parent.parent / "settings-backup"
    backup.mkdir(parents=True, exist_ok=True)
    for name, content in files.items():
        (backup / name).write_bytes(content)
    print(f"Copy of the settings on this computer: {backup}")
    build_fs(output, prepare_data_dir(ROOT / "firmware/data", output.parent.parent / "fs-data", files))
    return migrate_plan(output, expected)


def ota_update(args):
    import getpass
    from tools.ota_upload import update
    output = build("full", LitePins(), 9600, "update")
    password = os.environ.get("DG_PASSWORD") or getpass.getpass(f"Password of {args.user} on {args.ota}: ")
    status = update(args.ota, output / "firmware.bin", args.user, password)
    print(f"\nDone: version {status.get('version')}, slot {status.get('slot')}.")
    if status.get("rolled_back"):
        print("Warning: the new firmware failed to start; the gateway went back to the previous version.")
    elif status.get("pending_verification"):
        print("The gateway confirms the new firmware after 60 s of normal operation;")
        print("if it crashes before that, it goes back to the previous version by itself.")
    return 0


def parser():
    p = argparse.ArgumentParser(description="Build and flash ESP32-C3 Lite / ESP32-S3 Full")
    p.add_argument("--chip", choices=TARGETS)
    p.add_argument("--firmware", choices=("lite", "full"))
    p.add_argument("--port", help="USB port: /dev/cu.usbmodem... or COM3")
    p.add_argument("--tx", help="GPIO TX, for example 6")
    p.add_argument("--rx", help="GPIO RX, for example 7")
    p.add_argument("--de", help="GPIO DE/RSE; none for automatic direction")
    p.add_argument("--re", help="GPIO /RE; defaults to the DE pin; none if unused")
    p.add_argument("--baud", type=int, choices=BAUD_RATES)
    p.add_argument("--mode", choices=("update", "install"), help="Update keeping the settings, or a first install")
    actions = p.add_mutually_exclusive_group()
    actions.add_argument("--build-only", action="store_true", help="Build without connecting to or writing the board")
    actions.add_argument("--dry-run", action="store_true", help="Show the selection and configuration without building or USB")
    p.add_argument("--yes", action="store_true", help="Confirm the shown write plan without asking")
    p.add_argument("--external-psram-8mb", action="store_true", help="Confirm external 8 MB octal PSRAM on an S3 the ROM does not report")
    p.add_argument("--ota", metavar="HOST", help="Update Full over the network: gateway IP or host name (asks for the password or reads DG_PASSWORD)")
    p.add_argument("--user", default="admin", help="Web UI user for --ota (default admin)")
    return p


def main(argv=None):
    args = parser().parse_args(argv)
    interactive = sys.stdin.isatty()
    try:
        if args.ota:
            if args.chip not in (None, "esp32s3") or args.firmware not in (None, "full"):
                raise ValueError("Network updates exist only for ESP32-S3 Full.")
            if args.build_only or args.dry_run or args.mode == "install" or args.port:
                raise ValueError("--ota cannot be combined with --build-only/--dry-run/--mode install/--port.")
            return ota_update(args)
        chip = args.chip
        if not chip:
            if not interactive:
                raise ValueError("Pass --chip esp32c3 or --chip esp32s3.")
            print("Controller: 1 - ESP32-C3, 2 - ESP32-S3")
            choice = prompt("Choice", 1)
            if choice not in ("1", "2"):
                raise ValueError("Invalid controller.")
            chip = {"1": "esp32c3", "2": "esp32s3"}[choice]
        flavor = args.firmware
        if not flavor and interactive and not (args.yes or args.build_only or args.dry_run):
            print("Firmware: 1 - Lite (C3, Modbus TCP + Wi-Fi portal), 2 - Full (S3, web UI + automations)")
            choice = prompt("Choice", 1 if chip == "esp32c3" else 2)
            if choice not in ("1", "2"):
                raise ValueError("Invalid firmware.")
            flavor = {"1": "lite", "2": "full"}[choice]
        flavor = flavor or TARGETS[chip]
        validate_target(chip, flavor)
        pins = LitePins()
        baud = args.baud or 9600
        if flavor == "full" and any(x is not None for x in (args.tx, args.rx, args.de, args.re, args.baud)):
            raise ValueError("Full GPIOs are set in its web UI. --tx/--rx/--de/--re/--baud apply to Lite only.")
        if flavor == "lite":
            ask = interactive and not (args.build_only or args.dry_run or args.yes)
            tx = args.tx if args.tx is not None else prompt("GPIO TX → DI", 6) if ask else "6"
            rx = args.rx if args.rx is not None else prompt("GPIO RX ← RO", 7) if ask else "7"
            de = args.de if args.de is not None else prompt("GPIO DE/RSE; none = automatic direction", 5) if ask else "5"
            de = parse_pin(de, optional=True)
            re = args.re if args.re is not None else prompt("GPIO /RE; same = shared with DE", "same") if ask else "same"
            re = de if re.lower() == "same" else parse_pin(re, optional=True)
            pins = LitePins(parse_pin(tx), parse_pin(rx), de, re)
            if ask and args.baud is None:
                baud = int(prompt("RS485 baud rate", 9600))
            cfg = lite_config(ROOT, ARTIFACTS / "build/lite-c3", pins, baud)
        print(f"\nController: {chip}; firmware: {flavor}; Modbus TCP: 502")
        if flavor == "lite":
            print(f"RS485: TX=GPIO{pins.tx}, RX=GPIO{pins.rx}, DE={pins.de}, RE={pins.re}, baud={baud}")
            if any(pin in (2, 8, 9) for pin in (pins.tx, pins.rx, pins.de, pins.re)):
                print("GPIO2/8/9 are C3 strapping pins; check the pull-ups of the connected module.")
        mode = args.mode
        if mode is None and interactive and not (args.build_only or args.dry_run or args.yes):
            choice = prompt("Mode: 1 - first install, 2 - update keeping the settings", 2)
            if choice not in ("1", "2"):
                raise ValueError("Invalid installation mode.")
            mode = {"1": "install", "2": "update"}[choice]
        mode = mode or ("install" if args.build_only else "update")
        print("Mode: " + ("FIRST INSTALL - old settings will be replaced" if mode == "install" else "update keeping the settings"))
        if args.dry_run:
            if flavor == "lite":
                import yaml
                print(yaml.safe_dump(cfg, sort_keys=False, allow_unicode=True))
            print("Dry run: nothing was built or written.")
            return 0
        port = None
        if not args.build_only:
            require_modules("serial", "esptool")
            port = choose_port(args.port)
        output = build(flavor, pins, baud, mode)
        expected = parse_partitions((output / "partitions.bin").read_bytes())
        if args.build_only:
            images = flash_plan(flavor, mode, output, expected, expected)
            print("\nBuild ready. USB was not used:")
            for image in images:
                print(f"  {image.offset:#x}  {image.path}")
            return 0
        with SerialDevice(port) as device:
            if device.chip != chip:
                raise ValueError(f"Selected {chip}, but {device.chip} is connected. Nothing was written.")
            if flavor == "full":
                external = args.external_psram_8mb
                if device.psram_code != 1 and device.psram_code != 2 and not external and interactive and not args.yes:
                    external = input("The ROM reports no embedded PSRAM. Does the module really have external 8 MB octal PSRAM (N8R8/N16R8)? [y/N]: ").strip().lower() in ("y", "yes")
                validate_full_memory(device.psram_code, external)
            current = device.partitions() if mode == "update" else ()
            if flavor == "full" and mode == "update" and current != expected and is_legacy_full(current):
                images = prepare_migration(device, output, current, expected)
                mode = "migrate"
            else:
                images = flash_plan(flavor, mode, output, expected, current)
            print(f"\nBoard: {device.chip}, flash {device.capacity // 1048576} MB; port: {port}")
            for image in images:
                print(f"  {image.offset:#010x}  {image.path.name}  ({image.path.stat().st_size} bytes)")
            if not args.yes:
                if not interactive:
                    raise ValueError("Writing without a terminal requires an explicit --yes.")
                if input("Write this firmware? [y/N]: ").strip().lower() not in ("y", "yes"):
                    print("Write cancelled.")
                    return 0
            flash_device(device, chip, images, expected, mode)
            device.reset_on_close = True
        print("\nFirmware written and verified. The board was restarted.")
        if flavor == "lite":
            print("Wi-Fi: Modbus-Bridge-C3-Setup, password 12741274; portal http://192.168.4.1/")
            print("In ha-solarman: board IP, port 502, transport Modbus TCP, inverter address as Slave ID.")
        return 0
    except (ValueError, OSError, EOFError, ImportError, RuntimeError, subprocess.CalledProcessError) as error:
        # OtaError is a RuntimeError subclass and is reported the same way.
        print(f"Error: {error}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("\nCancelled by the user.", file=sys.stderr)
        return 130
