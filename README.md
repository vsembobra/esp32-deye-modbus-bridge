# Deye Modbus Gateway for ESP32

A local gateway between an inverter with Modbus RTU / RS485 and Home Assistant.
The ESP32 connects to the router over Wi-Fi and accepts **Modbus TCP requests
on port 502**. Two firmware builds are available: **ESP32-C3 Lite** and **ESP32-S3 Full**.

```text
Home Assistant / ha-solarman
          │ Modbus TCP :502, local Wi-Fi network
       ESP32
          │ UART → RS485 converter
       Inverter
```

## Which version to choose

| Feature | ESP32-C3 Lite | ESP32-S3 Full |
|---|---|---|
| Board memory | 4 MB flash | 8 MB flash or more + 8 MB octal PSRAM, e.g. N8R8/N16R8 |
| Modbus TCP :502 for HA | Yes | Yes |
| Wi-Fi setup | Captive portal: network and password only | Captive portal and the "System" tab |
| Inverter panel in the browser | — | Readings, energy flows, settings, manual type selection |
| Local automations | — | Expressions, GPIO, relays, writes to the inverter |
| RS485 GPIO selection | TX/RX/DE/RE in the script before the build | TX/RX and shared DE/RE in the web interface |
| Updates | Over USB via the script | Over the network (web interface or `flash.py --ota`) and over USB |

Lite works as a logger for Home Assistant. It has no main web panel,
no local rules, no ESPHome Native API and no firmware upload through the portal.
Full reads the inverter on its own and runs automations;
details are in the [Full guide](GATEWAY.md).

## Quick start

You need Python 3.11, a USB cable that carries data, and an RS485 converter
whose UART is compatible with the ESP32's 3.3 V levels. The first build needs
internet access to download tools and libraries.

From the project root:

```bash
python3 -m venv .venv-flasher
source .venv-flasher/bin/activate
python -m pip install -r requirements-flasher.txt
python flash.py
```

On Windows, activate the environment with `.venv-flasher\Scripts\activate`.
ESPHome is pinned to **2024.12.4**, the version the C3 captive portal was tested with.

The script asks you to choose the controller, the firmware, the GPIOs for Lite, the RS485 baud rate,
the install mode and the USB port. It then builds the firmware, checks the chip and the partition layout,
shows the write addresses and asks for confirmation.

- **install** — first installation on a new board or switching from another firmware.
  For Full it replaces the file system with settings, profiles and the interface.
- **update** — updates our firmware while keeping the settings if the partition layout
  is compatible. Full writes the application; from the old layout (without a second slot)
  the script migrates once to the OTA layout and carries over the settings and rules.

After that, Full is updated over the network: **System → Firmware** in the web interface or
`python flash.py --firmware full --ota <gateway IP>`. If the new firmware fails to
start, the gateway rolls back to the previous one on its own.

All options and modes are described in the [flashing guide](docs/FLASHING.md).

## RS485 and GPIO

| Converter signal | C3 Lite default | S3 Full default |
|---|---|---|
| DI ← TX | GPIO6 | GPIO17 |
| RO → RX | GPIO7 | GPIO18 |
| DE + /RE, shared RSE | GPIO5 | GPIO8 |
| UART baud rate | 9600 baud | 9600 baud |

Connect the GND of the board and the converter; wire the converter's A/B to the inverter's
RS485. The baud rate and Modbus address must match the inverter settings.
Several devices on the same bus must have different addresses.
The ESP32 UART pins connect to the converter's DI/RO, not to A/B.

Example of a first Lite installation with separate DE and /RE:

```bash
python flash.py --chip esp32c3 --firmware lite \
  --tx 6 --rx 7 --de 5 --re 4 --baud 9600 --mode install
```

For a shared DE + /RE use `--de 5 --re same`; for automatic
direction control use `--de none --re none`. Pins can also be chosen in the menu.
The script checks for signal conflicts and GPIOs that are not allowed in the C3 configuration.

## Wi-Fi setup

After the first installation, connect to the board's access point:

| Firmware | Setup network | Password |
|---|---|---|
| C3 Lite | `Modbus-Bridge-C3-Setup` | `12741274` |
| S3 Full | `Deye-Gateway-Setup` | `12741274` |

Open the captive portal or `http://192.168.4.1/`. In Lite, choose your router
and enter its password; in Full, set up Wi-Fi in the "System" tab.
The network is stored on the device. The ESP32's new address can be found in the router's
client list.

The Full web interface is protected by a login. On first start, sign in as
**admin / admin** — the gateway immediately asks you to set your own user name and password (at least
8 characters); until then the other sections are unavailable. The password is changed in
"System → Account"; changing the password ends the sessions in all other browsers.
If you forget the password, hold the **BOOT** button on the running board for 10 seconds;
the login is reset to admin/admin (settings and rules are not lost). Modbus TCP :502
for Home Assistant has no authentication — that is how the protocol itself works.

## Home Assistant / ha-solarman

