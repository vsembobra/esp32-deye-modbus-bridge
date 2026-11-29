#pragma once
// Codec: translates between raw Modbus registers and typed item values.
// Mirrors the semantics of ha-solarman's parser.py / number.py / time.py /
// datetime.py so profiles converted from solarman YAML behave identically.
#include <Arduino.h>
#include <ArduinoJson.h>
#include <functional>
#include "Profile.h"

namespace codec {

// Provides one 16-bit register by address; returns false if not available.
using RegReader = std::function<bool(uint16_t addr, uint16_t& out)>;

// Decode an item from registers into item.value / item.text / item.valid.
bool decode(Item& it, const RegReader& rd);

// Encode a user input (JSON: number for "number", string for select/switch/
// time/datetime, bool for switch) into raw register values.
// Validates platform, range and lookup; err is set on rejection.
bool encode(const Item& it, JsonVariant in, std::vector<uint16_t>& out, String& err);

// Human-readable label for a lookup entry matching a raw value.
String lookupLabel(const Item& it, long raw);

}  // namespace codec
