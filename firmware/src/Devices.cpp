#include "Devices.h"
#include <LittleFS.h>
#include <HTTPClient.h>

Devices devices;

static const char* DEVICES_PATH = "/devices.json";

bool Devices::begin() {
  if (!load()) return false;
  for (auto& d : list) {
    if (d.type == "gpio" && d.pin >= 0) {
      pinMode(d.pin, OUTPUT);
      digitalWrite(d.pin, d.on ? HIGH : LOW);
      d.stateKnown = true;
    }
  }
  return true;
}

bool Devices::load() {
  list.clear();
  File f = LittleFS.open(DEVICES_PATH, "r");
  if (!f) return true;  // no devices yet is fine
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, f);
  f.close();
  if (err) return false;
  for (JsonObject jd : doc.as<JsonArray>()) {
    Device d;
    d.id = jd["id"] | "";
    d.name = jd["name"] | d.id;
    d.type = jd["type"] | "";
    d.host = jd["host"] | "";
    d.pin = jd["pin"] | -1;
    d.on = jd["on"] | false;
    if (d.id.length()) list.push_back(d);
  }
  return true;
}

bool Devices::save() const {
  JsonDocument doc;
  JsonArray arr = doc.to<JsonArray>();
  for (const auto& d : list) {
    JsonObject jd = arr.add<JsonObject>();
    jd["id"] = d.id;
    jd["name"] = d.name;
    jd["type"] = d.type;
    jd["host"] = d.host;
    if (d.pin >= 0) jd["pin"] = d.pin;
    jd["on"] = d.on;
  }
  File f = LittleFS.open(DEVICES_PATH, "w");
  if (!f) return false;
  serializeJson(doc, f);
  f.close();
  return true;
}

Device* Devices::find(const String& id) {
  for (auto& d : list)
    if (d.id == id) return &d;
  return nullptr;
}

static bool httpGet(const String& url, String* body, String& err) {
  HTTPClient http;
  http.setTimeout(3000);
  if (!http.begin(url)) {
    err = "bad url";
    return false;
  }
  int code = http.GET();
  if (body && code > 0) *body = http.getString();
  http.end();
  if (code != 200) {
    err = "HTTP " + String(code);
    return false;
  }
  return true;
}

bool Devices::setState(const String& id, bool on, String& err) {
  Device* d = find(id);
  if (!d) {
    err = "unknown device: " + id;
    return false;
  }
  bool ok = false;
  if (d->type == "gpio") {
    if (d->pin < 0) {
      err = "gpio pin not set";
      return false;
    }
    digitalWrite(d->pin, on ? HIGH : LOW);
    ok = true;
  } else if (d->type == "tasmota") {
    ok = httpGet("http://" + d->host + "/cm?cmnd=Power%20" + (on ? "On" : "Off"),
                 nullptr, err);
  } else if (d->type == "shelly") {
    ok = httpGet("http://" + d->host + "/relay/0?turn=" + (on ? "on" : "off"),
                 nullptr, err);
  } else {
    err = "unknown device type: " + d->type;
    return false;
  }
  if (ok) {
    d->on = on;
    d->stateKnown = true;
    if (onChange) onChange(*d);
  }
  return ok;
}

void Devices::queryState(Device& d) {
  String body, err;
  if (d.type == "tasmota") {
    if (httpGet("http://" + d.host + "/cm?cmnd=Power", &body, err)) {
      d.on = body.indexOf("\"ON\"") >= 0;
      d.stateKnown = true;
    }
  } else if (d.type == "shelly") {
    if (httpGet("http://" + d.host + "/relay/0", &body, err)) {
      d.on = body.indexOf("\"ison\":true") >= 0;
      d.stateKnown = true;
    }
  }
  // gpio state is tracked locally, nothing to query
}
