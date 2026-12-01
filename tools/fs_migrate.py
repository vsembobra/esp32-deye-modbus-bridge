"""Carry the gateway's settings over a flash layout change.

The OTA layout moves LittleFS to another offset. Before rewriting the
partition table we read the old filesystem over USB, keep the user's files
(Wi-Fi/RS485/inverter settings, rules, relays, GPIO inputs) and build the new
filesystem image from the bundled profiles plus those files. NVS (login,
relay states) keeps its offset and is never touched.
"""
from __future__ import annotations

from pathlib import Path
import shutil

BLOCK = 4096
USER_FILES = ("config.json", "automation.json", "devices.json", "inputs.json",
              "automation.bad.json")


def _device_context(device, offset: int, size: int):
    """A littlefs block device that reads blocks from the board on demand.

    Mounting and opening a few small files touches only metadata and those
    files' blocks, so the USB transfer is tens of kilobytes instead of the
    whole partition (USB-JTAG reads run at ~10 KB/s)."""
    from littlefs.context import UserContext

    class LazyDevice(UserContext):
        def __init__(self):
            self.buffer = bytearray()
            self.in_size = size
            self.cache: dict[int, bytes] = {}

        def block(self, number: int) -> bytes:
            if number not in self.cache:
                self.cache[number] = bytes(device.read(offset + number * BLOCK, BLOCK))
            return self.cache[number]

        def read(self, cfg, block, off, length):
            return bytearray(self.block(block)[off:off + length])

        def prog(self, cfg, block, off, data):
            raise OSError("read-only access to the old filesystem")

        def erase(self, cfg, block):
            raise OSError("read-only access to the old filesystem")

        def sync(self, cfg):
            return 0

    return LazyDevice()


def read_user_files(device, offset: int, size: int, log=print) -> tuple[dict[str, bytes], int]:
    """Preserved files straight from the board; returns (files, blocks read)."""
    from littlefs import LittleFS
    context = _device_context(device, offset, size)
    fs = LittleFS(context=context, block_size=BLOCK, block_count=size // BLOCK, mount=False)
    fs.mount()
    files = {}
    for name in USER_FILES:
        try:
            with fs.open(name, "rb") as handle:
                files[name] = handle.read()
        except FileNotFoundError:
            continue
    log(f"Прочитано блоков старой файловой системы: {len(context.cache)}.")
    return files, len(context.cache)


def extract_user_files(image: bytes) -> dict[str, bytes]:
    from littlefs import LittleFS
    fs = LittleFS(block_size=BLOCK, block_count=len(image) // BLOCK, mount=False)
    fs.context.buffer = bytearray(image)
    fs.mount()
    files = {}
    for name in USER_FILES:
        try:
            with fs.open(name, "rb") as handle:
                files[name] = handle.read()
        except FileNotFoundError:
            continue
    return files


def prepare_data_dir(source: Path, target: Path, files: dict[str, bytes]) -> Path:
    """Bundled data (profiles, UI) plus the preserved user files."""
    if target.exists():
        shutil.rmtree(target)
    shutil.copytree(source, target)
    for name, content in files.items():
        (target / name).write_bytes(content)
    return target
