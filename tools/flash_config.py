"""Configuration generation for the C3 Lite / S3 Full flasher."""
from dataclasses import dataclass
from pathlib import Path
import math
import re

TARGETS = {"esp32c3": "lite", "esp32s3": "full"}
BAUD_RATES = (1200, 2400, 4800, 9600, 19200, 38400, 57600, 115200)


@dataclass(frozen=True)
class LitePins:
    tx: int = 6
    rx: int = 7
    de: int | None = 5
    re: int | None = 5


def parse_pin(value: str, optional: bool = False) -> int | None:
    text = value.strip().lower()
    if optional and text in ("none", "auto", "-", "нет"):
        return None
    if text.startswith("gpio"):
        text = text[4:]
    if not re.fullmatch(r"\d+", text):
        raise ValueError("Введите номер GPIO, например 6 или GPIO6.")
    return int(text)


def validate_target(chip: str, flavor: str) -> None:
    if TARGETS.get(chip) != flavor:
        raise ValueError("Поддерживаются ESP32-C3 / Lite и ESP32-S3 / Full. Full требует S3 с PSRAM.")


def validate_pins(pins: LitePins) -> None:
    used = [p for p in (pins.tx, pins.rx, pins.de, pins.re) if p is not None]
    if any(type(p) is not int or not 0 <= p <= 21 for p in used):
        raise ValueError("ESP32-C3: допустимые номера GPIO — 0–21.")
    if any(11 <= p <= 17 for p in used):
        raise ValueError("GPIO11–17 зарезервированы для flash/питания памяти ESP32-C3.")
    if any(p in (18, 19) for p in used):
        raise ValueError("GPIO18/19 оставлены для USB; выберите другие ножки RS485.")
    if pins.tx == pins.rx or pins.tx in (pins.de, pins.re) or pins.rx in (pins.de, pins.re):
        raise ValueError("TX, RX и управление направлением должны использовать разные GPIO.")
    if pins.de is None and pins.re is not None:
        raise ValueError("Для автонаправления DE и RE должны быть отключены вместе.")


def lite_config(root: Path, build: Path, pins: LitePins, baud: int) -> dict:
    import yaml
    validate_pins(pins)
    if baud not in BAUD_RATES:
        raise ValueError("Неподдерживаемая скорость RS485: " + str(baud))
    cfg = yaml.safe_load((root / "firmware-lite-c3.yaml").read_text())
    cfg["esphome"]["build_path"] = str(build.resolve())
    cfg["external_components"][0]["source"]["path"] = str((root / "components").resolve())
    cfg["uart"].update(tx_pin=f"GPIO{pins.tx}", rx_pin=f"GPIO{pins.rx}", baud_rate=baud)
    for key, pin in (("de_pin", pins.de), ("re_pin", pins.re)):
        cfg["modbus_bridge"].pop(key, None)
        if pin is not None:
            cfg["modbus_bridge"][key] = f"GPIO{pin}"
    cfg["modbus_bridge"]["rtu_response_timeout"] = max(1000, math.ceil(2560000 / baud) + 500)
    return cfg
