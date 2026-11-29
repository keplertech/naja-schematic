#pragma once

#include <map>
#include <set>

namespace naja::NL {
class SNLBitTerm;
class SNLDesign;
}

// Directions for the pins naja left Undefined, inferred from how the
// netlist connects them. naja creates such pins on the cells a Verilog load
// makes up for modules it doesn't know (unknown designs allowed): it knows
// their pin names, not which way they point. Mirrored by
// infer_unknown_directions() in python/naja_schematic/protocol.py; shared
// cases in tests/data/unknown_cell_protocol_cases.json.
//
// A pin's role is the same on every instance of its cell, so the inference
// is per cell term, over every net of every design under the top. A net's
// pins are classified by the directions known so far: an output pin, an
// input port of the net's design (seen from inside) or a constant 0/1 drives
// it; an input pin or an output port reads it; an inout either way. Then,
// for each net with a pin of unknown direction:
//  - the net has a driver: each unknown pin on it votes "input";
//  - no driver, no inout, at least one reader and exactly one unknown pin:
//    that pin votes "output".
// After a pass over every net, a term with only input votes becomes an
// input, only output votes an output, both a conflict (it stays unknown for
// good). Passes repeat with what was learned until one decides nothing, so a
// chain of unknown cells resolves from the known pins inward. Names are
// never looked at.
class DirectionInference {
  public:
    enum class Inferred { Input, Output, Unknown };

    // Infers over the designs under `top` (none: nothing is inferred).
    explicit DirectionInference(const naja::NL::SNLDesign* top);

    // The inferred direction of a pin naja left Undefined. Unknown for one
    // no rule decided, a conflicted one, and any other pin.
    Inferred direction(const naja::NL::SNLBitTerm* term) const;

  private:
    std::map<const naja::NL::SNLBitTerm*, Inferred> decided_;
};
