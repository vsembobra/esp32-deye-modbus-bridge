#include "ModbusEngine.h"
#include "Codec.h"
#include <algorithm>
#include <cstring>

ModbusEngine engine;

// ---------------------------------------------------------------------------
// Minimal Modbus RTU master
//
// Own implementation instead of ModbusMaster for one reason: auto-direction
// transceivers (e.g. MAX13487) keep their receiver always on, so the gateway
// hears an echo of its own request. Flush the echo at TX completion before
// releasing DE; delaying a flush until after turnaround can erase a fast reply.
// ---------------------------------------------------------------------------

namespace {

HardwareSerial rs485Serial(1);
int dePin = -1;
uint32_t rs485Baud = 9600;

void preTransmission() {
  if (dePin >= 0) digitalWrite(dePin, HIGH);
}
void postTransmission() {
  if (dePin >= 0) digitalWrite(dePin, LOW);
}

uint16_t crc16(const uint8_t* data, size_t len) {
  uint16_t crc = 0xFFFF;
  while (len--) {
    crc ^= *data++;
    for (int i = 0; i < 8; i++)
      crc = (crc & 1) ? (crc >> 1) ^ 0xA001 : (crc >> 1);
  }
  return crc;
}

constexpr uint32_t POLL_SPACING_MS = 1500;   // between polls of one inverter
constexpr uint32_t OFFLINE_AFTER_MS = 30000;
constexpr uint16_t MAX_GROUP_REGS = 60;      // one FC03 request
constexpr uint16_t MAX_GROUP_GAP = 4;        // bridge small holes between regs
constexpr uint32_t RESPONSE_TIMEOUT_MS = 800;
constexpr uint32_t RAW_BUS_WAIT_MS = 1000;
constexpr size_t MAX_RTU_REQUEST_BYTES = 256;
constexpr size_t MAX_RTU_CAPTURE_BYTES = 320;

class MutexLock {
public:
  MutexLock(SemaphoreHandle_t mutex, uint32_t waitMs)
    : _owned(mutex && xSemaphoreTake(mutex, pdMS_TO_TICKS(waitMs)) == pdTRUE
                 ? mutex : nullptr) {}
  ~MutexLock() { if (_owned) xSemaphoreGive(_owned); }
  MutexLock(const MutexLock&) = delete;
  MutexLock& operator=(const MutexLock&) = delete;
  explicit operator bool() const { return _owned != nullptr; }

private:
  SemaphoreHandle_t _owned;
};

// Send a raw RTU frame and collect the response.
// Returns the number of response bytes in resp (capacity via respLen in/out).
size_t rtuExchange(const uint8_t* req, size_t reqLen,
                   uint8_t* resp, size_t respCap) {
  while (rs485Serial.available()) rs485Serial.read();
  preTransmission();
  rs485Serial.write(req, reqLen);
  rs485Serial.flush(false);  // wait for TX, then discard RX echo while DE is high
  postTransmission();

  size_t n = 0;
  const uint32_t started = millis();
  uint32_t firstRx = started;
  uint32_t lastRx = started;
  // Keep the no-response timeout, but allow an entire 8N1 frame to arrive
  // at the configured wire speed (255 bytes take over a second at 2400 baud).
  const uint32_t frameBudget =
      (uint64_t(respCap) * 10000 + rs485Baud - 1) / rs485Baud + 50;
  while (n < respCap) {
    const uint32_t current = millis();
    if ((!n && current - started >= RESPONSE_TIMEOUT_MS) ||
        (n && (current - lastRx > 50 || current - firstRx >= frameBudget))) break;
    if (rs485Serial.available()) {
      if (!n) firstRx = current;
      resp[n++] = (uint8_t)rs485Serial.read();
      lastRx = current;
    }
  }
  return n;
}

// Locate a valid response frame, tolerating garbage bytes that
// auto-direction transceivers inject onto the bus around transmissions.
// Returns offset of the frame start or -1.
int findFrame(const uint8_t* buf, size_t n, uint8_t addr, uint8_t fc, size_t frameLen) {
  for (size_t i = 0; i + frameLen <= n; i++) {
    if (buf[i] != addr || buf[i + 1] != fc) continue;
    uint16_t rc = crc16(buf + i, frameLen - 2);
    if (buf[i + frameLen - 2] == (rc & 0xFF) && buf[i + frameLen - 1] == (rc >> 8))
      return (int)i;
  }
  return -1;
}

void debugDump(const char* what, const uint8_t* buf, size_t n) {
  Serial.printf("[engine] %s (%u B):", what, (unsigned)n);
  for (size_t i = 0; i < n && i < 32; i++) Serial.printf(" %02X", buf[i]);
  if (n > 32) Serial.print(" ...");
  Serial.println();
}

bool readHolding(uint8_t addr, uint16_t start, uint16_t count, uint16_t* out) {
  uint8_t req[8] = {addr, 0x03, (uint8_t)(start >> 8), (uint8_t)start,
                    (uint8_t)(count >> 8), (uint8_t)count, 0, 0};
  uint16_t c = crc16(req, 6);
  req[6] = c & 0xFF;
  req[7] = c >> 8;

  const size_t need = 5 + 2 * (size_t)count;
  uint8_t resp[160];
  size_t got = rtuExchange(req, 8, resp, sizeof(resp));
  int off = got >= need ? findFrame(resp, got, addr, 0x03, need) : -1;
  if (off < 0) {
    if (got) debugDump("rx garbage", resp, got);
    return false;
  }
  if (resp[off + 2] != count * 2) return false;
  for (uint16_t i = 0; i < count; i++)
    out[i] = (resp[off + 3 + 2 * i] << 8) | resp[off + 4 + 2 * i];
  return true;
}

bool readHoldingLocked(SemaphoreHandle_t mutex, uint8_t addr,
                       uint16_t start, uint16_t count, uint16_t* out) {
  MutexLock busLock(mutex, 2000);
  return busLock && readHolding(addr, start, count, out);
}

bool writeMultiple(uint8_t addr, uint16_t start, const uint16_t* vals, uint16_t count) {
  uint8_t req[9 + 2 * 16];
  if (count > 16) return false;
  req[0] = addr;
  req[1] = 0x10;
  req[2] = start >> 8;
  req[3] = start & 0xFF;
  req[4] = count >> 8;
  req[5] = count & 0xFF;
  req[6] = count * 2;
  for (uint16_t i = 0; i < count; i++) {
    req[7 + 2 * i] = vals[i] >> 8;
    req[8 + 2 * i] = vals[i] & 0xFF;
  }
  size_t len = 7 + 2 * count;
  uint16_t c = crc16(req, len);
  req[len] = c & 0xFF;
  req[len + 1] = c >> 8;

  uint8_t resp[32];
  size_t got = rtuExchange(req, len + 2, resp, sizeof(resp));
  int off = got >= 8 ? findFrame(resp, got, addr, 0x10, 8) : -1;
  return off >= 0 && memcmp(resp + off + 2, req + 2, 4) == 0;  // same start + count
}

// Like ha-solarman, register 0 selects both the map and its model variant.
String detectProfile(SemaphoreHandle_t mutex, uint8_t addr, uint8_t& variant) {
  variant = 0;
  uint16_t word = 0;
  if (readHoldingLocked(mutex, addr, 0x0000, 1, &word)) {
    Serial.printf("[engine] autodetect addr=%u device=0x%04X\n", addr, word);
    switch (word) {
      case 0x0003:  // Single-Phase Hybrid Inverter
      case 0x0300:
      case 0x0103:  // Off-Grid Inverter: use the single-phase map
        return "deye_hybrid";
      case 0x0005:  // LV 3-Phase Hybrid Inverter
      case 0x0500:
        return "deye_p3";
      case 0x0006:  // HV 3-Phase Hybrid Inverter
      case 0x0007:  // HV 3-Phase Inverter 6-15 kW
      case 0x0600:
      case 0x0008:  // HV 3-Phase Inverter 20-50 kW
      case 0x0601:
        variant = 1;
        return "deye_p3";
      default:
        break;
    }
  }

  // Device Phases: low nibble is 1 for hybrid and 3 for p3. The high nibble
  // holds the MPPT count; requiring it avoids mistaking an unrelated register
  // for a valid phase word on the other profile.
  bool hybrid = false, p3 = false;
  delay(1);
  if (readHoldingLocked(mutex, addr, 0x0012, 1, &word)) {
    Serial.printf("[engine] autodetect addr=%u phase@0x0012=0x%04X\n", addr, word);
    hybrid = (word & 0x000F) == 1 && ((word >> 8) & 0x0F) >= 1;
  }
  delay(1);
  if (readHoldingLocked(mutex, addr, 0x0016, 1, &word)) {
    Serial.printf("[engine] autodetect addr=%u phase@0x0016=0x%04X\n", addr, word);
    p3 = (word & 0x000F) == 3 && ((word >> 8) & 0x0F) >= 1;
  }
  if (hybrid && !p3) return "deye_hybrid";
  // Three phases alone cannot distinguish the LV/HV scale and write limits.
  Serial.printf("[engine] autodetect addr=%u: waiting for a known device family\n", addr);
  return "";
}

}  // namespace

