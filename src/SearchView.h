#pragma once

class INetlistProvider;

// The Find Instance window (View > Find Instance..., Ctrl/Cmd+F): a pattern,
// searched in the whole hierarchy as it's typed (SearchStore), over the list
// of matches. Clicking one, or moving to it with the arrow keys, selects it
// (the tree opens down to it); a double-click or Enter also brings it into
// the schematic.
class SearchView {
  public:
    // Opens the window, or brings it forward, the pattern ready to be typed.
    static void open();
    static bool isOpen();
    // Drawn once per frame at the top level; does nothing while closed.
    static void render(INetlistProvider* provider);
};
