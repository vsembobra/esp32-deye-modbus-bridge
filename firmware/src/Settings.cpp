#include "Settings.h"
#include <LittleFS.h>
#include "FsUtil.h"

Settings settings;

static const char* CONFIG_PATH = "/config.json";

static bool validChoice(const String& profile, int variant) {
  if (profile.isEmpty()) return variant == -1;
  if (profile == "auto") return false;
  if (profile == "deye_p3") return variant == 0 || variant == 1;
  return variant == 0;
}

static InverterConfig readInverter(JsonObject inv) {
  InverterConfig c;
  c.name = inv["name"] | "Inverter";
  c.addr = inv["addr"] | 1;
  c.profile = inv["profile"] | "";
  // Old single-phase/custom maps are unambiguous. Old p3 and Auto settings
  // require an explicit choice: never guess the previous battery variant.
  int fallback = inv["variant"].isUnbound() && c.profile.length() &&
      c.profile != "auto" && c.profile != "deye_p3" ? 0 : -1;
  int variant = inv["variant"].is<int>() ? inv["variant"].as<int>() : fallback;
  if (!validChoice(c.profile, variant)) {
    c.profile = "";
    variant = -1;
  }
  c.variant = variant;
  return c;
}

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

  // One gateway serves exactly one inverter. Older configs could list
  // several; keep the first and ignore the rest (logged, never auto-saved).
  JsonArray saved = doc["inverters"].as<JsonArray>();
  if (saved.size() > 0) inverters.push_back(readInverter(saved[0]));
  if (saved.size() > 1)
    Serial.printf("[cfg] %u inverters configured; only the first one is used\n",
                  (unsigned)saved.size());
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
    o["variant"] = c.variant;
  }
}

bool Settings::save() const {
  JsonDocument doc;
  toJson(doc.to<JsonObject>());
  return saveJsonAtomic(CONFIG_PATH, doc);
}

bool Settings::applyJson(JsonObject in, String& err) {
  // Validate before touching anything: fail early, change nothing.
  JsonArray invs = in["inverters"].as<JsonArray>();
  if (invs.isNull() || invs.size() == 0) {
    err = "at least one inverter is required";
    return false;
  }
  if (invs.size() > 1) {
    err = "one gateway serves exactly one inverter";
    return false;
  }
  std::vector<int> addresses;
  for (JsonObject inv : invs) {
    int addr = inv["addr"].is<int>() ? inv["addr"].as<int>() : 0;
    const char* profile = inv["profile"];
    if (addr < 1 || addr > 247) {
      err = "modbus address must be 1..247";
      return false;
    }
    for (int previous : addresses) {
      if (addr == previous) { err = "inverter addresses must be unique"; return false; }
    }
    addresses.push_back(addr);
    if (!inv["variant"].is<int>()) {
      err = "profile variant must be an explicit integer (-1, 0 or 1)";
      return false;
    }
    int variant = inv["variant"].as<int>();
    if (!profile || !validChoice(profile, variant) ||
        (*profile && !LittleFS.exists(String("/profiles/") + profile + ".json"))) {
      err = "select an installed profile and its LV/HV variant, or leave it unconfigured";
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
    inverters.push_back(readInverter(inv));
  }
  if (!save()) {
    err = "failed to write /config.json";
    return false;
  }
  return true;
}
