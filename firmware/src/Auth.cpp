#include "Auth.h"

#include <Preferences.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <mbedtls/md.h>
#include <mbedtls/pkcs5.h>
#include <mbedtls/sha256.h>
#include <array>
#include <cstring>
#include <vector>

namespace auth {

namespace {

constexpr const char* NVS_NAMESPACE = "auth";
constexpr const char* DEFAULT_USER = "admin";
constexpr const char* DEFAULT_PASSWORD = "admin";
constexpr uint32_t ITERATIONS = 10000;
constexpr size_t SALT_BYTES = 16;
constexpr size_t HASH_BYTES = 32;
constexpr size_t TOKEN_BYTES = 16;
constexpr size_t MAX_SESSIONS = 8;
constexpr uint8_t MAX_FAILURES = 5;
constexpr uint32_t LOCKOUT_MS = 30000;

using Digest = std::array<uint8_t, HASH_BYTES>;

SemaphoreHandle_t mutex = nullptr;
String account = DEFAULT_USER;
uint8_t salt[SALT_BYTES];
Digest passwordHash{};
uint32_t iterations = ITERATIONS;
bool mustChange = true;
std::vector<Digest> sessions;  // SHA-256 of active tokens, oldest first
uint8_t failures = 0;
uint32_t lockedUntil = 0;

class Lock {
public:
  Lock() { xSemaphoreTake(mutex, portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(mutex); }
};

bool derive(const String& password, const uint8_t* saltBytes, uint32_t rounds, Digest& out) {
  mbedtls_md_context_t ctx;
  mbedtls_md_init(&ctx);
  bool ok = mbedtls_md_setup(&ctx, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 1) == 0 &&
      mbedtls_pkcs5_pbkdf2_hmac(&ctx, (const unsigned char*)password.c_str(), password.length(),
                                saltBytes, SALT_BYTES, rounds, HASH_BYTES, out.data()) == 0;
  mbedtls_md_free(&ctx);
  return ok;
}

Digest sha256(const String& text) {
  Digest out{};
  mbedtls_sha256_ret((const unsigned char*)text.c_str(), text.length(), out.data(), 0);
  return out;
}

bool equal(const uint8_t* a, const uint8_t* b, size_t n) {
  uint8_t diff = 0;
  for (size_t i = 0; i < n; i++) diff |= a[i] ^ b[i];
  return diff == 0;
}

String newToken() {
  uint8_t bytes[TOKEN_BYTES];
  esp_fill_random(bytes, sizeof(bytes));
  char hex[TOKEN_BYTES * 2 + 1];
  for (size_t i = 0; i < TOKEN_BYTES; i++) snprintf(hex + i * 2, 3, "%02x", bytes[i]);
  return String(hex);
}

void saveSessions() {
  Preferences prefs;
  if (!prefs.begin(NVS_NAMESPACE, false)) return;
  std::vector<uint8_t> blob;
  for (const auto& digest : sessions) blob.insert(blob.end(), digest.begin(), digest.end());
  if (blob.empty()) prefs.remove("sess");
  else prefs.putBytes("sess", blob.data(), blob.size());
  prefs.end();
}

void saveCredentials() {
  Preferences prefs;
  if (!prefs.begin(NVS_NAMESPACE, false)) return;
  prefs.putString("user", account);
  prefs.putBytes("salt", salt, SALT_BYTES);
  prefs.putBytes("hash", passwordHash.data(), HASH_BYTES);
  prefs.putUInt("iter", iterations);
  prefs.putBool("must", mustChange);
  prefs.end();
}

// Defaults live in RAM only until the user sets a password.
void loadDefaults() {
  account = DEFAULT_USER;
  esp_fill_random(salt, SALT_BYTES);
  iterations = ITERATIONS;
  derive(DEFAULT_PASSWORD, salt, iterations, passwordHash);
  mustChange = true;
  sessions.clear();
}

void load() {
  Preferences prefs;
  if (!prefs.begin(NVS_NAMESPACE, true) || !prefs.isKey("hash")) {
    prefs.end();
    loadDefaults();
    Serial.println("[auth] no password set yet: log in as admin/admin and set a new one");
    return;
  }
  account = prefs.getString("user", DEFAULT_USER);
  prefs.getBytes("salt", salt, SALT_BYTES);
  prefs.getBytes("hash", passwordHash.data(), HASH_BYTES);
  iterations = prefs.getUInt("iter", ITERATIONS);
  mustChange = prefs.getBool("must", false);
  sessions.clear();
  const size_t size = prefs.getBytesLength("sess");
  if (size && size % HASH_BYTES == 0 && size <= MAX_SESSIONS * HASH_BYTES) {
    std::vector<uint8_t> blob(size);
    prefs.getBytes("sess", blob.data(), size);
    for (size_t offset = 0; offset < size; offset += HASH_BYTES) {
      Digest digest;
      memcpy(digest.data(), blob.data() + offset, HASH_BYTES);
      sessions.push_back(digest);
    }
  }
  prefs.end();
  Serial.printf("[auth] user '%s', %u saved session(s)\n", account.c_str(),
                (unsigned)sessions.size());
}

int findSession(const String& token) {
  if (token.length() != TOKEN_BYTES * 2) return -1;
  const Digest digest = sha256(token);
  for (size_t i = 0; i < sessions.size(); i++)
    if (equal(sessions[i].data(), digest.data(), HASH_BYTES)) return (int)i;
  return -1;
}

String addSession() {
  const String token = newToken();
  sessions.push_back(sha256(token));
  while (sessions.size() > MAX_SESSIONS) sessions.erase(sessions.begin());
  saveSessions();
  return token;
}

bool verifyLocked(const String& password, String& err) {
  const uint32_t now = millis();
  if (lockedUntil && (int32_t)(now - lockedUntil) < 0) {
    err = "too many attempts, try again in " + String((lockedUntil - now + 999) / 1000) + " s";
    return false;
  }
  Digest candidate{};
  if (!derive(password, salt, iterations, candidate) ||
      !equal(candidate.data(), passwordHash.data(), HASH_BYTES)) {
    if (++failures >= MAX_FAILURES) {
      failures = 0;
      lockedUntil = now + LOCKOUT_MS;
      if (!lockedUntil) lockedUntil = 1;
    }
    err = "wrong user name or password";
    return false;
  }
  failures = 0;
  lockedUntil = 0;
  return true;
}

}  // namespace

void begin() {
  if (!mutex) mutex = xSemaphoreCreateMutex();
  Lock lock;
  load();
}

Status check(const String& token) {
  Lock lock;
  if (findSession(token) < 0) return Status::None;
  return mustChange ? Status::MustChange : Status::Valid;
}

bool login(const String& user, const String& password, String& token, String& err) {
  Lock lock;
  // Always run the key derivation so timing does not reveal the user name.
  if (!verifyLocked(password, err)) return false;
  if (user != account) {
    if (++failures >= MAX_FAILURES) {
      failures = 0;
      lockedUntil = millis() + LOCKOUT_MS;
      if (!lockedUntil) lockedUntil = 1;
    }
    err = "wrong user name or password";
    return false;
  }
  token = addSession();
  Serial.printf("[auth] '%s' logged in\n", account.c_str());
  return true;
}

bool change(const String& token, const String& current, const String& newUser,
            const String& newPassword, String& newToken, String& err) {
  Lock lock;
  if (findSession(token) < 0) {
    err = "login required";
    return false;
  }
  if (!validCredentials(newUser, newPassword, err)) return false;
  if (!verifyLocked(current, err)) {
    err = "current password is wrong";
    return false;
  }
  account = newUser;
  esp_fill_random(salt, SALT_BYTES);
  iterations = ITERATIONS;
  if (!derive(newPassword, salt, iterations, passwordHash)) {
    err = "failed to hash the password";
    load();  // keep the previous stored credentials
    return false;
  }
  mustChange = false;
  saveCredentials();
  sessions.clear();  // every other browser has to log in again
  newToken = addSession();
  Serial.printf("[auth] credentials changed for '%s'\n", account.c_str());
  return true;
}

void logout(const String& token) {
  Lock lock;
  const int index = findSession(token);
  if (index < 0) return;
  sessions.erase(sessions.begin() + index);
  saveSessions();
}

void resetToDefaults() {
  Lock lock;
  Preferences prefs;
  if (prefs.begin(NVS_NAMESPACE, false)) {
    prefs.clear();
    prefs.end();
  }
  loadDefaults();
  failures = 0;
  lockedUntil = 0;
  Serial.println("[auth] login reset to admin/admin");
}

String user() {
  Lock lock;
  return account;
}

}  // namespace auth
