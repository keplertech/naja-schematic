#include "SchematicView.h"

#include "RasterPainter.h"
#include "ViewOptions.h"

#include <imgui.h>
#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace {
inline float clampf(float v, float lo, float hi) {
    return std::max(lo, std::min(hi, v));
}

// ---------------------------------------------------------------------------
// Label legibility helpers
//
// Names are drawn in world space (their pixel size follows zoom, like the
// boxes/ports they annotate) rather than at a fixed screen size. That keeps
// text proportional to the shrinking/growing box instead of overflowing it
// or fighting neighboring labels at any given zoom level. Below a minimum
// screen size a label is hidden outright (an unreadable smear is worse than
// no label); above a cap it stops growing so heavy zoom-in doesn't blow up
// glyphs into blurry blocks.
//
// Wires and pin ticks never vanish: they are the connectivity, and boxes
// left floating with no wire between them read as a broken drawing. A wire
// thinner than a pixel is held at a 1 px hairline whose ink fades with its
// true width (kMinPlainWireInk at most), so a far-out view reads as a light
// web under the boxes rather than a black mass; a tick just shrinks with
// the zoom. Only the decorations on them (open-pin circles, bus slashes,
// junction dots, labels) vanish when too small to read.
// ---------------------------------------------------------------------------
constexpr float kInstanceLabelBaseSize = SchematicLayout::kNameFontSize; // world-space "1x zoom" size
constexpr float kPortLabelBaseSize     = 11.0f;
constexpr float kMinLabelFontSize      = 7.0f;
constexpr float kMinValueFontSize      = 10.0f;  // a captured value's
constexpr float kMaxLabelFontSize      = 30.0f;

// Schematic-style pin: a short tick line flush with the box edge rather than a
// filled dot -- direction is read from position/wire, not from a red/green
// fill, matching the "color is reserved for highlighting" convention below.
constexpr float kPortTickBaseLen  = SchematicLayout::kPinTick; // world-space "1x zoom" tick length
// How near a run's wire a constant tag keeps its slash and name off.
constexpr float kInlineTagClear = 20.0f;

// How far a partly tied bus's tag stands left of its pin's tick end: room
// for the lead that joins them.
constexpr float kInlineTagLead = 8.0f;

constexpr float kMinPortTickLen   = 2.5f;
constexpr float kWireBaseThickness = 2.0f; // world-space "1x zoom" wire thickness
// Below a pixel, a wire is drawn this wide (see above).
constexpr float kMinWirePx = 1.0f;
// The least a plain hairline keeps of its ink's alpha, however far out. A
// highlighted wire (a trace's, a style's or a diagnosis' color) is the
// point of the drawing: it keeps all of it.
constexpr float kMinPlainWireInk = 0.35f;

// Junction dot: a filled circle marks a real electrical branch
// (one driver pin feeding more than one receiver) -- two wires that merely
// cross on screen without sharing a pin get no dot, so a dot always means
// "connected here" and a bare crossing always means "not connected."
// A wire shared by several traces is striped in their colors: dashes this
// long in world units, anchored to world coordinates so they line up across
// corners and branches. Below kMinStripePx on screen the stripes would read
// as noise, and the tree is drawn in its plain (convergence) color instead.
constexpr float kStripeWorldLen = 10.0f;
constexpr float kMinStripePx    = 5.0f;
// A wire tree some of whose sinks are hidden in a fanout summary is dashed:
// kPartialDashLen on, kPartialGapLen off, world units anchored to world
// coordinates like the stripes (which go on under the dashes). Drawn solid
// when the gaps would be under kMinPartialGapPx on screen.
constexpr float kPartialDashLen  = 6.0f;
constexpr float kPartialGapLen   = 4.0f;
constexpr float kMinPartialGapPx = 2.0f;

constexpr float kJunctionDotBaseR = 3.0f;
constexpr float kMinJunctionDotR  = 1.25f;

// Top-level design port "flag" geometry: SchematicLayout's kPortFlag*
// (shared with the pin hit test, SchematicInteraction::pickPin()).
constexpr float kBoundaryPortHalfHBase  = SchematicLayout::kPortFlagHalfH;
constexpr float kMinBoundaryPortHalfH   = SchematicLayout::kPortFlagMinHalfHPx;
constexpr float kBoundaryPortBodyHalfHs = SchematicLayout::kPortFlagBodyHalfHs;
// The gap between a flag and its name, outside it.
constexpr float kBoundaryPortLabelGap   = 4.0f;
// The bracket of an expanded bus (drawBusBrackets(), drawPortBrackets()),
// world units: its line this far from the box edge (or past the flags'
// outer end), serifs this long toward the pins, reaching this fraction of
// a pin pitch past the outer bits; the bits' names move kBusBracketRoom
// further in, and a top-level bus's name is kBusBracketRoom past it.
constexpr float kBusBracketInset = 3.0f;
constexpr float kBusBracketSerif = 2.5f;
constexpr float kBusBracketReach = 0.35f;
constexpr float kBusBracketRoom  = 4.0f;

// Near-monochrome palette (Theme.h's SchematicPalette): every instance
// shares the same flat neutral fill rather than an arbitrary per-category
// color, so color stays reserved for diagnosis/selection highlighting rather
// than decorating every box. The palette is the drawing view's: set by
// SchematicView::render() for its duration.
const SchematicPalette* g_palette = nullptr;
const SchematicPalette& pal() { return g_palette ? *g_palette : paperPalette(); }
struct PaletteScope {
    const SchematicPalette* saved = g_palette;
    explicit PaletteScope(const SchematicPalette& p) { g_palette = &p; }
    ~PaletteScope() { g_palette = saved; }
    PaletteScope(const PaletteScope&) = delete;
    PaletteScope& operator=(const PaletteScope&) = delete;
};
// World offset of each box drawn behind a fanout summary (fits in kRowSpacing's
// room under it: kRowSpacing - kNameH = 10).
constexpr float kSummaryStackStep   = 3.0f;
// World-space radius of a gate's negation bubble (NAND/NOR/XNOR/INV).
constexpr float kBubbleR = 4.0f;
// Top-level design ports get their own tint (pal().port*) so they can't be
// mistaken for an instance pin or a small instance box. Interaction feedback
// (pal().hover, pending), not a finding, stays clear of the diagnosis
// red/amber/blue-ish severities by being brighter and used only transiently.
// The selected instance (SelectionStore) gets an outline just outside its
// box, the selected net a halo around its wires, in pal().selection.
void addSelectionOutline(SchematicPainter* dl, ImVec2 rmin, ImVec2 rmax) {
    dl->AddRect(ImVec2(rmin.x - 4.0f, rmin.y - 4.0f), ImVec2(rmax.x + 4.0f, rmax.y + 4.0f),
                pal().selection, 2.0f, 0, 2.5f);
}
// Open-pin stub circle (see Port::open), world-space "1x zoom" radius.
constexpr float kOpenPinBaseR = 3.5f;
constexpr float kMinOpenPinR  = 2.0f;
// A hierarchical pin's flag (no frames): its open circle, past the flag's
// outer end, before its name.
constexpr float kHierFlagStub = 2.0f * kOpenPinBaseR + kBoundaryPortLabelGap;

// Returns 0.0f when the label would render too small to read -- callers
// should skip drawing (and any backing rect) in that case.
float labelFontSize(float baseSize, float scale) {
    float sz = baseSize * scale;
    if (sz < kMinLabelFontSize) return 0.0f;
    return std::min(sz, kMaxLabelFontSize);
}

// Same shrink-then-vanish policy as labelFontSize(), for elements (pin dots,
// wires) with no upper cap on how large they should grow when zoomed in.
float zoomedSizeOrHidden(float baseSize, float scale, float minPx) {
    float sz = baseSize * scale;
    return sz < minPx ? 0.0f : sz;
}

// How a wire is stroked on screen: never under kMinWirePx wide. A plain
// wire thinner than that keeps only the share of its ink its true width
// covers (down to kMinPlainWireInk); a highlighted one keeps it all. A wire
// drawn faint (only hidden traces show it) isn't highlighted.
struct WireStroke {
    float thickness;
    float ink;  // multiplies the alpha of the wire's colors
};
WireStroke wireStroke(float baseSize, float scale, ImU32 color, bool striped) {
    const float px = baseSize * scale;
    if (px >= kMinWirePx) return { px, 1.0f };
    const bool opaque = ((color >> IM_COL32_A_SHIFT) & 0xFF) == 0xFF;
    const bool highlighted = striped || (opaque && color != kPaperWireColor);
    return { kMinWirePx, highlighted ? 1.0f : std::max(px / kMinWirePx, kMinPlainWireInk) };
}

// `c` with its alpha scaled by `ink`.
ImU32 withInk(ImU32 c, float ink) {
    if (ink >= 1.0f) return c;
    const unsigned a = unsigned(((c >> IM_COL32_A_SHIFT) & 0xFF) * ink + 0.5f);
    return (c & ~IM_COL32_A_MASK) | (a << IM_COL32_A_SHIFT);
}

// Picks black or white text (by relative luminance) so a label stays legible
// against an arbitrary fill color, including diagnosis-tinted boxes.
ImU32 contrastingTextColor(ImU32 bg, unsigned char alpha = 235) {
    float r = ((bg >> IM_COL32_R_SHIFT) & 0xFF) / 255.0f;
    float g = ((bg >> IM_COL32_G_SHIFT) & 0xFF) / 255.0f;
    float b = ((bg >> IM_COL32_B_SHIFT) & 0xFF) / 255.0f;
    float luminance = 0.2126f * r + 0.7152f * g + 0.0722f * b;
    return luminance > 0.55f ? IM_COL32(20, 20, 20, alpha) : IM_COL32(245, 245, 245, alpha);
}

// `over` painted over the opaque `under` (alpha compositing): opaque.
ImU32 blendOver(ImU32 over, ImU32 under) {
    const float a = ((over >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f;
    auto ch = [&](int shift) {
        float o = float((over >> shift) & 0xFF), u = float((under >> shift) & 0xFF);
        return unsigned(o * a + u * (1.0f - a) + 0.5f);
    };
    return IM_COL32(ch(IM_COL32_R_SHIFT), ch(IM_COL32_G_SHIFT), ch(IM_COL32_B_SHIFT), 255);
}

// A shape's body fill: the host style's (StyleStore) when it has one -- a
// translucent one tints `base` -- else `base`.
ImU32 fillOf(const InstanceShape& inst, ImU32 base) {
    return inst.fill == 0 ? base : blendOver(inst.fill, base);
}

// The highlight outline's thickness: `def` screen pixels, or the host
// style's width (world units) at the current zoom.
float outlineThickness(const InstanceShape& inst, float scale, float def) {
    return inst.outlineWidth > 0.0f ? std::max(1.0f, inst.outlineWidth * scale) : def;
}

// Truncates `text` to fit within maxWidth pixels at fontSize, appending "..."
// when it doesn't fit whole ("" if there isn't even room for the ellipsis).
std::string truncateToWidth(ImFont* font, float fontSize, const std::string& text, float maxWidth) {
    if (maxWidth <= 0.0f) return "";
    if (font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, text.c_str()).x <= maxWidth) return text;
    const char* kEllipsis = "...";
    float ellipsisWidth = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, kEllipsis).x;
    if (ellipsisWidth > maxWidth) return "";
    size_t lo = 0, hi = text.size();
    while (lo < hi) {
        size_t mid = (lo + hi + 1) / 2;
        float w = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, text.data(), text.data() + mid).x;
        if (w + ellipsisWidth <= maxWidth) lo = mid; else hi = mid - 1;
    }
    return text.substr(0, lo) + kEllipsis;
}

// Screen-space point sampling for gate body outlines (§ standard shapes
// library, below): a plain vector of points rather than ImDrawList's own
// Path*() buffer, since a shape needs its points twice (once filled, once
// stroked as the outline) and Path*() consumes its buffer on Fill/Stroke.
void appendArcPoints(std::vector<ImVec2>& pts, ImVec2 center, float radius,
                     float a0, float a1, int segments) {
    for (int i = 0; i <= segments; ++i) {
        float t = a0 + (a1 - a0) * (float(i) / float(segments));
        pts.push_back(ImVec2(center.x + cosf(t) * radius, center.y + sinf(t) * radius));
    }
}

// How many segments a curve drawn with `full` at 1x gets at `scale`: as
// many at 1x and closer (exports are drawn at 1x), fewer as the symbol
// shrinks on screen -- a gate a few pixels tall needs no 24-point arc, and
// filling the body costs ImGui's concave triangulation per point.
int curveSegments(int full, float scale) {
    if (scale >= 1.0f) return full;
    return std::clamp(int(std::ceil(float(full) * scale)), 3, full);
}

void appendQuadBezierPoints(std::vector<ImVec2>& pts, ImVec2 p0, ImVec2 c, ImVec2 p1, int segments) {
    for (int i = 0; i <= segments; ++i) {
        float t = float(i) / float(segments);
        float u = 1.0f - t;
        pts.push_back(ImVec2(u * u * p0.x + 2.0f * u * t * c.x + t * t * p1.x,
                              u * u * p0.y + 2.0f * u * t * c.y + t * t * p1.y));
    }
}

// Draws a sampled body outline both filled and stroked (plus a thicker
// diagnosis-severity stroke on top, when flagged) -- shared tail end of every
// standard gate shape below.
void fillAndStrokeBody(SchematicPainter* dl, std::vector<ImVec2> pts,
                       ImU32 fillColor, ImU32 diagOutline, float diagThickness = 3.0f) {
    // Curves appended back to back repeat their joint point, which breaks
    // the concave fill's triangulation.
    auto same = [](ImVec2 a, ImVec2 b) { return std::abs(a.x - b.x) < 0.01f && std::abs(a.y - b.y) < 0.01f; };
    pts.erase(std::unique(pts.begin(), pts.end(), same), pts.end());
    while (pts.size() > 1 && same(pts.front(), pts.back())) pts.pop_back();
    dl->AddConcavePolyFilled(pts.data(), int(pts.size()), fillColor);
    dl->AddPolyline(pts.data(), int(pts.size()), pal().instanceLine, 1.25f, ImDrawFlags_Closed);
    if (diagOutline != 0)
        dl->AddPolyline(pts.data(), int(pts.size()), diagOutline, diagThickness, ImDrawFlags_Closed);
}

// Draws a bubble (small negation circle), touching the tip of a gate body's
// output side -- shared by NAND/NOR/XNOR/INV.
void drawNegationBubble(SchematicPainter* dl, ImVec2 tip, float radius, ImU32 fillColor) {
    ImVec2 center(tip.x + radius, tip.y);
    dl->AddCircleFilled(center, radius, fillColor);
    dl->AddCircle(center, radius, pal().instanceLine, 16, 1.25f);
}

// Draws a dashed closed polygon in screen space.
// dashPx / gapPx are in screen pixels, whatever the zoom (see dashedBorder()).
void addDashedPolygon(SchematicPainter* dl, const std::vector<ImVec2>& pts,
                      ImU32 col, float thickness,
                      float dashPx = 6.0f, float gapPx = 4.0f) {
    auto seg = [&](float ax, float ay, float bx, float by) {
        float dx = bx - ax, dy = by - ay;
        float len = sqrtf(dx * dx + dy * dy);
        if (len < 0.001f) return;
        dx /= len; dy /= len;
        bool on = true;
        for (float t = 0.0f; t < len; ) {
            float step = on ? dashPx : gapPx;
            float t2 = std::min(t + step, len);
            if (on)
                dl->AddLine({ax + dx * t, ay + dy * t},
                            {ax + dx * t2, ay + dy * t2}, col, thickness);
            t = t2;
            on = !on;
        }
    };
    for (size_t i = 0; i < pts.size(); ++i) {
        const ImVec2 a = pts[i], b = pts[(i + 1) % pts.size()];
        seg(a.x, a.y, b.x, b.y);
    }
}

// Draws a dashed rectangle in screen space (no corner rounding).
void addDashedRect(SchematicPainter* dl, ImVec2 rmin, ImVec2 rmax,
                   ImU32 col, float thickness) {
    addDashedPolygon(dl, { rmin, ImVec2(rmax.x, rmin.y), rmax, ImVec2(rmin.x, rmax.y) },
                     col, thickness);
}

// Whether a box's border is dashed, for the pins it doesn't show. Solid once
// instance names are too small to draw: dashes keep their size on screen, so
// on small boxes they'd be all one sees.
bool dashedBorder(const InstanceShape& inst, float scale) {
    return inst.partialInterface && labelFontSize(kInstanceLabelBaseSize, scale) > 0.0f;
}
} // namespace

// Convert a point in world coordinates to screen coordinates using the renderer transform.
ImVec2 SchematicView::worldToScreen(const ImVec2& world, const ImVec2& canvasPos, const ImVec2& /*canvasSize*/) const {
    // world -> scaled screen offset
    float sx = (world.x - transform.offset.x + transform.screenOrigin.x / transform.scale) * transform.scale;
    float sy = (world.y - transform.offset.y + transform.screenOrigin.y / transform.scale) * transform.scale;
    return ImVec2(canvasPos.x + sx, canvasPos.y + sy);
}

// Convert a rectangle in world coordinates (x,y,w,h) to screen rect (min,max)
void SchematicView::worldRectToScreen(float x, float y, float w, float h,
                                      const ImVec2& canvasPos, const ImVec2& canvasSize,
                                      ImVec2& outMin, ImVec2& outMax) const {
    ImVec2 topLeft = worldToScreen(ImVec2(x, y), canvasPos, canvasSize);
    ImVec2 bottomRight = worldToScreen(ImVec2(x + w, y + h), canvasPos, canvasSize);
    outMin = ImVec2(std::min(topLeft.x, bottomRight.x), std::min(topLeft.y, bottomRight.y));
    outMax = ImVec2(std::max(topLeft.x, bottomRight.x), std::max(topLeft.y, bottomRight.y));
}

// Find instance by id (returns pointer or nullptr) -- const
InstanceShape* SchematicView::findInstanceById(int id) const {
    auto at = [&]() -> InstanceShape* {
        const auto it = idIndex_.find(id);
        if (it == idIndex_.end() || it->second >= instances.size() || instances[it->second].id != id)
            return nullptr;
        return const_cast<InstanceShape*>(&instances[it->second]);
    };
    if (InstanceShape* found = at()) return found;
    // Missing or stale: index the shapes as they are now.
    idIndex_.clear();
    for (size_t i = 0; i < instances.size(); ++i) idIndex_.emplace(instances[i].id, i);
    return at();
}

