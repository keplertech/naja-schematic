#include "SchematicInteraction.h"

#include <gtest/gtest.h>

using namespace SchematicInteraction;

namespace {

// A 180x70 box at (0,0) with pins given as {id, lx, ly}.
InstanceShape box(int id, std::vector<std::tuple<int, float, float>> pins,
                  float x = 0.f, float y = 0.f) {
  InstanceShape s;
  s.id = id; s.name = "u" + std::to_string(id);
  s.x = x; s.y = y; s.w = 180.f; s.h = 70.f;
  for (auto [pid, lx, ly] : pins) {
    Port p;
    p.id = pid; p.lx = lx; p.ly = ly;
    s.ports.push_back(p);
  }
  return s;
}

// Top-level port flag: a zero-size shape whose single pin sits at (x, y).
// An input flag's body is left of it (tip on the anchor), an output's right.
InstanceShape flag(int id, int pid, float x, float y, bool isInput = true) {
  InstanceShape s;
  s.id = id; s.x = x; s.y = y; s.w = 0.f; s.h = 0.f; s.modelName = "port";
  Port p;
  p.id = pid; p.lx = isInput ? 1.0f : -1.0f; p.isInput = isInput;
  s.ports.push_back(p);
  return s;
}

int pickedPort(const std::vector<InstanceShape>& shapes, ImVec2 world, float scale = 1.f) {
  auto hit = pickPin(shapes, world, scale);
  return hit ? hit->portId : -1;
}

} // namespace

// ---------------------------------------------------------------------------
// pickPin
// ---------------------------------------------------------------------------

TEST(PickPin, HitsThePinAnchorAndItsTick) {
  // Left pin anchored at (0, 35), its tick reaching out to (-10, 35).
  std::vector<InstanceShape> shapes = {box(1, {{7, -0.5f, 0.f}})};
  EXPECT_EQ(pickedPort(shapes, {0.f, 35.f}), 7);
  EXPECT_EQ(pickedPort(shapes, {-kPinTickWorld, 35.f}), 7);
  // Past the tick tip, still within the radius around it.
  EXPECT_EQ(pickedPort(shapes, {-kPinTickWorld - 15.f, 35.f}), 7);

  auto hit = pickPin(shapes, {-5.f, 35.f}, 1.f);
  ASSERT_TRUE(hit.has_value());
  EXPECT_EQ(hit->instanceId, 1);
}

TEST(PickPin, RightPinsReachOutToTheRight) {
  std::vector<InstanceShape> shapes = {box(1, {{7, 0.5f, 0.f}})};
  EXPECT_EQ(pickedPort(shapes, {180.f + kPinTickWorld + 10.f, 35.f}), 7);
  EXPECT_EQ(pickedPort(shapes, {-10.f, 35.f}), -1);  // the other side of the box
}

TEST(PickPin, MissesOutsideTheRadius) {
  std::vector<InstanceShape> shapes = {box(1, {{7, -0.5f, 0.f}})};
  EXPECT_EQ(pickedPort(shapes, {0.f, 35.f + kPinHitRadiusPx + 1.f}), -1);
  EXPECT_EQ(pickedPort(shapes, {-kPinTickWorld - kPinHitRadiusPx - 1.f, 35.f}), -1);
}

TEST(PickPin, BoxBodyAwayFromPinsIsNotAPin) {
  // A double-click on the box body must reach the box (full-interface
  // expansion), not be swallowed by a pin -- even zoomed far out, where the
  // pin's screen radius would otherwise cover most of the box.
  std::vector<InstanceShape> shapes = {box(1, {{7, -0.5f, 0.f}, {8, 0.5f, 0.f}})};
  EXPECT_EQ(pickedPort(shapes, {90.f, 35.f}, 1.f), -1);
  EXPECT_EQ(pickedPort(shapes, {90.f, 35.f}, 0.1f), -1);
  EXPECT_EQ(pickedPort(shapes, {kPinHitMaxWorld + 5.f, 35.f}, 0.1f), -1);
}

