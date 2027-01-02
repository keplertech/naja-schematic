// SchematicLayout.h — pure layout geometry for the equipotential schematic.
//
// Everything here only computes world-space positions/sizes: no ImGui frame,
// no provider requests, no DiagnosisStore lookups. EquipotentialView drives
// it from renderSchematic() and adds the interactive/decorative parts, which
// keeps the geometry testable without a render backend (see
// tests/SchematicLayoutTest.cpp).
#pragma once

#include <algorithm>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>
#include <imgui.h>

#include "Types.h"
#include "ViewOptions.h"

namespace SchematicLayout {

// ---------------------------------------------------------------------------
// Geometry constants (world units)
//
// Schematic sheet: every pin sits on a kGrid multiple, so a driver pin and
// the receiver pin placed level with it are joined by a straight wire.
// ---------------------------------------------------------------------------
inline constexpr float kGrid       = 10.0f;
inline constexpr float kPinPitch   = 20.0f;  // distance between neighboring pins
inline constexpr float kRowSpacing = 30.0f;  // vertical gap between boxes in a column
inline constexpr float kLeftMargin = 20.0f;
inline constexpr float kChannelMin = 50.0f;  // narrowest routing channel between columns
inline constexpr float kPinTick    = 10.0f;  // a pin's tick, drawn out of its box
inline constexpr float kTrackPitch = 10.0f;  // extra channel width per vertical wire track
inline constexpr float kPortGap    = 50.0f;  // top-level ports -> nearest box, with no wire between
// The routing channel between a sheet edge's port flags and the nearest
// box: kPortGap plus a track for each net wired to a flag on that edge, so
// the trunks there are no closer than kTrackPitch (as between columns).
inline float portGap(int wiredPorts) { return kPortGap + kTrackPitch * float(std::max(wiredPorts, 0)); }
// A top-level port flag (drawn by SchematicView, grabbed by
// SchematicInteraction::pickPin()): half-height in world units, floored at
// kPortFlagMinHalfHPx on screen so it never vanishes on zoom-out; its body
// is kPortFlagBodyHalfHs half-heights long and its tip one more. An input
// flag's tip is on its anchor, its body to the left; an output flag's base
// is on its anchor, its tip to the right.
inline constexpr float kPortFlagHalfH      = 8.0f;
inline constexpr float kPortFlagMinHalfHPx = 3.0f;
inline constexpr float kPortFlagBodyHalfHs = 2.0f;
inline constexpr float kBandGap    = kRowSpacing + 2.0f * kPinPitch;  // between two drivers' sink bands

// Hierarchy grouping (module frames around traced leaves).
// Grid multiples, so leaves inside frames keep their pins on the grid.
inline constexpr float kGroupHeader = 40.0f; // room for the frame's label and a leaf's name
inline constexpr float kGroupPad    = 20.0f; // inner padding of a frame
inline constexpr float kGroupColGap = 70.0f; // gap between columns inside a frame

// ---------------------------------------------------------------------------
// Instance names. A symbol's name is drawn above it, left-aligned, and is
// part of the symbol's footprint: a column (flat, or inside a module frame)
// is as wide as its widest symbol or name, the sheet's edges clear the names,
// and names are routing obstacles. So a name never runs into another symbol,
// another name or a wire, at any zoom (the drawn name never gets wider in
// world units than at kNameFontSize). A name wider than kNameMaxW is
// shortened in the middle, keeping its start and its end.
// ---------------------------------------------------------------------------
inline constexpr float kNameFontSize = 13.0f;     // world-space size of a name
inline constexpr float kNameH        = kPinPitch; // the row a name takes above its symbol
inline constexpr float kNameMaxW     = 240.0f;

// World width of a string drawn at kNameFontSize. The view measures with its
// font; tests can pass any function.
using NameWidthFn = std::function<float(const std::string&)>;

// `name` fitted into maxW: whole if it fits, else its head and tail around
// "...". Empty when not even the ellipsis fits.
std::string shortenMiddle(const std::string& name, const NameWidthFn& width, float maxW);

// Natural order: runs of digits compare by value, so "i_lut_111" comes
// before "i_lut_1037" (and "u2" before "u10"); otherwise byte order. Equal
// values with different spellings ("07", "7") fall back to byte order.
bool naturalLess(const std::string& a, const std::string& b);
// naturalLess() on instance names, level by level; ids break ties.
bool naturalPathLess(const InstancePath& a, const InstancePath& b);

// The name drawn above `s` (its label, else its name, shortened to
// kNameMaxW), or "" for shapes drawn without one (frames, top-level ports,
// a box showing its model only).
std::string shownName(const InstanceShape& s, const NameWidthFn& width);

// The cell model drawn under `s` (shortened to kNameMaxW), or "" when it
// shows none: in the kNameH row right below the symbol, left-aligned.
std::string shownModel(const InstanceShape& s, const NameWidthFn& width);

// Width of `s`'s footprint: its symbol, or its shown name or model when
// wider, or as far as a net label on one of its right-side pins reaches.
float footprintWidth(const InstanceShape& s, const NameWidthFn& width);

// Height of `s`'s footprint below its top: the symbol, plus the model's
// row when it shows one. (The name's row, above, is in the spacing between
// boxes: kRowSpacing > kNameH.)
float footprintHeight(const InstanceShape& s, const NameWidthFn& width);

// ---------------------------------------------------------------------------
// Symbols. A gate (AND/OR/XOR families, INV/BUF, assign, tie cells) is drawn as its
// standard symbol, sized by its input count; anything else (including a mux
// and a word-level operator, see below) is a box sized to
// fit its pin names, which are drawn inside it. Pins sit on the kPinPitch
// grid: a gate's inputs are centered on its single output, a box's pins run
// down from the top on each side. Pin offsets are from the symbol's top edge.
// ---------------------------------------------------------------------------
struct SymbolGeometry {
    float              w = 0.f, h = 0.f;
    std::vector<float> leftY;   // one per left (input) pin, in order
    std::vector<float> rightY;  // one per right (output/inout) pin, in order
    std::optional<ScanMuxGeometry> scanMux;  // ScanDff, and a Mux with known pins
};

// Where a scan flop's input pin goes (PrimitiveType::ScanDff), by its naja
// role: onto the mux ("data_input", "scan_input"), onto the mux's select
// ("scan_enable"), or straight to the flop (anything else, a pin with no
// role included: only pins naja marks go on the mux). Never from the pin's
// name. A mux's pins (PrimitiveType::Mux) go by the same groups: its data
// passed at select 0 ("mux_data0": MuxInput) above the data passed at 1
// ("mux_data1": MuxInput1), and its select ("mux_select").
enum class ScanPinGroup { MuxInput, MuxInput1, Select, Other };
ScanPinGroup scanPinGroup(const std::string& role);

// True for the types drawn as a gate symbol rather than a box.
bool isGateSymbol(PrimitiveType type);

// Room a gate leaves on its left, between the pin ticks and its body, when
// an input is drawn with a bubble (Port::inverted): its body is that much
// wider, so the gate keeps its shape.
inline constexpr float kInputBubbleW = kGrid;

// A gate with more than one right-side pin can't be drawn as its symbol and
// falls back to a box.
//
// A scan flop (ScanDff) is a mux feeding a flop, in one box-sized symbol:
// `leftGroups` (one per left pin, scanPinGroup(); absent = Other) puts the
// mux inputs at the top, on the mux, then the select pins, whose leads rise
// into the mux's bottom, then the rest, whose leads run past the mux to the
// flop. The mux always spans at least two pin rows, so it reads as a mux
// even while only one of its inputs is shown.
//
// `inputBubbles`: a gate with an inverted input shown is kInputBubbleW
// wider, the room its bubbles take before the body (pins don't move).
SymbolGeometry symbolGeometry(PrimitiveType type,
                              const std::vector<std::string>& leftNames,
                              const std::vector<std::string>& rightNames,
                              const std::vector<ScanPinGroup>& leftGroups = {},
                              bool inputBubbles = false);

// A mux is a box whose right side is narrowed to a trapezoid, its outputs
// centered on the right. With `leftGroups` saying what its pins do, its data
// inputs run down from the top, the one passed at select 0 above the one
// passed at 1 (each keeps a row even when not shown, so its place says which
// it is), and the select pin is below the body, its lead rising into it
// (`scanMux`); otherwise its inputs run down from the top in order. muxSlant() is how far the right edge's ends are
// pulled in, top and bottom, for a mux `h` high with `rightPins` outputs --
// always short of the outermost output, so every pin touches the body.
float muxSlant(float h, size_t rightPins);

// Word-level operators (add, sub, mul, shifts, divmod) and adder cells are boxes with room
// for their operator glyph between the two columns of pin names.
bool isOperatorSymbol(PrimitiveType type);
inline constexpr float kOperatorGlyphW = 2.f * kPinPitch;

// ---------------------------------------------------------------------------
// Layered placement (Sugiyama-style):
//   1. cycles are broken (DFS back edges are ignored for layering);
//   2. each instance gets a logic level: longest path from the sources; an
//      instance driving a top-level output and no other instance goes to
//      the last column, next to the output ports; then each source is pulled
//      right next to its nearest receiver;
//   3. instances are ordered within each level by barycenter sweeps to cut
//      wire crossings (first-seen order breaks ties, so adding a net mostly
//      appends to the drawing);
//   4. levels become columns, with a routing channel between neighbors that
//      grows with the number of wires crossing it (a merged bus is one);
//   5. each column is placed vertically by isotonic regression towards the
//      heights that put an instance's pins level with the pins they connect
//      to (straight wires), keeping the column order and spacing.
//   6. a column with more than `maxSinkRows` sinks -- nodes nothing placed
//      is driven by (a net's loads: flops, a summary box) -- is wrapped into
//      a grid, placed before the column's other nodes, which keep the last
//      column next to what they drive. The grid has a band of rows per
//      driver (a sink's nearest one), in column order: each band's sinks,
//      in their order, are dealt into as few columns of at most that many
//      as needed (balanced), starting from the grid's first column, and the
//      band is placed level with its driver, below the band above it
//      (kBandGap apart), rows aligned across its columns. So no driver's
//      wires cross another driver's sinks. Each grid column is a level of
//      its own (Placement::level), with a channel before it like any
//      other. 0: no limit.
// Stability: a node can carry a hint, where an earlier layout put it (its
// Placement::logicLevel and pos.y). When any node has one, the hinted nodes
// keep their arrangement and the others are fitted around them:
//   - columns: hinted nodes keep their columns relative to each other (one
//     column stays one column, in the same left-to-right order, no closer
//     together); an edge between two of them going the other way, or within
//     a column, is drawn as a feedback wire instead of moving them. The
//     others are levelled around them by longest path, which may move a
//     whole run of hinted columns right to make room, together;
//   - order: in a column, hinted nodes keep their top-to-bottom order;
//   - heights: hinted nodes stay at their heights unless a node placed
//     between two of them needs room.
//   Sink grids (step 6) are laid out as usual. With no hints, nothing above
//   applies: the layout is exactly the unhinted one.
// Pure geometry: the result depends only on the inputs, in their order.
// ---------------------------------------------------------------------------
struct PlaceNode {
    float w = 0.f, h = 0.f;
    // Room it needs left of its column, in the channel before it: tags of
    // constants tied to its input pins (see layeredPlacement step 4).
    float left = 0.f;
    bool  drivesOutput = false;  // drives a net that reaches a top-level output
    // Order among sinks the crossing reduction can't tell apart (same
    // barycenter: e.g. the loads of one driver pin): lower first. The
    // caller's, e.g. the natural order of the names (naturalLess).
    int   rank = 0;
    // Where an earlier layout put it (see Stability above).
    bool  hinted    = false;
    int   hintLevel = 0;    // that layout's Placement::logicLevel
    float hintY     = 0.f;  // that layout's Placement::pos.y
};
struct PlacePin {
    int   node = 0;
    float dy   = 0.f;   // pin offset from the node's top edge
    // Order among the bits of one merged bus pin (they share `dy`): its
    // bit's place in the bus, so the loads of a bus pin follow its bits
    // where the crossing reduction can't tell them apart. 0 otherwise.
    float sub  = 0.f;
};
struct PlaceNet {
    std::vector<PlacePin> drivers;
    std::vector<PlacePin> receivers;
};
struct Placement {
    std::vector<ImVec2> pos;    // top-left per node
    std::vector<int>    level;  // logic level per node (0 = leftmost column)
    // The level before sink grids split columns (step 6): what a later
    // layout takes as PlaceNode::hintLevel.
    std::vector<int>    logicLevel;
};
Placement layeredPlacement(const std::vector<PlaceNode>& nodes, const std::vector<PlaceNet>& nets,
                           int maxSinkRows = 0);

// Stacks the top-level port flags of one side of the drawing: each wants the
// height of the pin it connects to (`desiredY`), and no two may be closer than
// kPinPitch. Returns the heights, in input order, as close to their desired
// ones as that spacing allows. Each of `blocks` (indices into desiredY,
// top to bottom) stays together, its ports kPinPitch apart: the flags of
// an expanded bus, drawn with one bracket. Placed as one item, as close
// to its ports' desired heights as it can be.
std::vector<float> stackPorts(const std::vector<float>& desiredY,
                              const std::vector<std::vector<size_t>>& blocks = {});

// ---------------------------------------------------------------------------
// Orthogonal net routing. Box rectangles are obstacles, and the vertical
// strips free of any box between the placed columns are routing channels.
// Each net is a tree:
//   - a vertical trunk in the channel next to the driver pin, and one in the
//     channel next to each group of receivers further away;
//   - a horizontal spine joining those trunks, at the driver's height when
//     that line is free, else at the nearest free height;
//   - a horizontal branch from each pin to its trunk.
// Trunks sharing a channel are spread over distinct tracks, so two nets never
// overlap on one vertical line, ordered so that two nets' horizontals at the
// same height never overlap either (channel routing's vertical constraints);
// trunks that don't overlap vertically share a track. A
// junction dot marks every point where three or more wire directions meet.
// ---------------------------------------------------------------------------
struct RouteRect {
    float x0 = 0.f, y0 = 0.f, x1 = 0.f, y1 = 0.f;
    bool operator==(const RouteRect&) const = default;
};
// The row `s`'s shown name takes above it, if it has one -- an obstacle
// like the symbol itself.
std::optional<RouteRect> nameRect(const InstanceShape& s, const NameWidthFn& width);
// Likewise the row its shown model takes below it.
std::optional<RouteRect> modelRect(const InstanceShape& s, const NameWidthFn& width);
// Net labels (a host style's label on a net, Port::netLabel): drawn above
// the wire right past its driver pin, kNetLabelGap from it (and from the
// shape's name when the name's row reaches down to the label's), its bottom
// kNetLabelLift over the wire. `rect` runs from the shape's right edge (so it
// joins the box's span: the wire's trunk goes in the channel after it) to
// the label's end; it's a routing obstacle and part of the footprint, so the
// label never sits under a box, a name, a flag or a trunk. `at` is where the
// text starts, on its bottom line. One per labeled right-side pin.
inline constexpr float kNetLabelGap      = 6.0f;
inline constexpr float kNetLabelH        = 15.0f;  // a label's row, for kNetLabelFontSize text
inline constexpr float kNetLabelLift     = 2.0f;
inline constexpr float kNetLabelFontSize = 11.0f;
struct NetLabelPlace {
    RouteRect rect;
    ImVec2    at;
    int       portId = -1;
};
std::vector<NetLabelPlace> netLabelPlaces(const InstanceShape& s, const NameWidthFn& width);
struct RoutePin {
    ImVec2 at;
    bool   right = true;   // the wire leaves the pin to the right (else left)
    bool operator==(const RoutePin& o) const { return at.x == o.at.x && at.y == o.at.y && right == o.right; }
};
struct RouteNet {
    RoutePin              driver;
    std::vector<RoutePin> receivers;
    // Regions (see routeNets): a confined net's spine stays out of every
    // region but the ones listed here, the ones it's inside, and in the
    // innermost of them when it can.
    bool                  confined = false;
    std::vector<int>      inside;
    bool operator==(const RouteNet&) const = default;
};
// A module frame: its left and right edges split the routing channels when
// it's a `wall` (it has pins on them), and it keeps confined nets outside it
// from running a spine through it.
struct RouteRegion {
    RouteRect r;
    bool      wall = false;
    bool operator==(const RouteRegion&) const = default;
};
struct RouteSegment {
    ImVec2 a, b;
};
struct RoutedNet {
    std::vector<RouteSegment> segments;
    std::vector<ImVec2>       junctions;
    // The region the net's wires belong in (-1: none): the innermost one
    // it's inside (a confined net), else the innermost one holding all its
    // pins. Its spine stays in it when there's a free row there.
    int                       home = -1;
};
// `keepOut` areas (labels drawn outside boxes) aren't obstacles for channels
// or pin stubs, but a spine avoids running through them when it can.
std::vector<RoutedNet> routeNets(const std::vector<RouteNet>& nets,
                                 const std::vector<RouteRect>& obstacles,
                                 const std::vector<RouteRect>& keepOut = {},
                                 const std::vector<RouteRegion>& regions = {});
// routeNets(), remembered: routing is deterministic, so the same inputs
// give the same wires, and a view drawn again unchanged (panned, zoomed,
// hovered) isn't routed again. Routing is most of what laying the
// schematic out costs each frame; comparing its inputs is linear.
class RouteCache {
public:
    const std::vector<RoutedNet>& route(const std::vector<RouteNet>& nets,
                                        const std::vector<RouteRect>& obstacles,
                                        const std::vector<RouteRect>& keepOut,
                                        const std::vector<RouteRegion>& regions);
    void clear() { valid_ = false; }
    // How many times route() has routed (rather than reused), for tests.
    unsigned routings() const { return routings_; }
private:
    bool                     valid_ = false;
    unsigned                 routings_ = 0;
    std::vector<RouteNet>    nets_;
    std::vector<RouteRect>   obstacles_, keepOut_;
    std::vector<RouteRegion> regions_;
    std::vector<RoutedNet>   routed_;
};
// The regions grown (vertically) so each holds the wires of the nets whose
// home it is: a spine that found no free row inside its frame runs past an
// edge, and the frame takes it in, with room for its label row above. A
// grown region's enclosing regions keep their margins around it.
std::vector<RouteRect> fitRegionsToRoutes(const std::vector<RouteRegion>& regions,
                                          const std::vector<RoutedNet>& routed);

// ---------------------------------------------------------------------------
// One endpoint of an equipotential: a top-level term, or a pin on an instance
// occurrence. Drivers are top-level inputs and instance outputs; everything
// else is a receiver.
// ---------------------------------------------------------------------------
struct Item {
    std::string            label;       // port/term name (for matching, port rendering)
    Direction              direction   = Direction::Inout;
    bool                   isTerm      = false;
    DesignRef              designRef{};
    PrimitiveType          primitiveType = PrimitiveType::Unknown;
    unsigned               termChildId = 0;
    std::optional<int>     termBit;
    bool                   clock = false;  // a sequential cell's clock pin
    std::string            role;           // naja's term role, "" = data (BitTerm::role)
    bool                   inverted = false;  // a gate input with a bubble (BitTerm::inverted)
    char                   constantValue = 0;  // a constant source's (InstTermOccurrence's)
    char                   inlineConstant = 0; // a literal on the pin itself
    // The pin's net at its own level, for display (displayNetLabel()); ""
    // when the host didn't say (older hosts) or the pin is unconnected.
    std::string            netName;
    // The same net as get_sources/get_properties address it (NetAddress):
    // absent when netName is.
    std::optional<NetAddress> net;
    std::vector<unsigned>  pathIds;
    // Only meaningful for instance occurrences (isTerm == false): whether
    // this instance's model has sub-instances worth expanding into a nested
    // schematic box.
    bool                   hasInstances = false;
    // Total bit-term count of the instance's model, if known.
    std::optional<size_t>  bitTermCount;
    // Whether the instance itself has source references (get_sources).
    bool                   hasSources = false;
    // Instance occurrences only: per-segment instance names / model names of
    // the full hierarchical path (the last entry is the instance itself).
    // `path` is the instance's identity in the layout.
    InstancePath             path;
    std::vector<std::string> pathModels;
    DirectionStatus          directionStatus = DirectionStatus::Declared;  // BitTerm's
    BlackBoxKind             blackbox = BlackBoxKind::None;  // the instance's model
};

void buildItems(const Equipotential* eq, std::vector<Item>& drivers, std::vector<Item>& receivers);

// ---------------------------------------------------------------------------
// Net segments. With module frames drawn, a net with a graph (Equipotential::
// graph) is wired one segment at a time -- the net inside one frame -- joined
// through pins on the frames' edges, so a wire only ever enters a frame
// through one of its pins. splitNet() cuts a net into those segments:
//   - nodes joined by an assign, or by a pin of an instance with no frame
//     drawn (`frames`), are one segment: the wire just goes on;
//   - from the segment of the net's first driving end, each port edge is a
//     frame pin, entering the frame (signal flowing in: on its left edge) or
//     leaving it (on its right edge), whichever way the walk crosses it. The
//     segment it's reached from gets the pin's face on its side as a
//     receiver; the segment beyond it, the other face as its source.
//   - an edge closing a cycle is a pin too, a receiver on both sides.
// `endNodes` gives the graph node of each of the caller's ends, `drives`
// which ones drive. Nothing (draw the net whole) when an end isn't on the
// graph, no end drives, or no frame pin is crossed.
// ---------------------------------------------------------------------------
struct FramePin {
    InstancePath       frame;       // the hierarchical instance
    unsigned           termId = 0;
    std::optional<int> bit;
    std::string        name;        // its label: "a", "d[3]"
    Direction          direction = Direction::Inout;
    bool               entering = true;  // left edge (else right)
    char               inlineConstant = 0;
};
struct SegmentEnd {
    int  end   = -1;     // one of the caller's ends, or
    int  pin   = -1;     // a frame pin (index in NetSegments::pins)
    bool inner = false;  //   on its inside face
    bool operator==(const SegmentEnd& o) const { return end == o.end && pin == o.pin && inner == o.inner; }
};
struct NetSegment {
    InstancePath            scope;    // the design it's in (the outermost, if it spans several)
    std::string             net;      // the net at its source: the driver's, or on the source pin
    std::optional<size_t>   node;     // the graph node `net` is read from
    SegmentEnd              source;
    std::vector<SegmentEnd> receivers;
};
struct NetSegments {
    std::vector<FramePin>   pins;
    std::vector<NetSegment> segments;   // the driver's first
};
std::optional<NetSegments> splitNet(const NetGraph& graph, const std::vector<std::optional<size_t>>& endNodes,
                                    const std::vector<bool>& drives, const std::set<InstancePath>& frames);

// ---------------------------------------------------------------------------
// Opened instances. A hierarchical instance opened in the schematic
// (load_instance_view) is drawn as its contents rather than as a box: the
// nets of its model, each an equipotential whose occurrences are the pins of
// the instance's own children (under its full path) and whose `terms` are
// the instance's pins the net reaches, seen from inside.
// ---------------------------------------------------------------------------
struct OpenedInstance {
    InstancePath               path;
    std::vector<std::string>   pathModels;  // matching model names
    std::vector<Equipotential> nets;
    // Tells this reply from any other, as Equipotential::serial does: what
    // OpenedViewCache compares, so it must not be edited once given to it.
    std::uint64_t              serial = Equipotential::nextSerial();
};

// A pin of an opened instance with nothing outside it in view, drawn as a
// port flag inside the instance's frame. Its shape has a made-up path: the
// instance's, plus a segment with an id from kBoundaryIdBase up, never sent
// to the host (the pin is addressed by `owner` and `term`).
inline constexpr unsigned kBoundaryIdBase = 0xE0000000u;
struct BoundaryPin {
    InstancePath             owner;
    std::vector<std::string> ownerModels;
    BitTerm                  term;        // the owner's pin, its own direction
    bool operator==(const BoundaryPin&) const = default;
};

struct OpenedView {
    std::vector<Equipotential>          nets;
    std::map<InstancePath, BoundaryPin> boundary;  // by the flag's made-up path
};

// The nets to draw once the instances in `opened` are open: `shown` (the
// nets in view) and every opened instance's nets, joined where they meet --
// a shown net reaching an opened instance's pin continues, through it, on
// the instance's inside net on that pin; an opened instance inside another
// joins its parent's nets the same way. An opened instance's own pins are
// dropped (it has no box). A directly tied input or a pin whose net reaches
// nothing outside becomes a BoundaryPin, an occurrence of the flag's made-up
// path driving the inside net (an input) or receiving it (an output).
// Shown nets keep their traces and stay separate from each other.
OpenedView openInstances(const std::vector<const Equipotential*>& shown,
                         const std::map<InstancePath, OpenedInstance>& opened);

// openInstances(), remembered, as RouteCache remembers the routing: joining
// the nets of a module with thousands of them each frame is slow, and they
// only change on a click or a reply. The shown nets (few once a module is
// opened) are compared whole, who shows them included; the opened instances
// by their serials.
class OpenedViewCache {
public:
    // Valid until the next join() or clear().
    const OpenedView& join(const std::vector<const Equipotential*>& shown,
                           const std::map<InstancePath, OpenedInstance>& opened);
    void clear();
    // How many times join() has joined (rather than reused), for tests.
    unsigned joins() const { return joins_; }
    // For tests: join again at every reuse, and count the reused views that
    // differ from what's joined afresh (0, or the cache misses an input).
    void     setChecking(bool on) { checking_ = on; }
    unsigned staleReuses() const { return staleReuses_; }
private:
    bool                                                valid_ = false;
    bool                                                checking_ = false;
    unsigned                                            joins_ = 0;
    unsigned                                            staleReuses_ = 0;
    std::vector<Equipotential>                          shown_;
    std::vector<std::pair<InstancePath, std::uint64_t>> opened_;
    OpenedView                                          view_;
};

// ---------------------------------------------------------------------------
// Closed boxes. A hierarchical instance drawn as a box (not opened) hides
// what's inside it: a net reaching pins inside it reaches the box's own pins
// instead, or the instance would be drawn twice -- as the box, and as the
// frame around the leaf inside (clicking the output of a box whose driver is
// inside it). `boxes` are the instances drawn as boxes, each with an
// occurrence of it to copy its fields from (its term is replaced).
//
// The pins inside the outermost box holding them are dropped, and the box's
// pins the net crosses (the port edges of its graph into the box) take their
// place, on the graph node outside it; the graph loses the nodes inside.
// A trace reaching a pin inside reaches the box. Without a graph the box's
// pins can't be told, and the net is left as it is. nullopt: nothing inside
// a box, the net is drawn as it is; a net left with under two ends is
// returned empty (nothing to draw).
// ---------------------------------------------------------------------------
std::optional<Equipotential> foldIntoBoxes(const Equipotential& eq,
                                           const std::map<InstancePath, InstTermOccurrence>& boxes);

// ---------------------------------------------------------------------------
// Constant sources. A net a structural constant drives (an equipotential's
// "constant_sources": 1'b0, 1'b1, 1'bx or 1'bz, at the design it's in) has
// no pin driving it: each constant becomes a made-up one-pin instance
// driving the net, in the design the constant is in (so Show Hierarchy
// frames it there), on the constant's graph node (so frame pins and
// folding into closed boxes treat it as any driver). Its path is the
// constant's design plus a segment with id `idOf(key)` (from
// kConstantIdBase up, never sent to the host), its pin is "1'b0" ...
// "1'bz", an output, and its occurrence's primitiveType is
// PrimitiveType::Constant with the value in `constantValue`. The same key
// -- the constant net, at its path -- gives the same id, so a constant
// reached by two nets that are later joined (openInstances()) is one
// source. nullopt: no constant source, the net is drawn as it is. Only
// "constant_sources" count, never a sampled value (SignalValueStore).
// ---------------------------------------------------------------------------
inline constexpr unsigned kConstantIdBase = 0xD0000000u;
using ConstantKey = std::tuple<InstancePath, unsigned, int>;  // path, net id, bit (-1: none)
std::optional<Equipotential> addConstantSources(const Equipotential& eq,
                                                const std::function<unsigned(const ConstantKey&)>& idOf);
// Whether `path` is a constant source's (its last segment made up by
// addConstantSources()).
bool isConstantSourcePath(const InstancePath& path);
// "1'b0", "1'b1", "1'bx", "1'bz": a constant source's pin, and its label.
std::string constantLiteral(char value);

// ---------------------------------------------------------------------------
// Fanout summaries (ViewOptions max_sinks/group_by). A net with more
// instance sinks than `maxSinks` draws the first ones, and the rest are
// gathered into groups, one summary box each ("DFF x812"), wired from the
// driver. Never gathered: a driver of any net, an instance in `pinned` (the
// caller's: shown on its own, selected, diagnosed...), a sink a net with few
// enough sinks draws anyway, a group the user expanded (`expanded`), nor a
// group of a single instance -- an instance drawn for any reason is drawn
// as itself on every net. Top-level ports are never gathered.
//
// A group is keyed by what it gathers: the model (Model), the module
// holding the sinks (Hierarchy), the receiving pin's naja role, by
// fanoutRoleGroup() (Role), or the receiving pin -- every clock pin
// together, else by base name (Pin).
// ---------------------------------------------------------------------------
// The group a receiving pin falls in with group_by "role", by its naja
// term role: "clock" (also a pin naja models as a clock with no role set),
// "reset", "set", "enable", "scan", "address", "select" (a mux's), else "data".
std::string fanoutRoleGroup(const Item& receiver);

struct FanoutGroupKey {
    std::string  text;     // Model: the model; Role: fanoutRoleGroup(); Pin: the pin's base name
    InstancePath module;   // Hierarchy: the module containing the sinks
    bool         clock = false;  // Pin: the clock pins
    auto tie() const { return std::tie(text, module, clock); }
    bool operator<(const FanoutGroupKey& o) const { return tie() < o.tie(); }
    bool operator==(const FanoutGroupKey& o) const { return tie() == o.tie(); }
};
struct FanoutNet {
    std::vector<Item> drivers, receivers;
};
struct FanoutGroup {
    size_t              net = 0;      // index in the nets given
    FanoutGroupKey      key;
    std::string         label;        // "DFF x812" (with a multiplication sign), the summary's name
    std::string         pin;          // the summary's input pin: the sinks' pin if they share one
    bool                clock = false;  // every gathered pin is a clock pin
    std::vector<size_t> receivers;    // the gathered receivers (indices in the net's)
    size_t              count = 0;    // distinct instances gathered
    // The deepest module holding every gathered sink, and its models: where
    // the summary goes when the hierarchy is shown.
    InstancePath             module;
    std::vector<std::string> moduleModels;
};
struct FanoutPlan {
    std::vector<std::vector<int>> groupOf;  // per net, per receiver: its group, or -1 (drawn)
    std::vector<FanoutGroup>      groups;
};
using FanoutExpandedFn = std::function<bool(size_t net, const FanoutGroupKey& key)>;
FanoutPlan planFanout(const std::vector<FanoutNet>& nets, int maxSinks, FanoutGroupBy groupBy,
                      const std::set<InstancePath>& pinned, const FanoutExpandedFn& expanded);

// ---------------------------------------------------------------------------
// Hierarchy grouping: nested frames for the hierarchical modules containing
// the displayed leaf instances. A driver trace (or any equipotential) spans
// leaf cells anywhere in the design; without this, they're shown as one flat
// sea of boxes and the module structure is lost.
//
// Each leaf keeps the logic level the layered placement gave it, and the
// modules become a tree of
// frames laid out bottom-up: inside a frame, its own leaves and sub-frames
// are bucketed into columns by the (average) logic column of their contents,
// left to right, and stacked by their original vertical order. That keeps the
// left-to-right signal flow while guaranteeing frames nest cleanly and never
// overlap.
// ---------------------------------------------------------------------------
struct LeafHier {
    InstancePath             path;        // full instance-name path, leaf last
    std::vector<std::string> pathModels;  // matching model names ("" if unknown)
    int                      level = 0;   // logic level (layeredPlacement)
};

struct HierFrame {
    InstanceShape shape;    // isHierGroup set, label "inst (Model)" in `name`,
                            // the module's instance path in `path`
};

// Extra room a frame needs for its pins (see splitNet): inside its left and
// right edges, past the padding, and its least height.
struct FrameRoom {
    float left = 0.f, right = 0.f, minH = 0.f;
};
// Heights for the pins on one side of a frame, `want` sorted ascending
// (where each would line up with what it leads to): on the grid, at least
// kPinPitch apart, within [lo, hi] as far as they fit (pushed down from lo,
// then up from hi).
std::vector<float> stackEdgePins(const std::vector<float>& want, float lo, float hi);

// A frame drawn with no leaf in it: a module a net only goes through (a
// feed-through), placed like a leaf at that logic level (a half level puts
// it in a column of its own between two) and height.
struct EmptyFrame {
    std::vector<std::string> pathModels;  // model per level of its path
    float level = 0.f;
    float y     = 0.f;
};

// Moves the leaves of `instances` (looked up through pathToInstId) into their
// module frames and returns the frames, parent first, with ids allocated from
// nextInstId. Leaves inside a frame get their `label` shortened to the leaf
// name; a column is as wide as its widest footprint (see footprintWidth).
// Returns an empty vector, leaving every shape untouched, when no displayed
// leaf sits below the top design (no hierarchy to show).
std::vector<HierFrame> layoutHierarchyGroups(const std::map<InstancePath, LeafHier>& leafHier,
                                             std::vector<InstanceShape>& instances,
                                             const std::map<InstancePath, int>& pathToInstId,
                                             int& nextInstId,
                                             const NameWidthFn& nameWidth,
                                             const std::map<InstancePath, FrameRoom>& room = {},
                                             const std::map<InstancePath, EmptyFrame>& empty = {});

// The frames layoutHierarchyGroups() draws for these leaves: every module
// above a leaf, when any leaf is below the top.
std::set<InstancePath> framePaths(const std::map<InstancePath, LeafHier>& leafHier);

} // namespace SchematicLayout
