#include "Settings.h"
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>

#define CHECK(condition) do { if (!(condition)) { \
  std::cerr << __func__ << ':' << __LINE__ << ": " << #condition << '\n'; \
  std::exit(1); } } while (false)

const char* path = "artifacts/host_tests/settings-profile.json";
void fixture(const char* value) { std::ofstream(path) << value; }
std::string stored() {
  std::ifstream f(path);
  return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

int main() {
  JsonDocument input;
  CHECK(!deserializeJson(input, R"JSON({"inverters":[
    {"name":"LV","addr":1,"profile":"deye_p3","variant":0},
    {"name":"HV","addr":2,"profile":"deye_p3","variant":1}]})JSON"));
  Settings selected;
  String error;
  CHECK(selected.applyJson(input.as<JsonObject>(), error));
  Settings reloaded;
  CHECK(reloaded.load());
  JsonDocument output;
  reloaded.toJson(output.to<JsonObject>());
  CHECK(output["inverters"][1]["variant"].is<int>());
  CHECK(output["inverters"][1]["variant"].as<int>() == 1);
  CHECK(output["inverters"][0]["variant"].as<int>() == 0);

  fixture(R"JSON({"inverters":[{"addr":1,"profile":"auto"},
    {"addr":2,"profile":"deye_p3"},{"addr":3,"profile":"deye_hybrid"}]})JSON");
  const auto oldFile = stored();
  CHECK(reloaded.load());
  reloaded.toJson(output.to<JsonObject>());
  CHECK(output["inverters"][0]["profile"].as<String>().isEmpty());
  CHECK(output["inverters"][1]["profile"].as<String>().isEmpty());
  CHECK(output["inverters"][2]["profile"].as<String>() == "deye_hybrid");
  CHECK(output["inverters"][2]["variant"].as<int>() == 0);
  CHECK(stored() == oldFile);  // migrating in memory never silently saves a choice

  for (const char* bad : {
      R"({"inverters":[{"addr":1,"profile":"auto","variant":0}]})",
      R"({"inverters":[{"addr":1,"profile":"deye_p3"}]})",
      R"({"inverters":[{"addr":1,"profile":"deye_p3","variant":9}]})",
      R"({"inverters":[{"addr":1,"profile":"deye_hybrid","variant":1}]})",
      R"({"inverters":[{"addr":1,"profile":"deye_hybrid","variant":"0"}]})",
      R"({"inverters":[{"addr":1,"profile":"deye_hybrid","variant":null}]})",
      R"({"inverters":[{"addr":1,"profile":"deye_hybrid","variant":true}]})",
      R"({"inverters":[{"addr":257,"profile":"deye_p3","variant":0}]})",
      R"({"inverters":[{"addr":1,"profile":"deye_p3","variant":0},
                           {"addr":1,"profile":"deye_p3","variant":1}]})"}) {
    CHECK(!deserializeJson(input, bad));
    error = "";
    CHECK(!reloaded.applyJson(input.as<JsonObject>(), error));
    CHECK(stored() == oldFile);
  }
  fixture(R"({"inverters":[{"addr":1,"profile":"deye_hybrid","variant":"0"}]})");
  CHECK(reloaded.load());
  CHECK(reloaded.inverters[0].profile.isEmpty());
  CHECK(!deserializeJson(input,
      R"({"wifi":{"ssid":"test"},"inverters":[{"addr":1,"profile":"","variant":-1}]})"));
  error = "";
  CHECK(reloaded.applyJson(input.as<JsonObject>(), error));
  CHECK(reloaded.load());
  CHECK(reloaded.inverters[0].profile.isEmpty());
  CHECK(reloaded.wifi.ssid == "test");
  std::remove(path);
  std::cout << "Manual profile persistence/migration tests passed\n";
}
