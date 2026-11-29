// ESP32-S3 Deye Gateway
// Standalone Modbus master: reads Deye (and compatible) inverters over RS485,
// serves a Preact web UI with live values over WebSocket, allows validated
// writes (Time-of-Use, SOC programs, work modes) and runs local automation
// rules that can also switch smart relays (Tasmota / Shelly / GPIO). A standard
// Modbus TCP-to-RTU server on port 502 also serves Home Assistant / ha-solarman.
#include <Arduino.h>
#include <DNSServer.h>
#include <LittleFS.h>
#include <WiFi.h>

#include "Automation.h"
#include "Devices.h"
#include "GpioInputs.h"
#include "ModbusEngine.h"
#include "ModbusTcpServer.h"
#include "Settings.h"
#include "WebApi.h"

namespace {

DNSServer dnsServer;
bool apMode = false;

void startWifi() {
  if (settings.wifi.ssid.length()) {
    WiFi.mode(WIFI_STA);
    WiFi.begin(settings.wifi.ssid.c_str(), settings.wifi.pass.c_str());
    Serial.printf("[wifi] connecting to %s", settings.wifi.ssid.c_str());
    for (int i = 0; i < 40 && WiFi.status() != WL_CONNECTED; i++) {
      delay(250);
      Serial.print('.');
    }
    Serial.println();
    if (WiFi.status() == WL_CONNECTED) {
      Serial.printf("[wifi] connected, IP %s\n", WiFi.localIP().toString().c_str());
      // NTP is needed for time-window automation rules
      configTzTime(settings.tz.c_str(), "pool.ntp.org", "time.nist.gov");
      return;
    }
    Serial.println("[wifi] failed, falling back to AP");
  }

  // fallback access point + captive DNS (all queries -> us)
  apMode = true;
  WiFi.mode(WIFI_AP);
  WiFi.softAP("Deye-Gateway-Setup", "12741274");
  dnsServer.start(53, "*", WiFi.softAPIP());
  Serial.printf("[wifi] AP Deye-Gateway-Setup, IP %s\n",
                WiFi.softAPIP().toString().c_str());
}

}  // namespace

void setup() {
  Serial.begin(115200);
  Serial.println("\n=== Deye Gateway (ESP32-S3) ===");
  Serial.printf("[sys] psram=%u bytes, heap=%u bytes\n",
                (unsigned)ESP.getPsramSize(), (unsigned)ESP.getFreeHeap());

  if (!LittleFS.begin(true)) {
    Serial.println("[fs] LittleFS mount failed!");
  }

  settings.load();
  Serial.printf("[cfg] rs485 tx=%d rx=%d de=%d baud=%u, %u inverter(s)\n",
                settings.rs485.tx, settings.rs485.rx, settings.rs485.de,
                settings.rs485.baud, (unsigned)settings.inverters.size());
  for (const auto& c : settings.inverters)
    Serial.printf("[cfg]   - '%s' addr=%u profile=%s\n",
                  c.name.c_str(), c.addr, c.profile.c_str());
  engine.begin();       // profiles + RS485; only FC03 reads until the user saves a setting
  // Do not run the raw-byte loopback test at boot: on a live RS485 bus those
  // bytes are visible to the inverter. The diagnostic remains available via API.
  devices.begin();      // smart relays
  inputs.begin();       // debounced GPIO expression variables
  automation.begin();   // rules (needs engine + devices + inputs ready)

  startWifi();
  webapi::begin();
  if (!modbustcp::begin())
    Serial.println("[modbus-tcp] failed to start server task");
}

void loop() {
  if (apMode) dnsServer.processNextRequest();
  engine.tick();        // modbus polling
  inputs.tick();        // GPIO debounce
  automation.tick();    // rule evaluation
  webapi::loop();       // websocket housekeeping
}