bool ModbusEngine::loadProfile(InverterRuntime& rt) {
  String selected = rt.cfg.profile;
  uint8_t variant = 0;
  if (selected == "auto" || selected == "deye_p3") {
    rt.lastDetect = millis();
    String detected = detectProfile(_mutex, rt.cfg.addr, variant);
    // An explicit p3 map still needs automatic LV/HV selection. A different
    // family is not sufficient evidence to use p3 voltage/write coefficients.
    if (selected == "deye_p3" && detected != "deye_p3") return false;
    selected = detected;
  }
  return selected.length() && rt.profile.load(selected.c_str(), variant);
}

bool ModbusEngine::begin() {
  _mutex = xSemaphoreCreateMutex();
  _modelMutex = xSemaphoreCreateMutex();
  _stateMutex = xSemaphoreCreateMutex();
  dePin = settings.rs485.de;
  pinMode(dePin, OUTPUT);
  digitalWrite(dePin, LOW);

  rs485Serial.setRxBufferSize(1024);
  rs485Baud = settings.rs485.baud ? settings.rs485.baud : 9600;
  rs485Serial.begin(rs485Baud, SERIAL_8N1, settings.rs485.rx, settings.rs485.tx);

  _invs.clear();
  for (const auto& cfg : settings.inverters) {
    InverterRuntime rt;
    rt.cfg = cfg;
    if (!loadProfile(rt))
      Serial.printf("[engine] profile %s not ready for %s\n",
                    cfg.profile.c_str(), cfg.name.c_str());
    _invs.push_back(std::move(rt));
  }
  return !_invs.empty();
}

