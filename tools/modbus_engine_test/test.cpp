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

void manualProfilesLoadOfflineWithoutProbes() {
  loadProfiles = true;
  settings.inverters = {{"LV", 0x11, "deye_p3", 0},
                        {"HV", 0x12, "deye_p3", 1},
                        {"single", 0x13, "deye_hybrid", 0}};
  transmitted.clear();
  inverterReply = {};
  profileLoads.clear();
  ModbusEngine manual;
  CHECK(manual.begin());
  CHECK(transmitted.empty());
  CHECK(profileLoads.size() == 3);
  CHECK(manual.inv(0)->profile.variant == 0);
  CHECK(manual.inv(1)->profile.variant == 1);
  CHECK(manual.inv(2)->profile.name == "deye_hybrid");
  for (int pass = 0; pass < 8; ++pass) {
    now += 6000;
    manual.tick();
  }
  CHECK(transmitted.empty());
  // Reappearing device identity has no effect on the saved selection.
  inverterReply = [](const Bytes& request) { return registerResponse(request[0], 6); };
  for (int pass = 0; pass < 8; ++pass) {
    now += 6000;
    manual.tick();
  }
  CHECK(transmitted.empty() && manual.inv(0)->profile.variant == 0);
}

void recommendationsNeverApplyThemselves() {
  settings.inverters = {{"selected LV", 0x11, "deye_p3", 0}};
  ModbusEngine manual;
  CHECK(manual.begin());
  for (uint16_t family : {3, 0x300, 0x103, 5, 0x500, 6, 7, 0x600, 8, 0x601}) {
    inverterReply = [family](const Bytes& request) {
      return request == familyRequest ? registerResponse(0x11, family) : Bytes{};
    };
    transmitted.clear();
    const auto loads = profileLoads.size();
    ProfileRecommendation recommendation;
    String error;
    CHECK(manual.recommendProfile(0x11, recommendation, error));
    CHECK(recommendation.deviceType == family);
    CHECK(recommendation.profile == (family == 3 || family == 0x300 || family == 0x103
                                    ? "deye_hybrid" : "deye_p3"));
    CHECK(recommendation.variant ==
          (family == 6 || family == 7 || family == 0x600 || family == 8 || family == 0x601 ? 1 : 0));
    CHECK(profileLoads.size() == loads);
    CHECK(manual.inv(0)->profile.variant == 0);
    CHECK(manual.inv(0)->cfg.variant == 0 && settings.inverters[0].variant == 0);
    CHECK(transmitted == std::vector<Bytes>{familyRequest});
  }
}

void onlineGraceRequiresAnActualReply() {
  settings.inverters = {{"offline at boot", 0x11, "deye_p3", 0}};
  ModbusEngine tested;
  CHECK(tested.begin());
  auto* rt = tested.inv(0);
  rt->profile.items[0].key = "test";
  rt->profile.items[0].regs = {1};
  rt->profile.items[0].interval = 1;
  tested.shouldPoll = [](size_t, const Item&) { return true; };
  inverterReply = {};
  now = 1500;
  tested.tick();
  CHECK(!rt->online);
  inverterReply = [](const Bytes& request) { return request == groupOne ? value32 : Bytes{}; };
  now += 1500;
  tested.tick();
  CHECK(rt->online);
  inverterReply = {};
  now += 1500;
  tested.tick();
  CHECK(rt->online);  // grace applies only after confirmed communication
  now += 30001;
  tested.tick();
  CHECK(!rt->online);
}

void unrelatedWritablePollingKeepsItsProfileCadence() {
  settings.inverters = {{"custom", 0x11, "deye_p3", 0}};
  ModbusEngine tested; CHECK(tested.begin());
  auto& item = tested.inv(0)->profile.items[0];
  item.key = "setting"; item.regs = {1}; item.writable = true; item.interval = 300;
  tested.shouldPoll = [](size_t, const Item&) { return true; };
  inverterReply = [](const Bytes& request) { return request == groupOne ? value32 : Bytes{}; };
  now = 1500; tested.tick(); transmitted.clear();
  now = 7500; tested.tick();
  CHECK(transmitted.empty());
}

void recommendationFailuresKeepTheSelectedProfile() {
  ModbusEngine manual;
  CHECK(manual.begin());
  for (int mode = 0; mode < 2; ++mode) {
    inverterReply = [mode](const Bytes&) {
      return mode ? registerResponse(0x11, 0xFFFF) : Bytes{};
    };
    ProfileRecommendation recommendation;
    String error;
    CHECK(!manual.recommendProfile(0x11, recommendation, error));
    CHECK(error.length() && recommendation.profile.isEmpty());
    CHECK(manual.inv(0)->profile.variant == 0);
  }
  transmitted.clear();
  for (uint8_t addr : {0, 248}) {
    ProfileRecommendation recommendation;
    String error;
    CHECK(!manual.recommendProfile(addr, recommendation, error));
  }
  CHECK(transmitted.empty());
}

void recommendationSharesBusAndSupportsDraftAddresses() {
  ModbusEngine manual;
  CHECK(manual.begin());
  inverterReply = [](const Bytes& request) { return registerResponse(request[0], 6); };
  bool checked = false;
  duringTransmit = [&] {
    if (checked) return;
    checked = true;
    std::array<uint8_t, 320> response{};
    size_t length = response.size();
    CHECK(manual.exchangeRaw(rawRequest.data(), rawRequest.size(), response.data(), length) == 0x06);
  };
  ProfileRecommendation recommendation;
  String error;
  CHECK(manual.recommendProfile(0x12, recommendation, error));
  duringTransmit = {};
  CHECK(checked && recommendation.variant == 1);
  CHECK(manual.count() == 1 && manual.inv(0)->cfg.addr == 0x11);
}

void unconfiguredProfilesNeverTriggerAutomaticDetection() {
  settings.inverters = {{"unconfigured", 0x11, "", -1}};
  transmitted.clear();
  ModbusEngine unset;
  CHECK(unset.begin());
  CHECK(unset.inv(0)->profile.items.empty());
  now += 10000;
  unset.tick();
  CHECK(transmitted.empty());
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

bool Profile::load(const char* profileName, uint8_t modelVariant, const std::vector<String>*) {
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
  manualProfilesLoadOfflineWithoutProbes();
  onlineGraceRequiresAnActualReply();
  unrelatedWritablePollingKeepsItsProfileCadence();
  recommendationsNeverApplyThemselves();
  recommendationFailuresKeepTheSelectedProfile();
  recommendationSharesBusAndSupportsDraftAddresses();
  unconfiguredProfilesNeverTriggerAutomaticDetection();
  std::cout << "Modbus engine tests passed\n";
}
