#include "WebApi.h"
#include "WebAssets.generated.h"

#include <ArduinoJson.h>
#include <AsyncJson.h>
#include <ESPAsyncWebServer.h>
#include <LittleFS.h>
#include <WiFi.h>

#include "Automation.h"
#include "Devices.h"
#include "GpioInputs.h"
#include "GpioPins.h"
#include "ModbusEngine.h"
#include "Settings.h"

namespace {

AsyncWebServer server(80);
AsyncWebSocket ws("/ws");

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

// ---------------------------------------------------------------------------
// push over WebSocket
// ---------------------------------------------------------------------------

void pushValues(size_t idx, const std::vector<String>& changed) {
  if (!ws.count()) return;
  InverterRuntime* rt = engine.inv(idx);
  if (!rt) return;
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

void pushRule(size_t index, const Rule& rule) {
  JsonDocument doc;
  doc["t"] = "rule";
  doc["index"] = index;
  doc["state"] = rule.state > 0 ? "TRUE" : rule.state == 0 ? "FALSE" : "UNKNOWN";
  doc["phase"] = rule.enabled
      ? automationPhaseName(rule.machine.phase(millis(), rule.timing())) : "DISABLED";
  doc["remaining_s"] = (rule.machine.remainingMs(millis(), rule.timing()) + 999) / 1000;
  doc["confirmed_state"] = rule.machine.confirmedState() > 0 ? "TRUE" :
      rule.machine.confirmedState() == 0 ? "FALSE" : "UNKNOWN";
  if (rule.lastRunAt) doc["last_run_s"] = rule.lastRunAt / 1000;
  doc["last_error"] = rule.lastError;
  doc["gpio_level"] = rule.gpioLevel;
  doc["restore_pending"] = rule.enabled && rule.restorePending;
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
  JsonArray invs = doc["inverters"].to<JsonArray>();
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
  ProfileRecommendation recommendation;
  String err;
  if (!engine.recommendProfile(addr, recommendation, err)) {
    sendError(req, 503, err);
    return;
  }
  JsonDocument doc;
  doc["ok"] = true;
  doc["addr"] = addr;
  doc["profile"] = recommendation.profile;
  doc["variant"] = recommendation.variant;
  doc["device_type"] = recommendation.deviceType;
  auto* response = req->beginResponseStream("application/json");
  response->addHeader("Cache-Control", "no-store");
  serializeJson(doc, *response);
  req->send(response);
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
  delay(300);
  ESP.restart();
}

void handleGetItems(AsyncWebServerRequest* req) {
  size_t idx = req->hasParam("inv") ? req->getParam("inv")->value().toInt() : 0;
  InverterRuntime* rt = engine.inv(idx);
  if (!rt) {
    sendError(req, 404, "unknown inverter");
    return;
  }
  JsonDocument doc(&psramAllocator);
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
  // Large payload: serialize into a LittleFS file and serve it as a file
  // response (chunked, TCP-acked). Streaming serializeJson() directly into
  // AsyncResponseStream trips the task watchdog on slow clients, and a big
  // String-based AsyncBasicResponse was observed to arrive truncated.
  String path = String("/items") + (unsigned)idx + ".json";
  size_t bytes = measureJson(doc);
  File f = LittleFS.open(path, "w");
  if (!f) {
    sendError(req, 500, "fs write failed");
    return;
  }
  serializeJson(doc, f);
  f.close();
  doc.clear();
  Serial.printf("[web] /api/items inv=%u: %u bytes, heap=%u\n", (unsigned)idx,
                (unsigned)bytes, (unsigned)ESP.getFreeHeap());
  AsyncWebServerResponse* res = req->beginResponse(LittleFS, path, "application/json");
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
  String err;
  bool ok = engine.writeItem(idx, key, body["value"], err);
  pushAck(ok, key, ok ? "written and verified" : err);
  if (ok) {
    // show the new value immediately, not after the item's next poll interval
    pushValues(idx, {key});
    sendOk(req);
  } else sendError(req, 400, err);
}

void devicesToJson(JsonArray out) {
  for (const auto& d : devices.list) {
    JsonObject o = out.add<JsonObject>();
    o["id"] = d.id;
    o["name"] = d.name;
    o["type"] = d.type;
    if (d.host.length()) o["host"] = d.host;
    if (d.pin >= 0) o["pin"] = d.pin;
    o["on"] = d.on;
    o["known"] = d.stateKnown;
  }
}

void handleGetDevices(AsyncWebServerRequest* req) {
  for (auto& d : devices.list) devices.queryState(d);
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
  std::vector<Device> next;
  for (JsonObject jd : arr) {
    Device d;
    d.id = jd["id"] | "";
    d.name = jd["name"] | d.id;
    d.type = jd["type"] | "";
    d.host = jd["host"] | "";
    d.pin = d.type == "gpio" ? jd["pin"] | -1 : -1;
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
  devices.begin();  // configure new GPIO outputs immediately, without a reboot
  sendOk(req);
}

void handleDeviceToggle(AsyncWebServerRequest* req, JsonVariant body) {
  String err;
  const char* id = body["id"];
  if (!id || body["on"].isNull()) {
    sendError(req, 400, "need {id, on}");
    return;
  }
  if (devices.setState(id, body["on"].as<bool>(), err)) sendOk(req);
  else sendError(req, 400, err);
}

void handleGetInputs(AsyncWebServerRequest* req) {
  JsonDocument doc;
  doc["ok"] = true;
  inputs.toJson(doc["inputs"].to<JsonArray>());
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
  if (!automation.applyJson(arr, err)) {
    sendError(req, 400, err);
    return;
  }
  sendOk(req);
}

// ---------------------------------------------------------------------------
// setup
// ---------------------------------------------------------------------------

bool pollInBackground(size_t idx, const Item& item) {
  InverterRuntime* rt = engine.inv(idx);
  if (!rt) return false;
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
  devices.onChange = pushDevice;
  inputs.onChange = pushInput;
  automation.onRule = pushRule;

  ws.onEvent(onWsEvent);
  server.addHandler(&ws);

  server.on("/api/rs485test", HTTP_GET, [](AsyncWebServerRequest* req) {
    String report;
    bool echo = engine.loopTest(report);
    JsonDocument doc;
    doc["ok"] = true;
    doc["echo"] = echo;
    doc["report"] = report;
    AsyncResponseStream* res = req->beginResponseStream("application/json");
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
}
