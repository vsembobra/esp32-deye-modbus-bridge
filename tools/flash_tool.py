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
        raise ValueError("USB-плата не найдена. Подключите ESP32 кабелем с передачей данных или укажите --port.")
    for n, p in enumerate(ports, 1):
        print(f"  {n}. {p.device} — {p.description}")
    if len(ports) == 1:
        return ports[0].device
    if not sys.stdin.isatty():
        raise ValueError("Найдено несколько USB-портов; укажите --port.")
    selection = int(prompt("Номер USB-порта", 1))
    if not 1 <= selection <= len(ports):
        raise ValueError("Неверный номер USB-порта.")
    return ports[selection - 1].device


def require_modules(*modules):
    missing = [m for m in modules if importlib.util.find_spec(m) is None]
    if missing:
        command = shlex.join([sys.executable, "-m", "pip", "install", "-r", str(ROOT / "requirements-flasher.txt")])
        raise ValueError("Не установлены " + ", ".join(missing) +
                         f". Выполните: {command}")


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
    print("\nНа плате старая разметка без второго слота прошивки. Для обновлений по сети")
    print("разметка будет заменена; настройки, правила, реле и вход переносятся.")
    files, _ = read_user_files(device, old_fs.offset, old_fs.size)
    if not files:
        print("Пользовательских файлов не найдено: шлюз начнёт с настроек по умолчанию.")
    else:
        print("Переносятся: " + ", ".join(sorted(files)))
    backup = output.parent.parent / "settings-backup"
    backup.mkdir(parents=True, exist_ok=True)
    for name, content in files.items():
        (backup / name).write_bytes(content)
    print(f"Копия настроек на компьютере: {backup}")
    build_fs(output, prepare_data_dir(ROOT / "firmware/data", output.parent.parent / "fs-data", files))
    return migrate_plan(output, expected)


def ota_update(args):
    import getpass
    from tools.ota_upload import update
    output = build("full", LitePins(), 9600, "update")
    password = os.environ.get("DG_PASSWORD") or getpass.getpass(f"Пароль {args.user} для {args.ota}: ")
    status = update(args.ota, output / "firmware.bin", args.user, password)
    print(f"\nГотово: версия {status.get('version')}, слот {status.get('slot')}.")
    if status.get("rolled_back"):
        print("Внимание: новая прошивка не запустилась, шлюз вернулся к прежней версии.")
    elif status.get("pending_verification"):
        print("Шлюз подтвердит новую прошивку после 60 секунд нормальной работы;")
        print("если она упадёт раньше, он сам вернётся к предыдущей версии.")
    return 0


def parser():
    p = argparse.ArgumentParser(description="Сборка и прошивка ESP32-C3 Lite / ESP32-S3 Full")
    p.add_argument("--chip", choices=TARGETS)
    p.add_argument("--firmware", choices=("lite", "full"))
    p.add_argument("--port", help="USB-порт: /dev/cu.usbmodem… или COM3")
    p.add_argument("--tx", help="GPIO TX, например 6")
    p.add_argument("--rx", help="GPIO RX, например 7")
    p.add_argument("--de", help="GPIO DE/RSE; none для автоматического направления")
    p.add_argument("--re", help="GPIO /RE; по умолчанию тот же, что DE; none если не используется")
    p.add_argument("--baud", type=int, choices=BAUD_RATES)
    p.add_argument("--mode", choices=("update", "install"), help="Обновление с сохранением настроек или первичная установка")
    actions = p.add_mutually_exclusive_group()
    actions.add_argument("--build-only", action="store_true", help="Собрать без подключения и записи платы")
    actions.add_argument("--dry-run", action="store_true", help="Показать выбор и конфигурацию без сборки и USB")
    p.add_argument("--yes", action="store_true", help="Подтвердить показанный план записи без вопроса")
    p.add_argument("--external-psram-8mb", action="store_true", help="Подтвердить внешнюю octal PSRAM 8 МБ на S3, если она не определяется ROM")
    p.add_argument("--ota", metavar="HOST", help="Обновить Full по сети: IP или имя шлюза (пароль спросит или возьмёт из DG_PASSWORD)")
    p.add_argument("--user", default="admin", help="Пользователь веб-интерфейса для --ota (по умолчанию admin)")
    return p


