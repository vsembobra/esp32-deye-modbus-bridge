# Modbus TCP for the standalone gateway

The user wants Home Assistant's davidrapan/ha-solarman to read the existing
ESP32-S3 gateway over the LAN using standard Modbus TCP on port 502. Keep the
web UI, RS485 polling and automation working at the same time.

## Approach

Use a live TCP-to-RTU bridge, not an emulated register map backed by the UI
cache: the cache deliberately polls only selected items and cannot answer an
arbitrary ha-solarman profile. HTTP/REST sensors require separate HA setup and
do not satisfy the requested ha-solarman connection.

Start a bounded, two-client TCP listener on port 502 in its own FreeRTOS task.
Own lwIP descriptors directly to avoid the pinned WiFiServer accept-error leak.
Bind only to the connected station's IP; leave the fallback setup AP for setup.
Incrementally parse standard MBAP frames, preserve transaction and unit IDs,
and pass valid requests through the existing Modbus engine's bus mutex.
Support FC03/04 reads (1–125 registers), FC06 and FC16 writes (1–123 registers).
Forward writes as standard raw Modbus requests, with validation and exception
handling; ha-solarman owns its profile's value validation. No Solarman V5 wrapper.

Route Unit IDs to configured inverter addresses (1–247), independently of
profile autodetection. Reject broadcast/unconfigured units with gateway path
unavailable (0x0A), report bus contention as busy (0x06), missing/invalid RTU
responses as target failed to respond (0x0B), and preserve device exceptions.
Allow 800 ms for the first RTU byte, then budget the full capture's wire time
at the configured baud. Remove transmit echo at TX completion before releasing
manual DE, so the first legitimate reply bytes are never deliberately drained.
Validate RTU CRC, unit, function, expected byte count and write acknowledgements
before forwarding. Bound buffers, frame sizes and client idle time; support
fragmented/coalesced requests and partial network writes.

Polling must release the bus between register groups so HA need not wait for
an entire inverter poll. TCP processing must not mutate profile/cache state
from its task. Existing UI/automation refresh their values through polling.

No UI redesign, MQTT, new credentials, deployment or device flashing is part
of this change. Document HA connection settings and verify host protocol/
transport tests, existing tests, profiles and the ESP32-S3 firmware build.