Add [ha-solarman](https://github.com/davidrapan/ha-solarman) and set:

| Parameter | Value |
|---|---|
| Host / IP | The ESP32's IP on the router network |
| Port | **502** |
| Transport | **Modbus TCP** (`modbus_tcp`) |
| Profile | `Auto` or the profile for your inverter model |
| Modbus Slave ID | The inverter's RS485 address, usually `1` |

Choose **Modbus TCP**: the `TCP` transport uses the Solarman logger wrapper.
Our firmware works as a plain Modbus TCP → RTU bridge.
In Full, the inverter with this Slave ID must be added in the "System" tab;
the TCP server is available on the Wi-Fi address on the router network.

## Three-phase Deye LV/HV

In Full, the inverter type is chosen **once, manually** in the "System" tab:
**Deye — single-phase**, **Deye — 3-phase LV** or **Deye — 3-phase HV**.
One Full gateway serves one inverter; its profile and LV/HV variant
are stored in the settings.

The variant defines the reading scale factors, composite energy counters, and the ranges
and steps of settings. On startup the saved profile is loaded, even if
the inverter is still off. There is no automatic type change on startup, when the connection
is restored, or during operation.

When the menu is opened, the gateway reads type register `0` and shows **Recommended**.
**Use recommendation** copies the recommendation into the form; **Save and reboot**
saves the choice. If there is no response, you can choose the type yourself;
**Check again** repeats the check with the saved RS485 parameters.

Old `Auto` and `deye_p3` settings without an explicit LV/HV require one manual
selection after the update. An old, explicitly selected single-phase profile is kept.
After replacing the inverter, choose the matching type and save the settings. Even before
saving, "System" shows which automation rules will stop working
with the new type (parameter missing, value out of range or not a multiple of the step).
Rules refer to parameters by name, not by register, so settings shared across
Deye lines (for example, grid peak shaving) carry over automatically.

The new interface and scale factors are part of the application: the **update**
mode is enough; LittleFS with settings and automations does not need to be overwritten.
When adding a new inverter, first choose its type in the menu.

The TCP bridge passes raw registers through; when working via HA, the scale factors are chosen by
ha-solarman. Lite contains no profiles of its own. Compatibility depends on
the Modbus map of the specific model. LV/HV has been verified at the level of code,
profiles and the build; Full has not yet been tested with a physical HV inverter.
Choosing `Auto` in the HA integration itself works independently of the manual selection in Full.

## Control by GPIO level

In Full, create an input in **Automation → GPIO inputs**, then a rule with a condition
such as `gpio_4`, the **Keep state** mode and **Inverter parameter** actions
for TRUE and FALSE. The required value is applied after startup, after the
connection is restored and after a write error — there is no need to toggle the input again.
If the GPIO changed while the gateway was off, its current stable
state is applied. To restore the value, define the FALSE actions explicitly.

The **Keep state** mode also works with readings (SOC, power): the rule
maintains the required state and re-checks it every 5 minutes. The
**On change only** mode runs the actions once when the condition changes. To
set up rules, a manually selected profile is enough — the inverter does not
need to be on. Details are in the [Full guide](GATEWAY.md).

## Development and checks

Build without USB and without writing to the board:

```bash
python flash.py --chip esp32c3 --firmware lite --build-only
python flash.py --chip esp32s3 --firmware full --build-only
```

After the first Full build, which installs ArduinoJson, run the tests.
You need a C++17 compiler (`clang++` or the `CXX` variable) and Node.js to check
the JavaScript of the Wi-Fi page.

```bash
python tools/run_host_tests.py
python tools/verify_profiles.py
```

The checks cover the Modbus transport, the RTU engine, expressions and automations,
loading LV/HV profiles, settings encoding, rule recovery,
the flashing script and the captive portal.

Running `npm ci && npm run build` in `web/` updates the built interface
in `firmware/data/www/`. Generating profiles and the built-in LV/HV variants is described
in the [profile format](docs/PROFILE_FORMAT.md).

## Files and documentation

| Path | Purpose |
|---|---|
| `flash.py`, `tools/flash_*.py` | Selecting, building and writing firmware over USB |
| `firmware-lite-c3.yaml` | Minimal C3 firmware |
| `firmware/src/` | Standalone S3 Full |
| `firmware/data/` | Profiles and the built Full interface |
| `web/` | Preact interface sources |
| `components/` | ESPHome Modbus and captive portal components |
| `reference/solarman/` | ha-solarman definitions and reference code |
| `tools/` | Converters, diagnostics and tests |

- [Flashing C3 Lite and S3 Full](docs/FLASHING.md).
- [Full interface and automations](GATEWAY.md).
- [JSON profile format and LV/HV generation](docs/PROFILE_FORMAT.md).
- [Reference for the original ESPHome component](docs/ESPHOME_COMPONENT.md).

The separate example `deye-bridge-c3-rse.yaml` enables the ESPHome API and OTA.
It differs from Lite and requires a local `secrets.yaml` based on
`secrets.example.yaml`. Local passwords, environments, builds and USB backups
are not committed to Git.

License — [LICENSE](LICENSE). Original ESPHome component:
[rosenrot00/esphome_modbus_bridge](https://github.com/rosenrot00/esphome_modbus_bridge).
