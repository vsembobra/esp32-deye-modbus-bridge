// Pure parts of auth: cookie parsing and the credential policy. No crypto,
// NVS or FreeRTOS, so they are covered by host tests.
#include "Auth.h"

namespace auth {

String cookieValue(const String& header, const char* name) {
  const String prefix = String(name) + "=";
  size_t start = 0;
  while (start < header.length()) {
    while (start < header.length() && (header[start] == ' ' || header[start] == ';')) start++;
    size_t end = start;
    while (end < header.length() && header[end] != ';') end++;
    const String pair = header.substring(start, end);
    if (pair.length() > prefix.length() && pair.substring(0, prefix.length()) == prefix)
      return pair.substring(prefix.length(), pair.length());
    start = end + 1;
  }
  return "";
}

bool validCredentials(const String& user, const String& password, String& err) {
  if (!user.length() || user.length() > 32) {
    err = "user name must be 1-32 characters";
    return false;
  }
  for (size_t i = 0; i < user.length(); i++) {
    const char c = user[i];
    if (!isalnum((unsigned char)c) && c != '_' && c != '-' && c != '.') {
      err = "user name may contain letters, digits, '_', '-' and '.'";
      return false;
    }
  }
  if (password.length() < 8 || password.length() > 64) {
    err = "password must be 8-64 characters";
    return false;
  }
  if (password == "admin" || password == user || password == "12345678" ||
      password == "password") {
    err = "choose a less obvious password";
    return false;
  }
  return true;
}

}  // namespace auth
