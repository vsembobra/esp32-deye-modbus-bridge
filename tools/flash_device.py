"""Partition-aware image planning and an esptool adapter; no import-time I/O."""
from dataclasses import dataclass
from pathlib import Path
import hashlib
import struct


@dataclass(frozen=True)
class Partition:
    label: str
    kind: int
    subtype: int
    offset: int
    size: int


@dataclass(frozen=True)
class Image:
    offset: int
    path: Path


def parse_partitions(data: bytes) -> tuple[Partition, ...]:
    entries = []
    for pos in range(0, len(data) - 31, 32):
        record = data[pos:pos + 32]
        magic = struct.unpack_from("<H", record)[0]
        if magic == 0xEBEB:
            if not entries or record[2:16] != b"\xff" * 14 or record[16:] != hashlib.md5(data[:pos]).digest():
                raise ValueError("Partition table checksum mismatch.")
            if any(b != 0xFF for b in data[pos + 32:]):
                raise ValueError("Invalid end of the partition table.")
            return tuple(entries)
        if magic == 0xFFFF and not entries and all(b == 0xFF for b in data[pos:]):
            return ()
        if magic != 0x50AA:
            raise ValueError("Invalid partition table entry.")
        _, kind, subtype, offset, size, label, flags = struct.unpack("<HBBII16sI", record)
        if flags:
            raise ValueError("Encrypted partitions are not supported by this script.")
        entries.append(Partition(label.split(b"\0", 1)[0].decode("ascii"), kind, subtype, offset, size))
    raise ValueError("The partition table does not end with a checksum.")


# Full layouts. The legacy one had a single factory app; the OTA layout has two
# app slots and moves LittleFS. NVS stays at 0x9000/0x6000 in both.
LEGACY_FULL = (Partition("nvs", 1, 2, 0x9000, 0x6000),
               Partition("phy_init", 1, 1, 0xF000, 0x1000),
               Partition("factory", 0, 0, 0x10000, 0x280000),
               Partition("spiffs", 1, 0x82, 0x290000, 0x570000))


def is_legacy_full(partitions: tuple[Partition, ...]) -> bool:
    return tuple(partitions) == LEGACY_FULL


def blank_otadata(build: Path, partitions: tuple[Partition, ...]) -> Image | None:
    """An erased OTA selector makes the bootloader start app slot 0."""
    otadata = next((p for p in partitions if p.kind == 1 and p.subtype == 0), None)
    if not otadata:
        return None
    path = build / "flasher-otadata-blank.bin"
    path.write_bytes(b"\xff" * otadata.size)
    return Image(otadata.offset, path)


def migrate_plan(build: Path, expected: tuple[Partition, ...]) -> list[Image]:
    """Legacy Full -> OTA layout: new table, app, OTA selector and a
    filesystem image that already contains the preserved settings. The
    bootloader and NVS are not written."""
    app = next((p for p in expected if p.kind == 0 and p.offset == 0x10000), None)
    fs = next((p for p in expected if p.label == "spiffs"), None)
    selector = blank_otadata(build, expected)
    if not app or not fs or not selector:
        raise ValueError("The new layout has no OTA partitions.")
    if not 0 < (build / "firmware.bin").stat().st_size <= app.size:
        raise ValueError("The application does not fit into the firmware partition.")
    return [Image(0x8000, build / "partitions.bin"), Image(app.offset, build / "firmware.bin"),
            selector, Image(fs.offset, build / "littlefs.bin")]


def validate_full_memory(psram_code: int | None, external_8mb: bool) -> None:
    if psram_code == 2:
        raise ValueError("Embedded 2 MB PSRAM detected; Full needs 8 MB octal PSRAM.")
    if psram_code != 1 and not external_8mb:
        raise ValueError("The ROM does not report 8 MB PSRAM. Check the module model and pass --external-psram-8mb for external 8 MB octal PSRAM.")


def flash_plan(flavor: str, mode: str, build: Path, expected: tuple[Partition, ...],
               current: tuple[Partition, ...]) -> list[Image]:
    if mode not in ("install", "update"):
        raise ValueError("Unknown installation mode.")
    if mode == "update" and current != expected:
        raise ValueError("The board has a different flash layout. Choose install; it replaces the old settings.")
    app = next((p for p in expected if p.kind == 0 and p.offset == 0x10000), None)
    if not app or not 0 < (build / "firmware.bin").stat().st_size <= app.size:
        raise ValueError("The application does not fit into the firmware partition.")
    if flavor == "lite":
        factory = build / "firmware.factory.bin"
        if mode == "install":
            return [Image(0, factory)]
        # Reset OTA selection to app0 without touching ESPHome's NVS preferences.
        boot = factory.read_bytes()[0xE000:0x10000]
        if len(boot) != 0x2000 or not any(b != 0xFF for b in boot):
            raise ValueError("The factory image has no OTA boot selector.")
        boot_path = build / "flasher-otadata.bin"
        boot_path.write_bytes(boot)
        return [Image(0xE000, boot_path), Image(app.offset, build / "firmware.bin")]
    if flavor != "full":
        raise ValueError("Unknown firmware flavor.")
    # A USB update/install must start slot 0 even if a network update had
    # selected slot 1, so the OTA selector is reset after the app is written.
    selector = blank_otadata(build, expected)
    if mode == "update":
        return [Image(app.offset, build / "firmware.bin")] + ([selector] if selector else [])
    fs = next(p for p in expected if p.label == "spiffs")
    images = [Image(0, build / "bootloader.bin"), Image(0x8000, build / "partitions.bin"),
              Image(app.offset, build / "firmware.bin")]
    return images + ([selector] if selector else []) + [Image(fs.offset, build / "littlefs.bin")]


