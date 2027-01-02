#pragma once

#include <optional>

#include "EquipotentialView.h"

// The "Timing" bottom-panel tab: the paths of TimingStore, and the points of
// the one last drawn. A click on a path draws it in place of the view; a
// click on a point selects its cell, a double-click goes to its pin.
class TimingView {
  public:
    struct Action {
      std::optional<size_t>                         showPath;
      std::optional<EquipotentialView::FocusTarget> goTo;
    };
    static Action render();
};
