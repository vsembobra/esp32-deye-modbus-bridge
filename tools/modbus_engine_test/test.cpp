#include "ModbusEngine.h"
#include "Codec.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <memory>

struct TestMutex {
  bool locked = false;
};

namespace {
using Bytes = std::vector<uint8_t>;
const Bytes rawRequest{0x11, 0x04, 0x00, 0x42, 0x00, 0x01, 0x93, 0x4E};
const Bytes rawResponse{0x11, 0x04, 0x02, 0x12, 0x34, 0x75, 0x84};
const Bytes groupOne{0x11, 0x03, 0x00, 0x01, 0x00, 0x01, 0xD7, 0x5A};
const Bytes groupTwo{0x11, 0x03, 0x00, 0x64, 0x00, 0x01, 0xC7, 0x45};
const Bytes familyRequest{0x11, 0x03, 0x00, 0x00, 0x00, 0x01, 0x86, 0x9A};
const Bytes familyResponse{0x11, 0x03, 0x02, 0x00, 0x03, 0x39, 0x86};
const Bytes value32{0x11, 0x03, 0x02, 0x00, 0x20, 0x78, 0x5F};
const Bytes value33{0x11, 0x03, 0x02, 0x00, 0x21, 0xB9, 0x9F};
const Bytes writeRequest{0x11, 0x10, 0x00, 0x01, 0x00, 0x01, 0x02,
                         0x00, 0x21, 0xAA, 0x59};
const Bytes writeAcknowledgment{0x11, 0x10, 0x00, 0x01, 0x00, 0x01, 0x52, 0x99};
const Bytes loopPattern{0x55, 0xAA, 0x11, 0x22, 0xDE, 0xAD};

std::vector<std::unique_ptr<TestMutex>> mutexes;
std::vector<Bytes> transmitted;
std::deque<uint8_t> received;
std::deque<uint8_t> echoed;
std::function<Bytes(const Bytes&)> inverterReply;
std::function<void(uint32_t)> duringDelay;
std::function<void()> duringTransmit;
uint32_t now = 10;
uint32_t receiveAt = 0;
uint32_t responseDelay = 4;
uint32_t wireBaud = 0;
size_t receivedConsumed = 0;
bool echoEnabled = false;
bool loadProfiles = false;
std::vector<std::pair<std::string, uint8_t>> profileLoads;

#define CHECK(condition) do { \
  if (!(condition)) { \
    std::cerr << __func__ << ':' << __LINE__ << ": " << #condition << '\n'; \
    std::exit(1); \
  } \
} while (false)

void rawRoutesConfiguredUnitBeforeProfileLoads() {
  CHECK(engine.inv(0)->profile.items.empty());
  inverterReply = [](const Bytes& request) {
    return request == rawRequest ? rawResponse : Bytes{};
  };
  std::array<uint8_t, 320> response{};
  size_t length = response.size();
  CHECK(engine.exchangeRaw(rawRequest.data(), rawRequest.size(), response.data(),
                           length) == 0);
  CHECK(Bytes(response.begin(), response.begin() + length) == rawResponse);
  CHECK(transmitted == std::vector<Bytes>{rawRequest});
  CHECK(engine.inv(0)->regs.empty() && !engine.inv(0)->online);
}

void rawRejectsUnknownAndBroadcastUnitsWithoutTouchingBus() {
  transmitted.clear();
  std::array<uint8_t, 320> response{};
  for (uint8_t unit : {0, 1, 248}) {
    Bytes request = rawRequest;
    request[0] = unit;
    size_t length = response.size();
    CHECK(engine.exchangeRaw(request.data(), request.size(), response.data(), length) == 0x0A);
    CHECK(length == 0);
  }
  CHECK(transmitted.empty());
}

