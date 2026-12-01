#pragma once
// Background worker for slow operations requested by the web UI: inverter
// writes, relay commands and state reads, RS485 probes. Web handlers run in
// the async_tcp task and must answer immediately, so they queue a job, return
// its id, and the browser receives the result via WebSocket ("job" message)
// or by polling GET /api/job?id=...
#include <Arduino.h>
#include <functional>

namespace jobs {

struct Result {
  bool ok = false;
  String error;
  String data;  // optional JSON object/array text, sent to the UI as-is
};

using Work = std::function<void(Result&)>;

bool begin();
// Queue work. An empty id runs fire-and-forget (no result kept).
// Returns false when the queue is full.
bool submit(const String& id, Work work);

enum class Status : uint8_t { Unknown, Queued, Running, Done };
Status status(const String& id, Result& out);

// Called from the worker task after each identified job finishes.
extern std::function<void(const String& id, const Result& result)> onDone;

}  // namespace jobs