uint8_t ModbusEngine::exchangeRaw(const uint8_t* req, size_t reqLen,
                                  uint8_t* resp, size_t& respLen) {
  const size_t capacity = std::min(respLen, MAX_RTU_CAPTURE_BYTES);
  respLen = 0;
  if (!req || reqLen < 4 || reqLen > MAX_RTU_REQUEST_BYTES || !resp || !capacity)
    return 0x0B;

  const uint8_t unit = req[0];
  if (unit < 1 || unit > 247 ||
      std::none_of(_invs.begin(), _invs.end(),
                   [unit](const InverterRuntime& rt) { return rt.cfg.addr == unit; }))
    return 0x0A;

  MutexLock busLock(_mutex, RAW_BUS_WAIT_MS);
  if (!busLock) return 0x06;
  respLen = rtuExchange(req, reqLen, resp, capacity);
  return respLen ? 0 : 0x0B;
}

bool ModbusEngine::readGroup(InverterRuntime& rt, uint16_t start, uint16_t count) {
  uint16_t buf[MAX_GROUP_REGS];
  if (!readHoldingLocked(_mutex, rt.cfg.addr, start, count, buf)) {
    Serial.printf("[engine] %s read 0x%04X+%u failed\n",
                  rt.cfg.name.c_str(), start, count);
    return false;
  }
  for (uint16_t i = 0; i < count; i++)
    rt.regs[start + i] = buf[i];
  rt.lastOk = millis();
  return true;
}

bool ModbusEngine::requestRead(size_t idx, const std::vector<String>& keys,
                               const String& requestId, String& err) {
  InverterRuntime* rt = inv(idx);
  if (!rt || rt->profile.items.empty()) {
    err = "inverter profile is not ready";
    return false;
  }
  if (!requestId.length() || keys.empty() || keys.size() > 128) {
    err = "read needs an id and 1-128 item keys";
    return false;
  }
  std::vector<String> uniqueKeys;
  for (const String& key : keys) {
    Item* it = rt->profile.find(key);
    if (!it || (it->regs.empty() && it->parts.empty())) {
      err = "unknown or unreadable item: " + key;
      return false;
    }
    if (std::find(uniqueKeys.begin(), uniqueKeys.end(), key) == uniqueKeys.end())
      uniqueKeys.push_back(key);
  }
  if (xSemaphoreTake(_stateMutex, pdMS_TO_TICKS(1000)) != pdTRUE) {
    err = "read queue busy";
    return false;
  }
  if (rt->readPending) {
    err = "another read is already in progress";
  } else {
    rt->readPending = true;
    rt->readId = requestId;
    rt->readKeys = std::move(uniqueKeys);
  }
  xSemaphoreGive(_stateMutex);
  return err.isEmpty();
}