// The old hit test took the first pin within radius, so with pins closer
// together than the radius a click often landed on the neighbour above.
TEST(PickPin, NearestOfOverlappingPinsWins) {
  // Pins 14 world units apart (ly step 0.2 * h 70): closer than the radius.
  std::vector<InstanceShape> shapes = {box(1, {{1, -0.5f, -0.2f}, {2, -0.5f, 0.f}, {3, -0.5f, 0.2f}})};
  const float y1 = 21.f, y2 = 35.f, y3 = 49.f;
  EXPECT_EQ(pickedPort(shapes, {-3.f, y1 + 1.f}), 1);
  EXPECT_EQ(pickedPort(shapes, {-3.f, y2 + 6.f}), 2);  // within reach of 1 and 3 too
  EXPECT_EQ(pickedPort(shapes, {-3.f, y3 - 1.f}), 3);
  EXPECT_EQ(pickedPort(shapes, {-3.f, y2 - 6.f}), 2);
}

TEST(PickPin, NearestAcrossDifferentInstances) {
  // Two boxes stacked with a small gap; the pin nearest the cursor wins
  // regardless of which instance comes first.
  std::vector<InstanceShape> shapes = {box(1, {{1, -0.5f, 0.5f}}),             // anchor (0, 70)
                                       box(2, {{2, -0.5f, -0.5f}}, 0.f, 80.f)};  // anchor (0, 80)
  EXPECT_EQ(pickedPort(shapes, {-2.f, 72.f}), 1);
  EXPECT_EQ(pickedPort(shapes, {-2.f, 78.f}), 2);
}

TEST(PickPin, RadiusFollowsZoomOnScreenButIsCappedInWorld) {
  EXPECT_FLOAT_EQ(pinHitRadius(1.f), kPinHitRadiusPx);
  EXPECT_FLOAT_EQ(pinHitRadius(3.f), kPinHitRadiusPx / 3.f);  // zoomed in: same 18px on screen
  EXPECT_FLOAT_EQ(pinHitRadius(0.2f), kPinHitMaxWorld);       // zoomed out: capped

  std::vector<InstanceShape> shapes = {box(1, {{7, -0.5f, 0.f}})};
  // 15 world units below the anchor: in reach at 1x, not at 3x zoom.
  EXPECT_EQ(pickedPort(shapes, {0.f, 50.f}, 1.f), 7);
  EXPECT_EQ(pickedPort(shapes, {0.f, 50.f}, 3.f), -1);
}

TEST(PickPin, InputPortFlagIsGrabbedOnItsBodyLeftOfItsTip) {
  std::vector<InstanceShape> shapes = {flag(1, 9, 100.f, 100.f)};
  const float len = flagLength(1.f);
  EXPECT_FLOAT_EQ(len, 3.f * SchematicLayout::kPortFlagHalfH);
  EXPECT_EQ(pickedPort(shapes, {100.f, 100.f}), 9);                    // its tip
  EXPECT_EQ(pickedPort(shapes, {100.f - len, 100.f + 6.f}), 9);        // its base corner
  EXPECT_EQ(pickedPort(shapes, {100.f - len - kPinHitRadiusPx - 1.f, 100.f}), -1);
}

TEST(PickPin, OutputPortFlagIsGrabbedOnItsBodyRightOfItsBase) {
  std::vector<InstanceShape> shapes = {flag(1, 9, 100.f, 100.f, /*isInput=*/false)};
  const float len = flagLength(1.f);
  EXPECT_EQ(pickedPort(shapes, {100.f + len, 104.f}), 9);
  EXPECT_EQ(pickedPort(shapes, {100.f + len + kPinHitRadiusPx + 1.f, 100.f}), -1);
}

// Zoomed in on a sheet edge, the wires run in the channel right of the
// input flags: hovering them must not grab a flag (it used to, over a fixed
// 30 world units -- over a hundred pixels there -- right of the tip).
TEST(PickPin, ZoomedInTheWiresNextToAnInputFlagDontGrabIt) {
  const float scale = 4.5f;
  std::vector<InstanceShape> shapes = {flag(1, 9, 100.f, 100.f)};
  const float r = pinHitRadius(scale);
  EXPECT_EQ(pickedPort(shapes, {100.f + 0.5f * r, 100.f}, scale), 9);   // just past the tip
  EXPECT_EQ(pickedPort(shapes, {100.f + 2.f * r, 100.f}, scale), -1);   // the channel's wires
  EXPECT_EQ(pickedPort(shapes, {100.f + 20.f, 100.f}, scale), -1);
  // The whole body is grabbed, even where it's taller than the pin radius.
  EXPECT_EQ(pickedPort(shapes, {100.f - flagLength(scale), 100.f + 7.f}, scale), 9);
}