def main(argv=None):
    args = parser().parse_args(argv)
    interactive = sys.stdin.isatty()
    try:
        if args.ota:
            if args.chip not in (None, "esp32s3") or args.firmware not in (None, "full"):
                raise ValueError("Обновление по сети есть только у ESP32-S3 Full.")
            if args.build_only or args.dry_run or args.mode == "install" or args.port:
                raise ValueError("--ota несовместим с --build-only/--dry-run/--mode install/--port.")
            return ota_update(args)
        chip = args.chip
        if not chip:
            if not interactive:
                raise ValueError("Укажите --chip esp32c3 или --chip esp32s3.")
            print("Контроллер: 1 — ESP32-C3, 2 — ESP32-S3")
            choice = prompt("Выбор", 1)
            if choice not in ("1", "2"):
                raise ValueError("Неверный контроллер.")
            chip = {"1": "esp32c3", "2": "esp32s3"}[choice]
        flavor = args.firmware
        if not flavor and interactive and not (args.yes or args.build_only or args.dry_run):
            print("Прошивка: 1 — Lite (C3, Modbus TCP + Wi-Fi portal), 2 — Full (S3, веб-интерфейс + автоматизации)")
            choice = prompt("Выбор", 1 if chip == "esp32c3" else 2)
            if choice not in ("1", "2"):
                raise ValueError("Неверная прошивка.")
            flavor = {"1": "lite", "2": "full"}[choice]
        flavor = flavor or TARGETS[chip]
        validate_target(chip, flavor)
        pins = LitePins()
        baud = args.baud or 9600
        if flavor == "full" and any(x is not None for x in (args.tx, args.rx, args.de, args.re, args.baud)):
            raise ValueError("GPIO Full задаются в её веб-интерфейсе. Параметры --tx/--rx/--de/--re/--baud относятся к Lite.")
        if flavor == "lite":
            ask = interactive and not (args.build_only or args.dry_run or args.yes)
            tx = args.tx if args.tx is not None else prompt("GPIO TX → DI", 6) if ask else "6"
            rx = args.rx if args.rx is not None else prompt("GPIO RX ← RO", 7) if ask else "7"
            de = args.de if args.de is not None else prompt("GPIO DE/RSE; none = автонаправление", 5) if ask else "5"
            de = parse_pin(de, optional=True)
            re = args.re if args.re is not None else prompt("GPIO /RE; same = общий с DE", "same") if ask else "same"
            re = de if re.lower() == "same" else parse_pin(re, optional=True)
            pins = LitePins(parse_pin(tx), parse_pin(rx), de, re)
            if ask and args.baud is None:
                baud = int(prompt("Скорость RS485", 9600))
            cfg = lite_config(ROOT, ARTIFACTS / "build/lite-c3", pins, baud)
        print(f"\nКонтроллер: {chip}; прошивка: {flavor}; Modbus TCP: 502")
        if flavor == "lite":
            print(f"RS485: TX=GPIO{pins.tx}, RX=GPIO{pins.rx}, DE={pins.de}, RE={pins.re}, baud={baud}")
            if any(pin in (2, 8, 9) for pin in (pins.tx, pins.rx, pins.de, pins.re)):
                print("GPIO2/8/9 — загрузочные ножки C3; проверьте подтяжки подключённого модуля.")
        mode = args.mode
        if mode is None and interactive and not (args.build_only or args.dry_run or args.yes):
            choice = prompt("Режим: 1 — первичная установка, 2 — обновить с сохранением настроек", 2)
            if choice not in ("1", "2"):
                raise ValueError("Неверный режим установки.")
            mode = {"1": "install", "2": "update"}[choice]
        mode = mode or ("install" if args.build_only else "update")
        print("Режим: " + ("ПЕРВИЧНАЯ УСТАНОВКА — старые настройки будут заменены" if mode == "install" else "обновление с сохранением настроек"))
        if args.dry_run:
            if flavor == "lite":
                import yaml
                print(yaml.safe_dump(cfg, sort_keys=False, allow_unicode=True))
            print("Dry-run: сборка и запись не выполнялись.")
            return 0
        port = None
        if not args.build_only:
            require_modules("serial", "esptool")
            port = choose_port(args.port)
        output = build(flavor, pins, baud, mode)
        expected = parse_partitions((output / "partitions.bin").read_bytes())
        if args.build_only:
            images = flash_plan(flavor, mode, output, expected, expected)
            print("\nСборка готова. USB не использовался:")
            for image in images:
                print(f"  {image.offset:#x}  {image.path}")
            return 0
        with SerialDevice(port) as device:
            if device.chip != chip:
                raise ValueError(f"Выбран {chip}, подключён {device.chip}. Запись отменена.")
            if flavor == "full":
                external = args.external_psram_8mb
                if device.psram_code != 1 and device.psram_code != 2 and not external and interactive and not args.yes:
                    external = input("ROM не видит встроенную PSRAM. На модуле точно есть внешняя octal PSRAM 8 МБ (N8R8/N16R8)? [y/N]: ").strip().lower() in ("y", "yes", "да")
                validate_full_memory(device.psram_code, external)
            current = device.partitions() if mode == "update" else ()
            if flavor == "full" and mode == "update" and current != expected and is_legacy_full(current):
                images = prepare_migration(device, output, current, expected)
                mode = "migrate"
            else:
                images = flash_plan(flavor, mode, output, expected, current)
            print(f"\nПлата: {device.chip}, flash {device.capacity // 1048576} МБ; порт: {port}")
            for image in images:
                print(f"  {image.offset:#010x}  {image.path.name}  ({image.path.stat().st_size} байт)")
            if not args.yes:
                if not interactive:
                    raise ValueError("Для записи без терминала требуется явный --yes.")
                if input("Записать эту прошивку? [y/N]: ").strip().lower() not in ("y", "yes", "да"):
                    print("Запись отменена.")
                    return 0
            flash_device(device, chip, images, expected, mode)
            device.reset_on_close = True
        print("\nПрошивка записана и проверена. Плата перезапущена.")
        if flavor == "lite":
            print("Wi-Fi: Modbus-Bridge-C3-Setup, пароль 12741274; портал http://192.168.4.1/")
            print("В ha-solarman: IP платы, порт 502, транспорт Modbus TCP, адрес инвертора в Slave ID.")
        return 0
    except (ValueError, OSError, EOFError, ImportError, RuntimeError, subprocess.CalledProcessError) as error:
        # OtaError is a RuntimeError subclass and is reported the same way.
        print(f"Ошибка: {error}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("\nОперация прервана пользователем.", file=sys.stderr)
        return 130
