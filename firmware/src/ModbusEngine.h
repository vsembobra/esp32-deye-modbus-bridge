#pragma once
// ModbusEngine: RTU master on the RS485 bus.
// - polls configured inverters, batching contiguous registers (FC03)
// - decodes items through codec, tracks changes
// - executes validated writes (FC06/FC16) with read-back verification
// - forwards raw Modbus TCP requests over the shared RTU bus
#include <Arduino.h>
#include <ArduinoJson.h>
#include <functional>
#include <map>
#include <vector>
#include "Profile.h"
#include "Settings.h"

struct InverterRuntime {
  InverterConfig cfg;
  Profile profile;
  std::map<uint16_t, uint16_t> regs;  // last known raw register values
  uint32_t lastPoll = 0;
  uint32_t lastOk = 0;                // millis of last good response
  bool hasResponse = false;
  bool online = false;

  // One-shot settings read, queued by the web API and completed by tick().
  bool readPending = false;
  String readId;
  std::vector<String> readKeys;
};

struct ProfileRecommendation {
  String profile;
  uint8_t variant = 0;
  uint16_t deviceType = 0;
};

class ModbusEngine {
public:
  bool begin();                       // UART + pins + load profiles
  void tick();                        // poll due inverters (called from loop)
  // One advisory read requested by the configuration menu. Never applies it.
  bool recommendProfile(uint8_t addr, ProfileRecommendation& out, String& err);

  size_t count() const { return _invs.size(); }
  InverterRuntime* inv(size_t i) { return i < _invs.size() ? &_invs[i] : nullptr; }

  // Validate (via codec::encode), write and verify one item.
  // Safe to call from any task; may wait for polling or RTU traffic.
  bool writeItem(size_t idx, const String& key, JsonVariant value, String& err);

  // Send a validated RTU request (CRC included) to a configured unit.
  // respLen is the buffer capacity on entry and the captured length on return.
  // Returns 0 for received bytes, 0x0A for an unavailable unit, 0x06 when
  // the bus is busy, or 0x0B if the exchange fails.
  uint8_t exchangeRaw(const uint8_t* req, size_t reqLen,
                      uint8_t* resp, size_t& respLen);

  // RS485 self-test: sends a pattern on the bus and reports what came back.
  // Echo is only heard if the receiver is enabled during transmission
  // (/RE tied to GND, or an auto-direction transceiver module).
  bool loopTest(String& report);

  // Queue a one-shot read. The result is reported through onRead.
  bool requestRead(size_t idx, const std::vector<String>& keys,
                   const String& requestId, String& err);

  // WebSocket clients subscribe only to expanded groups on the Inverter tab.
  void setSubscription(uint32_t client, size_t idx,
                       const std::vector<String>& groups);
  void removeSubscription(uint32_t client);

  // fired after a poll pass with the keys that changed
  std::function<void(size_t inv, const std::vector<String>& changed)> onValues;
  // background poll filter (energy flow + enabled automation conditions)
  std::function<bool(size_t inv, const Item& item)> shouldPoll;
  // GPIO-controlled settings provide a <=5 s liveness heartbeat even for maps
  // without flow sensors. Other background items retain their own cadence.
  std::function<bool(size_t inv, const Item& item)> fastPoll;
  std::function<void(size_t inv, const String& requestId,
                     bool ok, const String& error)> onRead;

private:
  bool loadProfile(InverterRuntime& rt);
  void pollInverter(InverterRuntime& rt, size_t idx);
  bool readGroup(InverterRuntime& rt, uint16_t start, uint16_t count);
  std::vector<String> subscribedGroups(size_t idx);

  std::vector<InverterRuntime> _invs;
  std::map<uint32_t, std::map<size_t, std::vector<String>>> _subscriptions;
  // Polls and item writes lock the model before acquiring the UART bus.
  SemaphoreHandle_t _modelMutex = nullptr;
  SemaphoreHandle_t _mutex = nullptr;
  SemaphoreHandle_t _stateMutex = nullptr;
};

extern ModbusEngine engine;
