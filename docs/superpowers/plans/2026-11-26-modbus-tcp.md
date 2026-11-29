# Modbus TCP Implementation Plan

> **For agentic workers:** Use superpowers:subagent-driven-development or
> superpowers:executing-plans. Track the steps below.

**Goal:** Connect ha-solarman to the standalone ESP32-S3 over Modbus TCP :502.

**Architecture:** A host-testable protocol core converts MBAP/RTU frames. A
bounded TCP listener task calls a serialized raw exchange on ModbusEngine.
Existing background polling yields the bus between requests.

**Tech Stack:** C++17 host tests; existing ESP32 Arduino/PlatformIO libraries.

**Spec:** `docs/superpowers/specs/2026-11-26-modbus-tcp-design.md`

## Global Constraints

- Port 502; standard Modbus TCP; two concurrent clients.
- Support FC03/04/06/16; CRC and matching-response validation.
- All UART exchanges use the engine mutex; no TCP-task cache mutations.
- Preserve existing UI, automation and ESPHome sources; no device flashing.

## Review Focus

- Split/coalesced MBAP input, maximum sizes, malformed lengths.
- Late, corrupt or mismatched RTU frames and exception replies.
- Bus fairness during a long poll and Wi-Fi disconnect/reconnect.
- Partial network writes and clients disconnecting mid-frame.
- No HA dependency on local profile selection or UI cache population.

### Task 1: Protocol core

- [x] Add failing host tests for frame accumulation, MBAP-to-RTU conversion,
  request bounds, correct CRC, response matching and gateway exceptions.
- [x] Implement `firmware/src/ModbusTcpProtocol.h/.cpp` with bounded buffers.
  Interface: `modbus_tcp::FrameBuffer` (`append(uint8_t)`, `data()`, `size()`,
  `clear()`); `Status {NeedMore, Complete, Invalid}`;
  `Exchange = std::function<uint8_t(const uint8_t*, size_t, uint8_t*, size_t&)>`;
  `size_t reply(const uint8_t*, size_t, uint8_t*, const Exchange&)`.
- [x] Integrate tests in `tools/run_host_tests.py`; correct its missing
  firmware include path revealed by the baseline run. Run the host suite.

### Task 2: TCP transport

- [x] Add failing transport tests against controlled client/socket I/O.
- [x] Implement `firmware/src/ModbusTcpServer.h/.cpp`, exporting
  `bool modbustcp::begin()` and a dedicated task with two bounded clients,
  60-second idle timeout, incomplete-frame timeout, partial writes and Wi-Fi
  restart handling. Use Task 1's protocol API and
  `engine.exchangeRaw(req, len, response, responseLen)` callback.
- [x] Verify split frames, coalesced frames, clients and reconnect behavior.

### Task 3: Engine integration and delivery

- [x] Add an RTU raw exchange under the existing engine mutex, configured
  Unit-ID routing, and release polling's mutex between register groups.
- [x] Start TCP after Wi-Fi initialization in `main.cpp`.
- [x] Document HA host/port/transport/profile/slave settings in `GATEWAY.md`.
- [x] Run host tests, profile verification and PlatformIO firmware build.
- [x] Obtain an independent review; resolve significant findings and retest.
