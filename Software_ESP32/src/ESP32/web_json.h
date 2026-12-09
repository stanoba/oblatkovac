#pragma once

#include <stdint.h>

class ChunkedOut;

// Bodies of the read-only endpoints. They stream into a ChunkedOut instead of building one String.
// live = true leaves out the settings the web UI reads only once to fill the Settings form (/api/status?live=1).
void writeStatus(ChunkedOut &out, bool live);
void writeHistory(ChunkedOut &out, uint32_t from);  // samples newer than uptime second `from` (0 = all)
void writeEvents(ChunkedOut &out);
void writeExport(ChunkedOut &out);                   // everything stored, for analysis (GET /api/export)
void writeMetrics(ChunkedOut &out);                  // Prometheus text format 0.0.4
