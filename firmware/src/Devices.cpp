#include "Devices.h"
#include <HTTPClient.h>
#include <LittleFS.h>
#include <Preferences.h>
#include "FsUtil.h"
#include "StateLock.h"

Devices devices;

namespace {

const char* DEVICES_PATH = "/devices.json";
const char* NVS_NAMESPACE = "relays";
// Short timeouts: an unreachable relay must not stall automation for long.
constexpr uint16_t CONNECT_TIMEOUT_MS = 1500;
constexpr uint16_t READ_TIMEOUT_MS = 2000;

// NVS keys are limited to 15 characters; device ids may be longer.
String nvsKey(const String& id) {
  uint32_t hash = 2166136261u;
  for (size_t i = 0; i < id.length(); i++) hash = (hash ^ (uint8_t)id[i]) * 16777619u;
  char key[12];
  snprintf(key, sizeof(key), "r%08lx", (unsigned long)hash);
  return key;
}

bool loadLastState(const String& id) {
  Preferences prefs;
  if (!prefs.begin(NVS_NAMESPACE, true)) return false;
  bool on = prefs.getBool(nvsKey(id).c_str(), false);
  prefs.end();
  return on;
}

void storeLastState(const String& id, bool on) {
  Preferences prefs;
  if (!prefs.begin(NVS_NAMESPACE, false)) return;
  const String key = nvsKey(id);
  if (!prefs.isKey(key.c_str()) || prefs.getBool(key.c_str(), !on) != on)
    prefs.putBool(key.c_str(), on);
  prefs.end();
}

bool httpGet(const String& url, String* body, String& err) {
  HTTPClient http;
  http.setConnectTimeout(CONNECT_TIMEOUT_MS);
  http.setTimeout(READ_TIMEOUT_MS);
  if (!http.begin(url)) {
    err = "bad url";
    return false;
  }
  int code = http.GET();
  if (body && code > 0) *body = http.getString();
  http.end();
  if (code != 200) {
    err = code < 0 ? String("relay unreachable (") + http.errorToString(code) + ")"
                   : "HTTP " + String(code);
    return false;
  }
  return true;
}

// Performs the physical command for a snapshot of a device. No lock held.
bool command(const Device& d, bool on, String& err) {
  if (d.type == "gpio") {
    if (d.pin < 0) {
      err = "gpio pin not set";
      return false;
    }
    digitalWrite(d.pin, on ? HIGH : LOW);
    return true;
  }
  if (d.type == "tasmota")
    return httpGet("http://" + d.host + "/cm?cmnd=Power%20" + (on ? "On" : "Off"), nullptr, err);
  if (d.type == "shelly")
    return httpGet("http://" + d.host + "/relay/0?turn=" + (on ? "on" : "off"), nullptr, err);
  err = "unknown device type: " + d.type;
  return false;
}

}  // namespace

bool Devices::begin() {
  StateLock lock;
  if (!load()) return false;
  for (auto& d : list) {
    if (d.type != "gpio" || d.pin < 0) continue;
    d.on = d.boot == "last" ? loadLastState(d.id) : false;
    d.stateKnown = true;
    Serial.printf("[devices] %s GPIO%d boot=%s -> %s\n", d.id.c_str(), d.pin,
                  d.boot.c_str(), d.on ? "ON" : "OFF");
  }
  configureOutputs();
  return true;
}

void Devices::configureOutputs() {
  StateLock lock;
  for (auto& d : list) {
    if (d.type != "gpio" || d.pin < 0) continue;
    // Set the level before switching to output to avoid a short glitch.
    digitalWrite(d.pin, d.on ? HIGH : LOW);
    pinMode(d.pin, OUTPUT);
    d.stateKnown = true;
  }
}

bool Devices::load() {
  StateLock lock;
  list.clear();
  File f = LittleFS.open(DEVICES_PATH, "r");
  if (!f) return true;  // no devices yet is fine
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, f);
  f.close();
  if (err) {
    Serial.printf("[devices] %s unreadable: %s\n", DEVICES_PATH, err.c_str());
    return false;
  }
  for (JsonObject jd : doc.as<JsonArray>()) {
    Device d;
    d.id = jd["id"] | "";
    d.name = jd["name"] | d.id;
    d.type = jd["type"] | "";
    d.host = jd["host"] | "";
    d.pin = jd["pin"] | -1;
    d.boot = jd["boot"] | "off";
    if (d.boot != "last") d.boot = "off";
    if (d.id.length()) list.push_back(d);
  }
  return true;
}

bool Devices::save() const {
  StateLock lock;
  JsonDocument doc;
  JsonArray arr = doc.to<JsonArray>();
  for (const auto& d : list) {
    JsonObject jd = arr.add<JsonObject>();
    jd["id"] = d.id;
    jd["name"] = d.name;
    jd["type"] = d.type;
    if (d.host.length()) jd["host"] = d.host;
    if (d.pin >= 0) jd["pin"] = d.pin;
    if (d.type == "gpio") jd["boot"] = d.boot;
  }
  return saveJsonAtomic(DEVICES_PATH, doc);
}

Device* Devices::find(const String& id) {
  for (auto& d : list)
    if (d.id == id) return &d;
  return nullptr;
}

bool Devices::setState(const String& id, bool on, String& err) {
  Device snapshot;
  {
    StateLock lock;
    Device* d = find(id);
    if (!d) {
      err = "unknown device: " + id;
      return false;
    }
    snapshot = *d;
  }
  if (!command(snapshot, on, err)) return false;
  if (snapshot.type == "gpio" && snapshot.boot == "last") storeLastState(id, on);
  StateLock lock;
  if (Device* d = find(id)) {  // the list may have been edited meanwhile
    d->on = on;
    d->stateKnown = true;
    if (onChange) onChange(*d);
  }
  return true;
}

void Devices::refreshStates() {
  std::vector<Device> snapshot;
  {
    StateLock lock;
    snapshot = list;
  }
  for (const auto& d : snapshot) {
    if (d.type != "tasmota" && d.type != "shelly") continue;
    String body, err;
    bool known = false, on = false;
    if (d.type == "tasmota" && httpGet("http://" + d.host + "/cm?cmnd=Power", &body, err)) {
      known = true;
      on = body.indexOf("\"ON\"") >= 0;
    } else if (d.type == "shelly" && httpGet("http://" + d.host + "/relay/0", &body, err)) {
      known = true;
      on = body.indexOf("\"ison\":true") >= 0;
    }
    StateLock lock;
    Device* current = find(d.id);
    if (!current || (current->stateKnown == known && (!known || current->on == on))) continue;
    current->stateKnown = known;
    if (known) current->on = on;
    if (onChange) onChange(*current);
  }
}