TEST(PickPin, ZoomedOutAFlagIsGrabbedAtItsFlooredSize) {
  const float scale = 0.1f;  // 8 world = 0.8px: drawn at the 3px floor
  EXPECT_FLOAT_EQ(flagHalfHeight(scale), SchematicLayout::kPortFlagMinHalfHPx / scale);
  std::vector<InstanceShape> shapes = {flag(1, 9, 100.f, 100.f)};
  EXPECT_EQ(pickedPort(shapes, {100.f - flagLength(scale) + 1.f, 100.f}, scale), 9);
}

TEST(PickPin, HierarchyFramesAreSkipped) {
  auto frame = box(1, {{7, -0.5f, 0.f}});
  frame.isHierGroup = true;
  EXPECT_EQ(pickedPort({frame}, {0.f, 35.f}), -1);
}

TEST(PickPin, NoShapesNoHit) {
  EXPECT_FALSE(pickPin({}, {0.f, 0.f}, 1.f).has_value());
}

// ---------------------------------------------------------------------------
// pinRequestKey / PendingRequests
// ---------------------------------------------------------------------------

TEST(PinRequestKey, DistinguishesPathTermAndBit) {
  auto k = pinRequestKey({1, 2}, 3, std::nullopt);
  EXPECT_EQ(k, pinRequestKey({1, 2}, 3, std::nullopt));
  EXPECT_NE(k, pinRequestKey({1, 2}, 3, 0));
  EXPECT_NE(k, pinRequestKey({1}, 3, std::nullopt));
  EXPECT_NE(k, pinRequestKey({1, 2}, 4, std::nullopt));
  EXPECT_NE(pinRequestKey({12}, 3, std::nullopt), pinRequestKey({1, 2}, 3, std::nullopt));
  EXPECT_NE(pinRequestKey({1}, 23, std::nullopt), pinRequestKey({12}, 3, std::nullopt));
}

// Two distinct pins.
const PinRequestKey kA = pinRequestKey({1}, 0, std::nullopt);
const PinRequestKey kB = pinRequestKey({2}, 0, std::nullopt);

TEST(PendingRequests, SecondClickWhileLoadingIsNotResent) {
  PendingRequests pending(5.0);
  EXPECT_TRUE(pending.begin(kA, 10.0));
  EXPECT_TRUE(pending.isPending(kA, 10.1));
  EXPECT_FALSE(pending.begin(kA, 10.2));
  EXPECT_TRUE(pending.begin(kB, 10.2));  // other pins are independent
}

TEST(PendingRequests, ResolvedRequestIsNoLongerPending) {
  PendingRequests pending;
  pending.begin(kA, 0.0);
  pending.resolve(kA);
  EXPECT_FALSE(pending.isPending(kA, 0.1));
  EXPECT_TRUE(pending.begin(kA, 0.2));
}

TEST(PendingRequests, UnansweredRequestExpiresSoThePinCanBeRetried) {
  PendingRequests pending(5.0);
  pending.begin(kA, 0.0);
  EXPECT_TRUE(pending.isPending(kA, 4.9));
  EXPECT_FALSE(pending.isPending(kA, 5.0));
  EXPECT_TRUE(pending.begin(kA, 6.0));
}

TEST(PendingRequests, ClearDropsEverything) {
  PendingRequests pending;
  pending.begin(kA, 0.0);
  pending.begin(kB, 0.0);
  pending.clear();
  EXPECT_FALSE(pending.isPending(kA, 0.0));
  EXPECT_FALSE(pending.isPending(kB, 0.0));
}

// A 1000x600 canvas at scale 2 showing world [0,500] x [0,300], 20px margin
// (10 world units at that scale).
constexpr ImVec2 kCanvas{1000.f, 600.f};
constexpr float  kMargin = 20.f;
const View       kView{ImVec2(0.f, 0.f), 2.f};

TEST(RevealRect, AlreadyVisibleLeavesTheViewAlone) {
  View v = revealRect(kView, ImVec2(100.f, 100.f), ImVec2(200.f, 150.f), kCanvas, kMargin, 0.1f);
  EXPECT_EQ(v.offset.x, 0.f);
  EXPECT_EQ(v.offset.y, 0.f);
  EXPECT_EQ(v.scale, 2.f);
}

