// Pure auth helpers: session cookie parsing and the credential policy.
#include "Auth.h"
#include <cstdlib>
#include <iostream>

#define CHECK(condition) do { if (!(condition)) { \
  std::cerr << __func__ << ':' << __LINE__ << ": " << #condition << '\n'; \
  std::exit(1); } } while (false)

uint32_t millis() { return 0; }

int main() {
  using auth::cookieValue;
  CHECK(cookieValue("dg_session=abc123", "dg_session") == "abc123");
  CHECK(cookieValue("theme=dark; dg_session=abc123; lang=ru", "dg_session") == "abc123");
  CHECK(cookieValue("theme=dark;dg_session=x", "dg_session") == "x");
  CHECK(cookieValue("xdg_session=evil; dg_session=good", "dg_session") == "good");
  CHECK(cookieValue("dg_session_old=1", "dg_session").isEmpty());
  CHECK(cookieValue("dg_session=", "dg_session").isEmpty());
  CHECK(cookieValue("", "dg_session").isEmpty());

  String error;
  CHECK(auth::validCredentials("admin", "s3cure-pass", error));
  CHECK(auth::validCredentials("tim.p_2", "longenough", error));
  CHECK(!auth::validCredentials("admin", "admin", error) && error.length());
  CHECK(!auth::validCredentials("admin", "short", error));
  CHECK(!auth::validCredentials("admin", "12345678", error));
  CHECK(!auth::validCredentials("operator1", "operator1", error));
  CHECK(!auth::validCredentials("", "longenough", error));
  CHECK(!auth::validCredentials("bad user", "longenough", error));
  CHECK(!auth::validCredentials("admin", std::string(65, 'x').c_str(), error));
  std::cout << "Auth cookie/credential policy tests passed\n";
}
