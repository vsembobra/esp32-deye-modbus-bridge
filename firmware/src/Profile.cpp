#include "Profile.h"
#include "ProfileVariants.generated.h"
#include <LittleFS.h>
#include <ArduinoJson.h>

// Profiles can exceed 100 KB of JSON; parse through a PSRAM-backed document
// and keep only compact C++ structs in internal RAM.
class PsramAllocator : public ArduinoJson::Allocator {
public:
  void* allocate(size_t n) override { return ps_malloc(n); }
  void deallocate(void* p) override { free(p); }
  void* reallocate(void* p, size_t n) override { return ps_realloc(p, n); }
};
static PsramAllocator psramAllocator;

static Platform parsePlatform(const char* p) {
  if (!p) return Platform::Sensor;
  if (!strcmp(p, "number")) return Platform::Number;
  if (!strcmp(p, "select")) return Platform::Select;
  if (!strcmp(p, "switch")) return Platform::Switch;
  if (!strcmp(p, "time")) return Platform::Time;
  if (!strcmp(p, "datetime")) return Platform::DateTime;
  if (!strcmp(p, "binary_sensor")) return Platform::BinarySensor;
  return Platform::Sensor;
}

bool Profile::load(const char* profileName, uint8_t modelVariant,
                   const std::vector<String>* onlyKeys) {
  String path = String("/profiles/") + profileName + ".json";
  File f = LittleFS.open(path, "r");
  if (!f) {
    Serial.printf("[profile] %s not found\n", path.c_str());
    return false;
  }
  JsonDocument doc(&psramAllocator);
  DeserializationError err = deserializeJson(doc, f);
  f.close();
  if (err) {
    Serial.printf("[profile] %s parse error: %s\n", path.c_str(), err.c_str());
    return false;
  }

  // The deltas are compiled into the application so an app-only upgrade also
  // fixes devices retaining the original LV JSON on LittleFS.
  if (modelVariant) {
    const char* json = profileVariants::overrides(profileName, modelVariant);
    if (!json) return false;
    JsonDocument overrides(&psramAllocator);
    if (deserializeJson(overrides, json)) return false;
    for (JsonObject ji : doc["items"].as<JsonArray>()) {
      const char* key = ji["key"] | "";
      for (JsonPair change : overrides[key].as<JsonObject>()) {
        if (change.value().isNull()) ji.remove(change.key());
        else ji[change.key()].set(change.value());
      }
    }
    if (doc.overflowed()) return false;
  }

  name = doc["name"] | profileName;
  variant = modelVariant;
  flow = FlowMap{};
  items.clear();
  if (!onlyKeys) items.reserve(doc["items"].size());

  for (JsonObject ji : doc["items"].as<JsonArray>()) {
    if (onlyKeys) {
      const char* key = ji["key"] | "";
      bool wanted = false;
      for (const auto& candidate : *onlyKeys) if (candidate == key) { wanted = true; break; }
      if (!wanted) continue;
    }
    Item it;
    it.key = ji["key"] | "";
    it.name = ji["name"] | it.key;
    it.group = ji["group"] | "Other";
    it.uom = ji["uom"] | "";
    it.cls = ji["cls"] | "";
    it.platform = parsePlatform(ji["platform"]);
    it.rule = ji["rule"] | 1;
    it.interval = ji["interval"] | 60;
    it.scale = ji["scale"] | 1.0f;
    it.offset = ji["offset"] | 0.0f;
    it.divide = ji["divide"] | 0.0f;
    it.isSigned = ji["signed"] | false;
    it.magnitude = ji["magnitude"] | false;
    it.inverted = ji["inverted"] | false;
    it.hexFmt = ji["hex"] | false;
    it.reverseBytes = ji["reverseBytes"] | false;
    it.dec = ji["dec"] | 100;
    it.delim = ji["delim"] | ".";
    it.remove = ji["remove"] | "";
    it.mask = ji["mask"] | 0u;
    it.bit = ji["bit"] | -1;
    it.bitmask = ji["bitmask"] | 0u;
    it.writable = ji["writable"] | false;

    for (JsonVariant r : ji["regs"].as<JsonArray>()) it.regs.push_back(r.as<uint16_t>());

    for (JsonObject jl : ji["lookup"].as<JsonArray>()) {
      LookupEntry le;
      if (jl["k"].is<JsonArray>()) {
        // multi-key entries ("key": [a, b]) are display-only aliases;
        // keep the first key for write-back
        le.hasKey = true;
        le.key = jl["k"][0].as<long>();
      } else if (jl["k"].is<long>()) {
        le.hasKey = true;
        le.key = jl["k"].as<long>();
      }
      if (jl["bit"].is<int>()) le.bit = jl["bit"].as<int>();
      le.bitOr = jl["or"] | false;
      le.value = jl["v"] | "";
      it.lookup.push_back(le);
    }

    auto parseRange = [&ji](const char* key, Range& range) {
      if (!ji[key].is<JsonObject>()) return;
      range.set = true;
      range.min = ji[key]["min"] | 0.0f;
      range.max = ji[key]["max"] | 0.0f;
      range.step = ji[key]["step"] | 1.0f;
    };
    parseRange("range", it.range);
    parseRange("config", it.config);
    it.swOn = ji["on"] | 1;
    it.swOff = ji["off"] | 0;
    it.swBit = ji["swBit"] | -1;

    for (JsonObject jp : ji["parts"].as<JsonArray>()) {
      CompositePart cp;
      const char* op = jp["op"];
      if (op) {
        if (!strcmp(op, "sub")) cp.op = '-';
        else if (!strcmp(op, "mul")) cp.op = '*';
        else if (!strcmp(op, "div")) cp.op = '/';
      }
      cp.isSigned = jp["signed"] | false;
      cp.scale = jp["scale"] | 0.0f;
      for (JsonVariant r : jp["regs"].as<JsonArray>()) cp.regs.push_back(r.as<uint16_t>());
      it.parts.push_back(std::move(cp));
    }

    items.push_back(std::move(it));
  }

  for (const char* slot : {"pv", "pv_parts", "battery", "grid", "load", "soc", "generator"}) {
    std::vector<String>* dst = nullptr;
    if (!strcmp(slot, "pv")) dst = &flow.pv;
    else if (!strcmp(slot, "pv_parts")) dst = &flow.pvParts;
    else if (!strcmp(slot, "battery")) dst = &flow.battery;
    else if (!strcmp(slot, "grid")) dst = &flow.grid;
    else if (!strcmp(slot, "load")) dst = &flow.load;
    else if (!strcmp(slot, "soc")) dst = &flow.soc;
    else dst = &flow.generator;
    for (JsonVariant k : doc["flow"][slot].as<JsonArray>()) dst->push_back(k.as<String>());
  }

  layoutJson.clear();
  if (!onlyKeys && doc["layout"].is<JsonArray>()) serializeJson(doc["layout"], layoutJson);

  Serial.printf("[profile] %s variant=%u: %u items loaded\n",
                name.c_str(), variant, (unsigned)items.size());
  return true;
}

Item* Profile::find(const String& key) {
  for (auto& it : items)
    if (it.key == key) return &it;
  return nullptr;
}