TEST(RevealRect, PansTheSmallestAmountToBringASideIn) {
  // Sticks out 50 left of the view (plus the margin): pan left by 60 only.
  View v = revealRect(kView, ImVec2(-50.f, 100.f), ImVec2(100.f, 150.f), kCanvas, kMargin, 0.1f);
  EXPECT_FLOAT_EQ(v.offset.x, -60.f);
  EXPECT_EQ(v.offset.y, 0.f);
  EXPECT_EQ(v.scale, 2.f);
  // Below the bottom edge: pan down.
  v = revealRect(kView, ImVec2(100.f, 250.f), ImVec2(150.f, 350.f), kCanvas, kMargin, 0.1f);
  EXPECT_FLOAT_EQ(v.offset.y, 60.f);
}

TEST(RevealRect, ZoomsOutOnlyWhenTheRectCannotFit) {
  // 960 world wide: fits the 1000-20*2 px canvas at scale 1, not 2.
  View v = revealRect(kView, ImVec2(0.f, 0.f), ImVec2(960.f, 100.f), kCanvas, kMargin, 0.1f);
  EXPECT_FLOAT_EQ(v.scale, 1.f);
  EXPECT_LE(v.offset.x + kMargin / v.scale, 0.f + 1e-3f);
  EXPECT_GE(v.offset.x + (kCanvas.x - kMargin) / v.scale, 960.f - 1e-3f);
}

TEST(RevealRect, NeverZoomsOutPastMinScaleAndThenShowsTheTopLeft) {
  View v = revealRect(kView, ImVec2(0.f, 0.f), ImVec2(1e5f, 100.f), kCanvas, kMargin, 0.5f);
  EXPECT_EQ(v.scale, 0.5f);
  EXPECT_FLOAT_EQ(v.offset.x, -kMargin / 0.5f);
}

// Where a world point is drawn on the canvas.
ImVec2 onScreen(const View& v, ImVec2 world) {
  return ImVec2((world.x - v.offset.x) * v.scale, (world.y - v.offset.y) * v.scale);
}

TEST(KeepPointInView, ARectThatFitsKeepsTheZoomAndThePointPut) {
  // The point (top-right corner of a 100x50 rect) was at (600, 200).
  View v = keepPointInView(kView, ImVec2(300.f, 40.f), ImVec2(600.f, 200.f),
                           ImVec2(200.f, 40.f), ImVec2(300.f, 90.f), kCanvas, kMargin, 0.1f);
  EXPECT_EQ(v.scale, 2.f);
  EXPECT_FLOAT_EQ(onScreen(v, ImVec2(300.f, 40.f)).x, 600.f);
  EXPECT_FLOAT_EQ(onScreen(v, ImVec2(300.f, 40.f)).y, 200.f);
}

TEST(KeepPointInView, ZoomsOutAboutThePointJustEnoughForTheRect) {
  // 400 world units left of the point, 580 px to the margin: scale 1.45.
  View v = keepPointInView(kView, ImVec2(500.f, 0.f), ImVec2(600.f, 100.f),
                           ImVec2(100.f, 0.f), ImVec2(500.f, 100.f), kCanvas, kMargin, 0.1f);
  EXPECT_FLOAT_EQ(v.scale, 580.f / 400.f);
  EXPECT_FLOAT_EQ(onScreen(v, ImVec2(500.f, 0.f)).x, 600.f);
  EXPECT_FLOAT_EQ(onScreen(v, ImVec2(500.f, 0.f)).y, 100.f);
  EXPECT_NEAR(onScreen(v, ImVec2(100.f, 0.f)).x, kMargin, 1e-3f);
}

TEST(KeepPointInView, APointNearAnEdgeShowsTheRectCenteredInstead) {
  // The point 30 px from the left edge, the rect 400 wide to its left:
  // keeping it there would draw the rect at a fraction of its size.
  View v = keepPointInView(kView, ImVec2(500.f, 0.f), ImVec2(30.f, 100.f),
                           ImVec2(100.f, 0.f), ImVec2(500.f, 100.f), kCanvas, kMargin, 0.1f);
  EXPECT_FLOAT_EQ(v.scale, 2.f);  // 400x100 fits at the current zoom
  const ImVec2 lo = onScreen(v, ImVec2(100.f, 0.f)), hi = onScreen(v, ImVec2(500.f, 100.f));
  EXPECT_NEAR(0.5f * (lo.x + hi.x), kCanvas.x * 0.5f, 1e-3f);
  EXPECT_NEAR(0.5f * (lo.y + hi.y), kCanvas.y * 0.5f, 1e-3f);
}

