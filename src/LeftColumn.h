#pragma once

#include <algorithm>

// The width of the main window's left column (hierarchy tree and selection
// panel): a width in pixels, held to a share of the window so a narrow one
// (an editor's split, a notebook) leaves room for the schematic. Dragging
// its splitter past that share raises it to what was dragged.
struct LeftColumn {
  float width;
  float share = 1.0f / 3.0f;

  // The width drawn in a window `total` wide.
  float shown(float total) const { return std::min(width, total * share); }

  // The splitter moved by `dx`, the column kept from 0 to `max`.
  void drag(float dx, float total, float max) {
    if (dx == 0.0f || total <= 0.0f) return;
    width = std::clamp(shown(total) + dx, 0.0f, std::max(max, 0.0f));
    share = std::max(share, width / total);
  }
};