// Find port by id within an instance (returns pointer or nullptr) -- const
Port* SchematicView::findPortById(InstanceShape& inst, int portId) const {
    for (auto &p : inst.ports) {
        if (p.id == portId) return const_cast<Port*>(&p);
    }
    return nullptr;
}

// Compute absolute world position of a port given its instance and normalized local coords (lx,ly).
ImVec2 SchematicView::portWorldPos(const InstanceShape& inst, const Port& port) const {
    return portAnchor(inst, port);
}

// ---------------------------------------------------------------------------
// Shared port drawing (used by all gate renderers)
// ---------------------------------------------------------------------------
// Pin labels: inside a box, next to the pin (the box is sized
// to hold them); a gate symbol's pins are unlabeled, as on a printed
// schematic -- except a merged bus pin, whose range is labeled outside.
// An expanded bus on a box: its bit pins are adjacent on one side, and a
// bracket inside the box, before their names, ties them together. Drawn
// while pin names are.
static void drawBusBrackets(SchematicPainter* dl, const InstanceShape& inst,
                            const SchematicView& sv,
                            const ImVec2& canvasPos, const ImVec2& canvasSize) {
    if (labelFontSize(kPortLabelBaseSize, sv.transform.scale) <= 0.0f) return;
    struct Span { float x, y0, y1; };
    std::map<std::pair<int, bool>, Span> spans;  // (bus, left side)
    for (const auto& p : inst.ports) {
        if (p.busBracket < 0) continue;
        const ImVec2 at = sv.worldToScreen(sv.portWorldPos(inst, p), canvasPos, canvasSize);
        auto [it, fresh] = spans.try_emplace({ p.busBracket, p.lx < 0.0f }, Span{ at.x, at.y, at.y });
        if (!fresh) {
            it->second.y0 = std::min(it->second.y0, at.y);
            it->second.y1 = std::max(it->second.y1, at.y);
        }
    }
    const float s = sv.transform.scale;
    for (const auto& [key, span] : spans) {
        const float dir   = key.second ? 1.0f : -1.0f;  // into the box
        const float x     = span.x + dir * kBusBracketInset * s;
        const float serif = dir * kBusBracketSerif * s;
        const float reach = kBusBracketReach * SchematicLayout::kPinPitch * s;
        const ImVec2 pts[4] = { { x + serif, span.y0 - reach }, { x, span.y0 - reach },
                                { x, span.y1 + reach },         { x + serif, span.y1 + reach } };
        dl->AddPolyline(pts, 4, pal().frameLine, std::max(1.0f, 1.25f * s), 0);
    }
}

static void drawPorts(SchematicPainter* dl, const InstanceShape& inst,
                      const SchematicView& sv,
                      const ImVec2& canvasPos, const ImVec2& canvasSize,
                      bool namesInside) {
    if (namesInside) drawBusBrackets(dl, inst, sv, canvasPos, canvasSize);
    for (const auto& p : inst.ports) {
        // A tick shrinks with the zoom but never vanishes: it joins the
        // wire to the box. What's drawn on it needs room to read.
        const float tickLen = kPortTickBaseLen * sv.transform.scale;
        const bool  tickGlyphs = tickLen >= kMinPortTickLen;

        ImVec2 worldP  = sv.portWorldPos(inst, p);
        ImVec2 screenP = sv.worldToScreen(worldP, canvasPos, canvasSize);
        bool   isLeft  = p.lx < 0.0f;

        // No direction color by default -- direction reads from the pin's
        // side of the box, not a red/green fill. p.color (diagnosis/
        // selection override) is the one case color is still used here.
        const bool hovered = !sv.exporting && p.id == sv.hoveredPortId;
        const bool pending = !sv.exporting && p.pending;
        // A diagnosis color wins over the host style's (StyleStore).
        ImU32 portColor = hovered ? pal().hover
                        : pending ? pal().pending
                        : p.color != 0 ? p.color
                        : p.styleColor != 0 ? p.styleColor : pal().pinLine;
        float tickThickness = p.styleWidth > 0.0f ? std::max(1.0f, p.styleWidth * sv.transform.scale)
                                                  : std::max(1.0f, 1.5f * sv.transform.scale);
        if (hovered) tickThickness *= 2.0f;

        ImVec2 tickEnd = ImVec2(screenP.x + (isLeft ? -tickLen : tickLen), screenP.y);
        if (hovered)
            dl->AddCircleFilled(tickEnd, std::max(6.0f, tickLen * 0.9f), pal().hoverHalo);
        dl->AddLine(screenP, tickEnd, portColor, tickThickness);
        // An open pin (net not in the view yet) ends in a hollow circle, a
        // loading one in a filled circle: "click here to see more" without
        // needing color for the resting state.
        if (p.open && !sv.hideUiGlyphs && tickGlyphs) {
            float r = std::max(kMinOpenPinR, kOpenPinBaseR * sv.transform.scale);
            ImVec2 c(tickEnd.x + (isLeft ? -r : r), tickEnd.y);
            dl->AddCircleFilled(c, r, pending ? portColor : pal().canvas);
            dl->AddCircle(c, r, portColor, 0, std::max(1.0f, tickThickness * 0.8f));
        }
        // Not connected: the schematic no-connect cross on the stub's end.
        if (p.unconnected && tickGlyphs) {
            float r = std::max(kMinOpenPinR, kOpenPinBaseR * sv.transform.scale);
            ImVec2 c(tickEnd.x + (isLeft ? -r : r), tickEnd.y);
            dl->AddLine(ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), portColor, tickThickness);
            dl->AddLine(ImVec2(c.x - r, c.y + r), ImVec2(c.x + r, c.y - r), portColor, tickThickness);
        }
        // A merged bus pin gets the classic diagonal bus slash across its
        // tick instead of a plain line, in addition to its "[hi:lo]" label.
        if (p.isBus && tickGlyphs) {
            ImVec2 mid = ImVec2((screenP.x + tickEnd.x) * 0.5f, screenP.y);
            float slashLen = std::max(4.0f, tickLen * 0.6f);
            dl->AddLine(ImVec2(mid.x, mid.y + slashLen * 0.5f),
                        ImVec2(mid.x + slashLen * 0.35f, mid.y - slashLen * 0.5f),
                        portColor, tickThickness);
        }

        // A host style's label replaces the name (display only), and is
        // shown on a gate's pin too.
        const std::string& pinName = p.label.empty() ? p.name : p.label;
        if (pinName.empty() || (!namesInside && !p.isBus && p.label.empty())) continue;
        float fontSize = labelFontSize(kPortLabelBaseSize, sv.transform.scale);
        if (fontSize <= 0.0f) continue;
        ImFont* font = ImGui::GetFont();
        // Plus room for the bracket of an expanded bus (drawBusBrackets()).
        const float room = namesInside && p.busBracket >= 0 ? kBusBracketRoom * sv.transform.scale : 0.0f;
        const float pad  = 4.0f * sv.transform.scale + room;
        // Inside: at most half the box, so left and right names never meet.
        const float maxWidth = namesInside ? inst.w * 0.5f * sv.transform.scale - (pad - room) * 1.5f - room
                                           : 90.0f * sv.transform.scale;
        // A gate's pins are unnamed on the canvas: its bus pin shows only its
        // range, "[7:0]" (the full name is in the pin's tooltip).
        const size_t range = pinName.rfind('[');
        // A pin whose direction nothing tells (an unknown cell's, which no
        // rule decided): "?" after its name.
        const std::string shown = (namesInside || !p.label.empty() || range == std::string::npos
                                       ? pinName : pinName.substr(range)) +
                                  (p.directionStatus == DirectionStatus::Unknown ? "?" : "");
        std::string label = truncateToWidth(font, fontSize, shown, maxWidth);
        if (label.empty()) continue;
        ImVec2 textSize = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, label.c_str());
        ImVec2 lblPos;
        // A clock pin's name starts past drawDffInstance()'s notch.
        float notch = p.clock ? 7.0f * sv.transform.scale : 0.0f;
        // On a mux or a scan flop, a select pin's name is right of its
        // riser, and on a scan flop a pin going past the mux has its name in
        // the flop.
        if (namesInside && isLeft && inst.scanMux) {
            const auto group = SchematicLayout::scanPinGroup(p.role);
            if (group == SchematicLayout::ScanPinGroup::Select)
                notch += inst.scanMux->selectX * sv.transform.scale;
            else if (group == SchematicLayout::ScanPinGroup::Other &&
                     inst.primitiveType == PrimitiveType::ScanDff)
                notch += inst.scanMux->flopX * sv.transform.scale;
        }
        if (namesInside)
            lblPos = isLeft ? ImVec2(screenP.x + pad + notch, screenP.y - textSize.y * 0.5f)
                            : ImVec2(screenP.x - pad - textSize.x, screenP.y - textSize.y * 0.5f);
        else  // above the tick, outside the symbol
            lblPos = isLeft ? ImVec2(tickEnd.x - textSize.x, screenP.y - textSize.y - 1.0f)
                            : ImVec2(tickEnd.x, screenP.y - textSize.y - 1.0f);
        // On a styled fill, inside a box, in whichever ink reads on it.
        const ImU32 labelColor = hovered ? pal().hover
                               : namesInside && inst.fill != 0
                                   ? contrastingTextColor(fillOf(inst, pal().instanceFill))
                                   : pal().pinLabel;
        dl->AddText(font, fontSize, lblPos, labelColor, label.c_str());
    }
}

float instanceNameWidth(const std::string& name) {
    return ImGui::GetFont()->CalcTextSizeA(kInstanceLabelBaseSize, FLT_MAX, 0.0f, name.c_str()).x;
}

float boundaryFlagWidth(const std::string& name, bool hierPin) {
    const float textW = name.empty() ? 0.0f
                      : ImGui::GetFont()->CalcTextSizeA(kPortLabelBaseSize, FLT_MAX, 0.0f, name.c_str()).x;
    return (kBoundaryPortBodyHalfHs + 1.0f) * kBoundaryPortHalfHBase +
           (hierPin ? kHierFlagStub : 0.0f) +
           (textW > 0.0f ? kBoundaryPortLabelGap + textW : 0.0f);
}

float boundaryFlagHeight() { return 2.0f * kBoundaryPortHalfHBase; }

// The width of the label of a pin on a frame's edge: its name, then its
// captured value if it has one.
static float edgeLabelWidth(const Port& p) {
    using namespace SchematicLayout;
    return 2.0f * kNetLabelGap + netLabelWidth(p.label.empty() ? p.name : p.label) +
           (p.edgeValueW > 0.0f ? kNetLabelGap + p.edgeValueW : 0.0f);
}

SchematicLayout::RouteRect framePinLabelRect(const InstanceShape& frame, const Port& p) {
    using namespace SchematicLayout;
    const ImVec2 at = portAnchor(frame, p);
    const float  w  = edgeLabelWidth(p);
    const float  y1 = at.y - kNetLabelLift, y0 = y1 - kNetLabelH;
    return p.lx < 0.0f ? RouteRect{ at.x, y0, at.x + w, y1 } : RouteRect{ at.x - w, y0, at.x, y1 };
}

SchematicLayout::RouteRect edgePinLabelRect(const InstanceShape& pin, const Port& p) {
    using namespace SchematicLayout;
    const float w  = edgeLabelWidth(p);
    const float y1 = pin.y - kNetLabelLift, y0 = y1 - kNetLabelH;
    return p.lx >= 0.0f ? RouteRect{ pin.x, y0, pin.x + w, y1 } : RouteRect{ pin.x - w, y0, pin.x, y1 };
}

float netLabelWidth(const std::string& label) {
    return ImGui::GetFont()->CalcTextSizeA(SchematicLayout::kNetLabelFontSize, FLT_MAX, 0.0f, label.c_str()).x;
}

// Review badges: a disc with the count of open threads, in the worst open
// severity's color -- on an instance box's (or module frame's) top-right
// corner, and next to a pin with threads on its term: above the end of its
// tick, or on the top of a top-level port's flag. Drawn through the painter,
// so they reach SVG exports; they hide with the labels when zoomed too far
// out to read. reviewBadges() hit-tests the same geometry.
namespace {
struct BadgeGeom {
    ImVec2      center;
    float       radius = 0.0f;
    float       fontSize = 0.0f;
    std::string count;
    ImVec2      textSize;
};

std::optional<BadgeGeom> badgeText(int open, float fontSize) {
    if (open <= 0 || fontSize <= 0.0f) return std::nullopt;
    BadgeGeom g;
    g.fontSize = fontSize;
    g.count    = std::to_string(open);
    g.textSize = ImGui::GetFont()->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, g.count.c_str());
    g.radius   = std::max(g.textSize.x, g.textSize.y) * 0.5f + 2.0f;
    return g;
}

std::optional<BadgeGeom> instanceBadge(const InstanceShape& inst, const SchematicView& sv,
                                       const ImVec2& canvasPos, const ImVec2& canvasSize) {
    if (inst.w <= 0.0f || inst.h <= 0.0f) return std::nullopt;
    auto g = badgeText(inst.reviewOpen, labelFontSize(kInstanceLabelBaseSize, sv.transform.scale));
    if (!g) return std::nullopt;
    ImVec2 rmin, rmax;
    sv.worldRectToScreen(inst.x, inst.y, inst.w, inst.h, canvasPos, canvasSize, rmin, rmax);
    g->center = ImVec2(rmax.x, rmin.y);
    return g;
}

std::optional<BadgeGeom> pinBadge(const InstanceShape& inst, const Port& p, const SchematicView& sv,
                                  const ImVec2& canvasPos, const ImVec2& canvasSize) {
    auto g = badgeText(p.reviewOpen, labelFontSize(kPortLabelBaseSize, sv.transform.scale));
    if (!g) return std::nullopt;
    if (inst.modelName == "port") {
        // The flag's top edge, at its wire end (see drawBoundaryPortInstance).
        const float halfH = std::max(kBoundaryPortHalfHBase * sv.transform.scale, kMinBoundaryPortHalfH);
        const ImVec2 anchor = sv.worldToScreen(ImVec2(inst.x, inst.y), canvasPos, canvasSize);
        g->center = ImVec2(anchor.x, anchor.y - halfH);
        return g;
    }
    // Above the outer end of the tick (see drawPorts), clear of the wire.
    const float tickLen = zoomedSizeOrHidden(kPortTickBaseLen, sv.transform.scale, kMinPortTickLen);
    if (tickLen <= 0.0f) return std::nullopt;
    const ImVec2 screenP = sv.worldToScreen(sv.portWorldPos(inst, p), canvasPos, canvasSize);
    const float side = p.lx < 0.0f ? -1.0f : 1.0f;
    g->center = ImVec2(screenP.x + side * (tickLen + g->radius), screenP.y - g->radius - 1.0f);
    return g;
}

void paintBadge(SchematicPainter* dl, const BadgeGeom& g, ImU32 color) {
    dl->AddCircleFilled(g.center, g.radius, color);
    dl->AddText(ImGui::GetFont(), g.fontSize,
                ImVec2(g.center.x - g.textSize.x * 0.5f, g.center.y - g.textSize.y * 0.5f),
                contrastingTextColor(color), g.count.c_str());
}
}  // namespace

static void drawReviewBadge(SchematicPainter* dl, const InstanceShape& inst,
                            const SchematicView& sv,
                            const ImVec2& canvasPos, const ImVec2& canvasSize) {
    if (auto g = instanceBadge(inst, sv, canvasPos, canvasSize)) paintBadge(dl, *g, inst.reviewColor);
    for (const auto& p : inst.ports)
        if (auto g = pinBadge(inst, p, sv, canvasPos, canvasSize)) paintBadge(dl, *g, p.reviewColor);
}

std::vector<SchematicView::ReviewBadge> SchematicView::reviewBadges(const ImVec2& canvasPos,
                                                                    const ImVec2& canvasSize) const {
    std::vector<ReviewBadge> badges;
    for (const auto& inst : instances) {
        if (auto g = instanceBadge(inst, *this, canvasPos, canvasSize))
            badges.push_back({inst.id, -1, g->center, g->radius});
        for (const auto& p : inst.ports)
            if (auto g = pinBadge(inst, p, *this, canvasPos, canvasSize))
                badges.push_back({inst.id, p.id, g->center, g->radius});
    }
    return badges;
}

// Instance name above its symbol: a box's inside holds its pin
// names, and a gate symbol has no room for text. The layout reserved this
// exact (possibly shortened) text's row, so it never overlaps anything.
static void drawInstanceName(SchematicPainter* dl, const InstanceShape& inst,
                             const SchematicView& sv, ImVec2 rmin) {
    float fontSize = labelFontSize(kInstanceLabelBaseSize, sv.transform.scale);
    if (fontSize <= 0.0f) return;
    ImFont* font = ImGui::GetFont();
    const std::string shown = SchematicLayout::shownName(inst, instanceNameWidth);
    if (!shown.empty()) {
        ImVec2 ts = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, shown.c_str());
        dl->AddText(font, fontSize, ImVec2(rmin.x, rmin.y - ts.y - 2.0f * sv.transform.scale),
                    pal().instanceName, shown.c_str());
    }
    // The cell model, in the row the layout reserved under the symbol.
    const std::string model = SchematicLayout::shownModel(inst, instanceNameWidth);
    if (!model.empty())
        dl->AddText(font, fontSize, ImVec2(rmin.x, rmin.y + (inst.h + 2.0f) * sv.transform.scale),
                    pal().instanceModel, model.c_str());
}