void rawHonorsResponseCapacityAndRejectsInvalidLengths() {
  transmitted.clear();
  std::array<uint8_t, 5> response{0, 0, 0, 0, 0xA5};
  size_t length = 4;
  CHECK(engine.exchangeRaw(rawRequest.data(), rawRequest.size(), response.data(), length) == 0);
  CHECK(length == 4 && response[4] == 0xA5);
  CHECK(std::equal(response.begin(), response.begin() + 4, rawResponse.begin()));

  std::array<uint8_t, 257> request{0x11, 4};
  for (size_t invalidLength : {0, 3, 257}) {
    length = response.size();
    CHECK(engine.exchangeRaw(request.data(), invalidLength, response.data(), length) == 0x0B);
    CHECK(length == 0);
  }
  length = 0;
  CHECK(engine.exchangeRaw(rawRequest.data(), rawRequest.size(), response.data(), length) == 0x0B);
  CHECK(transmitted == std::vector<Bytes>{rawRequest});
}

void rawReportsUnresponsiveInverter() {
  transmitted.clear();
  inverterReply = {};
  std::array<uint8_t, 320> response{};
  size_t length = response.size();
  CHECK(engine.exchangeRaw(rawRequest.data(), rawRequest.size(), response.data(),
                           length) == 0x0B);
  CHECK(length == 0);
  CHECK(transmitted == std::vector<Bytes>{rawRequest});
}

void rawPreservesEarlySlaveResponse() {
  responseDelay = 2;  // A valid response can begin before a 2 ms task delay ends.
  inverterReply = [](const Bytes&) { return rawResponse; };
  std::array<uint8_t, 320> response{};
  size_t length = response.size();
  CHECK(engine.exchangeRaw(rawRequest.data(), rawRequest.size(), response.data(), length) == 0);
  CHECK(Bytes(response.begin(), response.begin() + length) == rawResponse);
  responseDelay = 4;
}

void rawCapturesFullResponseAtLowBaud() {
  settings.rs485.baud = 2400;
  ModbusEngine slow;
  CHECK(slow.begin());
  wireBaud = 2400;
  const Bytes request{0x11, 4, 0, 0x42, 0, 125, 0x92, 0xAF};
  Bytes expected(255, 0);
  expected[0] = 0x11;
  expected[1] = 4;
  expected[2] = 250;
  expected[253] = 0xCF;
  expected[254] = 0xEF;
  inverterReply = [&](const Bytes&) { return expected; };
  std::array<uint8_t, 320> response{};
  size_t length = response.size();
  CHECK(slow.exchangeRaw(request.data(), request.size(), response.data(), length) == 0);
  CHECK(length == expected.size());
  CHECK(Bytes(response.begin(), response.begin() + length) == expected);
  wireBaud = 0;
  settings.rs485.baud = 9600;
  CHECK(engine.begin());
}

void rawDoesNotAcceptTransmitEchoAsWriteAcknowledgment() {
  echoEnabled = true;
  inverterReply = {};
  const Bytes request{0x11, 6, 0, 0x42, 0x12, 0x34, 0x26, 0x39};
  std::array<uint8_t, 320> response{};
  size_t length = response.size();
  CHECK(engine.exchangeRaw(request.data(), request.size(), response.data(), length) == 0x0B);
  CHECK(length == 0);
  echoEnabled = false;
}

void pollLetsTcpUseBusBetweenRegisterGroups() {
  transmitted.clear();
  auto& items = engine.inv(0)->profile.items;
  items.resize(2);
  items[0].key = "first";
  items[0].regs = {1};
  items[1].key = "second";
  items[1].regs = {100};
  engine.shouldPoll = [](size_t, const Item&) { return true; };
  inverterReply = [](const Bytes& request) {
    if (request == rawRequest) return rawResponse;
    if (request == groupOne || request == groupTwo) return value32;
    return Bytes{};
  };

  bool checkedWhilePolling = false;
  bool checkedBetweenGroups = false;
  duringTransmit = [&] {
    std::array<uint8_t, 320> response{};
    size_t length = response.size();
    if (!checkedWhilePolling) {
      checkedWhilePolling = true;
      CHECK(engine.exchangeRaw(rawRequest.data(), rawRequest.size(), response.data(),
                               length) == 0x06);
      CHECK(length == 0);
    }
  };
  duringDelay = [&](uint32_t delayMs) {
    std::array<uint8_t, 320> response{};
    size_t length = response.size();
    if (delayMs == 1 && !checkedBetweenGroups) {
      checkedBetweenGroups = true;
      CHECK(engine.exchangeRaw(rawRequest.data(), rawRequest.size(), response.data(),
                               length) == 0);
      CHECK(Bytes(response.begin(), response.begin() + length) == rawResponse);
      String error;
      CHECK(!engine.writeItem(0, "first", {33}, error));
    }
  };

  now += 1500;
  engine.tick();
  duringDelay = {};
  duringTransmit = {};
  CHECK(checkedWhilePolling && checkedBetweenGroups);
  CHECK((transmitted == std::vector<Bytes>{groupOne, rawRequest, groupTwo}));
  CHECK(items[0].valid && items[0].value == 32);
  CHECK(items[1].valid && items[1].value == 32);
}

