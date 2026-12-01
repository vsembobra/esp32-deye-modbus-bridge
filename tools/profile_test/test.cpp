#include "Profile.h"
#include "Codec.h"
#include <cstdlib>
#include <iostream>
#include <map>

#define CHECK(condition) do { if (!(condition)) { \
  std::cerr << __func__ << ':' << __LINE__ << ": " << #condition << '\n'; \
  std::exit(1); } } while (false)

Item& item(Profile& profile, const char* key) {
  auto* found = profile.find(key);
  CHECK(found);
  return *found;
}

bool encode(Item& it, double value, std::vector<uint16_t>& words) {
  JsonDocument input;
  input.set(value);
  String error;
  return codec::encode(it, input.as<JsonVariant>(), words, error);
}

int main() {
  Profile lv, hv;
  CHECK(lv.load("deye_p3"));
  CHECK(hv.load("deye_p3", 1));
  CHECK(lv.items.size() == 528 && hv.items.size() == 528);
  auto read = [](uint16_t, uint16_t& value) { value = 4000; return true; };
  auto& voltage = item(hv, "battery_voltage_sensor");
  CHECK(codec::decode(voltage, read));
  CHECK(voltage.value == 400);
  CHECK(codec::decode(item(lv, "battery_voltage_sensor"), read));
  CHECK(item(lv, "battery_voltage_sensor").value == 40);
  auto& power = item(hv, "battery_power_sensor");
  CHECK(codec::decode(power, read) && power.value == 40000);

  std::vector<uint16_t> words;
  auto& absorption = item(hv, "battery_absorption_number");
  CHECK(absorption.config.max == 800 && absorption.range.max == 8000);
  CHECK(encode(absorption, 400, words) && words == std::vector<uint16_t>{4000});
  CHECK(encode(absorption, 800, words) && words == std::vector<uint16_t>{8000});
  CHECK(!encode(absorption, 801, words));
  CHECK(!encode(item(lv, "battery_absorption_number"), 400, words));
  CHECK(encode(item(lv, "battery_absorption_number"), 52, words) &&
        words == std::vector<uint16_t>{5200});

  auto& zeroExport = item(hv, "zero_export_power_number");
  CHECK(zeroExport.config.min == 0 && zeroExport.config.step == 10);
  CHECK(item(lv, "zero_export_power_number").config.step == 1);
  // HV counts an additional energy source. It must contribute to the actual
  // decoded result, not only appear in the register list.
  std::map<uint16_t, uint16_t> energy{{520, 100}, {529, 50}, {536, 20},
      {515, 30}, {521, 10}, {526, 40}, {514, 20}};
  auto energyRead = [&energy](uint16_t address, uint16_t& value) {
    auto found = energy.find(address);
    if (found == energy.end()) return false;
    value = found->second;
    return true;
  };
  CHECK(codec::decode(item(hv, "today_losses_sensor"), energyRead));
  CHECK(item(hv, "today_losses_sensor").value == 13);
  CHECK(codec::decode(item(lv, "today_losses_sensor"), energyRead));
  CHECK(item(lv, "today_losses_sensor").value == 11);

  const auto pvCount = lv.flow.pv.size();
  CHECK(lv.load("deye_p3", 1));
  CHECK(item(lv, "battery_voltage_sensor").scale > 0.09f);
  CHECK(lv.flow.pv.size() == pvCount);
  CHECK(lv.load("deye_p3", 0));
  CHECK(item(lv, "battery_voltage_sensor").scale < 0.02f);
  CHECK(!item(lv, "battery_voltage_sensor").valid);
  CHECK(item(hv, "battery_voltage_sensor").value == 400);
  CHECK(lv.flow.pv.size() == pvCount);
  CHECK(lv.load("deye_hybrid"));
  CHECK(lv.items.size() == 187);
  CHECK(!lv.load("deye_p3", 99));

  // Values off the register step are rejected instead of silently rounded.
  auto& peak = item(hv, "grid_peak_shaving_number");
  CHECK(encode(peak, 5010, words) && words == std::vector<uint16_t>{501});
  CHECK(!encode(peak, 5005, words));
  {
    JsonDocument input;
    input.set(5005);
    String error;
    CHECK(!codec::encode(peak, input.as<JsonVariant>(), words, error));
    CHECK(error.indexOf("multiple of 10") >= 0);
  }
  CHECK(encode(absorption, 400.3, words) && words == std::vector<uint16_t>{4003});
  CHECK(!encode(absorption, 400.35, words));
  CHECK(lv.load("deye_p3", 0));
  CHECK(encode(item(lv, "grid_peak_shaving_number"), 5005, words) &&
        words == std::vector<uint16_t>{5005});

  // A filtered load keeps only the requested items and the full flow map.
  std::vector<String> keys = {"grid_peak_shaving_switch", "battery_sensor"};
  Profile partial;
  CHECK(partial.load("deye_hybrid", 0, &keys));
  CHECK(partial.items.size() == 2 && partial.layoutJson.isEmpty());
  CHECK(partial.find("grid_peak_shaving_switch") && !partial.find("work_mode_select"));
  CHECK(!partial.flow.soc.empty() && partial.flow.soc[0] == "battery_sensor");
  std::cout << "Profile and codec LV/HV tests passed\n";
}