// Hierarchy open/close glyph: a small "+" (a box: open it) or "-" (an
// opened instance's frame: close it) square straddling the top border. Its
// world-space rect is shared with EquipotentialView's click hit-test via
// hierToggleGlyphRect().
static void drawHierToggle(SchematicPainter* dl, const InstanceShape& inst, const SchematicView& sv,
                           const ImVec2& canvasPos, const ImVec2& canvasSize) {
    if (!canShowHierToggle(inst) || sv.exporting) return;
    float gx0, gy0, gx1, gy1;
    hierToggleGlyphRect(inst, gx0, gy0, gx1, gy1);
    ImVec2 gmin, gmax;
    sv.worldRectToScreen(gx0, gy0, gx1 - gx0, gy1 - gy0, canvasPos, canvasSize, gmin, gmax);
    // Hovered: lighter, so it reads as the button it is. Refused (too
    // large to open): greyed.
    const bool hovered = sv.hoveredToggleId == inst.id;
    const bool refused = inst.openRefused && !inst.hierExpanded;
    dl->AddRectFilled(gmin, gmax, refused ? IM_COL32(150, 150, 150, 200)
                                  : hovered ? IM_COL32(80, 80, 80, 240) : IM_COL32(40, 40, 40, 230), 3.0f);
    dl->AddRect(gmin, gmax, IM_COL32(200, 200, 200, 200), 3.0f, 0, 1.5f);
    const char* glyph = inst.hierExpanded ? "-" : "+";
    ImVec2 ts = ImGui::CalcTextSize(glyph);
    ImVec2 c((gmin.x + gmax.x) * 0.5f, (gmin.y + gmax.y) * 0.5f);
    dl->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(c.x - ts.x * 0.5f, c.y - ts.y * 0.5f),
                refused ? IM_COL32(230, 230, 230, 255) : IM_COL32(255, 255, 255, 255), glyph);
}

// An unknown cell (nothing loaded defines it, so its pins' directions are
// guesses at best): its box hatched with diagonal lines, kUnknownHatchStep
// world units apart, anchored to world coordinates so the pattern doesn't
// crawl when the view pans.
static constexpr float kUnknownHatchStep = 8.0f;

static void drawUnknownHatch(SchematicPainter* dl, const InstanceShape& inst,
                             const SchematicView& sv, const ImVec2& rmin, const ImVec2& rmax) {
    const float step = kUnknownHatchStep * sv.transform.scale;
    if (step < 3.0f) return;  // too dense to read: the plain box
    const float thickness = std::max(1.0f, 0.75f * sv.transform.scale);
    // Lines x + y = c (screen), going up to the right, clipped to the box.
    const float offset = std::fmod((inst.x + inst.y) * sv.transform.scale, step);
    const float c0 = rmin.x + rmin.y - offset;
    for (float c = c0 + step; c < rmax.x + rmax.y; c += step) {
        // Where the line enters and leaves the box.
        const float xa = std::max(rmin.x, c - rmax.y), xb = std::min(rmax.x, c - rmin.y);
        if (xb <= xa) continue;
        dl->AddLine(ImVec2(xa, c - xa), ImVec2(xb, c - xb), pal().unknownHatch, thickness);
    }
}

// ---------------------------------------------------------------------------
// Generic box renderer (fallback for unknown gate types)
// ---------------------------------------------------------------------------
static void drawGenericInstance(SchematicPainter* dl, const InstanceShape& inst,
                                const SchematicView& sv,
                                const ImVec2& canvasPos, const ImVec2& canvasSize) {
    ImVec2 rmin, rmax;
    sv.worldRectToScreen(inst.x, inst.y, inst.w, inst.h, canvasPos, canvasSize, rmin, rmax);

    if (inst.w > 0.0f && inst.h > 0.0f) {
        // A fanout summary stands for many boxes: two more peek out behind
        // it, down and to the right.
        if (inst.isSummary) {
            for (float k : { 2.0f, 1.0f }) {
                const ImVec2 d(kSummaryStackStep * k * sv.transform.scale, kSummaryStackStep * k * sv.transform.scale);
                const ImVec2 a(rmin.x + d.x, rmin.y + d.y), b(rmax.x + d.x, rmax.y + d.y);
                dl->AddRectFilled(a, b, fillOf(inst, pal().instanceFill), 0.0f);
                dl->AddRect(a, b, pal().instanceLine, 0.0f, 0, 1.0f);
            }
        }
        // Flat fill: a neutral "paper" tone shared by every
        // box, not a per-category color -- color stays reserved for
        // diagnosis/selection highlighting rather than decorating every
        // instance. Sharp corners (no rounding).
        dl->AddRectFilled(rmin, rmax, fillOf(inst, pal().instanceFill), 0.0f);
        if (inst.blackbox == BlackBoxKind::Unknown) drawUnknownHatch(dl, inst, sv, rmin, rmax);

        if (dashedBorder(inst, sv.transform.scale))
            // Dashing alone (not a color) signals "only a
            // subset of the interface is shown" -- same ink as a fully
            // expanded box's solid border, since color stays reserved for
            // diagnosis/selection highlighting.
            addDashedRect(dl, rmin, rmax, pal().instanceLine, 1.25f);
        else
            dl->AddRect(rmin, rmax, pal().instanceLine, 0.0f, 0, 1.25f);

        // Diagnosis outline drawn on top so it stays visible regardless of
        // the partialInterface dashed border above.
        if (inst.diagOutline != 0)
            dl->AddRect(rmin, rmax, pal().ink(inst.diagOutline), 0.0f, 0, outlineThickness(inst, sv.transform.scale, 3.5f));
        if (inst.selected) addSelectionOutline(dl, rmin, rmax);

        drawInstanceName(dl, inst, sv, rmin);

        if (inst.partialInterface && !sv.hideUiGlyphs) {
            float boxH = rmax.y - rmin.y;
            if (boxH > 28.0f) {
                const float dotR    = 2.5f;
                const float spacing = 7.0f;
                const float dotY    = rmax.y - dotR - 5.0f;
                const float dotX    = (rmin.x + rmax.x) * 0.5f;
                dl->AddCircleFilled({dotX - spacing, dotY}, dotR, pal().instanceLine);
                dl->AddCircleFilled({dotX,           dotY}, dotR, pal().instanceLine);
                dl->AddCircleFilled({dotX + spacing, dotY}, dotR, pal().instanceLine);
            }
        }

        drawHierToggle(dl, inst, sv, canvasPos, canvasSize);
    }

    drawPorts(dl, inst, sv, canvasPos, canvasSize, /*namesInside=*/true);
}

// ---------------------------------------------------------------------------
// Standard shapes library
//
// Traditional (non-IEC) gate symbols for PrimitiveType::{And,Nand,Or,Nor,
// Xor,Xnor,Inv,Buf,Assign,Tie0,Tie1}. Each body fills its instance's box exactly --
// flat back on the left edge where the input pins attach, output tip (or
// negation bubble) on the right edge where the output pin attaches -- so the
// pin ticks drawn by drawPorts() always touch the body. Box size and pin
// positions come from SchematicLayout::symbolGeometry().
// ---------------------------------------------------------------------------

// Right end of a gate body: the box's right edge, less a negation bubble.
static float bodyRight(const ImVec2& rmax, bool negated, float scale) {
    return rmax.x - (negated ? 2.0f * kBubbleR * scale : 0.0f);
}

// Room left of a gate's body for its input bubbles (kInputBubbleW, the
// symbol is that much wider), when one of its shown inputs has one.
static float inputBubbleRoom(const InstanceShape& inst, float scale) {
    for (const auto& p : inst.ports)
        if (p.lx < 0.0f && p.inverted) return SchematicLayout::kInputBubbleW * scale;
    return 0.0f;
}

// A gate's input leads, from each pin's anchor on the box's left edge to
// the body's back at `backX(y)`: an inverted input's bubble touches the
// back, the others' leads reach it.
template <class BackX>
static void drawInputLeads(SchematicPainter* dl, const InstanceShape& inst, const SchematicView& sv,
                           const ImVec2& canvasPos, const ImVec2& canvasSize, BackX backX) {
    const float r = kBubbleR * sv.transform.scale;
    const float thickness = std::max(1.0f, 1.5f * sv.transform.scale);
    for (const auto& p : inst.ports) {
        if (p.lx >= 0.0f) continue;
        const ImVec2 at = sv.worldToScreen(sv.portWorldPos(inst, p), canvasPos, canvasSize);
        const float end = backX(at.y) - (p.inverted ? 2.0f * r : 0.0f);
        if (end > at.x) dl->AddLine(at, ImVec2(end, at.y), pal().pinLine, thickness);
        if (p.inverted) drawNegationBubble(dl, ImVec2(end, at.y), r, fillOf(inst, pal().instanceFill));
    }
}

// Shared tail of every gate: selection, name, bubble, pins.
static void finishGate(SchematicPainter* dl, const InstanceShape& inst, const SchematicView& sv,
                       const ImVec2& canvasPos, const ImVec2& canvasSize,
                       ImVec2 rmin, ImVec2 rmax, bool negated) {
    if (negated) {
        float r = kBubbleR * sv.transform.scale;
        drawNegationBubble(dl, ImVec2(bodyRight(rmax, true, sv.transform.scale), (rmin.y + rmax.y) * 0.5f),
                           r, fillOf(inst, pal().instanceFill));
    }
    if (inst.selected) addSelectionOutline(dl, rmin, rmax);
    drawInstanceName(dl, inst, sv, rmin);
    drawPorts(dl, inst, sv, canvasPos, canvasSize, /*namesInside=*/false);
}

// AND / NAND — flat back, semicircular (bulging right) front. NAND adds a
// negation bubble at the tip, an inverted input one before the back.
static void drawAndLikeInstance(SchematicPainter* dl, const InstanceShape& inst,
                                const SchematicView& sv,
                                const ImVec2& canvasPos, const ImVec2& canvasSize,
                                bool negated) {
    ImVec2 rmin, rmax;
    sv.worldRectToScreen(inst.x, inst.y, inst.w, inst.h, canvasPos, canvasSize, rmin, rmax);
    float cy = (rmin.y + rmax.y) * 0.5f;
    float r  = (rmax.y - rmin.y) * 0.5f;
    const float back = rmin.x + inputBubbleRoom(inst, sv.transform.scale);
    float xm = std::max(back, bodyRight(rmax, negated, sv.transform.scale) - r);

    std::vector<ImVec2> pts;
    pts.push_back(ImVec2(back, rmin.y));
    appendArcPoints(pts, ImVec2(xm, cy), r, -1.5707963f, 1.5707963f, curveSegments(24, sv.transform.scale));
    pts.push_back(ImVec2(back, rmax.y));
    fillAndStrokeBody(dl, pts, fillOf(inst, pal().instanceFill), pal().ink(inst.diagOutline),
                      outlineThickness(inst, sv.transform.scale, 3.0f));
    if (back > rmin.x) drawInputLeads(dl, inst, sv, canvasPos, canvasSize, [&](float) { return back; });
    finishGate(dl, inst, sv, canvasPos, canvasSize, rmin, rmax, negated);
}

// OR / NOR / XOR / XNOR — concave back, curved sides meeting in a point on
// the right; NOR/XNOR add a negation bubble at the tip; XOR/XNOR add the
// extra curved line behind the back. Input pins are extended from the box
// edge to the concave back so they visibly reach the body; an inverted
// input's bubble touches the back.
static void drawOrLikeInstance(SchematicPainter* dl, const InstanceShape& inst,
                               const SchematicView& sv,
                               const ImVec2& canvasPos, const ImVec2& canvasSize,
                               bool negated, bool exclusive) {
    ImVec2 rmin, rmax;
    sv.worldRectToScreen(inst.x, inst.y, inst.w, inst.h, canvasPos, canvasSize, rmin, rmax);
    const float s  = sv.transform.scale;
    const float cy = (rmin.y + rmax.y) * 0.5f;
    const float sh = rmax.y - rmin.y;
    const float xl = rmin.x + inputBubbleRoom(inst, s);         // the symbol's left end
    const float x0 = xl + (exclusive ? 8.0f * s : 0.0f);       // body back
    const float x1 = bodyRight(rmax, negated, s);              // body tip
    const float sw = x1 - x0;
    const float depth = std::min(sw * 0.25f, sh * 0.2f);       // concavity of the back
    ImVec2 tip(x1, cy);

    const int side = curveSegments(16, s), back = curveSegments(12, s);
    std::vector<ImVec2> pts;
    appendQuadBezierPoints(pts, ImVec2(x0, rmin.y), ImVec2(x0 + sw * 0.6f, rmin.y), tip, side);
    appendQuadBezierPoints(pts, tip, ImVec2(x0 + sw * 0.6f, rmax.y), ImVec2(x0, rmax.y), side);
    appendQuadBezierPoints(pts, ImVec2(x0, rmax.y), ImVec2(x0 + 2.0f * depth, cy), ImVec2(x0, rmin.y), back);
    pts.pop_back(); // closes back onto the first point
    fillAndStrokeBody(dl, pts, fillOf(inst, pal().instanceFill), pal().ink(inst.diagOutline),
                      outlineThickness(inst, sv.transform.scale, 3.0f));

    // The back curve at height y (a quadratic whose control point sits at
    // mid-height, so y is linear in t): x = x0 + 2t(1-t) * 2*depth.
    auto backX = [&](float xBase, float y) {
        float t = sh > 0.0f ? (y - rmin.y) / sh : 0.5f;
        return xBase + 4.0f * depth * t * (1.0f - t);
    };
    drawInputLeads(dl, inst, sv, canvasPos, canvasSize, [&](float y) { return backX(x0, y); });
    if (exclusive) {
        std::vector<ImVec2> arc;
        appendQuadBezierPoints(arc, ImVec2(xl, rmax.y), ImVec2(xl + 2.0f * depth, cy),
                               ImVec2(xl, rmin.y), back);
        dl->AddPolyline(arc.data(), int(arc.size()), pal().instanceLine, 1.25f, 0);
    }
    finishGate(dl, inst, sv, canvasPos, canvasSize, rmin, rmax, negated);
}

// INV / BUF / assign — triangle pointing right; INV adds a negation bubble at
// the tip, an assign is marked with "=".
static void drawBufLikeInstance(SchematicPainter* dl, const InstanceShape& inst,
                                const SchematicView& sv,
                                const ImVec2& canvasPos, const ImVec2& canvasSize,
                                bool negated, bool isAssign = false) {
    ImVec2 rmin, rmax;
    sv.worldRectToScreen(inst.x, inst.y, inst.w, inst.h, canvasPos, canvasSize, rmin, rmax);
    ImVec2 tl = rmin, bl(rmin.x, rmax.y);
    ImVec2 mr(bodyRight(rmax, negated, sv.transform.scale), (rmin.y + rmax.y) * 0.5f);

    std::vector<ImVec2> pts{ tl, mr, bl };
    fillAndStrokeBody(dl, pts, fillOf(inst, pal().instanceFill), pal().ink(inst.diagOutline),
                      outlineThickness(inst, sv.transform.scale, 3.0f));
    if (isAssign) {
        float fs = labelFontSize(kPortLabelBaseSize, sv.transform.scale);
        if (fs > 0.0f) {
            ImFont* font = ImGui::GetFont();
            ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0.0f, "=");
            dl->AddText(font, fs, ImVec2(tl.x + (mr.x - tl.x) * 0.3f - ts.x * 0.5f, mr.y - ts.y * 0.5f),
                        contrastingTextColor(fillOf(inst, pal().instanceFill), 200), "=");
        }
    }
    finishGate(dl, inst, sv, canvasPos, canvasSize, rmin, rmax, negated);
}

// TIE1 / TIE0 (constant cells: Liberty function "1" / "0") -- the supply
// symbol their output is tied to: a stem rising to a bar (VDD) or dropping
// to the three-line ground symbol (GND), with a lead from the stem to the
// output pin on the right edge. No body to fill: the symbol is the lines.
static void drawTieGlyph(SchematicPainter* dl, ImVec2 rmin, ImVec2 rmax,
                         bool high, ImU32 color, float thickness) {
    const float w = rmax.x - rmin.x, h = rmax.y - rmin.y;
    const float cy = (rmin.y + rmax.y) * 0.5f;
    const float xs = rmin.x + w * 0.4f;
    const float ye = high ? rmin.y + h * 0.2f : rmax.y - h * 0.35f;
    dl->AddLine(ImVec2(rmax.x, cy), ImVec2(xs, cy), color, thickness);
    dl->AddLine(ImVec2(xs, cy), ImVec2(xs, ye), color, thickness);
    const int bars = high ? 1 : 3;
    for (int i = 0; i < bars; ++i) {
        const float half = w * 0.3f * (1.0f - i / 3.0f), y = ye + i * h * 0.1f;
        dl->AddLine(ImVec2(xs - half, y), ImVec2(xs + half, y), color, thickness);
    }
}

static void drawTieInstance(SchematicPainter* dl, const InstanceShape& inst,
                            const SchematicView& sv,
                            const ImVec2& canvasPos, const ImVec2& canvasSize,
                            bool high) {
    ImVec2 rmin, rmax;
    sv.worldRectToScreen(inst.x, inst.y, inst.w, inst.h, canvasPos, canvasSize, rmin, rmax);
    if (inst.diagOutline != 0)
        drawTieGlyph(dl, rmin, rmax, high, pal().ink(inst.diagOutline),
                     outlineThickness(inst, sv.transform.scale, 3.0f));
    drawTieGlyph(dl, rmin, rmax, high, pal().instanceLine, std::max(1.25f, 1.5f * sv.transform.scale));
    finishGate(dl, inst, sv, canvasPos, canvasSize, rmin, rmax, /*negated=*/false);
}

// A net's structural constant driver (PrimitiveType::Constant, made up by
// SchematicLayout::addConstantSources()). A 0 or 1 is drawn as a tie cell
// is, ground or supply, so a tie-off reads the same whether a cell or an
// assignment makes it. X and Z have no such symbol: a tag pointing at its
// output pin, the value inside. An X or Z constant is a source like the
// others; an undriven net has none, and a sampled value is a wire label,
// never this.
static void drawConstantInstance(SchematicPainter* dl, const InstanceShape& inst,
                                 const SchematicView& sv,
                                 const ImVec2& canvasPos, const ImVec2& canvasSize) {
    if (inst.constantValue == '0' || inst.constantValue == '1') {
        drawTieInstance(dl, inst, sv, canvasPos, canvasSize, /*high=*/inst.constantValue == '1');
        return;
    }
    ImVec2 rmin, rmax;
    sv.worldRectToScreen(inst.x, inst.y, inst.w, inst.h, canvasPos, canvasSize, rmin, rmax);
    const float cy  = (rmin.y + rmax.y) * 0.5f;
    const float tip = std::max(rmin.x, rmax.x - (rmax.y - rmin.y) * 0.5f);
    std::vector<ImVec2> pts{ rmin, ImVec2(tip, rmin.y), ImVec2(rmax.x, cy), ImVec2(tip, rmax.y),
                             ImVec2(rmin.x, rmax.y) };
    fillAndStrokeBody(dl, pts, fillOf(inst, pal().instanceFill), pal().ink(inst.diagOutline),
                      outlineThickness(inst, sv.transform.scale, 3.0f));
    const float fontSize = labelFontSize(kInstanceLabelBaseSize, sv.transform.scale);
    if (fontSize > 0.0f) {
        const char v = inst.constantValue;
        const char text[2] = { v == 'x' ? 'X' : v == 'z' ? 'Z' : v ? v : '?', 0 };
        ImFont* font = ImGui::GetFont();
        const ImVec2 ts = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, text);
        dl->AddText(font, fontSize, ImVec2((rmin.x + tip) * 0.5f - ts.x * 0.5f, cy - ts.y * 0.5f),
                    pal().instanceName, text);
    }
    finishGate(dl, inst, sv, canvasPos, canvasSize, rmin, rmax, /*negated=*/false);
}

