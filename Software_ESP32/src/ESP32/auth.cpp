#include "auth.h"

#include <Arduino.h>
#include <esp_system.h>
#include "settings.h"
#include "web_api.h"

struct Session {
  char token[33];
  uint32_t createdMs;
};
static Session sessions[4];
static const uint32_t kSessionTtlMs = 12UL * 60UL * 60UL * 1000UL;
static uint8_t loginFailures = 0;
static uint32_t lastLoginFailureMs = 0;

static bool constantTimeEquals(const String &a, const String &b) {
  const size_t n = a.length(), m = b.length();
  uint8_t diff = (n != m) ? 1 : 0;
  for (size_t i = 0; i < n; i++) diff |= (uint8_t)(a[i] ^ (m ? b[i % m] : 0));
  return diff == 0;
}

// Non-blocking brute-force brake: 1 s after a failure, 30 s from the fifth one on.
static bool loginBlocked() { return loginFailures && millis() - lastLoginFailureMs < (loginFailures < 5 ? 1000UL : 30000UL); }

static void noteLoginFailure() {
  if (loginFailures < 255) loginFailures++;
  lastLoginFailureMs = millis();
}

static String cookieToken() {
  if (!server.hasHeader("Cookie")) return String();
  const String c = server.header("Cookie");
  int at = c.indexOf("wf_session=");
  if (at < 0) return String();
  at += 11;
  const int end = c.indexOf(';', at);
  return end < 0 ? c.substring(at) : c.substring(at, end);
}

static Session *findSession() {
  const String t = cookieToken();
  if (t.length() != 32) return nullptr;
  for (Session &s : sessions) {
    if (!s.token[0]) continue;
    if (millis() - s.createdMs >= kSessionTtlMs) {
      s.token[0] = 0;
      continue;
    }
    if (constantTimeEquals(t, String(s.token))) return &s;
  }
  return nullptr;
}

// Takes a free slot, or else the oldest session.
static String createSession() {
  Session *slot = &sessions[0];
  for (Session &s : sessions) {
    if (!s.token[0]) {
      slot = &s;
      break;
    }
    if (millis() - s.createdMs > millis() - slot->createdMs) slot = &s;
  }
  snprintf(slot->token, sizeof(slot->token), "%08lx%08lx%08lx%08lx", (unsigned long)esp_random(), (unsigned long)esp_random(),
           (unsigned long)esp_random(), (unsigned long)esp_random());
  slot->createdMs = millis();
  return String(slot->token);
}

static bool basicAuthOk() {
  if (!server.hasHeader("Authorization") || loginBlocked()) return false;
  if (server.authenticate(adminUser.c_str(), uiPassword.c_str())) {
    loginFailures = 0;
    return true;
  }
  noteLoginFailure();
  return false;
}

bool isAuthenticated() { return !authEnabled || findSession() != nullptr || basicAuthOk(); }

bool authorized() {
  if (isAuthenticated()) return true;
  server.send(401, "application/json", "{\"error\":\"login_required\"}");
  return false;
}

bool pageAuthorized(const char *page) {
  if (isAuthenticated()) return true;
  redirectTo(String("/login?redir=") + page);
  return false;
}

void handleLoginSubmit() {
  if (!authEnabled) {
    server.send(200, "application/json", "{\"ok\":true}");
    return;
  }
  if (loginBlocked()) {
    server.send(429, "application/json", "{\"error\":\"too_many_attempts\"}");
    return;
  }
  const bool userOk = constantTimeEquals(server.arg("username"), adminUser);
  const bool passwordOk = constantTimeEquals(server.arg("password"), uiPassword);
  if (!userOk || !passwordOk) {
    noteLoginFailure();
    server.send(401, "application/json", "{\"error\":\"invalid_credentials\"}");
    return;
  }
  loginFailures = 0;
  server.sendHeader("Set-Cookie", "wf_session=" + createSession() + "; Path=/; Max-Age=43200; HttpOnly; SameSite=Strict");
  server.send(200, "application/json", "{\"ok\":true}");
}

void handleLogout() {
  Session *s = findSession();
  if (s) s->token[0] = 0;
  server.sendHeader("Set-Cookie", "wf_session=; Path=/; Max-Age=0; HttpOnly; SameSite=Strict");
  redirectTo("/login");
}