def flash_device(device, chip: str, images: list[Image], partitions: tuple[Partition, ...], mode: str):
    if mode not in ("install", "update", "migrate"):
        raise ValueError("Unknown installation mode.")
    if device.chip != chip:
        raise ValueError(f"Selected {chip}, but {device.chip} is connected. Nothing was written.")
    if not images:
        raise ValueError("No images to write.")
    minimum = max(p.offset + p.size for p in partitions)
    if device.capacity < minimum:
        raise ValueError("The connected board does not have enough flash for this firmware.")
    end = 0
    for image in sorted(images, key=lambda i: i.offset):
        size = image.path.stat().st_size
        if size == 0 or image.offset < end or image.offset + size > device.capacity:
            raise ValueError("Invalid image size or overlapping images.")
        end = image.offset + size
    protected = [p for p in partitions if p.kind == 1 and p.subtype != 0]
    if mode == "migrate":
        # The layout change rewrites the filesystem (with preserved files);
        # NVS and PHY data must stay byte-identical, the bootloader untouched.
        protected = [p for p in partitions if p.kind == 1 and p.subtype in (1, 2)]
        if any(image.offset < 0x8000 for image in images):
            raise ValueError("The settings migration never writes the bootloader.")
    elif mode != "update":
        protected = []
    if mode == "update":
        allowed = [p for p in partitions if p.kind == 0 or (p.kind == 1 and p.subtype == 0)]
        for image in images:
            if image.offset % 4096 or not any(
                p.offset <= image.offset and image.offset + image.path.stat().st_size <= p.offset + p.size
                for p in allowed
            ):
                raise ValueError("An update may only write the application and the OTA selector.")
    # Enforce preservation independently of the coordinator's generated plan.
    for part in protected:
        for image in images:
            if image.offset < part.offset + part.size and image.offset + image.path.stat().st_size > part.offset:
                raise ValueError(f"The update overlaps partition {part.label}.")
    before = {p: device.digest(p.offset, p.size) for p in protected}
    selectors = [i for i in images if any(p.kind == 1 and p.subtype == 0 and p.offset == i.offset for p in partitions)]
    application_images = [i for i in images if i not in selectors]
    if mode == "update" and selectors:
        # esptool sorts addresses within each call. Verify the application in
        # a separate operation before committing the boot selection.
        device.write(application_images)
        device.write(selectors)
    else:
        device.write(images)
    for p, digest in before.items():
        if device.digest(p.offset, p.size) != digest:
            raise RuntimeError(f"Protected partition {p.label} changed during the write; the board was left in the bootloader.")


class SerialDevice:
    """One connection for probe, confirmation, writing and checksum verification."""
    def __init__(self, port: str):
        self.port = port
        self.esp = None
        self.reset_on_close = True

    def __enter__(self):
        import esptool
        rom = esptool.detect_chip(port=self.port)
        self.esp = rom
        try:
            self.chip = rom.CHIP_NAME.lower().replace("-", "")
            self.esp = rom.run_stub()
            size = esptool.detect_flash_size(self.esp)
            if size is None:
                raise ValueError("Could not detect a supported flash size.")
            self.capacity = esptool.flash_size_bytes(size)
            self.psram_code = self.esp.get_psram_cap() if self.chip == "esp32s3" else None
            return self
        except BaseException:
            try:
                self.__exit__(None, None, None)
            except Exception:
                pass
            raise

    def partitions(self):
        return parse_partitions(self.esp.read_flash(0x8000, 0x1000))

    def digest(self, offset, size):
        return self.esp.flash_md5sum(offset, size).lower()

    def read(self, offset, size):
        return self.esp.read_flash(offset, size)

    def write(self, images):
        import esptool
        args = ["--chip", self.chip, "--port", self.port, "--baud", "460800",
                "--no-stub", "--after", "no_reset_stub", "write_flash", "--compress",
                "--flash_mode", "keep", "--flash_freq", "keep", "--flash_size", "keep"]
        for image in images:
            args.extend([hex(image.offset), str(image.path)])
        self.reset_on_close = False  # Leave recoverable download mode on a failed write.
        esptool.main(args, esp=self.esp)
        for image in images:
            actual = self.digest(image.offset, image.path.stat().st_size)
            if actual != hashlib.md5(image.path.read_bytes()).hexdigest():
                raise RuntimeError(f"Verification of the written image {image.path.name} failed.")

    def __exit__(self, exc_type, exc, traceback):
        if self.esp:
            try:
                if self.reset_on_close:
                    self.esp.hard_reset()
            finally:
                self.esp._port.close()
