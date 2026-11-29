# Interactive C3 Lite / S3 Full flasher

The user requests a single script which selects the controller and firmware,
asks for RS485 GPIOs for Lite, builds and flashes the connected device.
Lite targets ESP32-C3 and provides standard Modbus TCP :502 plus a captive
portal for router Wi-Fi credentials. Full is the existing ESP32-S3 gateway.

Use the existing ESPHome 2024.12.4 Arduino components for C3 Lite. Generate a
configuration without router credentials, native API, application web_server,
local register profiles or automation. Keep the existing captive-portal fixes.
The Lite portal must omit the existing portal's OTA upload handler and form.
Default pins are TX6/RX7/shared DE+RE5; support separate RE and auto-direction.
Validate GPIOs, collisions, USB/flash pins, baud and incompatible chip/flavor.

Provide `python3 flash.py`, CLI options, build-only and dry-run. Interactive
selection covers target, GPIOs, USB port and initial installation versus update.
The script checks the actual connected chip and flash capacity, presents a
concrete write plan and asks for confirmation before writing. No hardware is
flashed as part of developing this script.

Build Full with PlatformIO; use the checked-in UI assets, and build LittleFS
only for initial installation. Update must check the existing partition table
and preserve NVS/LittleFS. Lite update preserves preferences and resets only
the OTA selection to boot the new application in app0. First installation
writes the factory image (Lite) or bootloader/table/app/LittleFS (Full), with
an explicit notice of configuration reset. No chip-wide erase command.

Use esptool 4.7.0, supplied by the pinned ESPHome dependency, for detection,
flash MD5 verification and reboot. When passing an existing running stub to
esptool.main, use --no-stub and --after no_reset_stub. Compare protected data
partition hashes before and after an update, before restarting the device.
Stage and verify a Lite app before committing its boot selector. Use a unique
build/config directory per invocation. Probe embedded S3 PSRAM and require an
explicit board declaration for externally attached octal 8 MB PSRAM.

Test generated configurations, invalid input, real CLI dry-runs, partition
compatibility and write boundaries, wrong-device refusal and update integrity.
Compile the C3 Lite firmware and verify existing host tests and Full build.
