#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include "Types.h"

// An equipotential as the design hierarchy it goes through, for the
// "Equipotential" tab (EquipotentialTreeView): one Module per hierarchical
// instance the net enters or reaches a pin in, holding what the net is called
// there, the module's own pins it crosses and the pins it reaches directly
// inside. Built from the host's "graph" when there is one; without it, from
// the pins' paths alone (no module pins, no feed-throughs).
struct EquipotentialTree {
  enum class PinKind {
    TopPort,     // a port of the top design
    ModulePort,  // the module's own pin, where the net enters or leaves it
    Instance,    // a pin of an instance in the module
    Constant     // a constant net of the module drives the net
  };
  struct Pin {
    PinKind                 kind = PinKind::Instance;
    InstancePath            path;   // whose pin it is ({} = the top); a constant's module
    std::string             label;  // "u_and/A[3]", "a_i[3]", "1'b0"
    std::string             model;  // PinKind::Instance only
    std::string             net;    // the net it's on in the module, "" when not sent
    Direction               direction = Direction::Inout;
    DirectionStatus         directionStatus = DirectionStatus::Declared;
    std::optional<unsigned> termId;  // none for a constant
    std::optional<int>      bit;
    bool                    driver = false;
  };
  struct Module {
    InstancePath             path;     // {} = the top design
    std::string              model;
    std::vector<std::string> nets;     // the net's names here (several joined by assigns)
    std::vector<Pin>         pins;     // drivers first, then the module's own pins
    std::vector<size_t>      modules;  // sub-modules, those a driver is in first
    bool                     holdsDriver = false;  // here or below
  };

  std::vector<Module> modules;  // [0] is the top design
  std::string         name;     // the net's outermost name, "u_core/q[3]"
  std::string         driver;   // the first driver, "" when none is listed
  size_t              drivers = 0;
  // The receiving pins listed: a driver trace's nets list only those the
  // trace came through, not every reader.
  size_t              readers = 0;

  static EquipotentialTree build(const Equipotential& eq);
};
