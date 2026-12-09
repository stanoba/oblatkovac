#pragma once

// One login protects the web UI, the API and OTA. Browsers use a session cookie (up to four sessions,
// 12 hours each); scripts may send an HTTP Basic header instead.
bool isAuthenticated();
// For API handlers: answers 401 without a WWW-Authenticate header, so browsers show no popup.
bool authorized();
// For HTML pages: sends the visitor to the login page.
bool pageAuthorized(const char *page);

void handleLoginSubmit();
void handleLogout();