void localWriteKeepsBusThroughReadBack() {
  transmitted.clear();
  bool wrote = false;
  inverterReply = [&](const Bytes& request) {
    if (request == groupOne) return wrote ? value33 : value32;
    if (request == writeRequest) {
      wrote = true;
      return writeAcknowledgment;
    }
    return Bytes{};
  };
  bool checked = false;
  duringDelay = [&](uint32_t delayMs) {
    if (delayMs != 50) return;
    std::array<uint8_t, 320> response{};
    size_t length = response.size();
    CHECK(engine.exchangeRaw(rawRequest.data(), rawRequest.size(), response.data(),
                             length) == 0x06);
    CHECK(length == 0);
    checked = true;
  };

  String error;
  CHECK(engine.writeItem(0, "first", {33}, error));
  duringDelay = {};
  CHECK(checked && wrote);
  CHECK((transmitted == std::vector<Bytes>{groupOne, writeRequest, groupOne}));
  CHECK(engine.inv(0)->profile.items[0].value == 33);
}

void loopbackKeepsBusUntilEchoReceived() {
  transmitted.clear();
  bool checked = false;
  inverterReply = [&](const Bytes& request) {
    std::array<uint8_t, 320> response{};
    size_t length = response.size();
    CHECK(engine.exchangeRaw(rawRequest.data(), rawRequest.size(), response.data(),
                             length) == 0x06);
    CHECK(length == 0);
    checked = true;
    return request == loopPattern ? request : Bytes{};
  };
  String report;
  CHECK(engine.loopTest(report));
  CHECK(checked && transmitted == std::vector<Bytes>{loopPattern});
  inverterReply = {};
}

void autodetectionRetryKeepsBusThroughProbe() {
  settings.inverters[0].profile = "auto";
  ModbusEngine detecting;
  CHECK(detecting.begin());
  transmitted.clear();
  inverterReply = [](const Bytes& request) {
    return request == familyRequest ? familyResponse : Bytes{};
  };

  bool checked = false;
  duringTransmit = [&] {
    if (checked) return;
    checked = true;
    std::array<uint8_t, 320> response{};
    size_t length = response.size();
    CHECK(detecting.exchangeRaw(rawRequest.data(), rawRequest.size(), response.data(),
                                length) == 0x06);
    CHECK(length == 0);
  };
  now += 5000;
  detecting.tick();
  duringTransmit = {};
  CHECK(checked && transmitted == std::vector<Bytes>{familyRequest});
}

Bytes registerResponse(uint8_t unit, uint16_t word) {
  Bytes response{unit, 3, 2, uint8_t(word >> 8), uint8_t(word)};
  uint16_t crc = 0xFFFF;
  for (auto byte : response) {
    crc ^= byte;
    for (int bit = 0; bit < 8; ++bit)
      crc = (crc & 1) ? (crc >> 1) ^ 0xA001 : crc >> 1;
  }
  response.push_back(crc & 0xFF);
  response.push_back(crc >> 8);
  return response;
}

