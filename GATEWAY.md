# Deye Gateway (ESP32-S3)

A standalone inverter gateway: it reads Deye inverters over RS485/Modbus RTU,
shows live data in a web interface (Preact + WebSocket), lets you
change inverter settings (Time-of-Use, SOC programs, operating modes) and
runs local automations, including control of smart relays. Home Assistant
can access the inverters through the built-in Modbus TCP bridge on port 502.

## Structure

```
firmware/          ESP32-S3 firmware (PlatformIO, Arduino)
  src/
    main.cpp         initialization, FreeRTOS tasks, Wi-Fi (STA with reconnect + AP)
    StateLock.h      shared state mutex (rules, relays, inputs, values)
    Jobs.*           background task for slow operations from the UI
    Auth*.cpp        web interface login: PBKDF2 password and sessions in NVS
    Ota*.cpp         network updates: image check, slots, rollback
    FsUtil.h         atomic JSON write (tmp + rename)
    Settings.*       /config.json — Wi-Fi, RS485, inverter list, TZ
    Profile.*        loading of the JSON register profile (/profiles/*.json)
    Codec.*          decoding/encoding per solarman rules 1–9
    ModbusEngine.*   bus polling (FC03 batching), writes (FC16) with read-back
    ModbusTcpProtocol.*  MBAP/RTU, CRC, request and response validation
    ModbusTcpServer.*    TCP :502, two clients, separate FreeRTOS task
    Devices.*        relays: Tasmota (HTTP), Shelly (HTTP), local GPIO output
    GpioInputs.*     3.3 V inputs with debounce (/inputs.json)
    Expression.*     safe condition parser, TRUE/FALSE/UNKNOWN
    Automation.*     rules (/automation.json): state and event modes
    StateReconciler.h   "keep state" mode: retries, reconnect
    RuleStateMachine.*  "on change" mode: hold/release/cooldown
    GpioPins.*       shared check of safe ESP32-S3 GPIOs
    WebApi.*         REST + WebSocket, compressed UI from the application image
  data/
    profiles/        deye_hybrid.json, deye_p3.json (from the converter)
    www/             built Preact UI (from web/)
web/               Preact application (vite build -> firmware/data/www)
tools/yaml2profile.py   solarman YAML -> JSON profile converter
docs/PROFILE_FORMAT.md  profile format
```

## Build and flashing

Interactive selection of **ESP32-C3 Lite / ESP32-S3 Full** and writing over USB:
`python3 flash.py`. Installing dependencies and choosing the update mode are described
in the [guide](docs/FLASHING.md).

```bash
# 1) register profiles (when adding new YAML files)
python3 tools/yaml2profile.py reference/solarman/deye_hybrid.yaml reference/solarman/deye_p3.yaml --variants-header firmware/src/ProfileVariants.generated.h

# 2) web interface
cd web && npm install && npm run build && cd ..

# 3) firmware + file system
cd firmware
pio run -t upload
pio run -t uploadfs
```

`uploadfs` overwrites the whole LittleFS: before running it, back up the settings,
relays, GPIO inputs and automation rules.

8 MB layout: two 2.5 MB application slots for network updates (OTA),
2.9 MB LittleFS; updates via **System → Firmware** or `flash.py --ota`,
with automatic rollback if the new firmware does not run for 60 seconds.

Board: ESP32-S3 **N8R8** (8 MB flash + 8 MB octal PSRAM). RS485 defaults:
TX=GPIO17, RX=GPIO18, DE/RE=GPIO8, 9600 baud (changed in UI → System).

## First start

If Wi-Fi is not configured, the gateway starts the `Deye-Gateway-Setup` access point
(password `12741274`) with a captive portal — open http://192.168.4.1 and set
the network in the "System" tab. If the router is unavailable at startup (for example, after
a power outage it boots more slowly than the ESP32), after 10 s the gateway opens the same
access point, but keeps trying to connect to the router and closes the access point
after a minute of stable connection if nobody is connected to it. If the connection is lost
during operation, the access point opens after 2 minutes. The inverter profile
(`deye_hybrid` / `deye_p3`) and its Modbus address are chosen there as well. One gateway serves exactly one
inverter: a second inverter needs a second gateway. From old settings with
several inverters, the first one is used.

All of `/api/*` and the WebSocket require a login (except `/api/login` and `/api/session`).
The first login is admin/admin; after it, only the password change is available. The password
is stored in NVS as PBKDF2-HMAC-SHA256 with a random salt; a session is a random
token in the `dg_session` cookie (HttpOnly, SameSite=Strict), and NVS holds only
SHA-256 hashes of the tokens (up to 8 sessions), so a login survives a reboot. Five
wrong passwords in a row lock the login for 30 seconds. Holding BOOT (GPIO0)
for 10 seconds on the running board resets the login to admin/admin.

