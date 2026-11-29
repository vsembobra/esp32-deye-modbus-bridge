#include "Settings.h"
#include <LittleFS.h>

Settings settings;

static const char* CONFIG_PATH = "/config.json";

bool Settings::load() {
  inverters.clear();
  File f = LittleFS.open(CONFIG_PATH, "r");
  if (!f) {
    // First boot defaults: one inverter on address 1.
    inverters.push_back(InverterConfig{});
    return false;
  }
  JsonDocument doc;
  if (deserializeJson(doc, f)) {
    f.close();
    return false;
  }
  f.close();

  wifi.ssid = doc["wifi"]["ssid"] | "";
  wifi.pass = doc["wifi"]["pass"] | "";
  tz = doc["tz"] | tz;
  uiPassword = doc["ui_password"] | uiPassword;
  rs485.tx = doc["rs485"]["tx"] | rs485.tx;
  rs485.rx = doc["rs485"]["rx"] | rs485.rx;
  rs485.de = doc["rs485"]["de"] | rs485.de;
  rs485.baud = doc["rs485"]["baud"] | rs485.baud;

  for (JsonObject inv : doc["inverters"].as<JsonArray>()) {
    InverterConfig c;
    c.name = inv["name"] | "Inverter";
    c.addr = inv["addr"] | 1;
    c.profile = inv["profile"] | "auto";
    inverters.push_back(c);
  }
  if (inverters.empty()) inverters.push_back(InverterConfig{});
  return true;
}

void Settings::toJson(JsonObject out) const {
  out["wifi"]["ssid"] = wifi.ssid;
  out["wifi"]["pass"] = wifi.pass;
  out["tz"] = tz;
  out["ui_password"] = uiPassword;
  out["rs485"]["tx"] = rs485.tx;
  out["rs485"]["rx"] = rs485.rx;
  out["rs485"]["de"] = rs485.de;
  out["rs485"]["baud"] = rs485.baud;
  JsonArray arr = out["inverters"].to<JsonArray>();
  for (const auto& c : inverters) {
    JsonObject o = arr.add<JsonObject>();
    o["name"] = c.name;
    o["addr"] = c.addr;
    o["profile"] = c.profile;
  }
}

bool Settings::save() const {
  JsonDocument doc;
  toJson(doc.to<JsonObject>());
  File f = LittleFS.open(CONFIG_PATH, "w");
  if (!f) return false;
  serializeJson(doc, f);
  f.close();
  return true;
}

bool Settings::applyJson(JsonObject in, String& err) {
  // Validate before touching anything: fail early, change nothing.
  JsonArray invs = in["inverters"].as<JsonArray>();
  if (invs.isNull() || invs.size() == 0) {
    err = "at least one inverter is required";
    return false;
  }
  if (invs.size() > 8) {
    err = "max 8 inverters";
    return false;
  }
  for (JsonObject inv : invs) {
    uint8_t addr = inv["addr"] | 0;
    const char* profile = inv["profile"];
    if (addr < 1 || addr > 247) {
      err = "modbus address must be 1..247";
      return false;
    }
    if (!profile || (strcmp(profile, "auto") != 0 &&
                     !LittleFS.exists(String("/profiles/") + profile + ".json"))) {
      err = String("unknown profile: ") + (profile ? profile : "(none)");
      return false;
    }
  }

  wifi.ssid = in["wifi"]["ssid"] | wifi.ssid;
  wifi.pass = in["wifi"]["pass"] | wifi.pass;
  tz = in["tz"] | tz;
  if (in["ui_password"].is<const char*>()) {
    const char* p = in["ui_password"];
    if (strlen(p) >= 4) uiPassword = p;  // ignore empty/too short
  }
  rs485.tx = in["rs485"]["tx"] | rs485.tx;
  rs485.rx = in["rs485"]["rx"] | rs485.rx;
  rs485.de = in["rs485"]["de"] | rs485.de;
  rs485.baud = in["rs485"]["baud"] | rs485.baud;

  inverters.clear();
  for (JsonObject inv : invs) {
    InverterConfig c;
    c.name = inv["name"] | "Inverter";
    c.addr = inv["addr"] | 1;
    c.profile = inv["profile"] | "auto";
    inverters.push_back(c);
  }
  if (!save()) {
    err = "failed to write /config.json";
    return false;
  }
  return true;
}
