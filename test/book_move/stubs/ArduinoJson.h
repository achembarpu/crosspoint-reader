#pragma once
#include <string>
struct JsonDocument {
  std::string text;
  bool overflowed() const { return false; }
};
using String = std::string;
inline size_t measureJson(const JsonDocument& doc) { return doc.text.size(); }
inline size_t serializeJson(const JsonDocument& doc, String& out) {
  out = doc.text;
  return out.size();
}
