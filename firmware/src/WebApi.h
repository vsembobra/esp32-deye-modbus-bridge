#pragma once
// WebApi: HTTP REST + WebSocket push + static Preact UI from LittleFS /www.
//
// REST:
//   GET  /api/state                gateway + inverter status
//   GET  /api/profiles             available profile names
//   GET  /api/config               current configuration
//   POST /api/config               replace configuration (reboots)
//   GET  /api/items?inv=N          profile items + live values + flow map
//   POST /api/write  {inv,key,value}   validated write to the inverter
//   GET/POST /api/devices          smart-relay list
//   POST /api/device {id,on}       switch one relay
//   GET/POST /api/automation       rule list
//
// WebSocket /ws pushes:
//   {"t":"vals","inv":N,"d":{"key":number,...},"s":{"key":"text",...}}
//   {"t":"ack","ok":bool,"key":"...","msg":"..."}     write results
//   {"t":"dev","id":"...","on":bool}                  relay state changes
#include <Arduino.h>

namespace webapi {
void begin();
void loop();       // websocket housekeeping, call from loop()
}
