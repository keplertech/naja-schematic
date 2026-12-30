#pragma once

#include <string>
#include <unordered_map>
#include <vector>
#include <imgui.h>
#include "SignalValueStore.h"
#include "Types.h"   // ensures InstanceShape, Port, NetWire are known
#include "SchematicLayout.h"
#include "SchematicPainter.h"
#include "Theme.h"

// World width of an instance name drawn with the current ImGui font at
// SchematicLayout::kNameFontSize: what the layout makes room for.
float instanceNameWidth(const std::string& name);
// World width of a net label (Port::netLabel) at
// SchematicLayout::kNetLabelFontSize.
float netLabelWidth(const std::string& label);
// World size of a port flag (modelName "port") and its name, as
// drawBoundaryPortInstance draws them at 1x: the flag's body and tip, then
// the name past its base.
// `hierPin`: an opened instance's pin drawn without frames, whose open
// circle sits past the flag's outer end, before its name.
float boundaryFlagWidth(const std::string& name, bool hierPin = false);
float boundaryFlagHeight();
// Where a module frame's pin (Port::framePin) has its name: inside the
// frame, above the wire, from the frame's edge -- as far as the name and a
// kNetLabelGap each side of it. The name starts kNetLabelGap past the edge
// (or ends that far before it), on the rect's bottom line.
SchematicLayout::RouteRect framePinLabelRect(const InstanceShape& frame, const Port& p);
// The same for an opened instance's pin on its frame's edge
// (InstanceShape::onFrameEdge), whose shape is the point on the edge.
SchematicLayout::RouteRect edgePinLabelRect(const InstanceShape& pin, const Port& p);
std::optional<SchematicLayout::RouteRect> inlineConstantRect(const InstanceShape& inst, const Port& p);

// The world rect a shape covers when drawn: the shape, plus its name row or
// its port flag.
void shapeWorldExtent(const InstanceShape& inst, ImVec2& outMin, ImVec2& outMax);

struct Transform {
    float scale = 1.0f;
    ImVec2 offset = ImVec2(0,0);
    ImVec2 screenOrigin = ImVec2(0,0);
};

class SchematicView {
public:
    // Zooms by `factor` about `anchor` (canvas-local pixels): the world point
    // under it stays put on screen. Counts as user interaction (no auto-fit).
    void zoomBy(float factor, const ImVec2& anchor);

    std::vector<InstanceShape> instances;
    std::vector<NetWire> nets;
    // A routed net: one orthogonal wire tree from a driving pin to all its
    // receivers, in world coordinates (SchematicLayout::routeNets). Its
    // NetWires are marked `routed` and aren't drawn on their own.
    struct NetRoute {
        std::vector<SchematicLayout::RouteSegment> segments;
        std::vector<ImVec2> junctions;   // three or more directions meet here
        ImU32       color = NetWire{}.color;
        // Two or more visible traces share this tree: it's drawn striped in
        // their colors (world-anchored dashes) rather than in `color` (the
        // convergence color), which is kept for when stripes are too short
        // to read at the current zoom.
        std::vector<ImU32> stripeColors;
        bool        isBus = false;
        // Some of its sinks are hidden in a fanout summary (planFanout()):
        // drawn dashed, world-anchored, so the wire itself says it goes on.
        bool        partial = false;
        std::string netName;
        // Host styling (StyleStore): wire width in world units (0 = the
        // default), and a label (the legend's). Drawn as `labelText` (the
        // driver pin's Port::netLabel) starting at `labelAt`, on its bottom
        // line, when `hasLabel` (SchematicLayout::netLabelPlaces()), else on
        // the longest horizontal run.
        float       width = 0.0f;
        std::string label;
        bool        hasLabel = false;
        ImVec2      labelAt;
        std::string labelText;
        // The net this tree draws, and whether it's the selected one
        // (SelectionStore): drawn over a selection-colored halo.
        SchematicNetRef ref;
        bool        selected = false;
        // Selected, and starting at the end driving the selection: ringed.
        // Of a net selected across the hierarchy, only the tree starting at
        // its driver, not those going on from a frame pin.
        bool        driverMark = false;
        // The shown equipotentials it's part of (NetWire::equis).
        std::vector<int> equis;
        // Every net it draws, by ids: one, or each bit's of a bus.
        std::vector<NetAddress> nets;
        // The pin it starts from (its driver, or a frame pin on the way
        // from it): as drawn this frame, and just past its tick, where a
        // selected net's driver mark goes.
        int         srcInstance = -1, srcPortId = -1;
        ImVec2      startAt;
        // Its net, as the host addresses it (NetWire::net): what the wire's
        // context menu asks Show Sources/Show Properties about.
        std::optional<NetAddress> net;
        // The captured signal whose value is shown on it, if any
        // (SignalValueStore's "net" items).
        std::optional<SignalValueStore::Signal> signal;
        // On the wire that shows it: the names its format goes by, and how
        // many bits it has.
        std::vector<SignalValueStore::Signal> valueNames;
        size_t                                valueBits = 0;
        // That value as written: also in the wire's tooltip, at any zoom.
        std::string                           valueText;
    };
    std::vector<NetRoute> routes;
    // An expanded top-level bus: its bit flags, stacked together on one
    // side of the sheet, drawn with a bracket on their outer side and the
    // bus's name past it.
    struct PortBracket {
        std::vector<int> flagIds;  // the flags' InstanceShape ids
        std::string      label;    // e.g. "d[3:0]"
        bool             isInput = true;  // left side of the sheet
    };
    std::vector<PortBracket> portBrackets;
    Transform transform;
    // Pin under the cursor (drawn highlighted), -1 = none. Set each frame by
    // the owning view, which does the hit-testing.
    int hoveredPortId = -1;
    // The shape whose open/close glyph is under the cursor, or -1.
    int hoveredToggleId = -1;