void ModbusEngine::setSubscription(uint32_t client, size_t idx,
                                   const std::vector<String>& groups) {
  if (!inv(idx) || xSemaphoreTake(_stateMutex, pdMS_TO_TICKS(1000)) != pdTRUE) return;
  if (groups.empty()) {
    auto c = _subscriptions.find(client);
    if (c != _subscriptions.end()) {
      c->second.erase(idx);
      if (c->second.empty()) _subscriptions.erase(c);
    }
  } else {
    _subscriptions[client][idx] = groups;
  }
  xSemaphoreGive(_stateMutex);
}

void ModbusEngine::removeSubscription(uint32_t client) {
  if (xSemaphoreTake(_stateMutex, pdMS_TO_TICKS(1000)) != pdTRUE) return;
  _subscriptions.erase(client);
  xSemaphoreGive(_stateMutex);
}

std::vector<String> ModbusEngine::subscribedGroups(size_t idx) {
  std::vector<String> groups;
  if (xSemaphoreTake(_stateMutex, pdMS_TO_TICKS(1000)) != pdTRUE) return groups;
  for (const auto& client : _subscriptions) {
    auto subscription = client.second.find(idx);
    if (subscription == client.second.end()) continue;
    for (const String& group : subscription->second) {
      if (std::find(groups.begin(), groups.end(), group) == groups.end())
        groups.push_back(group);
    }
  }
  xSemaphoreGive(_stateMutex);
  return groups;
}

void ModbusEngine::pollInverter(InverterRuntime& rt, size_t idx) {
  uint32_t now = millis();
  if (rt.profile.items.empty()) return;

  bool readPending = false;
  String readId;
  std::vector<String> readKeys;
  if (xSemaphoreTake(_stateMutex, pdMS_TO_TICKS(1000)) == pdTRUE) {
    readPending = rt.readPending;
    readId = rt.readId;
    readKeys = rt.readKeys;
    xSemaphoreGive(_stateMutex);
  }
  std::vector<String> groups = subscribedGroups(idx);

  // 1) Collect only background items, subscribed groups and forced Read items.
  std::vector<Item*> due;
  std::vector<uint16_t> addrs;
  for (auto& it : rt.profile.items) {
    if (it.regs.empty() && it.parts.empty()) continue;
    bool forced = readPending &&
        std::find(readKeys.begin(), readKeys.end(), it.key) != readKeys.end();
    bool subscribed = std::find(groups.begin(), groups.end(), it.group) != groups.end();
    bool background = shouldPoll && shouldPoll(idx, it);
    if (!forced && !subscribed && !background) continue;
    uint32_t interval = subscribed && it.interval > 10 ? 10 : it.interval;
    if (!forced && it.lastRead && (now - it.lastRead) < interval * 1000UL) continue;
    due.push_back(&it);
    for (uint16_t a : it.regs) addrs.push_back(a);
    for (const auto& p : it.parts)
      for (uint16_t a : p.regs) addrs.push_back(a);
  }
  if (addrs.empty()) {
    if (readPending && onRead) onRead(idx, readId, false, "no registers to read");
    return;
  }

  std::sort(addrs.begin(), addrs.end());
  addrs.erase(std::unique(addrs.begin(), addrs.end()), addrs.end());

  // 2) Read contiguous groups and remember registers received in THIS pass.
  // A manual Read must never be acknowledged using stale cached registers.
  bool anyOk = false;
  std::vector<uint16_t> fresh;
  size_t g = 0;
  while (g < addrs.size()) {
    size_t e = g;
    while (e + 1 < addrs.size() &&
           addrs[e + 1] - addrs[g] < MAX_GROUP_REGS &&
           (addrs[e + 1] == addrs[e] + 1 ||
            (!readPending && addrs[e + 1] - addrs[e] <= MAX_GROUP_GAP))) e++;
    uint16_t start = addrs[g];
    uint16_t count = addrs[e] - start + 1;
    // Manual reads never include undocumented holes: some Deye firmware
    // rejects the whole range even when all requested items are valid.
    if (readGroup(rt, start, count)) {
      anyOk = true;
      for (uint16_t a = start; a < start + count; a++) fresh.push_back(a);
    }
    g = e + 1;
    if (g < addrs.size()) delay(1);  // let a waiting TCP task acquire the bus
  }
  rt.online = anyOk || (now - rt.lastOk) < OFFLINE_AFTER_MS;

  // 3) Decode only items whose registers were all refreshed successfully.
  codec::RegReader rd = [&rt](uint16_t addr, uint16_t& out) {
    auto it = rt.regs.find(addr);
    if (it == rt.regs.end()) return false;
    out = it->second;
    return true;
  };
  auto isFresh = [&fresh](const Item& it) {
    for (uint16_t a : it.regs)
      if (!std::binary_search(fresh.begin(), fresh.end(), a)) return false;
    for (const auto& p : it.parts)
      for (uint16_t a : p.regs)
        if (!std::binary_search(fresh.begin(), fresh.end(), a)) return false;
    return true;
  };
  std::vector<String> changed;
  bool readOk = true;
  for (Item* it : due) {
    bool forced = readPending &&
        std::find(readKeys.begin(), readKeys.end(), it->key) != readKeys.end();
    if (!isFresh(*it)) {
      if (forced) readOk = false;
      continue;
    }
    double oldV = it->value;
    String oldT = it->text;
    bool oldValid = it->valid;
    if (codec::decode(*it, rd)) {
      it->lastRead = now;
      if (!oldValid || oldV != it->value || oldT != it->text) changed.push_back(it->key);
    } else {
      if (forced) readOk = false;
      if (oldValid) {
        it->valid = false;
        changed.push_back(it->key);
      }
    }
  }
  if (!changed.empty() && onValues) onValues(idx, changed);

  if (readPending) {
    if (xSemaphoreTake(_stateMutex, pdMS_TO_TICKS(1000)) == pdTRUE) {
      if (rt.readPending && rt.readId == readId) {
        rt.readPending = false;
        rt.readId = "";
        rt.readKeys.clear();
      }
      xSemaphoreGive(_stateMutex);
    }
    if (onRead) onRead(idx, readId, readOk,
                       readOk ? "" : "one or more registers could not be read");
  }
}

