#pragma once
// Host substitutes for Arduino strings/PSRAM only; profile parsing and codecs
// use the real ArduinoJson dependency and firmware implementation.
#define ARDUINOJSON_ENABLE_ARDUINO_STRING 1
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <string>
using std::isfinite;
constexpr int HEX = 16;

class String {
public:
  String() = default;
  String(const char* value) : value_(value ? value : "") {}
  String(const std::string& value) : value_(value) {}
  String(long value) : value_(std::to_string(value)) {}
  String(int value, int base = 10) {
    char buffer[32];
    if (base == HEX) std::snprintf(buffer, sizeof(buffer), "%x", value);
    else std::snprintf(buffer, sizeof(buffer), "%d", value);
    value_ = buffer;
  }
  String(float value, int digits) {
    char buffer[64]; std::snprintf(buffer, sizeof(buffer), "%.*f", digits, value); value_ = buffer;
  }
  String(double value, int digits) : String(static_cast<float>(value), digits) {}
  const char* c_str() const { return value_.c_str(); }
  char operator[](size_t index) const { return index < value_.size() ? value_[index] : 0; }
  String substring(size_t start, size_t end) const { return value_.substr(start, end - start); }
  size_t length() const { return value_.size(); }
  bool isEmpty() const { return value_.empty(); }
  void clear() { value_.clear(); }
  bool concat(const char* value) { if (value) value_ += value; return true; }
  bool concat(const char* value, size_t count) { value_.append(value, count); return true; }
  int indexOf(const String& value) const {
    auto position = value_.find(value.value_);
    return position == std::string::npos ? -1 : static_cast<int>(position);
  }
  void remove(size_t position, size_t count) { value_.erase(position, count); }
  void toUpperCase() {
    std::transform(value_.begin(), value_.end(), value_.begin(),
                   [](unsigned char c) { return std::toupper(c); });
  }
  bool operator==(const String& other) const { return value_ == other.value_; }
  bool operator!=(const String& other) const { return !(*this == other); }
  String& operator+=(const String& other) { value_ += other.value_; return *this; }
  String& operator+=(char other) { value_ += other; return *this; }
  friend String operator+(String a, const String& b) { return a += b; }
private:
  std::string value_;
};

inline void* ps_malloc(size_t size) { return std::malloc(size); }
inline void* ps_realloc(void* ptr, size_t size) { return std::realloc(ptr, size); }
struct LogSerial {
  template<class... Args> void printf(const char*, Args...) {}
  void print(const char*) {}
  void println() {}
};
static LogSerial Serial;
using SemaphoreHandle_t = void*;
uint32_t millis();
inline bool hostTimeKnown = false;
inline struct tm hostLocalTime{};
inline bool getLocalTime(struct tm* out, uint32_t) {
  if (!hostTimeKnown) return false;
  *out = hostLocalTime;
  return true;
}