// DFF (and other clocked sequential cells) — the generic box, plus the
// standard clock-triangle notch on the left edge at the clock pin's
// position, so a flop reads differently from a plain unclassified
// hierarchical/blackbox instance even though its outline is the same.
static void drawDffInstance(SchematicPainter* dl, const InstanceShape& inst,
                            const SchematicView& sv,
                            const ImVec2& canvasPos, const ImVec2& canvasSize) {
    drawGenericInstance(dl, inst, sv, canvasPos, canvasSize);

    for (const auto& p : inst.ports) {
        if (!p.clock) continue;
        ImVec2 world  = sv.portWorldPos(inst, p);
        float  notchH = std::min(inst.h * 0.3f, 10.0f);
        ImVec2 top  = sv.worldToScreen(ImVec2(inst.x,               world.y - notchH * 0.5f), canvasPos, canvasSize);
        ImVec2 bot  = sv.worldToScreen(ImVec2(inst.x,               world.y + notchH * 0.5f), canvasPos, canvasSize);
        ImVec2 apex = sv.worldToScreen(ImVec2(inst.x + notchH * 0.6f, world.y),               canvasPos, canvasSize);
        dl->AddLine(top, apex, pal().instanceLine, 1.25f);
        dl->AddLine(apex, bot, pal().instanceLine, 1.25f);
        break; // one clock pin is enough to draw the notch once
    }
}

// ---------------------------------------------------------------------------
// Mux — a trapezoid: full height on the input side, its right edge pulled
// in by SchematicLayout::muxSlant() top and bottom, short of the centered
// outputs (see symbolGeometry()). Pin names inside, as in a box. The select
// pin is under the body (InstanceShape::scanMux), its lead rising into it.
// ---------------------------------------------------------------------------
static void drawMuxInstance(SchematicPainter* dl, const InstanceShape& inst,
                            const SchematicView& sv,
                            const ImVec2& canvasPos, const ImVec2& canvasSize) {
    ImVec2 rmin, rmax;
    sv.worldRectToScreen(inst.x, inst.y, inst.w, inst.h, canvasPos, canvasSize, rmin, rmax);
    size_t rightPins = 0;
    for (const auto& p : inst.ports) if (p.lx >= 0.0f) ++rightPins;
    const float s = sv.transform.scale;
    const float bodyH = inst.scanMux ? inst.scanMux->bottom : inst.h;
    const float worldSlant = SchematicLayout::muxSlant(bodyH, rightPins);
    const float slant = worldSlant * s, bottom = rmin.y + bodyH * s;
    std::vector<ImVec2> pts = {
        rmin, ImVec2(rmax.x, rmin.y + slant), ImVec2(rmax.x, bottom - slant), ImVec2(rmin.x, bottom),
    };
    if (inst.scanMux) {
        const float x = rmin.x + inst.scanMux->selectX * s;
        // Where the body's slanted bottom edge is at the riser.
        const float yb = bottom - slant * (inst.scanMux->selectX / inst.scanMux->right);
        for (const auto& p : inst.ports) {
            if (p.lx >= 0.0f || SchematicLayout::scanPinGroup(p.role) != SchematicLayout::ScanPinGroup::Select)
                continue;
            const ImVec2 at = sv.worldToScreen(sv.portWorldPos(inst, p), canvasPos, canvasSize);
            dl->AddLine(at, ImVec2(x, at.y), pal().instanceLine, 1.25f);
            dl->AddLine(ImVec2(x, at.y), ImVec2(x, yb), pal().instanceLine, 1.25f);
        }
    }
    dl->AddConvexPolyFilled(pts.data(), int(pts.size()), fillOf(inst, pal().instanceFill));
    if (dashedBorder(inst, sv.transform.scale))
        addDashedPolygon(dl, pts, pal().instanceLine, 1.25f);
    else
        dl->AddPolyline(pts.data(), int(pts.size()), pal().instanceLine, 1.25f, ImDrawFlags_Closed);
    if (inst.diagOutline != 0)
        dl->AddPolyline(pts.data(), int(pts.size()), pal().ink(inst.diagOutline),
                        outlineThickness(inst, sv.transform.scale, 3.5f), ImDrawFlags_Closed);
    if (inst.selected) addSelectionOutline(dl, rmin, rmax);
    drawInstanceName(dl, inst, sv, rmin);
    drawPorts(dl, inst, sv, canvasPos, canvasSize, /*namesInside=*/true);
}

// ---------------------------------------------------------------------------
// Scan flop — a mux feeding a flop, in one symbol (InstanceShape::scanMux,
// laid out by SchematicLayout::symbolGeometry()): the data and scan inputs
// on the mux's left edge, the scan enable's lead rising into its bottom, its
// output into the flop's box, which has the clock notch and the other pins.
// ---------------------------------------------------------------------------
static void drawScanDffInstance(SchematicPainter* dl, const InstanceShape& inst,
                                const SchematicView& sv,
                                const ImVec2& canvasPos, const ImVec2& canvasSize) {
    if (!inst.scanMux) {
        drawDffInstance(dl, inst, sv, canvasPos, canvasSize);
        return;
    }
    const ScanMuxGeometry& m = *inst.scanMux;
    auto at = [&](float x, float y) {
        return sv.worldToScreen(ImVec2(inst.x + x, inst.y + y), canvasPos, canvasSize);
    };
    ImVec2 rmin, rmax;
    sv.worldRectToScreen(inst.x, inst.y, inst.w, inst.h, canvasPos, canvasSize, rmin, rmax);
    const float line = 1.25f;
    const ImU32 fill = fillOf(inst, pal().instanceFill);

    // The leads inside the symbol, under the bodies: a select pin's along
    // its row and up into the mux, the others' past the mux to the flop.
    const float slant = SchematicLayout::muxSlant(m.bottom - m.top, 1);
    for (const auto& p : inst.ports) {
        if (p.lx >= 0.0f) continue;
        const float y = sv.portWorldPos(inst, p).y - inst.y;
        switch (SchematicLayout::scanPinGroup(p.role)) {
            case SchematicLayout::ScanPinGroup::Select: {
                // Where the mux's slanted bottom edge is at selectX.
                const float yb = m.bottom - slant * (m.selectX / m.right);
                dl->AddLine(at(0.0f, y), at(m.selectX, y), pal().instanceLine, line);
                dl->AddLine(at(m.selectX, y), at(m.selectX, yb), pal().instanceLine, line);
                break;
            }
            case SchematicLayout::ScanPinGroup::Other:
                dl->AddLine(at(0.0f, y), at(m.flopX, y), pal().instanceLine, line);
                break;
            default:
                break;
        }
    }
    const float mid = 0.5f * (m.top + m.bottom);
    dl->AddLine(at(m.right, mid), at(m.flopX, mid), pal().instanceLine, line);

    // The mux.
    std::vector<ImVec2> mux = { at(0.0f, m.top), at(m.right, m.top + slant),
                                at(m.right, m.bottom - slant), at(0.0f, m.bottom) };
    dl->AddConvexPolyFilled(mux.data(), int(mux.size()), fill);
    dl->AddPolyline(mux.data(), int(mux.size()), pal().instanceLine, line, ImDrawFlags_Closed);

    // The flop, its border dashed when only some pins are shown.
    const ImVec2 fmin = at(m.flopX, 0.0f), fmax = rmax;
    dl->AddRectFilled(fmin, fmax, fill, 0.0f);
    if (dashedBorder(inst, sv.transform.scale)) addDashedRect(dl, fmin, fmax, pal().instanceLine, line);
    else dl->AddRect(fmin, fmax, pal().instanceLine, 0.0f, 0, line);
    for (const auto& p : inst.ports) {
        if (!p.clock || p.lx >= 0.0f) continue;
        const float y = sv.portWorldPos(inst, p).y - inst.y;
        const float notchH = std::min(inst.h * 0.3f, 10.0f);
        dl->AddLine(at(m.flopX, y - notchH * 0.5f), at(m.flopX + notchH * 0.6f, y), pal().instanceLine, line);
        dl->AddLine(at(m.flopX + notchH * 0.6f, y), at(m.flopX, y + notchH * 0.5f), pal().instanceLine, line);
        break;
    }

    if (inst.diagOutline != 0)
        dl->AddRect(rmin, rmax, pal().ink(inst.diagOutline), 0.0f, 0, outlineThickness(inst, sv.transform.scale, 3.5f));
    if (inst.selected) addSelectionOutline(dl, rmin, rmax);
    drawInstanceName(dl, inst, sv, rmin);
    drawHierToggle(dl, inst, sv, canvasPos, canvasSize);
    drawPorts(dl, inst, sv, canvasPos, canvasSize, /*namesInside=*/true);
}

// ---------------------------------------------------------------------------
// Word-level operator (add, sub, mul, shifts, divmod) or adder cell — a box, with its
// operator in a circle between the two columns of pin names, in the room
// symbolGeometry() left for it (kOperatorGlyphW).
// ---------------------------------------------------------------------------
static const char* operatorGlyph(PrimitiveType type) {
    switch (type) {
        case PrimitiveType::Eq:     return "==";
        case PrimitiveType::Lt:     return "<";
        case PrimitiveType::Add:    return "+";
        case PrimitiveType::Sub:    return "-";
        case PrimitiveType::Mul:    return "*";
        case PrimitiveType::Shl:    return "<<";
        case PrimitiveType::Shr:    return ">>";
        case PrimitiveType::Ashr:   return ">>>";
        case PrimitiveType::DivMod: return "/%";
        case PrimitiveType::HalfAdder: return "HA";
        case PrimitiveType::FullAdder: return "FA";
        default:                    return "";
    }
}

// A bubble on each complemented output of a box (an adder cell's), between
// its edge and the tick's end.
static void drawOutputBubbles(SchematicPainter* dl, const InstanceShape& inst, const SchematicView& sv,
                              const ImVec2& canvasPos, const ImVec2& canvasSize) {
    for (const auto& p : inst.ports)
        if (p.lx >= 0.0f && p.inverted)
            drawNegationBubble(dl, sv.worldToScreen(sv.portWorldPos(inst, p), canvasPos, canvasSize),
                               kBubbleR * sv.transform.scale, fillOf(inst, pal().instanceFill));
}

static void drawOperatorInstance(SchematicPainter* dl, const InstanceShape& inst,
                                 const SchematicView& sv,
                                 const ImVec2& canvasPos, const ImVec2& canvasSize) {
    drawGenericInstance(dl, inst, sv, canvasPos, canvasSize);
    drawOutputBubbles(dl, inst, sv, canvasPos, canvasSize);
    float fontSize = labelFontSize(kInstanceLabelBaseSize, sv.transform.scale);
    if (fontSize <= 0.0f) return;
    ImVec2 rmin, rmax;
    sv.worldRectToScreen(inst.x, inst.y, inst.w, inst.h, canvasPos, canvasSize, rmin, rmax);
    const ImVec2 c((rmin.x + rmax.x) * 0.5f, (rmin.y + rmax.y) * 0.5f);
    const float r = 0.5f * SchematicLayout::kOperatorGlyphW * 0.8f * sv.transform.scale;
    dl->AddCircle(c, r, pal().instanceLine, 24, 1.25f);
    const char* glyph = operatorGlyph(inst.primitiveType);
    ImFont* font = ImGui::GetFont();
    ImVec2 ts = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, glyph);
    dl->AddText(font, fontSize, ImVec2(c.x - ts.x * 0.5f, c.y - ts.y * 0.5f), pal().pinLabel, glyph);
}

// ---------------------------------------------------------------------------
// Top-level design port — a "flag": a small pentagon, the same size for
// every port, pointing the way the signal flows, its name written next to
// it on the side away from the sheet (right-aligned on the left edge,
// left-aligned on the right one), so a column of ports lines up whatever
// their names. The wire attaches at the
// pseudo-instance's own x/y (the zero-size term box built in
// EquipotentialView.cpp). Inputs sit on the sheet's left edge: the flag lies
// left of that point with its tip on it, pointing into the design. Outputs
// sit on the right edge: the flag's flat base is on the point and its tip
// points away, off the sheet. Replaces the generic tick-line pin drawn by
// drawPorts() for every other kind of port: a boundary port isn't a pin on a
// box, it *is* the box.
// ---------------------------------------------------------------------------
// A hierarchical pin's marker (a net crossing a module's boundary: a frame
// pin, an opened instance's pin): an arrowhead on `at` pointing the way the
// signal flows (rightwards: frames take their inputs on the left and give
// their outputs on the right), a diamond for an inout. Hollow while its net
// outside isn't in view. Never a top-level port's flag or color.
static void drawHierPinMarker(SchematicPainter* dl, ImVec2 at, float r, bool inout, bool hollow,
                              ImU32 color, float line) {
    ImVec2 pts[4];
    int n = 0;
    if (inout) {
        pts[n++] = ImVec2(at.x - r, at.y);
        pts[n++] = ImVec2(at.x, at.y - r);
        pts[n++] = ImVec2(at.x + r, at.y);
        pts[n++] = ImVec2(at.x, at.y + r);
    } else {
        pts[n++] = ImVec2(at.x - r, at.y - r);
        pts[n++] = ImVec2(at.x + r, at.y);
        pts[n++] = ImVec2(at.x - r, at.y + r);
    }
    dl->AddConvexPolyFilled(pts, n, hollow ? pal().hierPinFill : color);
    dl->AddPolyline(pts, n, color, line, ImDrawFlags_Closed);
}

// The color a hierarchical pin is drawn in: interaction feedback, then
// diagnosis > style > the palette's.
static ImU32 hierPinColor(const Port& p, const SchematicView& sv) {
    if (!sv.exporting && p.id == sv.hoveredPortId) return pal().hover;
    if (!sv.exporting && p.pending) return pal().pending;
    return p.color != 0 ? p.color : p.styleColor != 0 ? p.styleColor : pal().hierPinLine;
}

static void drawBoundaryPortInstance(SchematicPainter* dl, const InstanceShape& inst,
                                     const SchematicView& sv,
                                     const ImVec2& canvasPos, const ImVec2& canvasSize) {
    if (inst.ports.empty()) return;
    const Port& p = inst.ports[0];

    // Floored, not hidden: top-level ports stay visible as long as instances
    // do (see kBoundaryPortHalfHBase).
    float halfH = std::max(kBoundaryPortHalfHBase * sv.transform.scale, kMinBoundaryPortHalfH);

    ImVec2 anchor = sv.worldToScreen(ImVec2(inst.x, inst.y), canvasPos, canvasSize);

    const bool hovered = !sv.exporting && p.id == sv.hoveredPortId;
    const bool pending = !sv.exporting && p.pending;
    // An opened instance's pin drawn without frames is a hierarchical pin,
    // not a top-level port: the hierarchical pins' colors, and a notch in
    // the flag's base (see below).
    const bool hier = inst.hierPin;
    ImU32 outline = hier ? hierPinColor(p, sv)
                  : hovered ? pal().hover : pending ? pal().pending
                  : p.color != 0 ? p.color
                  : p.styleColor != 0 ? p.styleColor : pal().portLine;
    float lineThickness = p.styleWidth > 0.0f ? std::max(1.0f, p.styleWidth * sv.transform.scale)
                                              : std::max(1.0f, 1.25f * sv.transform.scale);
    const std::string& shownName = p.label.empty() ? p.name : p.label;
    const ImU32 flagFill = fillOf(inst, hier ? pal().hierPinFill : pal().portFill);
    if (hovered) lineThickness *= 2.0f;

    // Name shown whenever instance names are (same visibility threshold),
    // drawn at pin-label size but never below the legible minimum.
    float fontSize = labelFontSize(kInstanceLabelBaseSize, sv.transform.scale) > 0.0f
        ? std::max(kMinLabelFontSize, labelFontSize(kPortLabelBaseSize, sv.transform.scale))
        : 0.0f;
    ImFont* font = ImGui::GetFont();
    ImVec2 textSize = (fontSize > 0.0f && !shownName.empty())
        ? font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, shownName.c_str())
        : ImVec2(0.0f, 0.0f);

    float bodyLen = halfH * kBoundaryPortBodyHalfHs;
    float tipLen  = halfH;

    // Input: [base .. body] tip on the anchor. Output: base on the anchor.
    float baseX = p.isInput ? anchor.x - tipLen - bodyLen : anchor.x;
    float bodyX = baseX + bodyLen;
    float tipX  = bodyX + tipLen;

    // A hierarchical pin's flag has its base notched, an arrow's tail: the
    // same footprint as a top-level port's, a different outline.
    ImVec2 pts[6] = {
        { baseX, anchor.y - halfH },
        { bodyX, anchor.y - halfH },
        { tipX,  anchor.y },
        { bodyX, anchor.y + halfH },
        { baseX, anchor.y + halfH },
        { baseX + halfH * 0.6f, anchor.y },
    };
    const int nPts = hier ? 6 : 5;
    if (hier) dl->AddConcavePolyFilled(pts, nPts, flagFill);
    else      dl->AddConvexPolyFilled(pts, nPts, flagFill);
    dl->AddPolyline(pts, nPts, outline, lineThickness, ImDrawFlags_Closed);
    // Open (its net isn't in the view yet, see Port::open): a hollow
    // circle where its wire would start, filled while it loads -- the same
    // "click here to see more" as an instance's open pin. A hierarchical
    // pin's net to load is outside: past the flag's outer end.
    const float outerX = p.isInput ? baseX : tipX;
    const float stub = hier ? (p.inlineConstant ? 20.0f : kHierFlagStub) * sv.transform.scale : 0.0f;
    if (p.open && !sv.hideUiGlyphs) {
        const float r = std::max(kMinOpenPinR, kOpenPinBaseR * sv.transform.scale);
        const float gap = kBoundaryPortLabelGap * sv.transform.scale;
        const ImVec2 c = hier ? ImVec2(outerX + (p.isInput ? -(gap + r) : gap + r), anchor.y)
                              : ImVec2(anchor.x + (p.isInput ? r : -r), anchor.y);
        dl->AddCircleFilled(c, r, pending ? outline : pal().canvas);
        dl->AddCircle(c, r, outline, 0, std::max(1.0f, lineThickness * 0.8f));
    }
    // Not connected: a no-connect cross where its wire would start.
    if (p.unconnected) {
        const float r = halfH * 0.6f;
        const ImVec2 c(anchor.x + (p.isInput ? r : -r) * 1.6f, anchor.y);
        dl->AddLine(ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), outline, lineThickness);
        dl->AddLine(ImVec2(c.x - r, c.y + r), ImVec2(c.x + r, c.y - r), outline, lineThickness);
    }
    if (inst.diagOutline != 0)
        dl->AddPolyline(pts, nPts, pal().ink(inst.diagOutline), outlineThickness(inst, sv.transform.scale, 3.0f),
                        ImDrawFlags_Closed);

    if (fontSize > 0.0f && !shownName.empty()) {
        // Outside the flag: left of an input's base, right of an output's tip.
        const float gap = std::max(2.0f, kBoundaryPortLabelGap * sv.transform.scale);
        const float textX = p.isInput ? baseX - stub - gap - textSize.x : tipX + stub + gap;
        dl->AddText(font, fontSize, ImVec2(textX, anchor.y - textSize.y * 0.5f), pal().pinLabel,
                    shownName.c_str());
    }
}

