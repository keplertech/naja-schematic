// SchematicInteraction.cpp — pure hit-testing/bookkeeping for schematic pins.
#include "SchematicInteraction.h"

#include <algorithm>
#include <cmath>

namespace SchematicInteraction {

float pinHitRadius(float scale) {
    return std::min(kPinHitRadiusPx / std::max(0.01f, scale), kPinHitMaxWorld);
}

float flagHalfHeight(float scale) {
    return std::max(SchematicLayout::kPortFlagHalfH,
                    SchematicLayout::kPortFlagMinHalfHPx / std::max(0.01f, scale));
}

float flagLength(float scale) {
    return (SchematicLayout::kPortFlagBodyHalfHs + 1.0f) * flagHalfHeight(scale);
}

// Squared distance from p to the segment [a, b].
static float distSqToSegment(ImVec2 p, ImVec2 a, ImVec2 b) {
    float dx = b.x - a.x, dy = b.y - a.y;
    float len2 = dx * dx + dy * dy;
    float t = len2 > 0.f ? std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / len2, 0.f, 1.f) : 0.f;
    float cx = a.x + t * dx - p.x, cy = a.y + t * dy - p.y;
    return cx * cx + cy * cy;
}

std::optional<PinHit> pickPin(const std::vector<InstanceShape>& instances,
                              ImVec2 world, float scale) {
    const float r = pinHitRadius(scale);
    // A flag is grabbed anywhere on its body, however tall it's drawn, and
    // within the pin radius of its center line (so not much past its ends).
    const float flagHalfH = flagHalfHeight(scale), flagLen = flagLength(scale);
    float best = std::max(r, flagHalfH) * std::max(r, flagHalfH);
    std::optional<PinHit> hit;
    for (const auto& inst : instances) {
        if (inst.isHierGroup) continue;
        const bool isFlag = inst.w <= 0.f && inst.h <= 0.f;
        for (const auto& port : inst.ports) {
            ImVec2 a = portAnchor(inst, port);
            ImVec2 b = isFlag ? ImVec2(a.x + (port.isInput ? -flagLen : flagLen), a.y)
                              : ImVec2(a.x + (port.lx < 0.f ? -kPinTickWorld : kPinTickWorld), a.y);
            float d = distSqToSegment(world, a, b);
            const bool onBody = isFlag && world.x >= std::min(a.x, b.x) && world.x <= std::max(a.x, b.x) &&
                                std::abs(world.y - a.y) <= flagHalfH;
            if ((d <= r * r || onBody) && d <= best) { best = d; hit = PinHit{inst.id, port.id}; }
        }
    }
    return hit;
}

float wireHitRadius(float scale) {
    return std::min(kWireHitRadiusPx / std::max(0.01f, scale), kWireHitMaxWorld);
}

std::optional<size_t> pickWire(
    const std::vector<const std::vector<SchematicLayout::RouteSegment>*>& wires,
    ImVec2 world, float scale) {
    const float r = wireHitRadius(scale);
    float best = r * r;
    std::optional<size_t> hit;
    for (size_t i = 0; i < wires.size(); ++i) {
        if (!wires[i]) continue;
        for (const auto& seg : *wires[i]) {
            float d = distSqToSegment(world, seg.a, seg.b);
            if (d <= best) { best = d; hit = i; }
        }
    }
    return hit;
}

PinRequestKey pinRequestKey(const std::vector<unsigned>& pathIds, unsigned termId,
                            std::optional<int> bit) {
    return {pathIds, termId, bit};
}

bool PendingRequests::begin(const PinRequestKey& key, double now) {
    if (isPending(key, now)) return false;
    started_[key] = now;
    return true;
}

bool PendingRequests::isPending(const PinRequestKey& key, double now) const {
    auto it = started_.find(key);
    return it != started_.end() && now - it->second < timeout_;
}

void PendingRequests::resolve(const PinRequestKey& key) { started_.erase(key); }

void PendingRequests::clear() { started_.clear(); }

