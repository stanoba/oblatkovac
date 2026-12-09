#pragma once

#include <WebServer.h>

// Web interface, HTTP API and browser firmware upload on port 80.
extern WebServer server;

void webBegin();  // registers the routes and starts the server
void redirectTo(const String &location);
void scheduleRestart(uint32_t delayMs, bool save = true);  // restarts from restartTick() after the delay (saving the data first)
void restartTick(uint32_t now);