// The screen x of a port flag's outer end, past its name: left of an
// input's, right of an output's (as drawBoundaryPortInstance draws them).
static float flagOuterScreenX(const InstanceShape& inst, const SchematicView& sv,
                              const ImVec2& canvasPos, const ImVec2& canvasSize) {
    const Port& p = inst.ports[0];
    const float halfH = std::max(kBoundaryPortHalfHBase * sv.transform.scale, kMinBoundaryPortHalfH);
    const ImVec2 anchor = sv.worldToScreen(ImVec2(inst.x, inst.y), canvasPos, canvasSize);
    const std::string& name = p.label.empty() ? p.name : p.label;
    const float fontSize = labelFontSize(kInstanceLabelBaseSize, sv.transform.scale) > 0.0f
        ? std::max(kMinLabelFontSize, labelFontSize(kPortLabelBaseSize, sv.transform.scale))
        : 0.0f;
    const float textW = fontSize > 0.0f && !name.empty()
        ? ImGui::GetFont()->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, name.c_str()).x : 0.0f;
    const float gap  = textW > 0.0f ? std::max(2.0f, kBoundaryPortLabelGap * sv.transform.scale) : 0.0f;
    const float flag = halfH * (kBoundaryPortBodyHalfHs + 1.0f) + gap + textW;
    return p.isInput ? anchor.x - flag : anchor.x + flag;
}

// An expanded top-level bus (SchematicView::PortBracket): a bracket on the
// outer side of its bit flags, which are stacked together, and the bus's
// name past it, turned to run along the bracket, centered on it.
static void drawPortBrackets(SchematicPainter* dl, const SchematicView& sv,
                             const ImVec2& canvasPos, const ImVec2& canvasSize) {
    const float s = sv.transform.scale;
    const float halfH = std::max(kBoundaryPortHalfHBase * s, kMinBoundaryPortHalfH);
    for (const auto& b : sv.portBrackets) {
        float outer = b.isInput ? 1e30f : -1e30f, y0 = 1e30f, y1 = -1e30f;
        for (int id : b.flagIds) {
            const InstanceShape* inst = sv.findInstanceById(id);
            if (!inst || inst->ports.empty()) continue;
            const float x = flagOuterScreenX(*inst, sv, canvasPos, canvasSize);
            outer = b.isInput ? std::min(outer, x) : std::max(outer, x);
            const float y = sv.worldToScreen(ImVec2(inst->x, inst->y), canvasPos, canvasSize).y;
            y0 = std::min(y0, y - halfH);
            y1 = std::max(y1, y + halfH);
        }
        if (y0 > y1) continue;
        const float dir   = b.isInput ? -1.0f : 1.0f;  // away from the flags
        const float x     = outer + dir * kBusBracketInset * s;
        const float serif = -dir * kBusBracketSerif * s;
        const ImVec2 pts[4] = { { x + serif, y0 }, { x, y0 }, { x, y1 }, { x + serif, y1 } };
        dl->AddPolyline(pts, 4, pal().frameLine, std::max(1.0f, 1.25f * s), 0);
        const float fontSize = labelFontSize(kPortLabelBaseSize, s);
        if (fontSize <= 0.0f || b.label.empty()) continue;
        ImFont* font = ImGui::GetFont();
        const ImVec2 size = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, b.label.c_str());
        // Turned: size.y wide, size.x tall.
        const float tx = b.isInput ? x - kBusBracketRoom * s - size.y : x + kBusBracketRoom * s;
        dl->AddTextVertical(font, fontSize, ImVec2(tx, 0.5f * (y0 + y1) - 0.5f * size.x), pal().frameLabel,
                            b.label.c_str());
    }
}

// ---------------------------------------------------------------------------
// Hierarchy group frame — a hierarchical module enclosing some traced leaf
// instances (see EquipotentialView's hierarchy grouping). Drawn under the
// nets with a translucent fill, so wires crossing the frame stay visible and
// nested frames read as progressively darker layers. Label at the top-left
// corner, clear of the leaf boxes laid out below it.
// ---------------------------------------------------------------------------
// The font size of a captured value (0: hidden). It's what the reader came
// for: it stays readable further out than names do, down to where the pin
// rows would touch.
static float valueFontSize(float scale) {
    const float fontSize = labelFontSize(SchematicLayout::kNetLabelFontSize, scale);
    return scale * SchematicLayout::kPinPitch >= kMinValueFontSize ? std::max(fontSize, kMinValueFontSize) : fontSize;
}

// The label of a pin on a frame's edge, in `rect` (framePinLabelRect(),
// edgePinLabelRect()): its name from the edge on, then its captured value.
// Zoomed out to where names are hidden, the value takes the name's place.
static void drawEdgePinLabel(SchematicPainter* dl, const Port& p, const SchematicLayout::RouteRect& rect, bool onLeft,
                             const SchematicView& sv, const ImVec2& canvasPos, const ImVec2& canvasSize) {
    ImFont* font = ImGui::GetFont();
    const float gap = SchematicLayout::kNetLabelGap * sv.transform.scale;
    const ImVec2 bottom = sv.worldToScreen(ImVec2(onLeft ? rect.x0 : rect.x1, rect.y1), canvasPos, canvasSize);
    float x = onLeft ? bottom.x + gap : bottom.x - gap;
    auto add = [&](const std::string& text, float fontSize, ImU32 color) {
        if (text.empty() || fontSize <= 0.0f) return;
        const ImVec2 size = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, text.c_str());
        dl->AddText(font, fontSize, ImVec2(onLeft ? x : x - size.x, bottom.y - size.y), color, text.c_str());
        x += onLeft ? size.x + gap : -size.x - gap;
    };
    add(p.label.empty() ? p.name : p.label, labelFontSize(SchematicLayout::kNetLabelFontSize, sv.transform.scale),
        pal().pinLabel);
    add(p.edgeValue, valueFontSize(sv.transform.scale), pal().valueText);
}

static void drawHierGroupInstance(SchematicPainter* dl, const InstanceShape& inst,
                                  const SchematicView& sv,
                                  const ImVec2& canvasPos, const ImVec2& canvasSize) {
    ImVec2 rmin, rmax;
    sv.worldRectToScreen(inst.x, inst.y, inst.w, inst.h, canvasPos, canvasSize, rmin, rmax);
    int alpha = std::min(90, 22 + 14 * std::max(0, inst.hierDepth - 1));
    // A styled frame (StyleStore fill) keeps its translucency: wires and
    // nested frames still show through it.
    const ImU32 tint = inst.fill != 0 ? (inst.fill & ~IM_COL32_A_MASK) : pal().frameTint;
    dl->AddRectFilled(rmin, rmax, tint | (ImU32(alpha) << IM_COL32_A_SHIFT), 0.0f);
    dl->AddRect(rmin, rmax, pal().frameLine, 0.0f, 0, 1.25f);
    if (inst.diagOutline != 0)
        dl->AddRect(rmin, rmax, pal().ink(inst.diagOutline), 0.0f, 0, outlineThickness(inst, sv.transform.scale, 3.5f));
    if (inst.selected) addSelectionOutline(dl, rmin, rmax);

    float fontSize = labelFontSize(kInstanceLabelBaseSize, sv.transform.scale);
    if (!inst.name.empty() && fontSize > 0.0f) {
        ImFont* font = ImGui::GetFont();
        float padding = std::max(2.0f, 5.0f * sv.transform.scale);
        std::string label = truncateToWidth(font, fontSize, inst.label.empty() ? inst.name : inst.label,
                                            (rmax.x - rmin.x) - 2.0f * padding);
        if (!label.empty())
            dl->AddText(font, fontSize, ImVec2(rmin.x + padding, rmin.y + padding),
                        pal().frameLabel, label.c_str());
    }
    drawHierToggle(dl, inst, sv, canvasPos, canvasSize);

    // Its pins (Port::framePin): a marker on the edge where the net crosses
    // it, the pin's name inside, above the wire.
    for (const auto& p : inst.ports) {
        if (!p.framePin || p.innerFace) continue;
        const ImVec2 at = sv.worldToScreen(portAnchor(inst, p), canvasPos, canvasSize);
        const float r = std::max(2.0f, 4.0f * sv.transform.scale);
        drawHierPinMarker(dl, at, r, p.direction == Direction::Inout, /*hollow=*/false,
                          hierPinColor(p, sv), std::max(1.0f, 1.0f * sv.transform.scale));
        drawEdgePinLabel(dl, p, framePinLabelRect(inst, p), p.lx < 0.0f, sv, canvasPos, canvasSize);
    }
}

// An opened instance's pin on its frame's edge (InstanceShape::onFrameEdge):
// drawn as the frame's pins are -- a marker on the edge, the name inside
// above the wire -- plus, while its net outside isn't in view, an open
// hollow circle outside the edge, where the wire outside would start.
static void drawFrameEdgePin(SchematicPainter* dl, const InstanceShape& inst, const SchematicView& sv,
                             const ImVec2& canvasPos, const ImVec2& canvasSize) {
    if (inst.ports.empty()) return;
    const Port& p = inst.ports[0];
    const ImVec2 at = sv.worldToScreen(ImVec2(inst.x, inst.y), canvasPos, canvasSize);
    const bool hovered = !sv.exporting && p.id == sv.hoveredPortId;
    const bool pending = !sv.exporting && p.pending;
    const ImU32 color = hierPinColor(p, sv);
    const float r = std::max(2.0f, 4.0f * sv.transform.scale) * (hovered ? 1.5f : 1.0f);
    const float outward = p.lx >= 0.0f ? -1.0f : 1.0f;  // an input's outside is left of the edge
    const float line = std::max(1.0f, 1.25f * sv.transform.scale);
    drawHierPinMarker(dl, at, r, p.direction == Direction::Inout, p.open && !pending, color,
                      std::max(1.0f, 1.0f * sv.transform.scale));
    if (p.open && !sv.hideUiGlyphs) {
        const float cr = std::max(kMinOpenPinR, kOpenPinBaseR * sv.transform.scale);
        const ImVec2 c(at.x + outward * (r + cr), at.y);
        dl->AddCircleFilled(c, cr, pending ? color : pal().canvas);
        dl->AddCircle(c, cr, color, 0, line);
    }
    if (p.unconnected) {
        const float cr = std::max(kMinOpenPinR, kOpenPinBaseR * sv.transform.scale);
        const ImVec2 c(at.x + outward * (r + cr), at.y);
        dl->AddLine(ImVec2(c.x - cr, c.y - cr), ImVec2(c.x + cr, c.y + cr), color, line);
        dl->AddLine(ImVec2(c.x - cr, c.y + cr), ImVec2(c.x + cr, c.y - cr), color, line);
    }
    drawEdgePinLabel(dl, p, edgePinLabelRect(inst, p), p.lx >= 0.0f, sv, canvasPos, canvasSize);
}

// ---------------------------------------------------------------------------
// Gate dispatcher — add new PrimitiveType values here as the library grows
// ---------------------------------------------------------------------------
// To add a new gate type:
//   1. Write a static drawXxxInstance() function above with the same signature
//   2. Add a case below matching its PrimitiveType
// ---------------------------------------------------------------------------
void SchematicView::drawInstance(SchematicPainter* dl, const InstanceShape& inst,
                                 const ImVec2& canvasPos, const ImVec2& canvasSize) const {
    if (inst.isHierGroup) {
        drawHierGroupInstance(dl, inst, *this, canvasPos, canvasSize);
        return;
    }
    if (inst.onFrameEdge) {
        drawFrameEdgePin(dl, inst, *this, canvasPos, canvasSize);
        return;
    }
    if (inst.modelName == "port") {
        drawBoundaryPortInstance(dl, inst, *this, canvasPos, canvasSize);
        return;
    }
    // A gate with several outputs has no symbol (symbolGeometry sized it as
    // a box): draw the box.
    int rightPins = 0;
    for (const auto& p : inst.ports) if (p.lx >= 0.0f) ++rightPins;
    if (rightPins > 1 && SchematicLayout::isGateSymbol(inst.primitiveType)) {
        drawGenericInstance(dl, inst, *this, canvasPos, canvasSize);
        return;
    }
    switch (inst.primitiveType) {
        case PrimitiveType::Assign:
            drawBufLikeInstance(dl, inst, *this, canvasPos, canvasSize, /*negated=*/false, /*isAssign=*/true);
            break;
        case PrimitiveType::And:
            drawAndLikeInstance(dl, inst, *this, canvasPos, canvasSize, /*negated=*/false);
            break;
        case PrimitiveType::Nand:
            drawAndLikeInstance(dl, inst, *this, canvasPos, canvasSize, /*negated=*/true);
            break;
        case PrimitiveType::Or:
            drawOrLikeInstance(dl, inst, *this, canvasPos, canvasSize, /*negated=*/false, /*exclusive=*/false);
            break;
        case PrimitiveType::Nor:
            drawOrLikeInstance(dl, inst, *this, canvasPos, canvasSize, /*negated=*/true, /*exclusive=*/false);
            break;
        case PrimitiveType::Xor:
            drawOrLikeInstance(dl, inst, *this, canvasPos, canvasSize, /*negated=*/false, /*exclusive=*/true);
            break;
        case PrimitiveType::Xnor:
            drawOrLikeInstance(dl, inst, *this, canvasPos, canvasSize, /*negated=*/true, /*exclusive=*/true);
            break;
        case PrimitiveType::Buf:
            drawBufLikeInstance(dl, inst, *this, canvasPos, canvasSize, /*negated=*/false);
            break;
        case PrimitiveType::Inv:
            drawBufLikeInstance(dl, inst, *this, canvasPos, canvasSize, /*negated=*/true);
            break;
        case PrimitiveType::Tie0:
            drawTieInstance(dl, inst, *this, canvasPos, canvasSize, /*high=*/false);
            break;
        case PrimitiveType::Tie1:
            drawTieInstance(dl, inst, *this, canvasPos, canvasSize, /*high=*/true);
            break;
        case PrimitiveType::Constant:
            drawConstantInstance(dl, inst, *this, canvasPos, canvasSize);
            break;
        case PrimitiveType::Dff:
            drawDffInstance(dl, inst, *this, canvasPos, canvasSize);
            break;
        case PrimitiveType::ScanDff:
            drawScanDffInstance(dl, inst, *this, canvasPos, canvasSize);
            break;
        case PrimitiveType::Mux:
            drawMuxInstance(dl, inst, *this, canvasPos, canvasSize);
            break;
        case PrimitiveType::Eq:   case PrimitiveType::Lt:
        case PrimitiveType::Add:  case PrimitiveType::Sub:
        case PrimitiveType::Mul:  case PrimitiveType::DivMod:
        case PrimitiveType::Shl:  case PrimitiveType::Shr:
        case PrimitiveType::Ashr:
        case PrimitiveType::HalfAdder: case PrimitiveType::FullAdder:
            drawOperatorInstance(dl, inst, *this, canvasPos, canvasSize);
            break;
        default:
            drawGenericInstance(dl, inst, *this, canvasPos, canvasSize);
            break;
    }
}