View revealRect(View view, ImVec2 rMin, ImVec2 rMax, ImVec2 canvas, float margin,
                float minScale) {
    const ImVec2 size(rMax.x - rMin.x, rMax.y - rMin.y);
    const ImVec2 room(canvas.x - 2.0f * margin, canvas.y - 2.0f * margin);
    if (room.x <= 0.0f || room.y <= 0.0f) return view;

    // Zoom out only as far as needed, about the canvas center.
    float scale = view.scale;
    if (size.x > 0.0f) scale = std::min(scale, room.x / size.x);
    if (size.y > 0.0f) scale = std::min(scale, room.y / size.y);
    scale = std::max(scale, std::min(minScale, view.scale));
    if (scale != view.scale) {
        const ImVec2 center(view.offset.x + 0.5f * canvas.x / view.scale,
                            view.offset.y + 0.5f * canvas.y / view.scale);
        view.offset = ImVec2(center.x - 0.5f * canvas.x / scale, center.y - 0.5f * canvas.y / scale);
        view.scale  = scale;
    }

    // Then the smallest pan that brings each side in.
    auto pan = [&](float& offset, float lo, float hi, float canvasLen) {
        const float m = margin / view.scale;
        const float visLo = offset + m, visHi = offset + canvasLen / view.scale - m;
        if (hi - lo > visHi - visLo) offset = lo - m;        // too big: its start
        else if (lo < visLo)         offset -= visLo - lo;
        else if (hi > visHi)         offset += hi - visHi;
    };
    pan(view.offset.x, rMin.x, rMax.x, canvas.x);
    pan(view.offset.y, rMin.y, rMax.y, canvas.y);
    return view;
}

View keepPointInView(View view, ImVec2 point, ImVec2 screen, ImVec2 rMin, ImVec2 rMax,
                     ImVec2 canvas, float margin, float minScale) {
    const ImVec2 room(canvas.x - 2.0f * margin, canvas.y - 2.0f * margin);
    if (room.x <= 0.0f || room.y <= 0.0f) return view;
    screen.x = std::clamp(screen.x, margin, canvas.x - margin);
    screen.y = std::clamp(screen.y, margin, canvas.y - margin);
    // The rect must hold the point (it's on the rect's edge, or inside).
    rMin = ImVec2(std::min(rMin.x, point.x), std::min(rMin.y, point.y));
    rMax = ImVec2(std::max(rMax.x, point.x), std::max(rMax.y, point.y));

    // The largest zoom, at most the current one, at which every side of the
    // rect is in the canvas with the point at `screen`.
    float scale = view.scale;
    auto fitSide = [&](float worldLen, float pixels) {
        if (worldLen > 0.0f) scale = std::min(scale, std::max(pixels, 0.0f) / worldLen);
    };
    fitSide(point.x - rMin.x, screen.x - margin);
    fitSide(rMax.x - point.x, canvas.x - margin - screen.x);
    fitSide(point.y - rMin.y, screen.y - margin);
    fitSide(rMax.y - point.y, canvas.y - margin - screen.y);

    // The zoom the rect would have alone on the canvas, no closer than now.
    const ImVec2 size(std::max(rMax.x - rMin.x, 1e-3f), std::max(rMax.y - rMin.y, 1e-3f));
    const float alone = std::min({ view.scale, room.x / size.x, room.y / size.y });
    if (scale < 0.5f * alone) {
        scale = std::max(alone, minScale);
        const ImVec2 center(0.5f * (rMin.x + rMax.x), 0.5f * (rMin.y + rMax.y));
        view.scale  = scale;
        view.offset = ImVec2(center.x - 0.5f * canvas.x / scale, center.y - 0.5f * canvas.y / scale);
        return view;
    }
    view.scale  = std::max(scale, std::min(minScale, view.scale));
    view.offset = ImVec2(point.x - screen.x / view.scale, point.y - screen.y / view.scale);
    return view;
}

ShapeKey shapeKey(const InstanceShape& shape) {
    const bool flag = shape.modelName == "port" && !shape.ports.empty();
    return { shape.path, flag ? shape.ports[0].name : std::string(), shape.isHierGroup };
}

} // namespace SchematicInteraction
