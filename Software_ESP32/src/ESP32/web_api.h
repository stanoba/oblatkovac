#pragma once

#include <WebServer.h>

// Web interface, HTTP API and browser firmware upload on port 80.
extern WebServer server;

void webBegin();  // registers the routes and starts the server
void redirectTo(const String &location);