void SchematicView::drawNet(SchematicPainter* dl, const NetWire& net, const ImVec2& canvasPos, const ImVec2& canvasSize) const {
    InstanceShape* srcInst = findInstanceById(net.srcInstance);
    InstanceShape* dstInst = findInstanceById(net.dstInstance);
    if (!srcInst || !dstInst) return;

    Port* srcPort = findPortById(*srcInst, net.srcPortId);
    Port* dstPort = findPortById(*dstInst, net.dstPortId);
    if (!srcPort || !dstPort) return;

    ImVec2 srcWorld = portWorldPos(*srcInst, *srcPort);
    ImVec2 dstWorld = portWorldPos(*dstInst, *dstPort);
    ImVec2 srcScreen = worldToScreen(srcWorld, canvasPos, canvasSize);
    ImVec2 dstScreen = worldToScreen(dstWorld, canvasPos, canvasSize);
    // Wire connects directly at the port world position (no triangle offset).
    float srcSide = (srcPort->lx >= 0.0f) ? 1.0f : -1.0f;
    float dstSide = (dstPort->lx >= 0.0f) ? 1.0f : -1.0f;

    // Held at a hairline when thinner than a pixel (wireStroke()).
    const WireStroke stroke = wireStroke(net.width > 0.0f ? net.width : kWireBaseThickness,
                                         transform.scale, net.color, false);
    float thickness = stroke.thickness;
    if (net.isBus) thickness *= 2.0f;

    const float stub = std::max(12.0f, 18.0f * transform.scale);
    ImU32 col = withInk(pal().ink(net.color), stroke.ink);

    // Depart/arrive with a short stub so the wire leaves the box orthogonally.
    ImVec2 p0 = srcScreen;
    ImVec2 p1 = ImVec2(srcScreen.x + stub * srcSide, srcScreen.y);
    ImVec2 p4 = ImVec2(dstScreen.x + stub * dstSide, dstScreen.y);
    float  midX = (p1.x + p4.x) * 0.5f;
    ImVec2 p2 = ImVec2(midX, p1.y);
    ImVec2 p3 = ImVec2(midX, p4.y);
    ImVec2 p5 = dstScreen;

    std::array<ImVec2, 6> points = {p0, p1, p2, p3, p4, p5};

    // Draw segments individually to keep thickness consistent at joints.
    for (size_t i = 0; i + 1 < points.size(); ++i) {
        dl->AddLine(points[i], points[i + 1], withInk(IM_COL32(0,0,0,80), stroke.ink), thickness + 2.0f);
        dl->AddLine(points[i], points[i + 1], col, thickness);
    }

    // Junction dot at the source pin when more than one NetWire departs from
    // it (one driver, several receivers) -- see kJunctionDotBaseR above.
    // Every receiver's NetWire recomputes and redraws the same dot at the
    // same point, which is harmless (identical draws just overlap).
    {
        int fanoutFromSrc = 0;
        for (const auto& other : nets)
            if (other.srcInstance == net.srcInstance && other.srcPortId == net.srcPortId)
                ++fanoutFromSrc;
        if (fanoutFromSrc > 1) {
            float dotR = zoomedSizeOrHidden(kJunctionDotBaseR, transform.scale, kMinJunctionDotR);
            if (dotR > 0.0f) dl->AddCircleFilled(p0, dotR, col);
        }
    }

    // Bus slash mark across the horizontal run, plus the net
    // name if we have one.
    if (!net.label.empty() && !net.isBus) {
        float fontSize = labelFontSize(kPortLabelBaseSize, transform.scale);
        if (fontSize > 0.0f) {
            ImFont* font = ImGui::GetFont();
            ImVec2 ts = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, net.label.c_str());
            dl->AddText(font, fontSize, ImVec2(midX + 4.0f, (p1.y + p4.y) * 0.5f - ts.y * 0.5f),
                        col, net.label.c_str());
        }
    }
    if (net.isBus) {
        ImVec2 mid = ImVec2(midX, (p1.y + p4.y) * 0.5f);
        float slashLen = std::max(6.0f, 9.0f * transform.scale);
        dl->AddLine(ImVec2(mid.x - slashLen * 0.35f, mid.y + slashLen * 0.5f),
                    ImVec2(mid.x + slashLen * 0.35f, mid.y - slashLen * 0.5f),
                    col, thickness);
        const std::string& busText = net.label.empty() ? net.netName : net.label;
        if (!busText.empty()) {
            float fontSize = labelFontSize(kPortLabelBaseSize, transform.scale);
            if (fontSize > 0.0f) {
                ImFont* font = ImGui::GetFont();
                ImVec2 ts = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, busText.c_str());
                ImVec2 lp = ImVec2(mid.x + 6.0f, mid.y - ts.y - 4.0f);
                dl->AddRectFilled(ImVec2(lp.x - 2.0f, lp.y - 1.0f),
                                  ImVec2(lp.x + ts.x + 2.0f, lp.y + ts.y + 1.0f),
                                  IM_COL32(30, 30, 30, 190));
                dl->AddText(font, fontSize, lp, col, busText.c_str());
            }
        }
    }
}

// Radius of the ring marking the selected net's driving end (drawRoute()).
static constexpr float kDriverMarkBaseR = 5.0f;

// The font size of a route's label placed by its driver pin (0: hidden).
static float placedLabelFontSize(const SchematicView::NetRoute& route, float scale) {
    return route.signal.has_value() ? valueFontSize(scale)
                                    : labelFontSize(SchematicLayout::kNetLabelFontSize, scale);
}

void SchematicView::drawRoute(SchematicPainter* dl, const NetRoute& route,
                              const ImVec2& canvasPos, const ImVec2& canvasSize) const {
    // Held at a hairline when thinner than a pixel (wireStroke()).
    const WireStroke stroke = wireStroke(route.width > 0.0f ? route.width : kWireBaseThickness,
                                         transform.scale, route.color, route.stripeColors.size() >= 2);
    float thickness = stroke.thickness;
    if (route.isBus) thickness *= 2.0f;
    const ImU32 ink = withInk(pal().ink(route.color), stroke.ink);
    // The selected net: a halo in the selection color under its wires and
    // junction dots, so its own (trace, diagnosis) colors still show.
    if (route.selected) {
        const float halo = thickness + 5.0f;
        for (const auto& seg : route.segments)
            dl->AddLine(worldToScreen(seg.a, canvasPos, canvasSize),
                        worldToScreen(seg.b, canvasPos, canvasSize), pal().selection, halo);
        for (const auto& seg : route.segments)
            for (ImVec2 w : { seg.a, seg.b })  // square corners and ends
                dl->AddCircleFilled(worldToScreen(w, canvasPos, canvasSize), halo * 0.5f, pal().selection);
    }
    const bool striped = route.stripeColors.size() >= 2 &&
                         kStripeWorldLen * transform.scale >= kMinStripePx;
    // The stripe color at world coordinate `t` along a segment's axis.
    auto stripeAt = [&](float t) {
        const long n = long(route.stripeColors.size());
        long k = long(std::floor(t / kStripeWorldLen)) % n;
        return route.stripeColors[size_t(k < 0 ? k + n : k)];
    };
    const bool dashed = route.partial && kPartialGapLen * transform.scale >= kMinPartialGapPx;
    constexpr float kDashPeriod = kPartialDashLen + kPartialGapLen;
    // Whether world coordinate `t` along a segment's axis is in a dash's gap.
    auto inGap = [&](float t) {
        return dashed && t - std::floor(t / kDashPeriod) * kDashPeriod >= kPartialDashLen;
    };
    // A point's color: the stripe of the horizontal axis (corner caps and
    // junction dots, where segments of both orientations meet).
    auto colorAt = [&](ImVec2 w) { return striped ? stripeAt(w.x) : ink; };
    for (const auto& seg : route.segments) {
        if (!striped && !dashed) {
            dl->AddLine(worldToScreen(seg.a, canvasPos, canvasSize),
                        worldToScreen(seg.b, canvasPos, canvasSize), ink, thickness);
            continue;
        }
        const bool horiz = std::abs(seg.a.y - seg.b.y) < 0.5f;
        float t0 = horiz ? seg.a.x : seg.a.y, t1 = horiz ? seg.b.x : seg.b.y;
        if (t0 > t1) std::swap(t0, t1);
        auto at = [&](float t) {
            return worldToScreen(horiz ? ImVec2(t, seg.a.y) : ImVec2(seg.a.x, t), canvasPos, canvasSize);
        };
        // Pieces end at every stripe and dash boundary.
        auto nextBoundary = [](float t, float len) { return (std::floor(t / len) + 1.0f) * len; };
        for (float t = t0; t < t1; ) {
            float next = t1;
            if (striped) next = std::min(next, nextBoundary(t, kStripeWorldLen));
            if (dashed) {
                const float base = std::floor(t / kDashPeriod) * kDashPeriod;
                next = std::min(next, t < base + kPartialDashLen ? base + kPartialDashLen : base + kDashPeriod);
            }
            const float mid = 0.5f * (t + next);
            if (!inGap(mid))
                dl->AddLine(at(t), at(next), striped ? stripeAt(mid) : ink, thickness);
            t = next;
        }
    }
    // A square cap where a horizontal and a vertical segment end at the same
    // point, so the corner isn't notched (butt-ended thick lines).
    auto same = [](ImVec2 a, ImVec2 b) { return std::abs(a.x - b.x) < 0.5f && std::abs(a.y - b.y) < 0.5f; };
    for (const auto& h : route.segments) {
        if (std::abs(h.a.y - h.b.y) > 0.5f) continue;
        for (ImVec2 w : { h.a, h.b }) {
            bool corner = false;
            for (const auto& v : route.segments)
                if (std::abs(v.a.x - v.b.x) < 0.5f && (same(v.a, w) || same(v.b, w))) { corner = true; break; }
            if (!corner || inGap(w.x) || inGap(w.y)) continue;
            ImVec2 p = worldToScreen(w, canvasPos, canvasSize);
            float r = thickness * 0.5f;
            dl->AddRectFilled(ImVec2(p.x - r, p.y - r), ImVec2(p.x + r, p.y + r), colorAt(w));
        }
    }
    float dotR = zoomedSizeOrHidden(kJunctionDotBaseR, transform.scale, kMinJunctionDotR);
    if (dotR > 0.0f)
        for (const auto& j : route.junctions)
            dl->AddCircleFilled(worldToScreen(j, canvasPos, canvasSize), route.isBus ? dotR * 1.5f : dotR, colorAt(j));

    // The selected net's driving end: a ring on the wire, by the pin.
    if (route.driverMark) {
        const float r = std::max(5.0f, kDriverMarkBaseR * transform.scale);
        const ImVec2 at = worldToScreen(route.startAt, canvasPos, canvasSize);
        dl->AddCircleFilled(at, r, pal().selection);
        dl->AddCircleFilled(at, r * 0.5f, pal().canvas);
    }

    // A host style's label, in the net's color, right past the driver pin
    // and above the wire: in the room the layout made for it.
    if (route.hasLabel && !route.labelText.empty()) {
        const float fontSize = placedLabelFontSize(route, transform.scale);
        const bool value = route.signal.has_value();
        if (fontSize > 0.0f) {
            ImFont* font = ImGui::GetFont();
            const ImVec2 at = worldToScreen(route.labelAt, canvasPos, canvasSize);
            const float textH = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, route.labelText.c_str()).y;
            dl->AddText(font, fontSize, ImVec2(at.x, at.y - textH),
                        value ? pal().valueText : pal().ink(route.color), route.labelText.c_str());
        }
    }

    // Bus slash mark on the longest horizontal run, plus the
    // net name if we have one -- or the host style's label when it has no
    // place by its driver pin.
    const bool labelOnRun = !route.label.empty() && !route.hasLabel;
    if (!route.isBus && !labelOnRun) return;
    // The slash goes at the middle of the longest horizontal stretch clear
    // of constant tags (inlineTags, gathered by render()), so a tag never
    // covers it; with no tag near, the longest run's middle.
    bool found = false;
    float runY = 0.0f, freeLo = 0.0f, freeHi = 0.0f;
    for (const auto& seg : route.segments) {
        if (std::abs(seg.a.y - seg.b.y) >= 0.5f) continue;
        const float y = seg.a.y, lo = std::min(seg.a.x, seg.b.x), hi = std::max(seg.a.x, seg.b.x);
        std::vector<std::pair<float, float>> blocked;
        for (const auto& tag : inlineTags)
            if (tag.x1 > lo && tag.x0 < hi && tag.y0 < y + kInlineTagClear && tag.y1 > y - kInlineTagClear)
                blocked.emplace_back(tag.x0 - 2.0f, tag.x1 + 2.0f);
        std::sort(blocked.begin(), blocked.end());
        auto consider = [&](float l, float h) {
            if (!found || h - l > freeHi - freeLo) { found = true; runY = y; freeLo = l; freeHi = h; }
        };
        float from = lo;
        for (const auto& [b0, b1] : blocked) {
            if (b0 > from) consider(from, b0);
            from = std::max(from, b1);
        }
        if (hi > from || blocked.empty()) consider(from, std::max(from, hi));
    }
    if (!found) return;
    ImVec2 mid = worldToScreen(ImVec2((freeLo + freeHi) * 0.5f, runY), canvasPos, canvasSize);
    // The label's gap from the slash: past the slash's own reach.
    const float slashLen = std::max(6.0f, 9.0f * transform.scale);
    const float labelGap = std::max(6.0f, slashLen * 0.35f + 2.0f);
    const std::string& text = labelOnRun ? route.label : route.isBus && route.label.empty() ? route.netName
                                                                                            : std::string();
    const float fontSize = labelFontSize(kPortLabelBaseSize, transform.scale);
    const bool styled = labelOnRun;
    ImFont* font = ImGui::GetFont();
    const ImVec2 ts = !text.empty() && fontSize > 0.0f ? font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, text.c_str())
                                                       : ImVec2(0.0f, 0.0f);
    ImVec2 at = styled ? ImVec2(mid.x - ts.x * 0.5f, mid.y - ts.y - thickness * 0.5f - 2.0f)
                       : ImVec2(mid.x + labelGap, mid.y - ts.y - 3.0f);
    // A net name goes where it covers no constant tag, box, pin name, other
    // net's name or wire: right then left of the slash, above then under the wire, the
    // slash sliding along its stretch until one is clear.
    bool nameFits = true;
    if (!styled && ts.x > 0.0f) {
        const ImVec2 runLo = worldToScreen(ImVec2(freeLo, runY), canvasPos, canvasSize);
        const ImVec2 runHi = worldToScreen(ImVec2(freeHi, runY), canvasPos, canvasSize);
        // What's near the stretch, as screen rects, gathered once.
        const float reachX = labelGap + ts.x + 2.0f, reachY = slashLen * 0.5f + ts.y + 4.0f;
        // What a place costs by what it covers: a frame's edge is better
        // than a wire, and anything is better than another name or a box
        // (drawn over it).
        constexpr int kEdge = 1, kMark = 4, kName = 1000;
        struct Near { ImVec2 lo, hi; int weight; };
        std::vector<Near> near;
        auto gatherScreen = [&](ImVec2 lo, ImVec2 hi, int weight) {
            lo = ImVec2(lo.x - 1.0f, lo.y - 1.0f);
            hi = ImVec2(hi.x + 1.0f, hi.y + 1.0f);
            if (hi.x > runLo.x - reachX && lo.x < runHi.x + reachX && hi.y > mid.y - reachY && lo.y < mid.y + reachY)
                near.push_back({ lo, hi, weight });
        };
        auto gather = [&](float x0, float y0, float x1, float y1, int weight) {
            gatherScreen(worldToScreen({x0, y0}, canvasPos, canvasSize),
                         worldToScreen({x1, y1}, canvasPos, canvasSize), weight);
        };
        // A pin on a frame's edge: its marker, and its name inside.
        auto gatherEdgePin = [&](ImVec2 at, const SchematicLayout::RouteRect& name) {
            gather(at.x - 4.0f, at.y - 4.0f, at.x + 4.0f, at.y + 4.0f, kMark);
            gather(name.x0, name.y0, name.x1, name.y1, kName);
        };
        for (const auto& tag : inlineTags) gather(tag.x0, tag.y0, tag.x1, tag.y1, kMark);
        for (const auto& inst : instances) {
            if (inst.isHierGroup) {
                for (const float x : { inst.x, inst.x + inst.w }) gather(x, inst.y, x, inst.y + inst.h, kEdge);
                for (const Port& p : inst.ports)
                    if (p.framePin && !p.innerFace) gatherEdgePin(portAnchor(inst, p), framePinLabelRect(inst, p));
                continue;
            }
            if (inst.onFrameEdge && !inst.ports.empty()) {
                gatherEdgePin(ImVec2(inst.x, inst.y), edgePinLabelRect(inst, inst.ports[0]));
                continue;
            }
            if (inst.modelName == "port" && !inst.ports.empty()) {
                // A flag (and its name) on its side of the anchor only.
                const Port& p = inst.ports[0];
                const float flag = boundaryFlagWidth(p.label.empty() ? p.name : p.label, inst.hierPin);
                gather(p.isInput ? inst.x - flag : inst.x, inst.y - kBoundaryPortHalfHBase,
                       p.isInput ? inst.x : inst.x + flag, inst.y + kBoundaryPortHalfHBase, kName);
                continue;
            }
            ImVec2 lo, hi;
            shapeWorldExtent(inst, lo, hi);  // the name above included
            gather(lo.x - kPortTickBaseLen, lo.y, hi.x + kPortTickBaseLen, hi.y, kName);  // and the pin ticks
        }
        // Every wire, this net's own too, but the runs the slash goes on.
        for (const auto& other : routes)
            for (const auto& seg : other.segments)
                if (&other != &route || std::abs(seg.a.y - runY) >= 0.5f || std::abs(seg.b.y - runY) >= 0.5f)
                    gather(std::min(seg.a.x, seg.b.x), std::min(seg.a.y, seg.b.y),
                           std::max(seg.a.x, seg.b.x), std::max(seg.a.y, seg.b.y), kMark);
        // The labels placed by driver pins, and the names already drawn on
        // the wires before this one.
        for (const auto& other : routes) {
            const float size = other.hasLabel ? placedLabelFontSize(other, transform.scale) : 0.0f;
            if (size <= 0.0f || other.labelText.empty()) continue;
            const ImVec2 p = worldToScreen(other.labelAt, canvasPos, canvasSize);
            const ImVec2 box = font->CalcTextSizeA(size, FLT_MAX, 0.0f, other.labelText.c_str());
            gatherScreen(ImVec2(p.x, p.y - box.y), ImVec2(p.x + box.x, p.y), kName);
        }
        for (const auto& [lo, hi] : wireNames) gatherScreen(lo, hi, kName);
        auto hits = [&](float x0, float y0, float x1, float y1) {
            int n = 0;
            for (const Near& o : near)
                if (o.lo.x < x1 && o.hi.x > x0 && o.lo.y < y1 && o.hi.y > y0) n += o.weight;
            return n;
        };
        // Under this wire but right over another one, a name would read as
        // the other's.
        std::vector<Near> wiresBelow;
        for (const auto& other : routes) {
            if (&other == &route) continue;
            for (const auto& seg : other.segments) {
                if (std::abs(seg.a.y - seg.b.y) >= 0.5f) continue;
                const ImVec2 a = worldToScreen(seg.a, canvasPos, canvasSize), b = worldToScreen(seg.b, canvasPos, canvasSize);
                if (a.y > mid.y && a.y < mid.y + reachY + ts.y)
                    wiresBelow.push_back({ ImVec2(std::min(a.x, b.x), a.y), ImVec2(std::max(a.x, b.x), a.y), kName });
            }
        }
        auto cost = [&](const ImVec2& p) {
            int n = hits(p.x, p.y, p.x + ts.x, p.y + ts.y);
            if (p.y > mid.y)
                for (const Near& w : wiresBelow)
                    if (w.lo.x < p.x + ts.x && w.hi.x > p.x && w.lo.y > p.y && w.lo.y < p.y + 1.6f * ts.y) {
                        n += w.weight;
                        break;
                    }
            return n;
        };
        // Each place scored by what it covers, the slash's own counting
        // most; the first of the least covered wins: the middle first,
        // then outward along the stretch, right then left of the slash,
        // above then under the wire, then centered on it.
        int bestScore = -1;
        float bestX = mid.x;
        const float reach = slashLen * 0.35f + 1.0f;
        const float above = mid.y - ts.y - 3.0f, below = mid.y + 3.0f;
        constexpr int kSteps = 16;
        const float step = (runHi.x - runLo.x) / float(2 * kSteps);
        for (int k = 0; k <= 2 * kSteps && bestScore != 0; ++k) {
            const float x = mid.x + float((k + 1) / 2) * step * (k % 2 ? -1.0f : 1.0f);
            if (x < runLo.x - 0.5f || x > runHi.x + 0.5f) continue;
            const int slash = 100 * hits(x - reach, mid.y - slashLen * 0.5f, x + reach, mid.y + slashLen * 0.5f);
            const float right = x + labelGap, left = x - labelGap - ts.x, center = x - ts.x * 0.5f;
            // Centered over or under the slash, clear of its ends: for a gap
            // too narrow to hold both side by side.
            const float over = mid.y - slashLen * 0.5f - ts.y - 1.0f, under = mid.y + slashLen * 0.5f + 1.0f;
            for (const ImVec2& p : {ImVec2(right, above), ImVec2(left, above), ImVec2(right, below), ImVec2(left, below),
                                    ImVec2(center, over), ImVec2(center, under)}) {
                const int score = slash + cost(p);
                if (bestScore < 0 || score < bestScore) { bestScore = score; at = p; bestX = x; }
                if (bestScore == 0) break;
            }
            if (step <= 0.0f) break;
        }
        mid.x = bestX;
        // No clear place (a short wire between pins with names of their
        // own): left out rather than drawn unreadable or misleading.
        nameFits = cost(at) < kName;
    }
    if (route.isBus) {
        dl->AddLine(ImVec2(mid.x - slashLen * 0.35f, mid.y + slashLen * 0.5f),
                    ImVec2(mid.x + slashLen * 0.35f, mid.y - slashLen * 0.5f),
                    pal().ink(route.color), thickness * 0.5f);
    }
    if (ts.x > 0.0f && nameFits) {
        dl->AddText(font, fontSize, at, styled ? pal().ink(route.color) : pal().pinLabel, text.c_str());
        wireNames.emplace_back(at, ImVec2(at.x + ts.x, at.y + ts.y));
    }
}

