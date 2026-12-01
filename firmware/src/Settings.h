#pragma once
// Settings: persistent device configuration stored in /config.json on LittleFS.
// Wi-Fi, RS485 pins and the list of inverters (modbus address + profile name).
#include <Arduino.h>
#include <ArduinoJson.h>
#include <vector>

struct WifiConfig {
  String ssid;
  String pass;
};

struct Rs485Config {
  int tx = 17;
  int rx = 18;
  int de = 8;
  uint32_t baud = 9600;
};

struct InverterConfig {
  String name = "Inverter";
  uint8_t addr = 1;            // modbus slave address
  String profile;             // explicit JSON map; empty until selected in System
  int8_t variant = -1;         // -1 unconfigured; 0 base/LV, 1 p3 HV
};

class Settings {
public:
  WifiConfig wifi;
  Rs485Config rs485;
  String tz = "UTC0";           // POSIX TZ, e.g. "MSK-3" (needed for time-window rules)
  String uiPassword = "1234";   // unlocks password-protected settings pages
  std::vector<InverterConfig> inverters;  // exactly one: one gateway per inverter

  bool load();                 // /config.json -> fields (defaults if missing)
  bool save() const;
  void toJson(JsonObject out) const;
  bool applyJson(JsonObject in, String& err);  // validate + replace + save
};

extern Settings settings;
