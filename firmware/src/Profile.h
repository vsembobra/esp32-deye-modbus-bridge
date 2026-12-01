#pragma once
// Profile: a parsed inverter register map (converted solarman YAML -> JSON,
// see tools/yaml2profile.py). Profiles live in /profiles/<name>.json.
//
// Item rules (same semantics as ha-solarman parser):
//   1/3 = unsigned int, 2/4 = signed int (multi-register little-endian words)
//   5 = ASCII, 6 = raw bits, 7 = version string, 8 = datetime, 9 = time HH:MM
//   items with "parts" are composites: sum/sub/mul/div of sub-readings
#include <Arduino.h>
#include <vector>

enum class Platform : uint8_t { Sensor, Number, Select, Switch, Time, DateTime, BinarySensor };

struct LookupEntry {
  bool hasKey = false;   // exact-key entry (writable option)
  long key = 0;
  int bit = -1;          // bit-flag entry (display only, e.g. "Enabled")
  bool bitOr = false;
  String value;
};

struct Range { bool set = false; float min = 0, max = 0, step = 1; };

struct CompositePart {
  std::vector<uint16_t> regs;
  char op = '+';         // '+', '-', '*', '/'
  bool isSigned = false;
  float scale = 0;       // 0 = inherit item scale
};

struct Item {
  // definition
  String key, name, group, uom, cls;
  Platform platform = Platform::Sensor;
  uint8_t rule = 1;
  std::vector<uint16_t> regs;
  float scale = 1, offset = 0, divide = 0;
  bool isSigned = false, magnitude = false, inverted = false, hexFmt = false;
  bool reverseBytes = false;
  int dec = 100;
  String delim = ".", remove;
  uint32_t mask = 0; int bit = -1; uint32_t bitmask = 0;
  uint32_t interval = 60;   // poll interval, seconds
  std::vector<LookupEntry> lookup;
  Range range;              // raw register limits from YAML "range"
  Range config;             // scaled UI/write limits from YAML "configurable"
  long swOn = 1, swOff = 0;
  int swBit = -1;           // switch occupies one bit; preserve all other bits
  std::vector<CompositePart> parts;
  bool writable = false;

  // runtime
  uint32_t lastRead = 0;    // millis of last successful poll
  bool valid = false;       // value/text hold live data
  double value = 0;         // numeric value (scaled)
  String text;              // string value (lookup label, ascii, time, ...)

  bool isNumeric() const { return text.isEmpty() && rule != 5 && rule != 8 && rule != 9 && rule != 7; }
};

struct FlowMap {
  // item keys feeding the dashboard energy-flow card
  std::vector<String> pv, pvParts, battery, grid, load, soc, generator;
};

class Profile {
public:
  // Read base JSON, then apply embedded model overrides (0=LV, 1=HV for p3).
  // onlyKeys keeps just those items (and skips the UI layout): enough to
  // check rules against another profile without a second full copy in RAM.
  bool load(const char* profileName, uint8_t modelVariant = 0,
            const std::vector<String>* onlyKeys = nullptr);
  Item* find(const String& key);
  const char* getName() const { return name.c_str(); }

  String name;
  uint8_t variant = 0;
  FlowMap flow;
  String layoutJson;            // settings pages, proxied to the UI as-is
  std::vector<Item> items;
};
