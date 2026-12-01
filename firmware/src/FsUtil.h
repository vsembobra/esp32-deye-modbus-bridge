#pragma once
// Power-loss-safe JSON persistence. The document is written to "<path>.tmp"
// and then renamed over the target; LittleFS renames atomically, so a reset
// at any moment leaves either the previous or the new complete file.
#include <ArduinoJson.h>
#include <LittleFS.h>

inline bool saveJsonAtomic(const char* path, JsonVariantConst doc) {
  const String target(path);
  const String temporary = target + ".tmp";
  File file = LittleFS.open(temporary, "w");
  if (!file) return false;
  const size_t expected = measureJson(doc);
  const size_t written = serializeJson(doc, file);
  file.close();
  if (!written || written != expected) {
    LittleFS.remove(temporary);
    return false;
  }
  return LittleFS.rename(temporary, target);
}