In the "System" tab, choose the type **manually**: `Deye — single-phase`,
`Deye — 3-phase LV` or `Deye — 3-phase HV`. The saved `profile` and `variant`
are loaded on every start without probing the type and without waiting for an RS485 response.
The HV variant changes the scale factors, composite counters and setting limits/steps.

When the menu is opened, one check of type register `0` is made for each
saved address. The **Recommended** result is a hint. The
**Use recommendation** button changes only the form; **Save and reboot** saves it.
**Check again** repeats the check of the selected address with the current
RS485 settings. There may be no response — manual selection remains available. Checks on
startup/connection restore and automatic profile switching are disabled.

Old `Auto` and `deye_p3` without an LV/HV variant require one manual selection.
An explicit old single-phase profile is kept. Until a profile is selected, local
readings and writes are unavailable, but Wi-Fi and Modbus TCP can be configured.

A **Full / update** is enough: the new UI and the HV corrections are built into
the application, and LittleFS settings/profiles/rules are kept. After replacing
the inverter, change the type manually and save. TCP passes raw registers through;
their scale factors in Home Assistant are chosen by ha-solarman independently of Full.

## UI tabs

- **Dashboard** — animated energy-flow diagram (PV/grid/battery/home) +
  key figures, updated over WebSocket.
- **Inverter** — all profile parameters by group, live.
- **Settings** — writable parameters only. A group is read manually with the Read
  button, after which editing becomes available; Save sends only the changed
  values. Every write is validated by the firmware (range, allowed options)
  and confirmed by reading the register back.
- **Automation** — relays (Tasmota/Shelly/GPIO output), 3.3 V GPIO inputs
  with 80 ms debounce, and expressions with autocomplete/live preview. Supported:
  `!`, `&&`, `||`, `==`, `!=`, `<`, `<=`, `>`, `>=`, parentheses, strings, arithmetic
  `+ - * /` and the functions `abs(x)`, `min(a, b)`, `max(a, b)`. Separate action lists
  are defined for the TRUE/FALSE states: relays or writes to the inverter.
  Example: `pv_power - load_power > 1500 && soc > 60`.

  Expressions can use profile keys (sensors and settings), GPIO input ids,
  common names that are the same for any Deye (`soc`, `pv_power`, `load_power`,
  `grid_power`, `battery_power`, `generator_power` — taken from the profile's
  flow map), and time: `hour` (0–23), `minute`, `weekday` (1 = Monday …
  7 = Sunday). Rules that use common names carry over between inverter types
  unchanged.

  The editor suggests all parameters with their groups and current values (settings
  and service parameters — as you type), polls the groups of the parameters mentioned while
  it is open, can edit and copy rules, and offers templates:
  water heater from PV surplus, load shedding at low SOC, night charging
  from the grid, daytime peak shaving. The **Check actions** button checks a rule without
  saving it and shows what each action will write (register, raw value,
  current value). Writing a value that is not a multiple of the register step (for example,
  5005 W with a 10 W step on HV) is rejected rather than silently rounded.

  A GPIO relay output after a reboot or power loss is either off
  (`boot: off`, the default) or returns to its last set state
  (`boot: last`, stored in NVS). Tasmota/Shelly network relays keep their own
  power-on behavior; the gateway only polls their state in the background.

  A rule that no longer passes validation (relay removed, profile changed)
  is not deleted: it is stored as is, is not executed, is shown in the UI
  with an error and is re-checked every 10 seconds. The settings, relay, input
  and rule files are written atomically, so a power failure during a save
  does not corrupt them.

  Every expression rule has a mode (`mode`):

  - **Keep state** (`state`, the default for new rules). While the condition is
    confirmed TRUE, the TRUE actions describe the required state; while it is
    FALSE, the FALSE actions do. The required branch is applied when the confirmed
    state changes, on the first known state after startup or after the rule is
    enabled, after the connection to the inverter is restored, after an error (retries
    after 5 s, 15 s, 1 min, then every 5 min) and every 5 minutes as a re-check
    in case the parameter was changed manually, from HA or from the app. Actions are idempotent:
    a write to the inverter is skipped if the register already holds the required value, and a relay
    receives the same ON/OFF command. Branches that write to the inverter wait for a connection to it
    (phase `WAITING_FOR_INVERTER`); branches with relays only do not depend on the inverter.
  - **On change only** (`event`). Actions run once when the confirmed
    state changes; the first state after startup is only
    remembered, and a failed action is not retried. Old `when/then` rules
    work the same way.

  Old rules without `mode` whose condition uses only GPIO and that write
  to the inverter are loaded as `state` (this used to be called level-based
  control); all others are loaded as `event`.

  `hold_s` requires a continuous TRUE before the state counts,
  `release_s` a continuous FALSE, and `cooldown_s` sets the minimum pause between
  action runs (each parameter: 0–86400 seconds). A short or cancelled
  transition triggers nothing.

  A time window is part of the condition: outside the window the rule is FALSE; without a clock, UNKNOWN.
  Time comes from NTP and, without internet, from the inverter clock
  (`date_time_datetime`, polled in the background once a minute); the source is shown
  on the automations tab. UNKNOWN (no fresh data) never triggers actions
  and keeps the last applied state. A reading older than three polling intervals
  (at least 30 s) is treated as UNKNOWN, even if the inverter connection is up.

  When rules are saved, the gateway warns if one parameter or one relay
  is controlled by several enabled rules. The phase, the remaining time
  and the number of failed attempts are visible in the UI and sent over WebSocket.
