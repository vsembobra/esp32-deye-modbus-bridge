# Choosing and flashing the firmware

Run from the project root:

```bash
python3 flash.py
```

The script asks you to choose the controller and firmware, the RS485 pins for Lite,
the bus baud rate, the install mode and the USB port. After the build it detects
the actual chip, shows the write addresses and asks for confirmation.

| Controller | Firmware | Features |
|---|---|---|
| ESP32-C3, 4 MB flash | Lite | Modbus TCP :502 and a captive portal for Wi-Fi |
| ESP32-S3, 8 MB flash or more and 8 MB octal PSRAM | Full | The current web interface, automations and Modbus TCP |

In Full, the type and LV/HV are chosen manually in the "System" tab and saved.
When the menu is opened, a recommendation appears; it does not change the selection by itself.
After an update, old `Auto` and `deye_p3` without an explicit LV/HV will require one
manual selection. The new UI and scale factors are built into the application: the
**update** mode is enough, and the file system with the settings is not overwritten.

The script rejects an incompatible pair, such as C3 + Full, before writing.
macOS, Linux and Windows with Python 3.11 are supported.
For the S3, the embedded PSRAM information is checked. If the module uses external
PSRAM, confirm that it really has 8 MB of octal PSRAM based on the N8R8/N16R8 model.
In a non-interactive run, use `--external-psram-8mb` for this. The ROM cannot
verify the presence of external memory; the confirmation is based on the board model.

## Dependencies — once

```bash
python3 -m venv .venv-flasher
source .venv-flasher/bin/activate
python -m pip install -r requirements-flasher.txt
python flash.py
```

On Windows, use `.venv-flasher\Scripts\activate` instead of `source`.
The build needs internet access to download tools and libraries; tools
and library sources that were already downloaded are used from the cache.
ESPHome is pinned to 2024.12.4: the local patched captive portal is compatible
with it. The script does not modify `secrets.yaml` or the original C3 configuration.

## Lite on ESP32-C3

Lite has no inverter control panel, local rules, JSON profiles
or ESPHome Native API. Requests are sent by `ha-solarman` over plain
Modbus TCP; the C3 converts them to Modbus RTU and returns the inverter's response.
The Lite portal contains only the Wi-Fi form; firmware upload through the portal
is disabled. Updates are done with this script over USB.

Default parameters:

| Purpose | GPIO |
|---|---|
| TX → converter DI | 6 |
| RX ← converter RO | 7 |
| DE and /RE, shared RSE | 5 |

Pins can be chosen in the menu or with arguments. For a shared DE+/RE, leave `same`
when asked about /RE. For separate pins, set a different GPIO for /RE.
If the converter switches direction automatically, specify
`none` for DE and leave `same` for /RE; no direction GPIO is used then.

The script forbids TX/RX/direction conflicts, the flash memory GPIO11–17 and the USB GPIO18/19.
For the strapping GPIO2/8/9 it shows a reminder about pull-ups/pull-downs; check
the selected GPIOs against your board's markings. The C3 connects to the inverter through
an RS485 converter with UART levels suitable for the ESP, not directly to A/B.

Example with preset parameters:

```bash
python flash.py --chip esp32c3 --firmware lite --tx 6 --rx 7 --de 5 --mode install
```

After flashing:

1. Connect to the Wi-Fi network **Modbus-Bridge-C3-Setup**, password **12741274**.
2. Open the page that appears, or `http://192.168.4.1/`.
3. Choose your router and enter its password. The board saves the network and connects to it.
4. In `ha-solarman`, set the board's IP, port **502**, transport **Modbus TCP**,
   the inverter profile and its **Slave ID** (usually 1).

If the network is unavailable, the portal appears again after the fallback Wi-Fi timeout.
The router password is entered on the device and does not end up in the build YAML.
The generated config and images are stored in a separate folder for each run,
`artifacts/flasher/lite-…/`. A parallel run with different GPIOs does not replace
firmware that has already been built. The path is printed after the build.

## Installation and update

**Initial installation (`--mode install`)** writes the bootloader, the partition
table and the application. For Full, LittleFS with the web interface
and profiles is written as well. This mode replaces the device's previous layout/settings;
use it for a new board or when switching from another firmware.

**Update (`--mode update`)** requires the existing partition layout to match.
Full writes the application to the `app0` slot and resets the OTA marker so that
exactly that slot boots (even if the gateway was previously updated over the network into `app1`).
Lite first writes and verifies
the application, then switches the boot OTA marker in a separate operation,
keeping Wi-Fi, NVS and the other partitions. The checksums of
protected partitions are compared before and after writing, before the board restarts.
If the layout does not match, the script suggests using the initial installation.

The script does not perform a full flash erase. After the write is successfully verified,
the board restarts. On a write error it stays in the bootloader so you can retry;
if cancelled before writing, the previous application starts.

### Migrating Full to the OTA layout

The old Full layout had a single application slot. The new one: two 2.5 MB slots
(`app0`/`app1`), an OTA marker and a 2.9 MB LittleFS; NVS (login, relay states)
stays in its old location. If `--mode update` sees the old layout, the script
performs the migration itself: it reads only the settings files from the old LittleFS
(`config.json`, `automation.json`, `devices.json`, `inputs.json`) — that is
tens of kilobytes, not the whole partition — saves a copy of them to
`artifacts/flasher/<build>/settings-backup/`, builds a new LittleFS
with the profiles and these files, and writes the partition table, the application,
the OTA marker and the file system. The bootloader and NVS are not written; their
checksums are verified. The copy contains the Wi-Fi password; keep it to yourself.

### Network update (OTA)

After the migration, Full firmware can be updated without USB:

- in the web interface: **System → Firmware**, the `firmware.bin` file of an
  ESP32-S3 Full build (`python flash.py --chip esp32s3 --firmware full --build-only`);
- from a computer: `python flash.py --firmware full --ota 192.168.5.133`
  (builds the firmware, asks for the web interface password — or takes it from
  the `DG_PASSWORD` variable — uploads it and waits for the reboot).

The new image is written to the inactive slot; the running firmware is not touched until
the image is fully verified. Only an ESP32-S3 image with this project's marker is accepted.
After the reboot, the new firmware stays "on probation" for 60 seconds: if it
crashes or hangs (watchdog), the bootloader restores the previous version on its own.
The previous firmware remains in the second slot, and the **Start the previous
firmware** button starts it again. Settings and rules are kept during the update.
Lite is not updated over the network.

## Build and check without a board

```bash
# Show the configuration; do not build and do not access USB
python flash.py --chip esp32c3 --firmware lite --tx 6 --rx 7 --de 5 --dry-run

# Build Lite; no writing
python flash.py --chip esp32c3 --firmware lite --build-only

# Build Full together with the LittleFS image; no writing
python flash.py --chip esp32s3 --firmware full --build-only

# Test the script
python -m unittest discover -s tools/tests -v
```

For a fully specified run without questions, pass the parameters, `--port`
and `--yes`. For example:

```bash
python flash.py --chip esp32c3 --firmware lite --tx 6 --rx 7 --de 5 \
  --re same --baud 9600 --mode install --port /dev/cu.usbmodem2101 --yes
```

On Windows the port usually looks like `COM3`. If the board does not enter the bootloader
automatically, hold BOOT while connecting USB and run the script again.