void ModbusEngine::tick() {
  uint32_t now = millis();
  static uint32_t lastStats = 0;
  if (now - lastStats > 15000) {
    lastStats = now;
    for (size_t i = 0; i < _invs.size(); i++) {
      size_t valid = 0;
      for (const auto& it : _invs[i].profile.items)
        if (it.valid) valid++;
      Serial.printf("[engine] inv%u online=%d valid=%u/%u heap=%u\n",
                    (unsigned)i, _invs[i].online, (unsigned)valid,
                    (unsigned)_invs[i].profile.items.size(),
                    (unsigned)ESP.getFreeHeap());
      // dashboard diagnostics: what the energy-flow diagram would show
      const auto& fl = _invs[i].profile.flow;
      auto dump = [&](const char* label, const std::vector<String>& keys) {
        for (const auto& k : keys) {
          Item* it = _invs[i].profile.find(k);
          if (it)
            Serial.printf(" %s(%s)=%.1f valid=%d\n", label, k.c_str(),
                          it->value, it->valid);
        }
      };
      dump("pv", fl.pv);
      dump("grid", fl.grid);
      dump("load", fl.load);
      dump("batt", fl.battery);
      dump("soc", fl.soc);
    }
  }
  for (size_t i = 0; i < _invs.size(); i++) {
    if (now - _invs[i].lastPoll < POLL_SPACING_MS) continue;
    MutexLock modelLock(_modelMutex, 2000);
    if (!modelLock) return;
    InverterRuntime& rt = _invs[i];
    rt.lastPoll = now;
    if ((rt.cfg.profile == "auto" || rt.cfg.profile == "deye_p3") &&
        rt.profile.items.empty() &&
        now - rt.lastDetect >= 5000) {
      if (loadProfile(rt))
        Serial.printf("[engine] %s: detected %s variant=%u on retry\n",
                      rt.cfg.name.c_str(), rt.profile.getName(), rt.profile.variant);
    }
    pollInverter(rt, i);
    return;  // one inverter per tick keeps loop() responsive
  }
}

