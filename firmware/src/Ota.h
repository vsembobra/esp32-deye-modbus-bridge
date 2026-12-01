#pragma once
// Firmware updates over the network (web UI upload or `flash.py --ota`).
//
// - Two application slots: the upload goes to the inactive one; the running
//   firmware is untouched until the new image is complete and verified.
// - Only an ESP32-S3 image that contains this project's marker is accepted,
//   so a Lite (C3) build or an unrelated .bin cannot be installed by mistake.
// - Automatic rollback: a new image starts "pending verification". If it
//   crashes or hangs (watchdog) before running healthily for 60 s, the
//   bootloader returns to the previous firmware on the next reset.
// - The previous firmware stays in the other slot and can be selected again.
#include <Arduino.h>
#include <ArduinoJson.h>

namespace ota {

void begin();
void tick();  // marks a new image valid once it has run healthily
const char* version();
void status(JsonObject out);

// Streaming upload, called chunk by chunk from the web server.
bool uploadBegin(size_t total, String& err);
bool uploadWrite(const uint8_t* data, size_t len, String& err);
bool uploadEnd(String& err);  // verifies and selects the new image
void uploadAbort();
bool uploading();

// Boot the firmware in the other slot again (after a reboot).
bool selectPrevious(String& err);

// Pure helpers (host-testable).
bool validImageHeader(const uint8_t* data, size_t len, String& err);

// Finds a byte pattern in a stream delivered in arbitrary chunks.
class MarkerScanner {
public:
  explicit MarkerScanner(const char* marker);
  void reset();
  void feed(const uint8_t* data, size_t len);
  bool found() const { return found_; }

private:
  const char* marker_;
  size_t length_;
  size_t matched_ = 0;
  bool found_ = false;
};

extern const char FIRMWARE_MARKER[];

}  // namespace ota