std::optional<SchematicLayout::RouteRect> inlineConstantRect(const InstanceShape& inst, const Port& p) {
    if (!p.inlineConstant && p.inlineConstantLabel.empty()) return std::nullopt;
    const ImVec2 at = portAnchor(inst, p);
    float right = at.x - kPortTickBaseLen;
    if (inst.onFrameEdge || p.framePin) right = at.x;
    else if (inst.modelName == "port")
        right = at.x - kBoundaryPortHalfHBase * (kBoundaryPortBodyHalfHs + 1.0f);
    if (p.inlineConstant) return SchematicLayout::RouteRect{ right - 18.0f, at.y - 9.0f, right, at.y + 9.0f };
    const float width = 8.0f + ImGui::GetFont()->CalcTextSizeA(kPortLabelBaseSize, FLT_MAX, 0.0f,
                                                             p.inlineConstantLabel.c_str()).x;
    // A fully tied bus: its tag on the tick's end, level with the pin.
    if (p.inlineConstantAll) return SchematicLayout::RouteRect{ right - width, at.y - 7.0f, right, at.y + 7.0f };
    // A partly tied one sits above and outside the wire so tied bits and
    // ordinary routed bits can share its collapsed pin; a lead joins it
    // to the wire (drawInlineConstants()).
    return SchematicLayout::RouteRect{ right - width - kInlineTagLead, at.y - 16.0f, right - kInlineTagLead, at.y - 2.0f };
}

static void drawInlineConstants(SchematicPainter* dl, const InstanceShape& inst, const SchematicView& sv,
                                const ImVec2& canvasPos, const ImVec2& canvasSize) {
    for (const Port& p : inst.ports) {
        const auto rect = inlineConstantRect(inst, p);
        if (!rect) continue;
        ImVec2 lo = sv.worldToScreen({rect->x0, rect->y0}, canvasPos, canvasSize);
        ImVec2 hi = sv.worldToScreen({rect->x1, rect->y1}, canvasPos, canvasSize);
        if (inst.hierPin && !inst.onFrameEdge && inst.modelName == "port") {
            const float dx = (kBoundaryPortBodyHalfHs + 1.0f) *
                std::max(0.0f, kMinBoundaryPortHalfH - kBoundaryPortHalfHBase * sv.transform.scale);
            lo.x -= dx;
            hi.x -= dx;
        }
        SchematicPainter::GroupAttrs attrs{{"class", "inline-constant"}, {"data-pin", p.name}};
        if (p.inlineConstant) {
            attrs.emplace_back("data-value", std::string(1, p.inlineConstant));
        } else {
            std::string bits;
            for (const auto& [bit, value] : p.inlineConstantBits) {
                if (!bits.empty()) bits += ',';
                bits += std::to_string(bit) + "=" + value;
            }
            attrs.emplace_back("data-bits", std::move(bits));
        }
        dl->BeginGroup(attrs);
        const ImU32 ink = hierPinColor(p, sv);
        const float stroke = std::max(1.0f, 1.25f * sv.transform.scale);
        if (p.inlineConstant == '0' || p.inlineConstant == '1') {
            drawTieGlyph(dl, lo, hi, p.inlineConstant == '1', ink, stroke);
        } else {
            const float cy = (lo.y + hi.y) * 0.5f;
            std::string text = p.inlineConstantLabel;
            float textRight = hi.x;
            if (p.inlineConstant) {
                text = p.inlineConstant == 'x' ? "X" : "Z";
                textRight -= (hi.y - lo.y) * 0.35f;
                const ImVec2 tag[] = {lo, {textRight, lo.y}, {hi.x, cy}, {textRight, hi.y}, {lo.x, hi.y}};
                dl->AddConvexPolyFilled(tag, 5, pal().canvas);
                dl->AddPolyline(tag, 5, ink, stroke, ImDrawFlags_Closed);
            } else {
                if (!p.inlineConstantAll) {
                    const float wireY = sv.worldToScreen({0.0f, portAnchor(inst, p).y}, canvasPos, canvasSize).y;
                    dl->AddLine({hi.x, cy}, {hi.x + kInlineTagLead * sv.transform.scale, wireY}, ink, stroke);
                }
                dl->AddRectFilled(lo, hi, pal().canvas, 2.0f * sv.transform.scale);
                dl->AddRect(lo, hi, ink, 2.0f * sv.transform.scale, 0, stroke);
            }
            const float size = labelFontSize(kPortLabelBaseSize, sv.transform.scale);
            if (size > 0) {
                ImFont* font = ImGui::GetFont();
                const ImVec2 ts = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text.c_str());
                dl->AddText(font, size, {(lo.x + textRight - ts.x) * 0.5f, cy - ts.y * 0.5f},
                            ink, text.c_str());
            }
        }
        dl->EndGroup();
    }
}

// Main render entry
// What a shape covers when drawn: the shape itself, plus a port's flag and
// its name (as drawBoundaryPortInstance draws them at 1x) or an instance's
// name above it.
void shapeWorldExtent(const InstanceShape& inst, ImVec2& outMin, ImVec2& outMax) {
    const bool port = inst.modelName == "port";
    float flag = 0.0f;
    if (port && !inst.ports.empty()) {
        const Port& p = inst.ports[0];
        flag = boundaryFlagWidth(p.label.empty() ? p.name : p.label, inst.hierPin);
    }
    const bool named = !SchematicLayout::shownName(inst, instanceNameWidth).empty();
    const float stack = inst.isSummary ? 2.0f * kSummaryStackStep : 0.0f;
    outMin = ImVec2(inst.x - flag, inst.y - (named ? SchematicLayout::kNameH : 0.0f));
    outMax = ImVec2(inst.x + SchematicLayout::footprintWidth(inst, instanceNameWidth) + flag + stack,
                    inst.y + std::max(SchematicLayout::footprintHeight(inst, instanceNameWidth), inst.h + stack));
    for (const Port& p : inst.ports) {
        if (const auto r = inlineConstantRect(inst, p)) {
            outMin.x = std::min(outMin.x, r->x0);
            outMin.y = std::min(outMin.y, r->y0);
            outMax.y = std::max(outMax.y, r->y1);
        }
    }
}

bool SchematicView::computeWorldBounds(ImVec2& outMin, ImVec2& outMax) const {
    if (instances.empty()) return false;
    float minX = 1e30f, minY = 1e30f, maxX = -1e30f, maxY = -1e30f;
    for (const auto& inst : instances) {
        ImVec2 lo, hi;
        shapeWorldExtent(inst, lo, hi);
        minX = std::min(minX, lo.x); minY = std::min(minY, lo.y);
        maxX = std::max(maxX, hi.x); maxY = std::max(maxY, hi.y);
    }
    for (const auto& route : routes)
        for (const auto& seg : route.segments)
            for (ImVec2 p : { seg.a, seg.b }) {
                minX = std::min(minX, p.x); maxX = std::max(maxX, p.x);
                minY = std::min(minY, p.y); maxY = std::max(maxY, p.y);
            }
    // An expanded top-level bus's bracket and name (turned: a line high
    // across), past its flags.
    for (const auto& b : portBrackets) {
        const float past = kBusBracketInset + kBusBracketRoom +
            ImGui::GetFont()->CalcTextSizeA(kPortLabelBaseSize, FLT_MAX, 0.0f, b.label.c_str()).y;
        for (int id : b.flagIds) {
            const InstanceShape* inst = findInstanceById(id);
            if (!inst || inst->ports.empty()) continue;
            const Port& p = inst->ports[0];
            const float flag = boundaryFlagWidth(p.label.empty() ? p.name : p.label);
            if (b.isInput) minX = std::min(minX, inst->x - flag - past);
            else           maxX = std::max(maxX, inst->x + flag + past);
        }
    }
    outMin = ImVec2(minX, minY);
    outMax = ImVec2(maxX, maxY);
    return true;
}

void SchematicView::fitToContents(const ImVec2& /*canvasPos*/, const ImVec2& canvasSize, float padding) {
    ImVec2 boundsMin, boundsMax;
    if (!computeWorldBounds(boundsMin, boundsMax)) return;
    fitToRect(boundsMin, boundsMax, canvasSize, padding);
}

void SchematicView::fitToRect(ImVec2 boundsMin, ImVec2 boundsMax, const ImVec2& canvasSize, float padding) {
    float width = std::max(1.0f, boundsMax.x - boundsMin.x);
    float height = std::max(1.0f, boundsMax.y - boundsMin.y);

    float scaleX = (canvasSize.x - 2.0f * padding) / width;
    float scaleY = (canvasSize.y - 2.0f * padding) / height;
    float targetScale = std::min(scaleX, scaleY);
    targetScale = clampf(targetScale, minScale, maxScale);
    transform.scale = targetScale;

    float usedWidth = width * transform.scale;
    float usedHeight = height * transform.scale;
    float padX = std::max(padding, (canvasSize.x - usedWidth) * 0.5f);
    float padY = std::max(padding, (canvasSize.y - usedHeight) * 0.5f);

    // With screenOrigin at (0,0), offset is the world-space top-left of the screen.
    transform.offset.x = boundsMin.x - padX / transform.scale;
    transform.offset.y = boundsMin.y - padY / transform.scale;
}

void SchematicView::zoomBy(float factor, const ImVec2& anchor) {
    const float oldScale = transform.scale;
    transform.scale = clampf(transform.scale * factor, minScale, maxScale);
    if (transform.scale == oldScale) return;
    // world = (anchor - screenOrigin) / scale + offset, kept constant.
    const ImVec2 a(anchor.x - transform.screenOrigin.x, anchor.y - transform.screenOrigin.y);
    transform.offset.x += a.x / oldScale - a.x / transform.scale;
    transform.offset.y += a.y / oldScale - a.y / transform.scale;
    hasUserInteraction_ = true;
}

void SchematicView::requestFit(bool resetInteraction) {
    needsFit_ = true;
    if (resetInteraction) {
        hasUserInteraction_ = false;
    }
}

void SchematicView::requestFitRect(const ImVec2& worldMin, const ImVec2& worldMax) {
    requestFit(true);
    hasFitRect_ = true;
    fitRectMin_ = worldMin;
    fitRectMax_ = worldMax;
}

void SchematicView::updateFitIfNeeded(const ImVec2& canvasPos, const ImVec2& canvasSize, float padding) {
    const bool resized = canvasSize.x != fittedCanvas_.x || canvasSize.y != fittedCanvas_.y;
    fittedCanvas_ = canvasSize;
    if (hasUserInteraction_) return;
    if (needsFit_) {
        fittedToRect_ = hasFitRect_;
    } else {
        if (!resized) return;
        // A rect (a module zoomed to) is only still what's shown if nothing
        // moved the view since, as a pin click's new net does.
        if (fittedToRect_ && (transform.scale != fitted_.scale || transform.offset.x != fitted_.offset.x ||
                              transform.offset.y != fitted_.offset.y))
            return;
    }
    if (fittedToRect_) fitToRect(fitRectMin_, fitRectMax_, canvasSize, padding);
    else               fitToContents(canvasPos, canvasSize, padding);
    fitted_ = transform;
    hasFitRect_ = false;
    needsFit_ = false;
}

void SchematicView::handleInteraction(const ImVec2& canvasPos, const ImVec2& canvasSize) {
    ImGuiIO& io = ImGui::GetIO();
    const bool allowKeyboard = ImGui::IsItemHovered() || ImGui::IsItemActive();

    // Drag with any button to pan, from anywhere on the canvas: clicks act
    // on release, and only when the mouse wasn't dragged (EquipotentialView).
    bool dragging = false;
    if (ImGui::IsItemActive())
        for (ImGuiMouseButton b : { ImGuiMouseButton_Left, ImGuiMouseButton_Middle, ImGuiMouseButton_Right }) {
            if (!ImGui::IsMouseDragging(b)) continue;
            // The first frame past the drag threshold catches up with the
            // cursor, so what was grabbed stays under it.
            const ImVec2 delta = panning_ ? io.MouseDelta : ImGui::GetMouseDragDelta(b);
            transform.offset.x -= delta.x / transform.scale;
            transform.offset.y -= delta.y / transform.scale;
            hasUserInteraction_ = true;
            dragging = true;
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
            break;
        }
    panning_ = dragging;

    // Zoom with wheel when hovered
    if (ImGui::IsItemHovered()) {
        float wheel = io.MouseWheel;
        if (wheel != 0.0f) {
            hasUserInteraction_ = true;
            float oldScale = transform.scale;
            float zoomFactor = (wheel > 0.0f) ? 1.1f : 0.9f;
            transform.scale = clampf(transform.scale * zoomFactor, minScale, maxScale);

            // Zoom to mouse position (keeps mouse world point stable)
            ImVec2 mousePos = io.MousePos;
            ImVec2 mouseWorldBefore = ImVec2(
                (mousePos.x - canvasPos.x) / oldScale + transform.offset.x - transform.screenOrigin.x / oldScale,
                (mousePos.y - canvasPos.y) / oldScale + transform.offset.y - transform.screenOrigin.y / oldScale
            );
            ImVec2 mouseWorldAfter = ImVec2(
                (mousePos.x - canvasPos.x) / transform.scale + transform.offset.x - transform.screenOrigin.x / transform.scale,
                (mousePos.y - canvasPos.y) / transform.scale + transform.offset.y - transform.screenOrigin.y / transform.scale
            );
            transform.offset.x += (mouseWorldBefore.x - mouseWorldAfter.x);
            transform.offset.y += (mouseWorldBefore.y - mouseWorldAfter.y);
        }
    }

    // Bare keys only: with Ctrl/Cmd/Alt held they belong to the app's
    // shortcuts (View menu, AppLogic.cpp), which would otherwise act twice.
    if (allowKeyboard && !io.KeyCtrl && !io.KeySuper && !io.KeyAlt) {
        float panSpeed = 420.0f * io.DeltaTime / std::max(0.001f, transform.scale);
        if (ImGui::IsKeyDown(ImGuiKey_A)) {
            transform.offset.x -= panSpeed;
            hasUserInteraction_ = true;
        }
        if (ImGui::IsKeyDown(ImGuiKey_D)) {
            transform.offset.x += panSpeed;
            hasUserInteraction_ = true;
        }
        if (ImGui::IsKeyDown(ImGuiKey_W)) {
            transform.offset.y -= panSpeed;
            hasUserInteraction_ = true;
        }
        if (ImGui::IsKeyDown(ImGuiKey_S)) {
            transform.offset.y += panSpeed;
            hasUserInteraction_ = true;
        }

        // Keyboard zoom is about the canvas center (the wheel's is about the
        // cursor).
        const ImVec2 center(canvasSize.x * 0.5f, canvasSize.y * 0.5f);
        if (ImGui::IsKeyDown(ImGuiKey_Equal) || ImGui::IsKeyDown(ImGuiKey_KeypadAdd)) zoomBy(1.02f, center);
        if (ImGui::IsKeyDown(ImGuiKey_Minus) || ImGui::IsKeyDown(ImGuiKey_KeypadSubtract)) zoomBy(0.98f, center);

        if (ImGui::IsKeyPressed(ImGuiKey_0) || ImGui::IsKeyPressed(ImGuiKey_Home)) {
            requestFit(true);
        }
    }
}