- **System** — Wi-Fi, RS485, time zone, the inverter and its profile.

## Checks

```bash
# Host tests and flasher tests (C++ compiler and requirements-flasher.txt)
python3 tools/run_host_tests.py

# Check of the production UI in headless Chrome, including mobile 390 px (Node.js 22+)
node tools/ui_browser_check.mjs

# Compare the generated profiles with the source YAML
python3 tools/verify_profiles.py
```

On Node.js 21, add the `--experimental-websocket` flag for the browser check.

## Home Assistant / ha-solarman

After flashing the gateway, connect it to your home Wi-Fi and add the
[davidrapan/ha-solarman](https://github.com/davidrapan/ha-solarman) integration to Home
Assistant. Connection parameters:

| Field | Value |
|---|---|
| Hostname or IP address | The gateway's IP on the home network |
| Port | `502` (ha-solarman may default to `8899`) |
| Transport protocol | **Modbus TCP** |
| Profile | The profile for your inverter model or `Auto` |
| Additional options → Modbus Slave ID | The inverter address from "System", usually `1` |

Be sure to choose `Modbus TCP`: the `TCP` option in ha-solarman uses the
Solarman logger wrapper, which this gateway does not emulate. The field names
follow the [ha-solarman settings](https://github.com/davidrapan/ha-solarman/blob/main/custom_components/solarman/translations/en.json).

The bridge runs automatically on the gateway's Wi-Fi address on the home network, port 502;
it is not available on the initial setup access point. Requests are passed directly
to the inverter: there is no need to keep web interface tabs open for HA data to update.
The profile in HA is chosen independently of the gateway's local profile. For several
inverters, use one IP/port and the corresponding Modbus Slave ID of each
inverter; all addresses must be present in the gateway's "System" tab.

Supported: reading holding/input registers (FC03/FC04, up to 125 registers),
writing a single register (FC06) and multiple registers (FC16, up to 123). Writes via Modbus
TCP are passed as raw register values; the range rules of the local
web interface do not apply to them. UI polling, automations and HA share
a common access queue for the RS485 bus. Two TCP clients are supported at the same time.
For an unavailable address the bridge returns exception `0x0A`, for a busy bus
`0x06`, and when there is no valid RTU response `0x0B`; exceptions from the
inverter itself are passed to the client.

Waiting for the first byte of an RTU response is limited to 800 ms; once reception starts, the gateway
takes the RS485 baud rate into account so that long responses can arrive even at 2400 baud.

When updating an already configured gateway, it is enough to upload the new firmware
(`cd firmware && pio run -t upload`). This feature does not require running
`uploadfs` again, which replaces the file system with the saved settings.

## Limitations of the current version

- Historical conditions ("SOC has not reached 100 % in 2 weeks") are not
  implemented — they need persistent time-series storage.
- Writes are supported for the number/select/switch/time/datetime platforms;
  multi-register select and signed number are currently rejected with an error.
- MQTT export is not implemented yet; Home Assistant connects via Modbus TCP.

## API (summary)

```
GET  /api/state | /api/profiles | /api/config | /api/items?inv=N
POST /api/config        (saves and reboots the gateway)
POST /api/profile-recommendation {addr} — one hint, does not save the choice
POST /api/write  {inv,key,value}
GET/POST /api/devices ; POST /api/device {id,on}
GET/POST /api/inputs {inputs:[...]}
POST /api/expression {inv,expression} — preview from cache, no Modbus request
GET/POST /api/automation {rules:[...]}
WS   /ws  — push: vals, ack, dev, input, rule
```
