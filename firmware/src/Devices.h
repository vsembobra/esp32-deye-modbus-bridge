#pragma once
// Devices: switchable loads controlled by the gateway (smart relays).
// Adapters:
//   tasmota — HTTP: http://<host>/cm?cmnd=Power%20On (Sonoff etc. w/ Tasmota)
//   shelly  — HTTP: http://<host>/relay/0?turn=on
//   gpio    — a pin on the gateway board itself (local relay/SSR)
// List is stored in /devices.json and editable from the UI.
//
// Thread safety: `list` is guarded by StateLock. setState() and
// refreshStates() release it during network I/O, so call them without
// holding the lock (from the worker task or automation).
#include <Arduino.h>
#include <ArduinoJson.h>
#include <functional>
#include <vector>

struct Device {
  String id;       // slug, stable identifier used by automation rules
  String name;
  String type;     // tasmota | shelly | gpio
  String host;     // ip/host for tasmota+shelly
  int pin = -1;    // for gpio
  // GPIO output level after a reboot or power loss: "off" (safe default) or
  // "last" (the last commanded state, kept in NVS). Network relays keep
  // their own power-on behaviour; the gateway only reads their state.
  String boot = "off";
  bool on = false;
  bool stateKnown = false;
};

class Devices {
public:
  bool begin();                       // load + apply the boot policy to GPIO outputs
  bool load();
  bool save() const;
  // (Re)configure GPIO outputs to their current state, e.g. after list edits.
  void configureOutputs();

  Device* find(const String& id);
  bool setState(const String& id, bool on, String& err);  // send command
  void refreshStates();               // best-effort read of network relay states

  std::vector<Device> list;
  std::function<void(const Device&)> onChange;  // notify UI via WebSocket
};

extern Devices devices;
