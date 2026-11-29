#pragma once
// Devices: switchable loads controlled by the gateway (smart relays).
// Adapters:
//   tasmota — HTTP: http://<host>/cm?cmnd=Power%20On (Sonoff etc. w/ Tasmota)
//   shelly  — HTTP: http://<host>/relay/0?turn=on
//   gpio    — a pin on the gateway board itself (local relay/SSR)
// List is stored in /devices.json and editable from the UI.
#include <Arduino.h>
#include <ArduinoJson.h>
#include <vector>

struct Device {
  String id;       // slug, stable identifier used by automation rules
  String name;
  String type;     // tasmota | shelly | gpio
  String host;     // ip/host for tasmota+shelly
  int pin = -1;    // for gpio
  bool on = false;
  bool stateKnown = false;
};

class Devices {
public:
  bool begin();                       // load + configure gpio pins
  bool load();
  bool save() const;

  Device* find(const String& id);
  bool setState(const String& id, bool on, String& err);  // send command
  void queryState(Device& d);         // best-effort state refresh

  std::vector<Device> list;
  std::function<void(const Device&)> onChange;  // notify UI via WebSocket
};

extern Devices devices;