TEST(KeepPointInView, NeverZoomsIn) {
  View zoomedOut{ImVec2(0.f, 0.f), 0.5f};
  View v = keepPointInView(zoomedOut, ImVec2(50.f, 0.f), ImVec2(500.f, 300.f),
                           ImVec2(0.f, 0.f), ImVec2(50.f, 20.f), kCanvas, kMargin, 0.1f);
  EXPECT_EQ(v.scale, 0.5f);
}

// ---------------------------------------------------------------------------
// Shape identity across layouts
// ---------------------------------------------------------------------------

namespace {
InstanceShape shapeAt(InstancePath path, float x, float y, float w = 100.f, float h = 50.f) {
  InstanceShape s;
  s.path = std::move(path);
  s.x = x; s.y = y; s.w = w; s.h = h;
  return s;
}
InstanceShape flag(const std::string& name, float x, float y) {
  InstanceShape s = shapeAt({}, x, y, 0.f, 0.f);
  s.modelName = "port";
  Port p;
  p.name = name;
  s.ports.push_back(p);
  return s;
}
} // namespace

TEST(ShapeKey, ShapesAreKeyedByPathFlagNameAndFrame) {
  const InstancePath u{{3, "u"}};
  InstanceShape box = shapeAt(u, 0.f, 0.f);
  InstanceShape frame = box;
  frame.isHierGroup = true;
  EXPECT_NE(shapeKey(box), shapeKey(frame));
  // Port flags all have the top's path: their name tells them apart.
  EXPECT_NE(shapeKey(flag("a", 0.f, 0.f)), shapeKey(flag("b", 0.f, 0.f)));
  EXPECT_EQ(shapeKey(flag("a", 0.f, 0.f)), shapeKey(flag("a", 50.f, 9.f)));
  // An instance is its ids, not its name.
  EXPECT_EQ(shapeKey(shapeAt({{3, "renamed"}}, 0.f, 0.f)), shapeKey(box));
}

// ---------------------------------------------------------------------------
// pickWire
// ---------------------------------------------------------------------------

namespace {
using SchematicLayout::RouteSegment;

int pickedWire(const std::vector<std::vector<RouteSegment>>& trees, ImVec2 world,
               float scale = 1.f) {
  std::vector<const std::vector<RouteSegment>*> wires;
  for (const auto& t : trees) wires.push_back(&t);
  auto hit = pickWire(wires, world, scale);
  return hit ? int(*hit) : -1;
}
} // namespace

TEST(PickWire, HitsAnySegmentOfATree) {
  // An L: (0,0) -> (100,0) -> (100,50).
  std::vector<std::vector<RouteSegment>> trees = {
      {{{0.f, 0.f}, {100.f, 0.f}}, {{100.f, 0.f}, {100.f, 50.f}}}};
  EXPECT_EQ(pickedWire(trees, {50.f, 3.f}), 0);
  EXPECT_EQ(pickedWire(trees, {103.f, 40.f}), 0);
  EXPECT_EQ(pickedWire(trees, {50.f, kWireHitRadiusPx + 1.f}), -1);
  EXPECT_EQ(pickedWire(trees, {50.f, 40.f}), -1);  // inside the bend
}

TEST(PickWire, NearestTreeWins) {
  // Two parallel trunks 6 apart: both in reach of a point between them.
  std::vector<std::vector<RouteSegment>> trees = {
      {{{0.f, 0.f}, {0.f, 100.f}}},
      {{{6.f, 0.f}, {6.f, 100.f}}}};
  EXPECT_EQ(pickedWire(trees, {2.f, 50.f}), 0);
  EXPECT_EQ(pickedWire(trees, {4.f, 50.f}), 1);
}

TEST(PickWire, ReachIsCappedInWorldUnitsWhenZoomedOut) {
  std::vector<std::vector<RouteSegment>> trees = {{{{0.f, 0.f}, {100.f, 0.f}}}};
  EXPECT_FLOAT_EQ(wireHitRadius(0.1f), kWireHitMaxWorld);
  EXPECT_EQ(pickedWire(trees, {50.f, kWireHitMaxWorld - 1.f}, 0.1f), 0);
  EXPECT_EQ(pickedWire(trees, {50.f, kWireHitMaxWorld + 1.f}, 0.1f), -1);
}
