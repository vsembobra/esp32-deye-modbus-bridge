#include "WebApi.h"
#include "WebAssets.generated.h"

#include <ArduinoJson.h>
#include <AsyncJson.h>
#include <ESPAsyncWebServer.h>
#include <LittleFS.h>
#include <WiFi.h>
#include <memory>

#include "Auth.h"
#include "Automation.h"
#include "Devices.h"
#include "GpioInputs.h"
#include "GpioPins.h"
#include "Jobs.h"
#include "ModbusEngine.h"
#include "Ota.h"
#include "Settings.h"
#include "StateLock.h"

namespace {

AsyncWebServer server(80);
AsyncWebSocket ws("/ws");
uint32_t restartAt = 0;          // deferred reboot after saving the config
uint32_t lastDeviceRefresh = 0;
volatile bool deviceRefreshQueued = false;
constexpr uint32_t DEVICE_REFRESH_MS = 60000;

// Large JSON documents go to PSRAM.
class PsramAllocator : public ArduinoJson::Allocator {
public:
  void* allocate(size_t n) override {
    void* p = ps_malloc(n);
    return p ? p : malloc(n);  // fallback if PSRAM is absent/misconfigured
  }
  void deallocate(void* p) override { free(p); }
  void* reallocate(void* p, size_t n) override {
    void* q = ps_realloc(p, n);
    return q ? q : realloc(p, n);
  }
};
static PsramAllocator psramAllocator;

void sendError(AsyncWebServerRequest* req, int code, const String& msg) {
  JsonDocument doc;
  doc["ok"] = false;
  doc["error"] = msg;
  AsyncResponseStream* res = req->beginResponseStream("application/json");
  res->setCode(code);
  serializeJson(doc, *res);
  req->send(res);
}

void sendOk(AsyncWebServerRequest* req) {
  AsyncWebServerResponse* res =
      req->beginResponse(200, "application/json", "{\"ok\":true}");
  req->send(res);
}

// Job ids come from the browser so it can wait for the WebSocket result
// before the HTTP answer arrives. Fall back to a local id if absent.
String jobId(const char* requested) {
  static uint32_t counter = 0;
  String id = requested ? requested : "";
  bool valid = id.length() > 0 && id.length() <= 40;
  for (size_t i = 0; valid && i < id.length(); i++) {
    char c = id[i];
    valid = isalnum((unsigned char)c) || c == '-' || c == '_';
  }
  return valid ? id : "srv-" + String(++counter);
}

// Answer 202 at once; the worker reports the outcome later.
void queueJob(AsyncWebServerRequest* req, const String& id, jobs::Work work) {
  if (!jobs::submit(id, std::move(work))) {
    sendError(req, 503, "gateway busy, try again");
    return;
  }
  JsonDocument doc;
  doc["ok"] = true;
  doc["queued"] = true;
  doc["job"] = id;
  AsyncResponseStream* res = req->beginResponseStream("application/json");
  res->setCode(202);
  serializeJson(doc, *res);
  req->send(res);
}

void putJobResult(JsonObject out, const jobs::Result& result) {
  out["success"] = result.ok;
  if (!result.ok) out["error"] = result.error;
  if (result.data.length()) out["data"] = serialized(result.data);
}

// ---------------------------------------------------------------------------
// push over WebSocket
// ---------------------------------------------------------------------------

void pushValues(size_t idx, const std::vector<String>& changed) {
  if (!ws.count()) return;
  InverterRuntime* rt = engine.inv(idx);
  if (!rt) return;
  StateLock lock;
  JsonDocument doc;
  doc["t"] = "vals";
  doc["inv"] = idx;
  JsonObject d = doc["d"].to<JsonObject>();
  JsonObject s = doc["s"].to<JsonObject>();
  for (const String& key : changed) {
    Item* it = rt->profile.find(key);
    if (!it) continue;
    if (!it->valid) {
      s[key] = nullptr;  // explicit "no data"
    } else if (it->text.length()) {
      s[key] = it->text;
    } else {
      d[key] = it->value;
    }
  }
  lock.unlock();
  String out;
  serializeJson(doc, out);
  ws.textAll(out);
}

void pushRead(size_t idx, const String& requestId, bool ok, const String& error) {
  JsonDocument doc;
  doc["t"] = "read";
  doc["inv"] = idx;
  doc["req"] = requestId;
  doc["ok"] = ok;
  if (!ok) doc["error"] = error;
  String out;
  serializeJson(doc, out);
  ws.textAll(out);
}

void pushAck(bool ok, const String& key, const String& msg) {
  JsonDocument doc;
  doc["t"] = "ack";
  doc["ok"] = ok;
  doc["key"] = key;
  doc["msg"] = msg;
  String out;
  serializeJson(doc, out);
  ws.textAll(out);
}

void pushDevice(const Device& d) {
  JsonDocument doc;
  doc["t"] = "dev";
  doc["id"] = d.id;
  doc["on"] = d.on;
  doc["known"] = d.stateKnown;
  String out;
  serializeJson(doc, out);
  ws.textAll(out);
}

void pushInput(const GpioInput& input) {
  JsonDocument doc;
  doc["t"] = "input";
  doc["id"] = input.id;
  doc["state"] = input.state;
  doc["known"] = input.known;
  String out;
  serializeJson(doc, out);
  ws.textAll(out);
}

void pushJob(const String& id, const jobs::Result& result) {
  if (!ws.count()) return;
  JsonDocument doc;
  doc["t"] = "job";
  doc["job"] = id;
  putJobResult(doc.as<JsonObject>(), result);
  String out;
  serializeJson(doc, out);
  ws.textAll(out);
}

// Called by automation with StateLock held.
void pushRule(size_t index, const Rule& rule) {
  const uint32_t now = millis();
  auto name = [](int state) { return state > 0 ? "TRUE" : state == 0 ? "FALSE" : "UNKNOWN"; };
  JsonDocument doc;
  doc["t"] = "rule";
  doc["index"] = index;
  doc["state"] = name(rule.state);
  doc["phase"] = rule.enabled ? automationPhaseName(rule.phase(now)) : "DISABLED";
  doc["remaining_s"] = (rule.remainingMs(now) + 999) / 1000;
  doc["confirmed_state"] = name(rule.confirmedState());
  if (rule.lastRunAt) doc["last_run_s"] = rule.lastRunAt / 1000;
  doc["last_error"] = rule.lastError;
  if (rule.mode == RuleMode::State) doc["failures"] = rule.reconciler.failures();
  String out;
  serializeJson(doc, out);
  ws.textAll(out);
}

// ---------------------------------------------------------------------------
// REST handlers
// ---------------------------------------------------------------------------

void handleState(AsyncWebServerRequest* req) {
  JsonDocument doc;
  doc["ok"] = true;
  doc["uptime_s"] = millis() / 1000;
  doc["ap_mode"] = WiFi.getMode() == WIFI_AP || WiFi.getMode() == WIFI_AP_STA;
  doc["ip"] = WiFi.getMode() == WIFI_AP ? WiFi.softAPIP().toString()
                                        : WiFi.localIP().toString();
  doc["heap"] = ESP.getFreeHeap();
  doc["time_source"] = automationTimeSource();
  ota::status(doc["firmware"].to<JsonObject>());
  JsonArray invs = doc["inverters"].to<JsonArray>();
  StateLock lock;
  for (size_t i = 0; i < engine.count(); i++) {
    InverterRuntime* rt = engine.inv(i);
    JsonObject o = invs.add<JsonObject>();
    o["name"] = rt->cfg.name;
    o["addr"] = rt->cfg.addr;
    o["profile"] = rt->profile.name.length() ? rt->profile.name : rt->cfg.profile;
    o["requested_profile"] = rt->cfg.profile;
    o["variant"] = rt->cfg.variant;
    o["online"] = rt->online;
    o["items"] = rt->profile.items.size();
  }
  lock.unlock();
  AsyncResponseStream* res = req->beginResponseStream("application/json");
  serializeJson(doc, *res);
  req->send(res);
}

void handleProfiles(AsyncWebServerRequest* req) {
  JsonDocument doc;
  JsonArray arr = doc.to<JsonArray>();
  File dir = LittleFS.open("/profiles");
  if (dir) {
    File f;
    while ((f = dir.openNextFile())) {
      String n = f.name();
      if (n.endsWith(".json")) arr.add(n.substring(0, n.length() - 5));
      f.close();
    }
  }
  AsyncResponseStream* res = req->beginResponseStream("application/json");
  serializeJson(doc, *res);
  req->send(res);
}

void handleProfileRecommendation(AsyncWebServerRequest* req, JsonVariant body) {
  if (!body["addr"].is<int>() || body["addr"].as<int>() < 1 || body["addr"].as<int>() > 247) {
    sendError(req, 400, "Modbus address must be 1..247");
    return;
  }
  int addr = body["addr"].as<int>();
  queueJob(req, jobId(body["req"].as<const char*>()), [addr](jobs::Result& result) {
    ProfileRecommendation recommendation;
    if (!engine.recommendProfile(addr, recommendation, result.error)) return;
    JsonDocument doc;
    doc["addr"] = addr;
    doc["profile"] = recommendation.profile;
    doc["variant"] = recommendation.variant;
    doc["device_type"] = recommendation.deviceType;
    serializeJson(doc, result.data);
    result.ok = true;
  });
}

void handleWifiScan(AsyncWebServerRequest* req) {
  if (req->hasParam("start")) {
    // Scanning also works while the setup AP remains available.
    if (WiFi.getMode() == WIFI_AP) WiFi.mode(WIFI_AP_STA);
    WiFi.scanDelete();
    int rc = WiFi.scanNetworks(true, false);  // async; never block the web task
    if (rc == WIFI_SCAN_FAILED) {
      sendError(req, 500, "failed to start Wi-Fi scan");
      return;
    }
  }

  JsonDocument doc;
  doc["ok"] = true;
  int n = WiFi.scanComplete();
  doc["running"] = n == WIFI_SCAN_RUNNING;
  JsonArray networks = doc["networks"].to<JsonArray>();
  if (n >= 0) {
    std::vector<String> seen;
    for (int i = 0; i < n; i++) {
      String ssid = WiFi.SSID(i);
      if (!ssid.length() || std::find(seen.begin(), seen.end(), ssid) != seen.end()) continue;
      seen.push_back(ssid);
      JsonObject network = networks.add<JsonObject>();
      network["ssid"] = ssid;
      network["rssi"] = WiFi.RSSI(i);
      network["secure"] = WiFi.encryptionType(i) != WIFI_AUTH_OPEN;
    }
    WiFi.scanDelete();
  }
  AsyncResponseStream* res = req->beginResponseStream("application/json");
  serializeJson(doc, *res);
  req->send(res);
}

void handleGetConfig(AsyncWebServerRequest* req) {
  JsonDocument doc;
  doc["ok"] = true;
  JsonObject cfg = doc["config"].to<JsonObject>();
  settings.toJson(cfg);
  cfg.remove("ui_password");  // never expose it to the client
  AsyncResponseStream* res = req->beginResponseStream("application/json");
  serializeJson(doc, *res);
  req->send(res);
}

void handlePostConfig(AsyncWebServerRequest* req, JsonVariant body) {
  String err;
  if (!body.is<JsonObject>() || !settings.applyJson(body.as<JsonObject>(), err)) {
    sendError(req, 400, err.length() ? err : "bad config");
    return;
  }
  sendOk(req);
  // Wi-Fi / RS485 / inverter topology all change at boot — keep it simple.
  // Reboot from the main loop so this response is delivered first.
  restartAt = millis() + 700;
  if (!restartAt) restartAt = 1;
}

void handleGetItems(AsyncWebServerRequest* req) {
  size_t idx = req->hasParam("inv") ? req->getParam("inv")->value().toInt() : 0;
  InverterRuntime* rt = engine.inv(idx);
  if (!rt) {
    sendError(req, 404, "unknown inverter");
    return;
  }
  JsonDocument doc(&psramAllocator);
  StateLock lock;  // item values change while the modbus task decodes
  doc["ok"] = true;
  doc["profile"] = rt->profile.name.length() ? rt->profile.name : rt->cfg.profile;
  doc["requested_profile"] = rt->cfg.profile;
  doc["variant"] = rt->cfg.variant;
  doc["name"] = rt->cfg.name;
  if (rt->profile.layoutJson.length())
    doc["layout"] = serialized(rt->profile.layoutJson);
  JsonObject flow = doc["flow"].to<JsonObject>();
  auto putKeys = [&](const char* k, const std::vector<String>& v) {
    JsonArray a = flow[k].to<JsonArray>();
    for (const String& s : v) a.add(s);
  };
  putKeys("pv", rt->profile.flow.pv);
  putKeys("pv_parts", rt->profile.flow.pvParts);
  putKeys("battery", rt->profile.flow.battery);
  putKeys("grid", rt->profile.flow.grid);
  putKeys("load", rt->profile.flow.load);
  putKeys("soc", rt->profile.flow.soc);
  putKeys("generator", rt->profile.flow.generator);

  JsonArray items = doc["items"].to<JsonArray>();
  for (const auto& it : rt->profile.items) {
    JsonObject o = items.add<JsonObject>();
    o["key"] = it.key;
    o["name"] = it.name;
    o["group"] = it.group;
    switch (it.platform) {
      case Platform::Number: o["platform"] = "number"; break;
      case Platform::Select: o["platform"] = "select"; break;
      case Platform::Switch: o["platform"] = "switch"; break;
      case Platform::Time: o["platform"] = "time"; break;
      case Platform::DateTime: o["platform"] = "datetime"; break;
      case Platform::BinarySensor: o["platform"] = "binary_sensor"; break;
      default: o["platform"] = "sensor";
    }
    if (it.uom.length()) o["uom"] = it.uom;
    o["writable"] = it.writable;
    if (it.writable) {
      const Range& limits = it.config.set ? it.config : it.range;
      if (limits.set) {
        float unitScale = it.config.set ? 1.0f : it.scale;
        o["min"] = limits.min * unitScale;
        o["max"] = limits.max * unitScale;
        o["step"] = limits.step * unitScale;
      }
      if (!it.lookup.empty()) {
        JsonArray opts = o["options"].to<JsonArray>();
        for (const auto& le : it.lookup)
          if (le.hasKey) opts.add(le.value);
      }
      if (it.platform == Platform::Switch) {
        o["on_val"] = it.swOn;
        o["off_val"] = it.swOff;
      }
    }
    if (it.valid) {
      if (it.text.length()) o["text"] = it.text;
      else o["value"] = it.value;
    }
  }
  lock.unlock();
  // Large payload (100+ KB for 3-phase maps): serialize once into PSRAM and
  // let the server pull it in TCP-sized chunks. Streaming serializeJson()
  // into AsyncResponseStream buffers everything in internal RAM, and a file
  // copy wore flash and raced between concurrent requests.
  const size_t bytes = measureJson(doc);
  char* raw = static_cast<char*>(ps_malloc(bytes + 1));
  if (!raw) raw = static_cast<char*>(malloc(bytes + 1));
  if (!raw) {
    sendError(req, 503, "out of memory");
    return;
  }
  std::shared_ptr<char> buffer(raw, free);
  serializeJson(doc, buffer.get(), bytes + 1);
  doc.clear();
  Serial.printf("[web] /api/items inv=%u: %u bytes, heap=%u\n", (unsigned)idx,
                (unsigned)bytes, (unsigned)ESP.getFreeHeap());
  AsyncWebServerResponse* res = req->beginResponse(
      "application/json", bytes,
      [buffer, bytes](uint8_t* out, size_t maxLen, size_t index) -> size_t {
        if (index >= bytes) return 0;
        const size_t n = std::min(maxLen, bytes - index);
        memcpy(out, buffer.get() + index, n);
        return n;
      });
  res->addHeader("Cache-Control", "no-cache");
  req->send(res);
}

void handleRead(AsyncWebServerRequest* req, JsonVariant body) {
  size_t idx = body["inv"] | 0;
  const char* requestId = body["req"];
  JsonArray keys = body["keys"].as<JsonArray>();
  if (!requestId || keys.isNull()) {
    sendError(req, 400, "need {inv, req, keys:[...]}");
    return;
  }
  std::vector<String> list;
  for (JsonVariant key : keys) {
    if (!key.is<const char*>()) {
      sendError(req, 400, "every key must be a string");
      return;
    }
    list.push_back(key.as<const char*>());
  }
  String err;
  if (!engine.requestRead(idx, list, requestId, err)) {
    sendError(req, 409, err);
    return;
  }
  JsonDocument doc;
  doc["ok"] = true;
  doc["queued"] = true;
  doc["req"] = requestId;
  AsyncResponseStream* res = req->beginResponseStream("application/json");
  serializeJson(doc, *res);
  req->send(res);
}

void handleWrite(AsyncWebServerRequest* req, JsonVariant body) {
  size_t idx = body["inv"] | 0;
  const char* key = body["key"];
  if (!key || body["value"].isNull()) {
    sendError(req, 400, "need {inv, key, value}");
    return;
  }
  if (!engine.inv(idx)) {
    sendError(req, 404, "unknown inverter");
    return;
  }
  // The request body is freed after this handler: keep a private copy.
  auto value = std::make_shared<JsonDocument>();
  value->set(body["value"]);
  String itemKey = key;
  queueJob(req, jobId(body["req"].as<const char*>()), [idx, itemKey, value](jobs::Result& result) {
    result.ok = engine.writeItem(idx, itemKey, value->as<JsonVariant>(), result.error);
    pushAck(result.ok, itemKey, result.ok ? "written and verified" : result.error);
  });
}

void devicesToJson(JsonArray out) {
  StateLock lock;
  for (const auto& d : devices.list) {
    JsonObject o = out.add<JsonObject>();
    o["id"] = d.id;
    o["name"] = d.name;
    o["type"] = d.type;
    if (d.host.length()) o["host"] = d.host;
    if (d.pin >= 0) o["pin"] = d.pin;
    if (d.type == "gpio") o["boot"] = d.boot;
    o["on"] = d.on;
    o["known"] = d.stateKnown;
  }
}

// Network relay states are read in the background, never in a web handler:
// one unreachable relay used to block async_tcp long enough to reboot.
void queueDeviceRefresh() {
  if (deviceRefreshQueued) return;
  deviceRefreshQueued = true;
  lastDeviceRefresh = millis();
  if (!jobs::submit("", [](jobs::Result&) {
        devices.refreshStates();
        deviceRefreshQueued = false;
      }))
    deviceRefreshQueued = false;
}

void handleGetDevices(AsyncWebServerRequest* req) {
  queueDeviceRefresh();  // fresh states arrive as "dev" WebSocket messages
  JsonDocument doc;
  doc["ok"] = true;
  devicesToJson(doc["devices"].to<JsonArray>());
  AsyncResponseStream* res = req->beginResponseStream("application/json");
  serializeJson(doc, *res);
  req->send(res);
}

void handlePostDevices(AsyncWebServerRequest* req, JsonVariant body) {
  JsonArray arr = body["devices"].as<JsonArray>();
  if (arr.isNull()) {
    sendError(req, 400, "need {devices:[...]}");
    return;
  }
  if (arr.size() > 32) {
    sendError(req, 400, "too many devices (maximum 32)");
    return;
  }
  StateLock lock;
  std::vector<Device> next;
  for (JsonObject jd : arr) {
    Device d;
    d.id = jd["id"] | "";
    d.name = jd["name"] | d.id;
    d.type = jd["type"] | "";
    d.host = jd["host"] | "";
    d.pin = d.type == "gpio" ? jd["pin"] | -1 : -1;
    d.boot = jd["boot"] | "off";
    if (d.boot != "off" && d.boot != "last") {
      sendError(req, 400, "boot must be off or last");
      return;
    }
    if (!d.id.length() || d.id.length() > 60 || d.name.length() > 60 ||
        (d.type != "tasmota" && d.type != "shelly" && d.type != "gpio")) {
      sendError(req, 400, "each device needs a valid id, name and type");
      return;
    }
    if (d.type != "gpio") {
      bool validHost = d.host.length() > 0 && d.host.length() <= 128;
      for (size_t i = 0; i < d.host.length(); i++) {
        char c = d.host[i];
        if (isspace((unsigned char)c) || c == '/' || c == '?' || c == '#') validHost = false;
      }
      if (!validHost) {
        sendError(req, 400, "network device needs a valid IP address or hostname");
        return;
      }
      d.pin = -1;
    } else {
      d.host = "";
      if (!usableGpioPin(d.pin, settings.rs485.tx, settings.rs485.rx, settings.rs485.de) ||
          inputs.pinUsed(d.pin)) {
        sendError(req, 400, "unsafe or busy GPIO output pin: " + String(d.pin));
        return;
      }
    }
    for (const auto& existing : next) {
      if (existing.id == d.id || (d.type == "gpio" && existing.pin == d.pin)) {
        sendError(req, 400, "device ids and GPIO output pins must be unique");
        return;
      }
    }
    if (Device* old = devices.find(d.id)) {
      d.on = old->on;
      d.stateKnown = old->stateKnown;
    }
    next.push_back(std::move(d));
  }

  // Removing or renaming an actuator must not silently break an existing rule.
  for (const auto& old : devices.list) {
    bool present = false;
    for (const auto& d : next) if (d.id == old.id) { present = true; break; }
    if (!present && automation.usesDevice(old.id)) {
      sendError(req, 409, "device is used by an automation rule: " + old.id);
      return;
    }
  }

  std::vector<Device> previous = devices.list;
  devices.list = std::move(next);
  if (!devices.save()) {
    devices.list = std::move(previous);
    sendError(req, 500, "failed to save /devices.json");
    return;
  }
  for (const auto& old : previous) {
    if (old.type != "gpio") continue;
    bool stillUsed = false;
    for (const auto& d : devices.list)
      if (d.type == "gpio" && d.pin == old.pin) { stillUsed = true; break; }
    if (!stillUsed && usableGpioPin(old.pin, settings.rs485.tx,
                                    settings.rs485.rx, settings.rs485.de)) pinMode(old.pin, INPUT);
  }
  devices.configureOutputs();  // new GPIO outputs work at once, no reboot
  lock.unlock();
  sendOk(req);
}

void handleDeviceToggle(AsyncWebServerRequest* req, JsonVariant body) {
  const char* id = body["id"];
  if (!id || body["on"].isNull()) {
    sendError(req, 400, "need {id, on}");
    return;
  }
  String deviceId = id;
  bool on = body["on"].as<bool>();
  queueJob(req, jobId(body["req"].as<const char*>()), [deviceId, on](jobs::Result& result) {
    result.ok = devices.setState(deviceId, on, result.error);
  });
}

void handleGetInputs(AsyncWebServerRequest* req) {
  JsonDocument doc;
  doc["ok"] = true;
  {
    StateLock lock;
    inputs.toJson(doc["inputs"].to<JsonArray>());
  }
  AsyncResponseStream* res = req->beginResponseStream("application/json");
  serializeJson(doc, *res);
  req->send(res);
}

void handlePostInputs(AsyncWebServerRequest* req, JsonVariant body) {
  JsonArray arr = body["inputs"].as<JsonArray>();
  String err;
  if (arr.isNull()) {
    sendError(req, 400, "need {inputs:[...]}");
    return;
  }
  StateLock lock;
  for (const auto& old : inputs.list) {
    bool present = false;
    for (JsonObject input : arr) {
      if (old.id == (input["id"] | "")) { present = true; break; }
    }
    if (!present && automation.usesInput(old.id)) {
      sendError(req, 409, "GPIO input is used by an automation rule: " + old.id);
      return;
    }
  }
  if (!inputs.applyJson(arr, err)) {
    sendError(req, 400, err);
    return;
  }
  lock.unlock();
  sendOk(req);
}

void handleExpression(AsyncWebServerRequest* req, JsonVariant body) {
  if (!body["expression"].is<const char*>()) {
    sendError(req, 400, "need {inv, expression}");
    return;
  }
  Value value;
  String err;
  if (!automation.preview(body["inv"] | 0, body["expression"].as<const char*>(), value, err)) {
    sendError(req, 400, err);
    return;
  }
  JsonDocument doc;
  doc["ok"] = true;
  doc["state"] = value.type == ValueType::Unknown ? "UNKNOWN" :
                 value.number != 0 ? "TRUE" : "FALSE";
  AsyncResponseStream* res = req->beginResponseStream("application/json");
  serializeJson(doc, *res);
  req->send(res);
}

// Dry run for the rule editor: validation + what each action would do.
void handleValidateRule(AsyncWebServerRequest* req, JsonVariant body) {
  JsonObject rule = body["rule"];
  if (rule.isNull()) {
    sendError(req, 400, "need {rule:{...}}");
    return;
  }
  JsonDocument doc;
  JsonObject out = doc.to<JsonObject>();
  String err;
  if (!automation.validate(rule, out, err)) {
    sendError(req, 400, err);
    return;
  }
  doc["ok"] = true;
  AsyncResponseStream* res = req->beginResponseStream("application/json");
  serializeJson(doc, *res);
  req->send(res);
}

// Which saved rules would stop working with another inverter type. The
// candidate profile is read from LittleFS on the worker task, limited to the
// items the rules use, so the active profile stays the only full copy.
void handleCheckProfile(AsyncWebServerRequest* req, JsonVariant body) {
  String profile = body["profile"] | "";
  int variant = body["variant"].is<int>() ? body["variant"].as<int>() : -1;
  if (!profile.length() || variant < 0 || variant > 1 ||
      (profile != "deye_p3" && variant != 0) ||
      !LittleFS.exists(String("/profiles/") + profile + ".json")) {
    sendError(req, 400, "select an installed profile and its variant");
    return;
  }
  queueJob(req, jobId(body["req"].as<const char*>()), [profile, variant](jobs::Result& result) {
    const std::vector<String> keys = automation.referencedKeys();
    Profile candidate;
    if (!candidate.load(profile.c_str(), (uint8_t)variant, &keys)) {
      result.error = "failed to load profile " + profile;
      return;
    }
    JsonDocument doc;
    doc["profile"] = profile;
    doc["variant"] = variant;
    automation.checkProfile(candidate, doc["rules"].to<JsonArray>());
    serializeJson(doc, result.data);
    result.ok = true;
  });
}

void handleGetAutomation(AsyncWebServerRequest* req) {
  JsonDocument doc(&psramAllocator);
  doc["ok"] = true;
  automation.toJson(doc["rules"].to<JsonArray>());
  AsyncResponseStream* res = req->beginResponseStream("application/json");
  serializeJson(doc, *res);
  req->send(res);
}

void handlePostAutomation(AsyncWebServerRequest* req, JsonVariant body) {
  JsonArray arr = body["rules"].as<JsonArray>();
  if (arr.isNull()) {
    sendError(req, 400, "need {rules:[...]}");
    return;
  }
  String err;
  std::vector<String> warnings;
  if (!automation.applyJson(arr, err, &warnings)) {
    sendError(req, 400, err);
    return;
  }
  JsonDocument doc;
  doc["ok"] = true;
  JsonArray list = doc["warnings"].to<JsonArray>();
  for (const auto& warning : warnings) list.add(warning);
  AsyncResponseStream* res = req->beginResponseStream("application/json");
  serializeJson(doc, *res);
  req->send(res);
}

// ---------------------------------------------------------------------------
// login
// ---------------------------------------------------------------------------

String sessionToken(AsyncWebServerRequest* req) {
  return req->hasHeader("Cookie") ? auth::cookieValue(req->header("Cookie"), auth::COOKIE) : "";
}

String sessionCookie(const String& token) {
  // HttpOnly: scripts cannot read it. SameSite=Strict: other sites cannot
  // make the browser send it (CSRF). No Secure flag: the UI is plain HTTP.
  return String(auth::COOKIE) + "=" + token +
         (token.length() ? "; Max-Age=31536000" : "; Max-Age=0") +
         "; Path=/; HttpOnly; SameSite=Strict";
}

void sendSession(AsyncWebServerRequest* req, auth::Status status, const String& cookieToken,
                 bool setCookie) {
  JsonDocument doc;
  doc["ok"] = true;
  doc["logged_in"] = status != auth::Status::None;
  doc["must_change"] = status == auth::Status::MustChange;
  if (status != auth::Status::None) doc["user"] = auth::user();
  AsyncResponseStream* res = req->beginResponseStream("application/json");
  res->addHeader("Cache-Control", "no-store");
  if (setCookie) res->addHeader("Set-Cookie", sessionCookie(cookieToken));
  serializeJson(doc, *res);
  req->send(res);
}

void handleSession(AsyncWebServerRequest* req) {
  sendSession(req, auth::check(sessionToken(req)), "", false);
}

void handleLogin(AsyncWebServerRequest* req, JsonVariant body) {
  String token, err;
  if (!auth::login(body["user"] | "", body["password"] | "", token, err)) {
    sendError(req, 401, err);
    return;
  }
  sendSession(req, auth::check(token), token, true);
}

void handleLogout(AsyncWebServerRequest* req) {
  auth::logout(sessionToken(req));
  sendSession(req, auth::Status::None, "", true);
}

void handlePassword(AsyncWebServerRequest* req, JsonVariant body) {
  String token, err;
  if (!auth::change(sessionToken(req), body["current"] | "", body["user"] | "",
                    body["password"] | "", token, err)) {
    sendError(req, 400, err);
    return;
  }
  sendSession(req, auth::Status::Valid, token, true);
}

// ---------------------------------------------------------------------------
// firmware update (OTA)
// ---------------------------------------------------------------------------

// One upload at a time. The upload callback runs while the body arrives,
// before the login middleware, so it checks the session itself.
AsyncWebServerRequest* firmwareOwner = nullptr;
String firmwareError;
bool firmwareReady = false;

void onFirmwareUpload(AsyncWebServerRequest* req, const String&, size_t index,
                      uint8_t* data, size_t len, bool final) {
  if (index == 0) {
    if (firmwareOwner && firmwareOwner != req) return;  // another upload owns it
    firmwareOwner = req;
    firmwareError = "";
    firmwareReady = false;
    if (auth::check(sessionToken(req)) != auth::Status::Valid) {
      firmwareError = "login_required";
      return;
    }
    if (!ota::uploadBegin(0, firmwareError)) return;
    req->onDisconnect([req]() {
      if (firmwareOwner != req) return;
      if (ota::uploading()) {
        ota::uploadAbort();
        Serial.println("[ota] upload aborted: connection closed");
      }
      firmwareOwner = nullptr;
    });
  }
  if (firmwareOwner != req || firmwareError.length()) return;
  if (len && !ota::uploadWrite(data, len, firmwareError)) return;
  if (final) firmwareReady = ota::uploadEnd(firmwareError);
}

void handleFirmwareDone(AsyncWebServerRequest* req) {
  if (firmwareOwner != req) {
    sendError(req, 409, ota::uploading() ? "another firmware upload is in progress"
                                         : "no firmware file received");
    return;
  }
  firmwareOwner = nullptr;
  if (!firmwareReady) {
    if (ota::uploading()) ota::uploadAbort();
    sendError(req, firmwareError == "login_required" ? 401 : 400,
              firmwareError.length() ? firmwareError : "upload incomplete");
    return;
  }
  JsonDocument doc;
  doc["ok"] = true;
  doc["rebooting"] = true;
  AsyncResponseStream* res = req->beginResponseStream("application/json");
  serializeJson(doc, *res);
  req->send(res);
  restartAt = millis() + 1500;  // let the response reach the browser first
  if (!restartAt) restartAt = 1;
}

void handleFirmwarePrevious(AsyncWebServerRequest* req) {
  String err;
  if (!ota::selectPrevious(err)) {
    sendError(req, 400, err);
    return;
  }
  sendOk(req);
  restartAt = millis() + 1000;
  if (!restartAt) restartAt = 1;
}

// Every /api/* request and the /ws upgrade need a session, except the
// login endpoints. A default password only allows setting a new one.
void requireLogin(AsyncWebServerRequest* req, ArMiddlewareNext next) {
  const String& url = req->url();
  const bool guarded = url.startsWith("/api/") || url == "/ws";
  if (!guarded || url == "/api/login" || url == "/api/session") return next();
  const auth::Status status = auth::check(sessionToken(req));
  if (status == auth::Status::None) return sendError(req, 401, "login_required");
  if (status == auth::Status::MustChange && url != "/api/password" && url != "/api/logout")
    return sendError(req, 403, "password_change_required");
  next();
}

// ---------------------------------------------------------------------------
// setup
// ---------------------------------------------------------------------------

bool pollInBackground(size_t idx, const Item& item) {
  InverterRuntime* rt = engine.inv(idx);
  if (!rt) return false;
  if (item.key == INVERTER_CLOCK_KEY) return true;  // fallback clock without NTP
  const auto& flow = rt->profile.flow;
  const std::vector<String>* flowKeys[] = {
    &flow.pv, &flow.pvParts, &flow.battery, &flow.grid,
    &flow.load, &flow.soc, &flow.generator,
  };
  for (const auto* keys : flowKeys) {
    if (std::find(keys->begin(), keys->end(), item.key) != keys->end()) return true;
  }
  for (const auto& rule : automation.rules) {
    if (!rule.enabled) continue;
    for (const auto& condition : rule.when) {
      if (condition.inv == idx && condition.key == item.key) return true;
    }
    if (rule.expressionRule && rule.inv == idx) {
      for (const String& variable : rule.expression.variables())
        if (variable == item.key) return true;
    }
  }
  return false;
}

void onWsEvent(AsyncWebSocket*, AsyncWebSocketClient* client,
               AwsEventType type, void* arg, uint8_t* data, size_t len) {
  if (type == WS_EVT_CONNECT) {
    Serial.printf("[ws] client connected, %u total\n", ws.count());
    return;
  }
  if (type == WS_EVT_DISCONNECT) {
    engine.removeSubscription(client->id());
    return;
  }
  if (type != WS_EVT_DATA) return;
  AwsFrameInfo* info = static_cast<AwsFrameInfo*>(arg);
  if (!info || !info->final || info->opcode != WS_TEXT || info->index != 0 || info->len != len)
    return;

  JsonDocument doc;
  if (deserializeJson(doc, data, len) != DeserializationError::Ok) return;
  if (doc["t"] != "sub" || !doc["groups"].is<JsonArray>()) return;
  size_t idx = doc["inv"] | 0;
  std::vector<String> groups;
  for (JsonVariant group : doc["groups"].as<JsonArray>()) {
    if (group.is<const char*>() && groups.size() < 64)
      groups.push_back(group.as<const char*>());
  }
  engine.setSubscription(client->id(), idx, groups);
}

}  // namespace

