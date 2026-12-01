// Pure OTA helpers: image header checks and the stream marker search.
#include "Ota.h"

namespace ota {

// Every Full build contains this string (the scanner below references it),
// and an uploaded image must contain it too. Its first character does not
// occur again, which keeps the streaming search simple.
const char FIRMWARE_MARKER[] = "DEYE-GATEWAY-S3-FULL-FIRMWARE-V1";

bool validImageHeader(const uint8_t* data, size_t len, String& err) {
  // esp_image_header_t: magic 0xE9 at 0, chip_id (uint16 LE) at 12.
  if (len < 24 || data[0] != 0xE9) {
    err = "not an ESP32 application image (.bin from the firmware build)";
    return false;
  }
  const uint16_t chip = data[12] | (data[13] << 8);
  if (chip != 9) {  // ESP_CHIP_ID_ESP32S3
    err = "this image is for another chip; the Full firmware needs an ESP32-S3 build";
    return false;
  }
  return true;
}

MarkerScanner::MarkerScanner(const char* marker) : marker_(marker), length_(0) {
  while (marker_[length_]) length_++;
}

void MarkerScanner::reset() {
  matched_ = 0;
  found_ = false;
}

void MarkerScanner::feed(const uint8_t* data, size_t len) {
  for (size_t i = 0; i < len && !found_; i++) {
    const char c = (char)data[i];
    // The marker has no repeated prefix, so a mismatch restarts the match
    // (re-checking the current byte against the first character).
    if (c == marker_[matched_]) {
      if (++matched_ == length_) found_ = true;
    } else {
      matched_ = c == marker_[0] ? 1 : 0;
    }
  }
}

}  // namespace ota
