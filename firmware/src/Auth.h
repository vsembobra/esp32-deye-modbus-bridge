#pragma once
// Web UI login. One account; first boot uses admin/admin and forces a new
// password before anything else is reachable.
//
// - The password is stored as PBKDF2-HMAC-SHA256 (random salt) in NVS.
// - A login creates a random session token sent as an HttpOnly,
//   SameSite=Strict cookie. Only SHA-256 hashes of the tokens are kept in
//   NVS (up to 8 sessions), so logins survive reboots.
// - Changing the password drops every session (other browsers log out).
// - Five wrong passwords in a row lock logins for 30 seconds.
// - Holding the BOOT button (GPIO0) for 10 s restores admin/admin.
// Modbus TCP :502 has no authentication by protocol design.
#include <Arduino.h>

namespace auth {

constexpr const char* COOKIE = "dg_session";

enum class Status : uint8_t { None, Valid, MustChange };

void begin();
Status check(const String& token);
bool login(const String& user, const String& password, String& token, String& err);
// Needs a valid session (a forced change is allowed) and the current password.
// Replaces the credentials, ends all sessions and returns a fresh token.
bool change(const String& token, const String& current, const String& newUser,
            const String& newPassword, String& newToken, String& err);
void logout(const String& token);
void resetToDefaults();
String user();

// Pure helpers (host-testable).
String cookieValue(const String& header, const char* name);
bool validCredentials(const String& user, const String& password, String& err);

}  // namespace auth
