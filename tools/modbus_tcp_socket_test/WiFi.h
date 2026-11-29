#pragma once
#include <cstdint>

constexpr int WL_CONNECTED = 3;
constexpr int WIFI_MODE_AP = 2;
struct Wifi {
  int stationStatus = WL_CONNECTED;
  uint32_t stationIP = 1;
  int mode = 1;
  uint32_t accessPointIP = 0;
  int status() const { return stationStatus; }
  uint32_t localIP() const { return stationIP; }
  int getMode() const { return mode; }
  uint32_t softAPIP() const { return accessPointIP; }
};
extern Wifi WiFi;
