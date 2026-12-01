#pragma once
#include <cstdio>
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
  static std::string map(const String& path) {
    const std::string value = path.c_str();
    const std::string suffix = ".tmp";
    if (value.size() > suffix.size() &&
        value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0)
      return map(String(value.substr(0, value.size() - suffix.size()))) + suffix;
    if (value == "/automation.json") return "artifacts/host_tests/automation-profile.json";
    if (value == "/config.json") return "artifacts/host_tests/settings-profile.json";
    return std::string("firmware/data") + value;
  }
  File open(const String& path, const char* mode) { return File(map(path).c_str(), mode); }
  bool exists(const String& path) { return static_cast<bool>(open(path, "r")); }
  bool remove(const String& path) { return std::remove(map(path).c_str()) == 0; }
  bool rename(const String& from, const String& to) {
    return std::rename(map(from).c_str(), map(to).c_str()) == 0;
  }
};
static HostLittleFS LittleFS;