void detectsLvHvForAutoAndExplicitProfiles() {
  loadProfiles = true;
  for (const char* config : {"auto", "deye_p3"}) {
    for (uint16_t family : {5, 0x500, 6, 7, 0x600, 8, 0x601}) {
      settings.inverters = {{"test", 0x11, config}};
      inverterReply = [family](const Bytes& request) {
        return request == familyRequest ? registerResponse(0x11, family) : Bytes{};
      };
      profileLoads.clear();
      ModbusEngine selected;
      CHECK(selected.begin());
      CHECK(profileLoads.size() == 1);
      CHECK(profileLoads[0].first == "deye_p3");
      CHECK(profileLoads[0].second == (family == 5 || family == 0x500 ? 0 : 1));
    }
  }
}

void p3WaitsForKnownFamilyAndRetries(const char* configured) {
  settings.inverters = {{"delayed HV", 0x11, configured}};
  inverterReply = {};
  profileLoads.clear();
  ModbusEngine delayed;
  CHECK(delayed.begin());
  CHECK(profileLoads.empty() && delayed.inv(0)->profile.items.empty());
  const auto sentBeforeWrite = transmitted.size();
  String error;
  CHECK(!delayed.writeItem(0, "battery_absorption_number", {400}, error));
  CHECK(transmitted.size() == sentBeforeWrite);
  // Phase count alone cannot distinguish LV from HV.
  inverterReply = [](const Bytes& request) {
    if (request == familyRequest) return registerResponse(0x11, 0xFFFF);
    if (request.size() == 8 && request[3] == 0x16) return registerResponse(0x11, 0x203);
    return Bytes{};
  };
  now += 5000;
  delayed.tick();
  CHECK(profileLoads.empty());
  std::array<uint8_t, 320> response{};
  size_t length = response.size();
  inverterReply = [](const Bytes& request) {
    if (request == rawRequest) return rawResponse;
    if (request == familyRequest) return registerResponse(0x11, 6);
    return Bytes{};
  };
  CHECK(delayed.exchangeRaw(rawRequest.data(), rawRequest.size(), response.data(), length) == 0);
  now += 5000;
  delayed.tick();
  CHECK(profileLoads.size() == 1 && profileLoads[0].second == 1);
  CHECK(delayed.inv(0)->profile.variant == 1);
}

void detectsMixedInvertersIndependently() {
  settings.inverters = {{"LV", 0x11, "auto"}, {"HV", 0x12, "deye_p3"}};
  inverterReply = [](const Bytes& request) {
    return registerResponse(request[0], request[0] == 0x11 ? 5 : 6);
  };
  ModbusEngine mixed;
  CHECK(mixed.begin());
  CHECK(mixed.inv(0)->profile.variant == 0);
  CHECK(mixed.inv(1)->profile.variant == 1);
}

void preservesSinglePhaseAndCustomProfiles() {
  settings.inverters = {{"single", 0x11, "auto"}, {"custom", 0x12, "custom"}};
  inverterReply = [](const Bytes& request) {
    return registerResponse(request[0], 3);
  };
  profileLoads.clear();
  ModbusEngine unchanged;
  CHECK(unchanged.begin());
  CHECK(profileLoads.size() == 2);
  CHECK(profileLoads[0].first == "deye_hybrid" && profileLoads[0].second == 0);
  CHECK(profileLoads[1].first == "custom" && profileLoads[1].second == 0);
  settings.inverters = {{"wrong family", 0x11, "deye_p3"}};
  profileLoads.clear();
  ModbusEngine mismatched;
  CHECK(mismatched.begin());
  CHECK(profileLoads.empty());
}
}  // namespace

Settings settings;
LogSerial Serial;
Esp ESP;

String::String(uint8_t value, int base) {
  if (base == HEX) {
    constexpr char digits[] = "0123456789ABCDEF";
    if (value >= 16) value_ += digits[value / 16];
    value_ += digits[value % 16];
  }
}

int HardwareSerial::available() {
  if (!echoed.empty()) return echoed.size();
  if (now < receiveAt || received.empty()) return 0;
  if (!wireBaud) return received.size();
  const size_t arrived = uint64_t(now - receiveAt) * wireBaud / 10000 + 1;
  return arrived > receivedConsumed ? 1 : 0;
}

