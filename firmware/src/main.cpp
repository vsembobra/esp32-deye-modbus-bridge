// ESP32-S3 Deye Gateway
// Standalone Modbus master: reads Deye (and compatible) inverters over RS485,
// serves a Preact web UI with live values over WebSocket, allows validated
// writes (Time-of-Use, SOC programs, work modes) and runs local automation
// rules that can also switch smart relays (Tasmota / Shelly / GPIO). A standard
// Modbus TCP-to-RTU server on port 502 also serves Home Assistant / ha-solarman.
//
// Tasks:
//   loopTask  — Wi-Fi supervision, GPIO debounce, automation rules
//   modbus    — RS485 polling (may wait ~1 s per unanswered request)
//   worker    — slow jobs from the UI: relay HTTP, inverter writes, probes
//   async_tcp — web server / WebSocket handlers (must never block)
//   modbus-tcp — Modbus TCP bridge for Home Assistant
#include <Arduino.h>
#include <DNSServer.h>
#include <LittleFS.h>
#include <WiFi.h>
#include <esp_system.h>
#include <esp_task_wdt.h>

#include "Auth.h"
#include "Automation.h"
#include "Devices.h"
#include "GpioInputs.h"
#include "Jobs.h"
#include "ModbusEngine.h"
#include "ModbusTcpServer.h"
#include "Ota.h"
#include "Settings.h"
#include "StateLock.h"
#include "WebApi.h"

namespace {

// A stuck task reboots the gateway. Generous enough for the slowest legal
// operation (an inverter write waiting for a poll pass and the bus).
constexpr uint32_t TASK_WDT_TIMEOUT_S = 30;

const char* SETUP_AP_SSID = "Deye-Gateway-Setup";
const char* SETUP_AP_PASS = "12741274";
constexpr uint32_t BOOT_CONNECT_WAIT_MS = 10000;
// After boot, open the setup AP only after a long outage: a router reboot
// should not expose the setup network for a few seconds of downtime.
constexpr uint32_t AP_FALLBACK_AFTER_MS = 120000;
constexpr uint32_t STA_RETRY_MS = 30000;
// Close the setup AP once the router link has been stable for this long
// and nobody is connected to the AP.
constexpr uint32_t AP_CLOSE_AFTER_MS = 60000;
// Holding BOOT (GPIO0) this long while running restores the admin/admin login.
constexpr int RESET_BUTTON_PIN = 0;
constexpr uint32_t RESET_HOLD_MS = 10000;

DNSServer dnsServer;
bool staConfigured = false;
bool apActive = false;
bool wasConnected = false;
uint32_t connectedSince = 0;
uint32_t disconnectedSince = 0;
uint32_t lastStaRetry = 0;

void startSetupAp() {
  if (apActive) return;
  WiFi.mode(staConfigured ? WIFI_AP_STA : WIFI_AP);
  WiFi.softAP(SETUP_AP_SSID, SETUP_AP_PASS);
  dnsServer.start(53, "*", WiFi.softAPIP());
  apActive = true;
  Serial.printf("[wifi] setup AP %s up, IP %s%s\n", SETUP_AP_SSID,
                WiFi.softAPIP().toString().c_str(),
                staConfigured ? " (still retrying the router)" : "");
}

void stopSetupAp() {
  if (!apActive) return;
  dnsServer.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  apActive = false;
  Serial.println("[wifi] setup AP closed, router link is stable");
}

void startWifi() {
  staConfigured = settings.wifi.ssid.length() > 0;
  if (!staConfigured) {
    startSetupAp();
    return;
  }
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(settings.wifi.ssid.c_str(), settings.wifi.pass.c_str());
  // SNTP starts now and syncs whenever the network comes up.
  configTzTime(settings.tz.c_str(), "pool.ntp.org", "time.nist.gov");
  Serial.printf("[wifi] connecting to %s", settings.wifi.ssid.c_str());
  const uint32_t started = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - started < BOOT_CONNECT_WAIT_MS) {
    delay(250);
    Serial.print('.');
  }
  Serial.println();
  if (WiFi.status() != WL_CONNECTED) {
    // Typical after a power cut: the router boots slower than the ESP32.
    // Keep retrying it in the background while the setup AP is available.
    Serial.println("[wifi] router not reachable yet");
    disconnectedSince = millis();
    startSetupAp();
  }
}

