// Real Automation + ModbusEngine + Codec, with a minimal no-flow profile.
#include "Automation.h"
#include "ModbusEngine.h"
#include "Devices.h"
#include "GpioInputs.h"
#include <deque>
#include <iostream>
#include <memory>

#define CHECK(condition) do { if (!(condition)) { \
  std::cerr << __func__ << ':' << __LINE__ << ": " << #condition << '\n'; \
  std::exit(1); } } while (false)

namespace {
uint32_t now = 0, receiveAt = 0;
bool responding = true;
uint16_t remoteValue = 0;
unsigned reads = 0, physicalWrites = 0;
std::deque<uint8_t> rx;
std::vector<std::unique_ptr<bool>> locks;
using Bytes = std::vector<uint8_t>;
void crc(Bytes& data) {
  uint16_t value = 0xFFFF;
  for (uint8_t byte : data) {
    value ^= byte;
    for (int i = 0; i < 8; ++i) value = (value & 1) ? (value >> 1) ^ 0xA001 : value >> 1;
  }
  data.push_back(value & 0xFF); data.push_back(value >> 8);
}
}

Settings settings;
Devices devices;
GpioInputs inputs;
Esp ESP;
uint32_t millis() { return now++; }
void delay(uint32_t value) { now += value; }
void pinMode(int, int) {}
void digitalWrite(int, int) {}
SemaphoreHandle_t xSemaphoreCreateMutex() {
  locks.push_back(std::make_unique<bool>(false)); return locks.back().get();
}
int xSemaphoreTake(SemaphoreHandle_t handle, uint32_t) {
  auto& locked = *static_cast<bool*>(handle);
  if (locked) return 0;
  locked = true; return pdTRUE;
}
void xSemaphoreGive(SemaphoreHandle_t handle) { *static_cast<bool*>(handle) = false; }
int HardwareSerial::available() { return now >= receiveAt ? rx.size() : 0; }
int HardwareSerial::read() { const auto value = rx.front(); rx.pop_front(); return value; }
void HardwareSerial::flush(bool txOnly) { if (!txOnly && now >= receiveAt) rx.clear(); }
size_t HardwareSerial::write(const uint8_t* data, size_t size) {
  Bytes request(data, data + size), response;
  if (responding && request[0] == 17 && request[2] == 0 && request[3] == 1) {
    if (request[1] == 3) {
      ++reads;
      response = {17, 3, 2, uint8_t(remoteValue >> 8), uint8_t(remoteValue)};
    } else if (request[1] == 16) {
      ++physicalWrites;
      remoteValue = uint16_t(request[7]) * 256 + request[8];
      response.assign(request.begin(), request.begin() + 6);
    }
    if (!response.empty()) crc(response);
  }
  rx.assign(response.begin(), response.end()); receiveAt = now + 4;
  return size;
}
Device* Devices::find(const String&) { return nullptr; }
bool Devices::setState(const String&, bool, String&) { return false; }
GpioInput* GpioInputs::find(const String& name) {
  for (auto& input : list) if (input.id == name) return &input;
  return nullptr;
}

int main() {
  settings.inverters = {{"no-flow custom inverter", 17, "missing-test-profile", 0}};
  CHECK(engine.begin());
  auto* rt = engine.inv(0);
  Item item;
  item.key = "control_number"; item.name = "Control"; item.writable = true;
  item.platform = Platform::Number; item.regs = {1}; item.interval = 300;
  rt->profile.items.push_back(item);
  CHECK(rt->profile.flow.pv.empty());
  GpioInput input;
  input.id = "gpio_4"; input.known = true; input.state = true;
  inputs.list.push_back(input);
  JsonDocument doc;
  CHECK(!deserializeJson(doc, R"([{"name":"Control","expression":"gpio_4","inv":0,
    "on_true":[{"type":"write","key":"control_number","value":42}],
    "on_false":[{"type":"write","key":"control_number","value":7}]}])"));
  String error;
  CHECK(automation.applyJson(doc.as<JsonArray>(), error));
  CHECK(automation.pollsWrite(0, "control_number"));
  engine.fastPoll = [](size_t index, const Item& target) {
    return automation.pollsWrite(index, target.key);
  };
  automation.tick();
  CHECK(reads == 0 && physicalWrites == 0 && !rt->online);
  now = 1500; engine.tick(); automation.tick();
  CHECK(rt->online && reads >= 3 && physicalWrites == 1 && remoteValue == 42);

  const auto beforeHeartbeat = reads;
  now += 6000; engine.tick(); automation.tick();
  CHECK(reads > beforeHeartbeat && physicalWrites == 1);
  responding = false;
  now += 31000; engine.tick(); automation.tick();
  CHECK(!rt->online);
  inputs.list[0].state = false; automation.tick();
  inputs.list[0].state = true; automation.tick();
  inputs.list[0].state = false; automation.tick();
  CHECK(physicalWrites == 1);
  responding = true; now += 6000;
  engine.tick(); automation.tick();
  CHECK(rt->online && remoteValue == 7 && physicalWrites == 2);
  automation.rules[0].enabled = false;
  CHECK(!automation.pollsWrite(0, "control_number"));
  std::remove("artifacts/host_tests/automation-profile.json");
  std::cout << "No-flow GPIO recovery via real RTU engine/readback passed\n";
}