    // As far out as the view moves by itself (going to an object, opening an
    // instance). The user and a fit go further when the drawing needs it:
    // see zoomFloor().
    float minScale = 0.1f;
    float maxScale = 6.0f;

    // Coordinate conversions
    ImVec2 worldToScreen(const ImVec2& world, const ImVec2& canvasPos, const ImVec2& canvasSize) const;
    void worldRectToScreen(float x, float y, float w, float h,
                           const ImVec2& canvasPos, const ImVec2& canvasSize,
                           ImVec2& outMin, ImVec2& outMax) const;

    // Helpers (marked const so they can be used from const methods)
    // By id, through an index of `instances` rebuilt when it's found stale
    // (shapes are added, removed and reordered freely): constant time while
    // the shapes don't change, as when a frame wires every pin.
    InstanceShape* findInstanceById(int id) const;
    Port* findPortById(InstanceShape& inst, int portId) const;

    // Port absolute position in world coords
    ImVec2 portWorldPos(const InstanceShape& inst, const Port& port) const;

    // Interaction + view helpers
    void handleInteraction(const ImVec2& canvasPos, const ImVec2& canvasSize);
    // A mouse drag is panning the canvas.
    bool panning() const { return panning_; }
    void requestFit(bool resetInteraction = false);
    // Fits if asked to, and again when the canvas is resized, until the user
    // moves the view (pan, zoom, holdView()).
    void updateFitIfNeeded(const ImVec2& canvasPos, const ImVec2& canvasSize, float padding = 40.0f);
    // Like requestFit(true), but fits the given world-space rect instead of
    // the whole contents (e.g. zooming onto one hierarchy frame).
    void requestFitRect(const ImVec2& worldMin, const ImVec2& worldMax);
    // The view was moved on purpose: resizing the canvas leaves it as it is,
    // until the next fit.
    void holdView() { hasUserInteraction_ = true; }

    // Draw helpers (const)
    void drawInstance(SchematicPainter* dl, const InstanceShape& inst,
                      const ImVec2& canvasPos, const ImVec2& canvasSize) const;
    void drawNet(SchematicPainter* dl, const NetWire& net,
                 const ImVec2& canvasPos, const ImVec2& canvasSize) const;
    void drawRoute(SchematicPainter* dl, const NetRoute& route,
                   const ImVec2& canvasPos, const ImVec2& canvasSize) const;
    // Constant tags' world rects this frame (inlineConstantRect()): a
    // bus's slash and name keep off them (drawRoute()).
    std::vector<SchematicLayout::RouteRect> inlineTags;
    // The net names drawn along wires so far this frame (screen rects),
    // which the next ones keep off.
    mutable std::vector<std::pair<ImVec2, ImVec2>> wireNames;

