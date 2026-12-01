// Pure OTA helpers: image header validation and the streaming marker search.
#include "Ota.h"
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#define CHECK(condition) do { if (!(condition)) { \
  std::cerr << __func__ << ':' << __LINE__ << ": " << #condition << '\n'; \
  std::exit(1); } } while (false)

uint32_t millis() { return 0; }

std::vector<uint8_t> image(uint16_t chip) {
  std::vector<uint8_t> data(64, 0);
  data[0] = 0xE9;
  data[12] = chip & 0xFF;
  data[13] = chip >> 8;
  return data;
}

bool scan(const std::string& stream, size_t chunk) {
  ota::MarkerScanner scanner(ota::FIRMWARE_MARKER);
  for (size_t i = 0; i < stream.size(); i += chunk)
    scanner.feed(reinterpret_cast<const uint8_t*>(stream.data() + i),
                 std::min(chunk, stream.size() - i));
  return scanner.found();
}

int main() {
  String error;
  auto s3 = image(9);
  CHECK(ota::validImageHeader(s3.data(), s3.size(), error));
  auto c3 = image(5);
  CHECK(!ota::validImageHeader(c3.data(), c3.size(), error) && error.indexOf("ESP32-S3") >= 0);
  auto junk = s3; junk[0] = 0x7F;
  CHECK(!ota::validImageHeader(junk.data(), junk.size(), error));
  CHECK(!ota::validImageHeader(s3.data(), 10, error));

  const std::string marker = ota::FIRMWARE_MARKER;
  const std::string body = std::string(5000, 'x') + "DEYE-GATE" + marker + std::string(3000, 'y');
  for (size_t chunk : {1u, 3u, 7u, 64u, 1436u, 9000u}) CHECK(scan(body, chunk));
  CHECK(!scan(std::string(5000, 'x') + marker.substr(0, marker.size() - 1) + "Z", 5));
  CHECK(!scan("DEYE-GATEWAY-S3-LITE-FIRMWARE-V1", 4));
  std::cout << "OTA image/marker tests passed\n";
}
