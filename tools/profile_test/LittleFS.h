#pragma once
#include <fstream>
#include <memory>
#include "Arduino.h"

class File {
public:
  explicit File(const char* path, const char* mode) : input_(std::make_shared<std::fstream>(
      path, mode[0] == 'w' ? std::ios::out | std::ios::trunc : std::ios::in)) {}
  explicit operator bool() const { return input_->is_open(); }
  int read() { return input_->get(); }
  size_t readBytes(char* data, size_t size) {
    input_->read(data, size);
    return input_->gcount();
  }
  void close() { input_->close(); }
  size_t write(uint8_t value) { input_->put(value); return input_->good() ? 1 : 0; }
  size_t write(const uint8_t* data, size_t size) {
    input_->write(reinterpret_cast<const char*>(data), size);
    return input_->good() ? size : 0;
  }
private:
  std::shared_ptr<std::fstream> input_;
};

struct HostLittleFS {
  File open(const String& path, const char* mode) {
    if (path == "/automation.json")
      return File("artifacts/host_tests/automation-profile.json", mode);
    if (path == "/config.json")
      return File("artifacts/host_tests/settings-profile.json", mode);
    return File((std::string("firmware/data") + path.c_str()).c_str(), mode);
  }
  bool exists(const String& path) { return static_cast<bool>(open(path, "r")); }
};
static HostLittleFS LittleFS;