int HardwareSerial::read() {
  if (!echoed.empty()) {
    const auto value = echoed.front();
    echoed.pop_front();
    return value;
  }
  const auto value = received.front();
  received.pop_front();
  ++receivedConsumed;
  return value;
}

size_t HardwareSerial::write(const uint8_t* data, size_t size) {
  const Bytes request(data, data + size);
  transmitted.push_back(request);
  const Bytes reply = inverterReply ? inverterReply(request) : Bytes{};
  received.assign(reply.begin(), reply.end());
  receivedConsumed = 0;
  receiveAt = now + responseDelay;
  if (echoEnabled) echoed.assign(request.begin(), request.end());
  return size;
}

void HardwareSerial::flush(bool txOnly) {
  if (duringTransmit) duringTransmit();
  if (!txOnly) {
    echoed.clear();
    if (now >= receiveAt) received.clear();
  }
}

void pinMode(int, int) {}
void digitalWrite(int, int) {}
uint32_t millis() { return now++; }
void delay(uint32_t ms) {
  now += ms;
  if (duringDelay) duringDelay(ms);
}

SemaphoreHandle_t xSemaphoreCreateMutex() {
  mutexes.push_back(std::make_unique<TestMutex>());
  return mutexes.back().get();
}

int xSemaphoreTake(SemaphoreHandle_t mutex, uint32_t) {
  if (mutex->locked) return 0;
  mutex->locked = true;
  return pdTRUE;
}

void xSemaphoreGive(SemaphoreHandle_t mutex) {
  if (!mutex->locked) std::abort();
  mutex->locked = false;
}

bool Profile::load(const char* profileName, uint8_t modelVariant) {
  if (!loadProfiles) return false;
  profileLoads.emplace_back(profileName, modelVariant);
  name = profileName;
  variant = modelVariant;
  items.resize(1);
  return true;
}

Item* Profile::find(const String& key) {
  auto it = std::find_if(items.begin(), items.end(),
                         [&](const Item& item) { return item.key == key; });
  return it != items.end() ? &*it : nullptr;
}

bool codec::decode(Item& item, const RegReader& read) {
  uint16_t value = 0;
  item.valid = read(item.regs.front(), value);
  item.value = value;
  return item.valid;
}

bool codec::encode(const Item&, JsonVariant input, std::vector<uint16_t>& words, String&) {
  words.push_back(input.value);
  return true;
}

int main(int argc, char** argv) {
  settings.inverters.push_back({"test inverter", 0x11, "missing profile"});
  CHECK(engine.begin());
  if (argc == 2) {
    const std::string selected = argv[1];
    if (selected == "early") rawPreservesEarlySlaveResponse();
    else if (selected == "slow") rawCapturesFullResponseAtLowBaud();
    else if (selected == "echo") rawDoesNotAcceptTransmitEchoAsWriteAcknowledgment();
    else return 2;
    return 0;
  }
  rawRoutesConfiguredUnitBeforeProfileLoads();
  rawRejectsUnknownAndBroadcastUnitsWithoutTouchingBus();
  rawHonorsResponseCapacityAndRejectsInvalidLengths();
  rawReportsUnresponsiveInverter();
  rawPreservesEarlySlaveResponse();
  rawCapturesFullResponseAtLowBaud();
  rawDoesNotAcceptTransmitEchoAsWriteAcknowledgment();
  pollLetsTcpUseBusBetweenRegisterGroups();
  localWriteKeepsBusThroughReadBack();
  loopbackKeepsBusUntilEchoReceived();
  autodetectionRetryKeepsBusThroughProbe();
  detectsLvHvForAutoAndExplicitProfiles();
  p3WaitsForKnownFamilyAndRetries("deye_p3");
  p3WaitsForKnownFamilyAndRetries("auto");
  detectsMixedInvertersIndependently();
  preservesSinglePhaseAndCustomProfiles();
  std::cout << "Modbus engine tests passed\n";
}