bool ModbusEngine::loopTest(String& report) {
  if (xSemaphoreTake(_mutex, pdMS_TO_TICKS(2000)) != pdTRUE) {
    report = "bus busy";
    return false;
  }
  while (rs485Serial.available()) rs485Serial.read();  // flush stale bytes

  const uint8_t pattern[] = {0x55, 0xAA, 0x11, 0x22, 0xDE, 0xAD};
  preTransmission();
  rs485Serial.write(pattern, sizeof(pattern));
  rs485Serial.flush();  // wait for the last stop bit
  postTransmission();

  uint8_t got[sizeof(pattern)] = {0};
  size_t n = 0;
  uint32_t deadline = millis() + 500;
  while (millis() < deadline && n < sizeof(pattern)) {
    if (rs485Serial.available()) got[n++] = (uint8_t)rs485Serial.read();
  }
  xSemaphoreGive(_mutex);

  report = "sent";
  bool match = n == sizeof(pattern);
  for (size_t i = 0; i < sizeof(pattern); i++) {
    report += String(pattern[i] < 16 ? " 0" : " ") + String(pattern[i], HEX);
    if (i < n && got[i] != pattern[i]) match = false;
  }
  report += " | recv";
  if (n == 0) {
    report += " nothing (receiver disabled during TX? wire /RE to GND for this test)";
  } else {
    for (size_t i = 0; i < n; i++)
      report += String(got[i] < 16 ? " 0" : " ") + String(got[i], HEX);
  }
  return match;
}

bool ModbusEngine::writeItem(size_t idx, const String& key, JsonVariant value, String& err) {
  InverterRuntime* rt = inv(idx);
  if (!rt) {
    err = "unknown inverter";
    return false;
  }
  MutexLock modelLock(_modelMutex, 3000);
  if (!modelLock) {
    err = "inverter busy";
    return false;
  }
  Item* it = rt->profile.find(key);
  if (!it) {
    err = "unknown item: " + key;
    return false;
  }

  std::vector<uint16_t> words;
  if (!codec::encode(*it, value, words, err)) return false;

  MutexLock busLock(_mutex, 3000);
  if (!busLock) {
    err = "modbus bus busy";
    return false;
  }
  // solarman writes EVERYTHING with FC16 (even single registers) and skips
  // the write when the register already holds the target value. Deye firmware
  // is known to mishandle FC06 on some settings registers — follow suit.
  bool ok = false;
  {
    uint16_t cur[16];
    if (words.empty() || words.size() > 16) {
      err = "invalid write length";
    } else if (!readHolding(rt->cfg.addr, it->regs[0], words.size(), cur)) {
      // Never write blind: bit switches need the current word, and solarman
      // likewise performs a read before every write.
      err = "pre-write read failed; nothing was written";
    } else {
      if (it->platform == Platform::Switch && it->swBit >= 0) {
        uint16_t mask = (uint16_t)(1U << it->swBit);
        words[0] = (cur[0] & ~mask) | ((words[0] & 1) ? mask : 0);
      }
      bool same = true;
      for (size_t i = 0; i < words.size(); i++)
        if (cur[i] != words[i]) { same = false; break; }
      if (same) {
        Serial.printf("[engine] write %s: already %u, skipped\n",
                      key.c_str(), words[0]);
        ok = true;
      } else {
        ok = writeMultiple(rt->cfg.addr, it->regs[0], words.data(), words.size());
      }
    }
  }
  if (!ok) {
    if (err.isEmpty()) err = "write failed (no/invalid response)";
  } else {
    // read-back verification
    delay(50);
    uint16_t got[16];
    if (!readHolding(rt->cfg.addr, it->regs[0], words.size(), got)) {
      err = "write sent but read-back failed";
      ok = false;
    } else {
      for (size_t i = 0; i < words.size(); i++) {
        if (got[i] != words[i]) {
          ok = false;
          err = "read-back mismatch (inverter rejected the value?)";
          break;
        }
        rt->regs[it->regs[0] + i] = got[i];
      }
    }
  }
  if (ok) {
    rt->lastOk = millis();
    rt->online = true;
    // refresh decoded value from the verified registers
    codec::RegReader rd = [&rt](uint16_t addr, uint16_t& out) {
      auto f = rt->regs.find(addr);
      if (f == rt->regs.end()) return false;
      out = f->second;
      return true;
    };
    codec::decode(*it, rd);
    it->lastRead = millis();
    if (onValues) onValues(idx, {it->key});
  }
  return ok;
}
