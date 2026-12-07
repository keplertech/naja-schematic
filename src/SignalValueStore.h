#pragma once

#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "StyleStore.h"

// Current captured values, separate from host styling and graph traces.
// Hosts own the time series and resolve waveform signals to explicit pins.
// A response replaces the complete snapshot atomically; root loads clear it.
// No waveform viewer or file format is involved in this interface.
class SignalValueStore {
 public:
  static bool setResponse(const nlohmann::json& response, std::string* error = nullptr);
  static void clear();
  static const std::string& time();
  static const std::string& unit();
  // Appends the captured value to an existing label, keeping styling intact.
  // A known reference mismatch takes precedence over a style's wire color;
  // diagnosis coloring, when enabled, still takes precedence over both.
  static StyleAttrs netStyle(const Equipotential& net, const StyleAttrs& base = {});
};