    // Main render entry (parameters by const reference)
    void render(ImDrawList* dl, const ImVec2& canvasPos, const ImVec2& canvasSize);
    void render(SchematicPainter& painter, const ImVec2& canvasPos, const ImVec2& canvasSize);

    // The whole schematic as an SVG document, at 1x with `margin` world
    // units around it, without transient interaction feedback (hover,
    // pending pins); the selection is kept. "" when there is nothing to draw.
    // Each net, instance, port flag, summary and module frame is a <g> with
    // data-* attributes naming it (the drawing itself is unchanged). The
    // export decorations of ViewOptions::current() apply (title band above,
    // legend and caption below, hide_ui_glyphs); exportPng() draws the same.
    std::string exportSvg(float margin = 24.0f) const;
    // The same drawing as a PNG file's bytes, `scale` pixels per SVG pixel
    // (RasterPainter: every stroke, radius and font size scaled with it,
    // over a white background). "" when nothing is drawn, or when the image
    // would be larger than kMaxPngPixels.
    std::string exportPng(float scale = 1.0f, float margin = 24.0f) const;
    static constexpr double kMaxPngPixels = 120e6;
    // Set on the copy exportSvg() draws: skips transient interaction feedback.
    bool exporting = false;
    // Set on the export copy by ViewOptions' hide_ui_glyphs: leaves out the
    // "more pins" dots of a partial box and the hollow stubs of open pins,
    // which only mean something to a viewer's user (clicks).
    bool hideUiGlyphs = false;
    // The colors it's drawn in (see Theme.h): paper by default, and on the
    // export copy whatever the theme; EquipotentialView sets the theme's on
    // the view it shows.
    SchematicPalette colors;

    // One row of an export's legend (ViewOptions' legend): a net color and
    // what it stands for -- a visible trace's label, or a host style's
    // label on a net. Filled by EquipotentialView with the shapes.
    struct LegendEntry {
        ImU32       color = 0;
        std::string label;
    };
    std::vector<LegendEntry> legend;

    bool computeWorldBounds(ImVec2& outMin, ImVec2& outMax) const;

    // A review badge as drawn, in screen coordinates: an instance box's or
    // module frame's (portId -1), or a pin's (a top-level port's flag
    // included). What the view hit-tests to show and open the threads.
    struct ReviewBadge {
        int    instanceId = -1;
        int    portId = -1;
        ImVec2 center;
        float  radius = 0.0f;
    };
    // Every badge shown at the current zoom (hidden with the labels).
    std::vector<ReviewBadge> reviewBadges(const ImVec2& canvasPos, const ImVec2& canvasSize) const;

    // The <g> attributes the export gives an instance box, port flag,
    // fanout summary or module frame, and a net (named by its driver pin;
    // `partial`: some of its sinks are in a fanout summary).
    static SchematicPainter::GroupAttrs instanceGroup(const InstanceShape& inst);
    static SchematicPainter::GroupAttrs netGroup(const std::string& netName, const SchematicNetRef& driver,
                                                 const std::string& label, bool partial = false);

private:
    mutable std::unordered_map<int, size_t> idIndex_;  // findInstanceById(): id -> index in instances

    bool exportSheet(float margin, SchematicView& sheet, ImVec2& size) const;

    bool needsFit_ = true;
    bool hasUserInteraction_ = false;
    bool panning_ = false;
    bool hasFitRect_ = false;
    ImVec2 fitRectMin_{}, fitRectMax_{};
    // The last fit: the canvas's size (then, or when last resized), whether
    // it was to fitRectMin_/fitRectMax_, and the view it gave.
    ImVec2    fittedCanvas_{};
    bool      fittedToRect_ = false;
    Transform fitted_{};

    // As far out as the user can zoom: minScale, or for a drawing too large
    // for it, half the scale that shows all of it. Never above the current
    // scale, so zooming out never zooms in.
    float zoomFloor() const;
    void fitToContents(const ImVec2& canvasPos, const ImVec2& canvasSize, float padding);
    void fitToRect(ImVec2 boundsMin, ImVec2 boundsMax, const ImVec2& canvasSize, float padding);
};
