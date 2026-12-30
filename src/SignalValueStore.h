#pragma once

#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <vector>

#include "StyleStore.h"

// How a captured value of several bits is written.
enum class ValueFormat {
  Hex,       // 0x0a (the default)
  Binary,    // 0b1010
  Unsigned,  // 10
  Signed,    // -6, two's complement
  Ascii,     // "Hi..": a character per byte, "." for an unprintable one
};
inline constexpr ValueFormat kValueFormats[] = {ValueFormat::Hex, ValueFormat::Binary, ValueFormat::Unsigned,
                                                ValueFormat::Signed, ValueFormat::Ascii};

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
  // Every name the bit net is captured under, netBit()'s first.
  static std::vector<Signal> names(const Equipotential& net, const InstancePath& driverPath,
                                   const std::string& driverNet);
  // Bits, msb first, as text: the bit itself, or the value in `format`. In
  // hex, a digit with any X, Z or missing bit reads "x", "z" or "?". Decimal
  // and ASCII can't say which bits are unknown, so a value with any is
  // written in hex. ASCII takes bytes from the lsb: a last partial one is
  // zero-extended.
  static std::string text(const std::string& bits, ValueFormat format = ValueFormat::Hex);
  // The most characters text() writes for a value of `width` bits, so that
  // the room it takes doesn't depend on the value.
  static size_t textRoom(size_t width, ValueFormat format);

  // The format of a net, given its names(): the user's choice for any of
  // them, else the one its host sent with an item ("format"), else hex. A
  // choice names signals, not objects of the design, so it stays through
  // new samples, clear() and root loads. It's never written to disk here:
  // the view tells the host (value_format_selected), which may keep it and
  // send it back with the items.
  static ValueFormat format(const std::vector<Signal>& names);
  static void chooseFormat(const std::vector<Signal>& names, ValueFormat format);
  static void clearFormats();
  static const char* name(ValueFormat format);   // on the wire: "hex", "binary", ...
  static const char* label(ValueFormat format);  // in the menu
  static std::optional<ValueFormat> parseFormat(const std::string& name);
};
