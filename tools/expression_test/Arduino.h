#pragma once
// Minimal host-test substitute for Arduino's String.
#include <cstdint>
#include <string>
#include <utility>

class String {
public:
  String() = default;
  String(const char* value) : value_(value ? value : "") {}
  String(const std::string& value) : value_(value) {}
  String(char value) : value_(1, value) {}
  size_t length() const { return value_.length(); }
  const char* c_str() const { return value_.c_str(); }
  char operator[](size_t index) const { return index < value_.size() ? value_[index] : 0; }
  String substring(size_t start, size_t end) const {
    if (start > value_.size()) start = value_.size();
    if (end > value_.size()) end = value_.size();
    if (end < start) end = start;
    return value_.substr(start, end - start);
  }
  bool operator==(const String& other) const { return value_ == other.value_; }
  bool operator!=(const String& other) const { return !(*this == other); }
  String& operator+=(const String& other) { value_ += other.value_; return *this; }
  String& operator+=(char other) { value_ += other; return *this; }
  friend String operator+(String a, const String& b) { return a += b; }
private:
  std::string value_;
};
