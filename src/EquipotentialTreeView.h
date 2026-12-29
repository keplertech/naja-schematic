#pragma once

#include <optional>
#include <vector>

#include "EquipotentialView.h"

struct Equipotential;

// The "Equipotential" bottom-panel tab: each net as a tree of the design
// hierarchy it goes through (EquipotentialTree). A click on a row selects its
// instance; a double-click goes to its object.
class EquipotentialTreeView {
  public:
    // Draws the nets, the first one open. Returns the object of a row
    // double-clicked this frame: an instance, or a pin (`termId` set), for
    // the caller to reveal in the design tree and the schematic.
    static std::optional<EquipotentialView::FocusTarget> render(
        const std::vector<Equipotential*>& equipotentials);
};
