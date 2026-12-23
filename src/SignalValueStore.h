#pragma once

#include <nlohmann/json.hpp>
#include <optional>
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

  // The captured signals named by net ("net" items: a design's instance path
  // and a net's name in it, as a simulation names its signals, with the whole
  // net's value). They're drawn by EquipotentialView on whatever carries the
  // net's bits, a merged bus wire included, so they don't go through
  // netStyle().
  struct Signal {
    std::vector<std::string> path;  // instance names, {} = the top
    std::string              net;   // no "[bit]"
    friend bool operator==(const Signal&, const Signal&) = default;
  };
  struct NetBit {
    char   value = 0;  // '0', '1', 'X', 'Z', '?' (no value yet)
    Signal signal;
  };
  static bool hasNetValues();
  // The value of one bit net, from `driverNet` ("name" or "name[bit]", in the
  // design at `driverPath`) when it's captured, else from the first of the
  // net's names across the hierarchy that is. nullopt when none is.
  static std::optional<NetBit> netBit(const Equipotential& net, const InstancePath& driverPath,
                                      const std::string& driverNet);
  // Bits, msb first, as text: the bit itself, or "0x" and hex digits (a digit
  // with any X, Z or missing bit reads "x", "z" or "?").
  static std::string text(const std::string& bits);
};