// Keeps the router link alive for the whole uptime instead of falling back
// to AP-only mode forever after one failed boot attempt.
void wifiTick() {
  if (!staConfigured) return;
  const uint32_t now = millis();
  const bool connected = WiFi.status() == WL_CONNECTED;
  if (connected) {
    if (!wasConnected) {
      connectedSince = now;
      Serial.printf("[wifi] connected to %s, IP %s\n", settings.wifi.ssid.c_str(),
                    WiFi.localIP().toString().c_str());
    }
    disconnectedSince = 0;
    if (apActive && now - connectedSince >= AP_CLOSE_AFTER_MS &&
        WiFi.softAPgetStationNum() == 0)
      stopSetupAp();
  } else {
    if (wasConnected || !disconnectedSince) {
      disconnectedSince = now;
      lastStaRetry = now;
      Serial.println("[wifi] router link lost, reconnecting");
    }
    if (!apActive && now - disconnectedSince >= AP_FALLBACK_AFTER_MS) startSetupAp();
    if (now - lastStaRetry >= STA_RETRY_MS) {
      lastStaRetry = now;
      WiFi.reconnect();
    }
  }
  wasConnected = connected;
}

void resetButtonTick() {
  static uint32_t pressedSince = 0;
  static bool done = false;
  if (digitalRead(RESET_BUTTON_PIN) == HIGH) {
    pressedSince = 0;
    done = false;
    return;
  }
  const uint32_t now = millis();
  if (!pressedSince) {
    pressedSince = now ? now : 1;
    Serial.println("[auth] BOOT held: keep it pressed 10 s to reset the login");
  }
  if (!done && now - pressedSince >= RESET_HOLD_MS) {
    done = true;
    auth::resetToDefaults();
  }
}

void modbusTask(void*) {
  esp_task_wdt_add(nullptr);
  for (;;) {
    engine.tick();
    esp_task_wdt_reset();
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

const char* resetReasonName(esp_reset_reason_t reason) {
  switch (reason) {
    case ESP_RST_POWERON: return "power-on";
    case ESP_RST_SW: return "software";
    case ESP_RST_PANIC: return "panic/exception";
    case ESP_RST_INT_WDT: return "interrupt watchdog";
    case ESP_RST_TASK_WDT: return "task watchdog";
    case ESP_RST_WDT: return "other watchdog";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_DEEPSLEEP: return "deep sleep";
    default: return "other";
  }
}

}  // namespace

void setup() {
  Serial.begin(115200);
  Serial.println("\n=== Deye Gateway (ESP32-S3) ===");
  Serial.printf("[sys] reset reason: %s\n", resetReasonName(esp_reset_reason()));
  ota::begin();
  Serial.printf("[sys] psram=%u bytes, heap=%u bytes\n",
                (unsigned)ESP.getPsramSize(), (unsigned)ESP.getFreeHeap());
  // Reconfigures the already running task watchdog (also used by async_tcp).
  esp_task_wdt_init(TASK_WDT_TIMEOUT_S, true);

  if (!LittleFS.begin(true)) {
    Serial.println("[fs] LittleFS mount failed!");
  }

  settings.load();
  auth::begin();
  pinMode(RESET_BUTTON_PIN, INPUT_PULLUP);
  Serial.printf("[cfg] rs485 tx=%d rx=%d de=%d baud=%u, %u inverter(s)\n",
                settings.rs485.tx, settings.rs485.rx, settings.rs485.de,
                settings.rs485.baud, (unsigned)settings.inverters.size());
  for (const auto& c : settings.inverters)
    Serial.printf("[cfg]   - '%s' addr=%u profile=%s\n",
                  c.name.c_str(), c.addr, c.profile.c_str());
  engine.begin();       // profiles + RS485; only FC03 reads until the user saves a setting
  // Do not run the raw-byte loopback test at boot: on a live RS485 bus those
  // bytes are visible to the inverter. The diagnostic remains available via API.
  devices.begin();      // smart relays; GPIO outputs take their boot state
  inputs.begin();       // debounced GPIO expression variables
  automation.begin();   // rules (needs engine + devices + inputs ready)

  startWifi();
  if (!jobs::begin())
    Serial.println("[jobs] failed to start worker task");
  webapi::begin();
  if (!modbustcp::begin())
    Serial.println("[modbus-tcp] failed to start server task");
  if (xTaskCreatePinnedToCore(modbusTask, "modbus", 8192, nullptr, 1, nullptr, 1) != pdPASS)
    Serial.println("[engine] failed to start polling task");
  enableLoopWDT();
}

void loop() {
  wifiTick();
  resetButtonTick();
  ota::tick();          // confirm a freshly installed firmware after 60 s
  if (apActive) dnsServer.processNextRequest();
  {
    StateLock lock;
    inputs.tick();      // GPIO debounce
  }
  automation.tick();    // rule evaluation; takes the state lock itself
  webapi::loop();       // websocket housekeeping, deferred restart
  delay(2);             // yield: no need to evaluate rules thousands of times/s
}