void webapi::begin() {
  engine.onValues = pushValues;
  engine.shouldPoll = pollInBackground;
  engine.fastPoll = [](size_t idx, const Item& item) { return automation.pollsWrite(idx, item.key); };
  engine.onRead = pushRead;
  jobs::onDone = pushJob;
  devices.onChange = pushDevice;
  inputs.onChange = pushInput;
  automation.onRule = pushRule;

  server.addMiddleware(requireLogin);
  ws.onEvent(onWsEvent);
  server.addHandler(&ws);
  server.on("/api/session", HTTP_GET, handleSession);
  server.on("/api/firmware-previous", HTTP_POST, handleFirmwarePrevious);
  server.on("/api/firmware", HTTP_POST, handleFirmwareDone, onFirmwareUpload);
  server.on("/api/logout", HTTP_POST, handleLogout);

  server.on("/api/rs485test", HTTP_GET, [](AsyncWebServerRequest* req) {
    const char* requested = req->hasParam("req") ? req->getParam("req")->value().c_str() : nullptr;
    queueJob(req, jobId(requested), [](jobs::Result& result) {
      String report;
      bool echo = engine.loopTest(report);
      JsonDocument doc;
      doc["echo"] = echo;
      doc["report"] = report;
      serializeJson(doc, result.data);
      result.ok = true;  // the test ran; "echo" carries its outcome
    });
  });
  server.on("/api/job", HTTP_GET, [](AsyncWebServerRequest* req) {
    String id = req->hasParam("id") ? req->getParam("id")->value() : "";
    jobs::Result result;
    jobs::Status status = jobs::status(id, result);
    if (status == jobs::Status::Unknown) {
      sendError(req, 404, "unknown or expired job");
      return;
    }
    JsonDocument doc;
    doc["ok"] = true;
    doc["job"] = id;
    doc["done"] = status == jobs::Status::Done;
    if (status == jobs::Status::Done) putJobResult(doc.as<JsonObject>(), result);
    AsyncResponseStream* res = req->beginResponseStream("application/json");
    res->addHeader("Cache-Control", "no-store");
    serializeJson(doc, *res);
    req->send(res);
  });
  server.on("/api/state", HTTP_GET, handleState);
  server.on("/api/profiles", HTTP_GET, handleProfiles);
  server.on("/api/wifiscan", HTTP_GET, handleWifiScan);
  server.on("/api/config", HTTP_GET, handleGetConfig);
  server.on("/api/items", HTTP_GET, handleGetItems);
  server.on("/api/devices", HTTP_GET, handleGetDevices);
  server.on("/api/inputs", HTTP_GET, handleGetInputs);
  server.on("/api/automation", HTTP_GET, handleGetAutomation);

  auto jsonPost = [](const char* uri, ArJsonRequestHandlerFunction fn, size_t maxLen) {
    AsyncCallbackJsonWebHandler* h = new AsyncCallbackJsonWebHandler(uri, fn);
    h->setMaxContentLength(maxLen);
    server.addHandler(h);
  };
  jsonPost("/api/config", [](AsyncWebServerRequest* r, JsonVariant v) { handlePostConfig(r, v); }, 8192);
  jsonPost("/api/profile-recommendation", [](AsyncWebServerRequest* r, JsonVariant v) {
    handleProfileRecommendation(r, v);
  }, 128);
  jsonPost("/api/login", [](AsyncWebServerRequest* r, JsonVariant v) { handleLogin(r, v); }, 512);
  jsonPost("/api/password", [](AsyncWebServerRequest* r, JsonVariant v) { handlePassword(r, v); }, 512);
  jsonPost("/api/unlock", [](AsyncWebServerRequest* r, JsonVariant v) {
    bool ok = v["password"].is<const char*>() &&
              settings.uiPassword == v["password"].as<const char*>();
    JsonDocument doc;
    doc["ok"] = ok;
    AsyncResponseStream* res = r->beginResponseStream("application/json");
    if (!ok) res->setCode(403);
    serializeJson(doc, *res);
    r->send(res);
  }, 256);
  jsonPost("/api/read", [](AsyncWebServerRequest* r, JsonVariant v) { handleRead(r, v); }, 8192);
  jsonPost("/api/write", [](AsyncWebServerRequest* r, JsonVariant v) { handleWrite(r, v); }, 1024);
  jsonPost("/api/devices", [](AsyncWebServerRequest* r, JsonVariant v) { handlePostDevices(r, v); }, 8192);
  jsonPost("/api/device", [](AsyncWebServerRequest* r, JsonVariant v) { handleDeviceToggle(r, v); }, 1024);
  jsonPost("/api/inputs", [](AsyncWebServerRequest* r, JsonVariant v) { handlePostInputs(r, v); }, 8192);
  jsonPost("/api/expression", [](AsyncWebServerRequest* r, JsonVariant v) { handleExpression(r, v); }, 1024);
  jsonPost("/api/automation/validate", [](AsyncWebServerRequest* r, JsonVariant v) {
    handleValidateRule(r, v);
  }, 4096);
  jsonPost("/api/automation/check-profile", [](AsyncWebServerRequest* r, JsonVariant v) {
    handleCheckProfile(r, v);
  }, 256);
  jsonPost("/api/automation", [](AsyncWebServerRequest* r, JsonVariant v) { handlePostAutomation(r, v); }, 16384);
  // browser-side diagnostics: JS errors land in the serial log
  jsonPost("/api/log", [](AsyncWebServerRequest* r, JsonVariant v) {
    Serial.printf("[ui] %s\n", v["msg"] | "?");
    r->send(r->beginResponse(200, "application/json", "{\"ok\":true}"));
  }, 1024);

  // Ship the UI with the application so app-only updates also deliver new
  // controls while preserving config, rules and profiles stored on LittleFS.
  auto sendAsset = [](AsyncWebServerRequest* req, const embeddedWeb::Asset* asset) {
    auto* response = req->beginResponse(200, asset->mime, asset->data, asset->size);
    response->addHeader("Content-Encoding", "gzip");
    response->addHeader("Cache-Control", "no-cache");
    req->send(response);
  };
  server.on("/", HTTP_GET, [sendAsset](AsyncWebServerRequest* req) {
    sendAsset(req, embeddedWeb::find("/"));
  });
  for (const auto& asset : embeddedWeb::assets) {
    server.on(asset.path, HTTP_GET, [asset, sendAsset](AsyncWebServerRequest* req) {
      sendAsset(req, &asset);
    });
  }
  server.onNotFound([sendAsset](AsyncWebServerRequest* req) {
    if (req->url().startsWith("/api/")) {
      sendError(req, 404, "unknown endpoint");
    } else {
      sendAsset(req, embeddedWeb::find("/"));
    }
  });

  server.begin();
  Serial.println("[web] server started on :80");
}

void webapi::loop() {
  ws.cleanupClients();
  const uint32_t now = millis();
  if (restartAt && (int32_t)(now - restartAt) >= 0) {
    Serial.println("[web] restarting after configuration change");
    delay(100);
    ESP.restart();
  }
  if (now - lastDeviceRefresh >= DEVICE_REFRESH_MS) queueDeviceRefresh();
}