// ---------------------------------------------------------------------------
// Export structure: the data-* attributes of each drawn object's <g>
// (SchematicPainter::BeginGroup; only the SVG keeps them).
// ---------------------------------------------------------------------------
namespace {

std::string idPathText(const InstancePath& path) {
    std::string out;
    for (size_t i = 0; i < path.size(); ++i) out += (i ? "," : "") + std::to_string(path[i].id);
    return out;
}

// True when the "u1/u2" (or "u1/u2:Q") text can't be read back: a name
// that is empty (anonymous) or holds a separator, as escaped Verilog names
// can. The group then also carries the path as JSON.
bool ambiguous(const InstancePath& path, const std::string& term = "") {
    for (const auto& ref : path)
        if (ref.name.empty() || ref.name.find_first_of("/:") != std::string::npos) return true;
    return term.find_first_of("/:") != std::string::npos;
}

std::string jsonText(const nlohmann::json& j) {
    return j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

nlohmann::json namesJson(const InstancePath& path) {
    nlohmann::json names = nlohmann::json::array();
    for (const auto& ref : path) names.push_back(ref.name);
    return names;
}

} // namespace

SchematicPainter::GroupAttrs SchematicView::instanceGroup(const InstanceShape& inst) {
    if (inst.modelName == "port") {
        const Port* p = inst.ports.empty() ? nullptr : &inst.ports[0];
        const char* dir = !p ? "" : p->direction == Direction::Input ? "input"
                                  : p->direction == Direction::Output ? "output" : "inout";
        if (inst.hierPin) {
            // An opened instance's pin: its owner is its path less the
            // made-up last segment.
            const InstancePath owner(inst.path.begin(), inst.path.empty() ? inst.path.end() : inst.path.end() - 1);
            return { { "class", "hier-pin" }, { "data-name", p ? p->name : inst.name }, { "data-direction", dir },
                     { "data-path", displayPath(owner) }, { "data-id-path", idPathText(owner) } };
        }
        return { { "class", "port" }, { "data-name", p ? p->name : inst.name }, { "data-direction", dir } };
    }
    if (inst.isSummary)
        return { { "class", "summary" }, { "data-group", inst.summaryGroup },
                 { "data-count", std::to_string(inst.summaryCount) } };
    if (inst.constantValue) {
        // No instance: its value, and the design the constant is in.
        const InstancePath scope(inst.path.begin(), inst.path.empty() ? inst.path.end() : inst.path.end() - 1);
        SchematicPainter::GroupAttrs attrs{ { "class", "constant" },
                                            { "data-value", std::string(1, inst.constantValue) },
                                            { "data-scope", displayPath(scope) },
                                            { "data-scope-id-path", idPathText(scope) } };
        return attrs;
    }
    SchematicPainter::GroupAttrs attrs{ { "class", inst.isHierGroup ? "module" : "instance" },
                                        { "data-path", displayPath(inst.path) },
                                        { "data-id-path", idPathText(inst.path) } };
    if (ambiguous(inst.path)) attrs.push_back({ "data-path-json", jsonText(namesJson(inst.path)) });
    if (!inst.model.empty()) attrs.push_back({ "data-model", inst.model });
    return attrs;
}

SchematicPainter::GroupAttrs SchematicView::netGroup(const std::string& netName, const SchematicNetRef& driver,
                                                     const std::string& label, bool partial) {
    SchematicPainter::GroupAttrs attrs{ { "class", "net" }, { "data-net", netName } };
    if (driver.port) {
        attrs.push_back({ "data-driver", driver.pin });
    } else if (SchematicLayout::isConstantSourcePath(driver.path)) {
        // A constant drives it: its literal, no made-up instance path.
        attrs.push_back({ "data-driver", driver.pin });
        attrs.push_back({ "data-constant", driver.pin.substr(driver.pin.size() - 1) });
    } else {
        attrs.push_back({ "data-driver", displayPath(driver.path) + ":" + driver.pin });
        attrs.push_back({ "data-driver-id-path", idPathText(driver.path) });
        if (ambiguous(driver.path, driver.pin))
            attrs.push_back({ "data-driver-json",
                              jsonText({ { "path", namesJson(driver.path) }, { "terminal", driver.pin } }) });
    }
    if (!label.empty()) attrs.push_back({ "data-label", label });
    if (partial) attrs.push_back({ "data-partial", "true" });
    return attrs;
}

void SchematicView::render(ImDrawList* drawList, const ImVec2& canvasPos, const ImVec2& canvasSize) {
    ImDrawListPainter painter(drawList);
    render(painter, canvasPos, canvasSize);
}

void SchematicView::render(SchematicPainter& painter, const ImVec2& canvasPos, const ImVec2& canvasSize) {
    SchematicPainter* dl = &painter;
    dl->PushClipRect(canvasPos, ImVec2(canvasPos.x + canvasSize.x, canvasPos.y + canvasSize.y));

    // The view's palette for this drawing (see pal()), then the sheet.
    const PaletteScope paletteScope(colors);
    dl->AddRectFilled(canvasPos, ImVec2(canvasPos.x + canvasSize.x, canvasPos.y + canvasSize.y), pal().canvas);

    // What can be seen: the canvas in world coordinates, widened by what a
    // shape or wire draws past its own rectangle -- an instance's name (up
    // to kNameMaxW wide) above it, pin ticks and names, badges, a selection
    // halo. Nothing outside it is drawn, so a frame zoomed in on part of a
    // large sheet costs what that part does. An export's sheet holds the
    // whole drawing, so it culls nothing.
    const float s = transform.scale;
    auto toWorld = [&](ImVec2 p) {
        return ImVec2((p.x - canvasPos.x) / s + transform.offset.x - transform.screenOrigin.x / s,
                      (p.y - canvasPos.y) / s + transform.offset.y - transform.screenOrigin.y / s);
    };
    const ImVec2 seenMin = toWorld(canvasPos);
    const ImVec2 seenMax = toWorld(ImVec2(canvasPos.x + canvasSize.x, canvasPos.y + canvasSize.y));
    const float padPx = 24.0f / s;  // screen-sized marks: halos, dots, badges
    auto seen = [&](ImVec2 lo, ImVec2 hi, float padX, float padY) {
        return hi.x + padX + padPx >= seenMin.x && lo.x - padX - padPx <= seenMax.x &&
               hi.y + padY + padPx >= seenMin.y && lo.y - padY - padPx <= seenMax.y;
    };
    // A port flag reaches out by its name, however long: always drawn.
    auto shapeSeen = [&](const InstanceShape& inst) {
        return inst.modelName == "port" ||
               seen(ImVec2(inst.x, inst.y), ImVec2(inst.x + inst.w, inst.y + inst.h),
                    SchematicLayout::kNameMaxW, 3.0f * SchematicLayout::kNameH);
    };
    // A wire tree by its segments' extent; one with a label (drawn by a
    // run, as wide as its text) always.
    auto routeSeen = [&](const NetRoute& route) {
        if (route.hasLabel || !route.label.empty() || route.isBus || route.segments.empty()) return true;
        ImVec2 lo = route.segments.front().a, hi = lo;
        for (const auto& seg : route.segments)
            for (ImVec2 p : { seg.a, seg.b }) {
                lo.x = std::min(lo.x, p.x); lo.y = std::min(lo.y, p.y);
                hi.x = std::max(hi.x, p.x); hi.y = std::max(hi.y, p.y);
            }
        return seen(lo, hi, 0.0f, 0.0f);
    };

    // Hierarchy group frames go under everything else -- they only outline
    // which module the traced leaves belong to, and are listed parent-first
    // so nested frames paint over their enclosing one.
    for (const auto& inst : instances) {
        if (inst.isHierGroup && shapeSeen(inst)) {
            dl->BeginGroup(instanceGroup(inst));
            drawInstance(dl, inst, canvasPos, canvasSize);
            drawInlineConstants(dl, inst, *this, canvasPos, canvasSize);
            drawReviewBadge(dl, inst, *this, canvasPos, canvasSize);
            dl->EndGroup();
        }
    }

    // Top-level nets draw next (so top-level instances render on top), as
    // before. A net nested inside an expanded instance (containerShapeId set)
    // is drawn later instead -- see drawSubtree below -- so that instance's
    // opaque box fill doesn't get painted over it afterward.
    inlineTags.clear();
    wireNames.clear();
    for (const auto& inst : instances)
        for (const Port& p : inst.ports)
            if (const auto tag = inlineConstantRect(inst, p)) inlineTags.push_back(*tag);
    for (const auto& route : routes) {
        if (!routeSeen(route)) continue;
        dl->BeginGroup(netGroup(route.netName, route.ref, route.label, route.partial));
        drawRoute(dl, route, canvasPos, canvasSize);
        dl->EndGroup();
    }
    // Unrouted wires by the shape they're inside (-1: none), and shapes by
    // their parent, gathered once: drawSubtree visits every shape.
    std::unordered_map<int, std::vector<const NetWire*>> netsIn;
    for (const auto& net : nets)
        if (!net.routed) netsIn[net.containerShapeId].push_back(&net);
    std::unordered_map<int, std::vector<const InstanceShape*>> childrenOf;
    for (const auto& inst : instances)
        if (inst.parentShapeId >= 0) childrenOf[inst.parentShapeId].push_back(&inst);

    // Unrouted wires, one group per run of wires from the same driver pin.
    auto drawNets = [&](int containerShapeId) {
        const auto in = netsIn.find(containerShapeId);
        if (in == netsIn.end()) return;
        std::optional<std::pair<int, int>> open;
        for (const NetWire* wire : in->second) {
            const NetWire& net = *wire;
            InstanceShape* src = findInstanceById(net.srcInstance);
            const Port* srcPort = src ? findPortById(*src, net.srcPortId) : nullptr;
            const std::pair<int, int> key{ net.srcInstance, net.srcPortId };
            if (open != key) {
                if (open) dl->EndGroup();
                open.reset();
                if (src && srcPort) {
                    dl->BeginGroup(netGroup(net.netName,
                                            src->modelName == "port"
                                                ? SchematicNetRef{ src->path, srcPort->name, true }
                                                : SchematicNetRef{ src->path, srcPort->name, false },
                                            net.label));
                    open = key;
                }
            }
            drawNet(dl, net, canvasPos, canvasSize);
        }
        if (open) dl->EndGroup();
    };
    drawNets(-1);

    // Recursive draw: a box, then the nets internal to it, then its nested
    // children on top of those nets -- so hierarchy embedding never hides a
    // wire under a box's fill or a child under its own internal wiring.
    std::function<void(const InstanceShape&)> drawSubtree = [&](const InstanceShape& inst) {
        if (shapeSeen(inst)) {
            dl->BeginGroup(instanceGroup(inst));
            drawInstance(dl, inst, canvasPos, canvasSize);
            drawInlineConstants(dl, inst, *this, canvasPos, canvasSize);
            drawReviewBadge(dl, inst, *this, canvasPos, canvasSize);
            dl->EndGroup();
        }
        drawNets(inst.id);
        if (const auto kids = childrenOf.find(inst.id); kids != childrenOf.end())
            for (const InstanceShape* child : kids->second) drawSubtree(*child);
    };
    for (const auto& inst : instances) {
        if (inst.parentShapeId < 0 && !inst.isHierGroup) drawSubtree(inst);
    }
    drawPortBrackets(dl, *this, canvasPos, canvasSize);

    dl->PopClipRect();
}

// ---------------------------------------------------------------------------
// Export page: the drawing, plus ViewOptions' decorations around it -- a
// title band above, the legend and a caption below. With none of them the
// page is the drawing alone, drawn exactly as before they existed.
// ---------------------------------------------------------------------------
namespace {

constexpr float kTitleFontSize   = 18.0f;
constexpr float kCaptionFontSize = 12.0f;
constexpr float kLegendFontSize  = 12.0f;
constexpr float kLegendSwatchW   = 24.0f;
constexpr float kLegendGap       = 6.0f;   // swatch to label
constexpr float kLegendSpacing   = 18.0f;  // between entries

struct TextBlock {
    std::vector<std::string> lines;
    float size = 0.0f, lineH = 0.0f, w = 0.0f, h = 0.0f;
};

TextBlock measureText(const std::string& text, float size) {
    TextBlock b;
    if (text.empty()) return b;
    ImFont* font = ImGui::GetFont();
    b.size  = size;
    b.lineH = font->CalcTextSizeA(size, FLT_MAX, 0.0f, "Xg").y;
    size_t from = 0;
    for (;;) {
        const size_t nl = text.find('\n', from);
        b.lines.push_back(text.substr(from, nl == std::string::npos ? std::string::npos : nl - from));
        if (nl == std::string::npos) break;
        from = nl + 1;
    }
    for (const auto& line : b.lines)
        b.w = std::max(b.w, font->CalcTextSizeA(size, FLT_MAX, 0.0f, line.c_str()).x);
    b.h = b.lineH * float(b.lines.size());
    return b;
}

struct ExportPage {
    ImVec2    size, drawingAt, drawing;
    bool      decorated = false;
    TextBlock title, caption;
    ImVec2    titleAt, captionAt;
    struct LegendItem { ImVec2 at; float textW = 0.0f; const SchematicView::LegendEntry* entry = nullptr; };
    std::vector<LegendItem> legend;
    float legendLineH = 0.0f;
};

ExportPage layoutPage(ImVec2 drawing, float margin, const ViewOptions& options,
                      const std::vector<SchematicView::LegendEntry>& legend) {
    ExportPage page;
    page.drawing = drawing;
    page.title   = measureText(options.title, kTitleFontSize);
    page.caption = measureText(options.caption, kCaptionFontSize);
    const bool withLegend = options.legend && !legend.empty();
    page.decorated = !page.title.lines.empty() || !page.caption.lines.empty() || withLegend;
    if (!page.decorated) {
        page.size = drawing;
        return page;
    }
    ImFont* font = ImGui::GetFont();
    // Width: the drawing's, or more for a long title, caption or legend entry.
    float width = std::max({ drawing.x, page.title.w + 2.0f * margin, page.caption.w + 2.0f * margin });
    std::vector<float> textW;
    if (withLegend) {
        page.legendLineH = font->CalcTextSizeA(kLegendFontSize, FLT_MAX, 0.0f, "Xg").y;
        for (const auto& e : legend) {
            textW.push_back(font->CalcTextSizeA(kLegendFontSize, FLT_MAX, 0.0f, e.label.c_str()).x);
            width = std::max(width, kLegendSwatchW + kLegendGap + textW.back() + 2.0f * margin);
        }
    }
    float y = 0.0f;
    if (!page.title.lines.empty()) {
        page.titleAt = ImVec2(margin, margin);
        y = margin + page.title.h;  // the drawing's own margin follows
    }
    page.drawingAt = ImVec2(std::floor((width - drawing.x) * 0.5f), y);
    y += drawing.y;
    if (withLegend) {
        // Entries left to right, wrapped at the page's inner width.
        const float rowH = page.legendLineH + 6.0f;
        float x = margin;
        for (size_t i = 0; i < legend.size(); ++i) {
            const float w = kLegendSwatchW + kLegendGap + textW[i];
            if (x > margin && x + w > width - margin) { x = margin; y += rowH; }
            page.legend.push_back({ ImVec2(x, y), textW[i], &legend[i] });
            x += w + kLegendSpacing;
        }
        y += rowH;
    }
    if (!page.caption.lines.empty()) {
        page.captionAt = ImVec2(margin, y + (withLegend ? 6.0f : 0.0f));
        y = page.captionAt.y + page.caption.h;
    }
    page.size = ImVec2(width, y + margin);
    return page;
}

void paintText(SchematicPainter& p, const TextBlock& b, ImVec2 at, ImU32 color) {
    for (size_t i = 0; i < b.lines.size(); ++i)
        p.AddText(ImGui::GetFont(), b.size, ImVec2(at.x, at.y + b.lineH * float(i)), color, b.lines[i].c_str());
}

void paintPage(SchematicPainter& p, SchematicView& sheet, const ExportPage& page) {
    if (!page.decorated) {
        sheet.render(p, ImVec2(0.0f, 0.0f), page.drawing);
        return;
    }
    const PaletteScope scope(sheet.colors);
    p.AddRectFilled(ImVec2(0.0f, 0.0f), page.size, pal().canvas);
    sheet.render(p, page.drawingAt, page.drawing);
    if (!page.title.lines.empty()) {
        p.BeginGroup({ { "class", "title" } });
        paintText(p, page.title, page.titleAt, pal().title);
        p.EndGroup();
    }
    if (!page.legend.empty()) {
        p.BeginGroup({ { "class", "legend" } });
        for (const auto& item : page.legend) {
            p.BeginGroup({ { "class", "legend-entry" }, { "data-label", item.entry->label } });
            const float midY = item.at.y + page.legendLineH * 0.5f;
            p.AddLine(ImVec2(item.at.x, midY), ImVec2(item.at.x + kLegendSwatchW, midY), pal().ink(item.entry->color), 3.0f);
            p.AddText(ImGui::GetFont(), kLegendFontSize, ImVec2(item.at.x + kLegendSwatchW + kLegendGap, item.at.y),
                      pal().caption, item.entry->label.c_str());
            p.EndGroup();
        }
        p.EndGroup();
    }
    if (!page.caption.lines.empty()) {
        p.BeginGroup({ { "class", "caption" } });
        paintText(p, page.caption, page.captionAt, pal().caption);
        p.EndGroup();
    }
}

} // namespace

// The sheet an export draws: this view at 1x over the whole drawing, with
// `margin` around it, with no hover or pending feedback -- but the
// selection is kept, so an export can point at something. False if empty.
bool SchematicView::exportSheet(float margin, SchematicView& sheet, ImVec2& size) const {
    ImVec2 lo, hi;
    if (!computeWorldBounds(lo, hi)) return false;
    sheet = *this;
    sheet.exporting = true;
    sheet.colors = paperPalette();  // exports go into documents: always on paper
    sheet.hideUiGlyphs = ViewOptions::current().hideUiGlyphs;
    sheet.hoveredPortId = -1;
    sheet.transform = Transform{};
    sheet.transform.offset = ImVec2(lo.x - margin, lo.y - margin);
    size = ImVec2(hi.x - lo.x + 2.0f * margin, hi.y - lo.y + 2.0f * margin);
    return true;
}

std::string SchematicView::exportSvg(float margin) const {
    // At 1x nothing is small enough to fade out (see the label legibility
    // helpers above).
    SchematicView sheet;
    ImVec2 drawing;
    if (!exportSheet(margin, sheet, drawing)) return "";
    const ExportPage page = layoutPage(drawing, margin, ViewOptions::current(), sheet.legend);
    SvgPainter svg(page.size);
    paintPage(svg, sheet, page);
    return svg.finish();
}

std::string SchematicView::exportPng(float scale, float margin) const {
    SchematicView sheet;
    ImVec2 drawing;
    if (!(scale > 0.0f) || !exportSheet(margin, sheet, drawing)) return "";
    const ExportPage page = layoutPage(drawing, margin, ViewOptions::current(), sheet.legend);
    if (double(page.size.x) * scale * double(page.size.y) * scale > kMaxPngPixels) return "";
    // Twice: the first drawing bakes the font sizes it needs into the atlas,
    // which may grow it and so move glyphs drawn before; the second finds
    // every glyph in place.
    {
        RasterPainter warmup(page.size, scale);
        paintPage(warmup, sheet, page);
    }
    RasterPainter raster(page.size, scale);
    paintPage(raster, sheet, page);
    return raster.png();
}
