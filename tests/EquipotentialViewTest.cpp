// Headless ImGui tests of the schematic's pin interactions: a real ImGui
// context (no render backend), simulated mouse input, and the real
// EquipotentialView::renderSchematic() -- asserting on the requests it sends
// through a FakeNetlistProvider and on the geometry it builds.
#include "EquipotentialView.h"
#include "ExpressionGroups.h"
#include "AppLogic.h"
#include "DiagnosisStore.h"
#include "GUIData.h"
#include "NetlistTree.h"
#include "ReviewStore.h"
#include "ReviewView.h"
#include "SchematicView.h"
#include "SchematicInteraction.h"
#include "SchematicLayout.h"
#include "SelectionStore.h"
#include "ShowNetStore.h"
#include "SignalValueStore.h"
#include "TraceStore.h"
#include "ViewOptions.h"

#include <imgui.h>
#include <imgui_internal.h>  // the context menu's popup window
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <map>
#include <regex>
#include <set>
#include <cstdio>
#include <nlohmann/json.hpp>
#include <gtest/gtest.h>

#include "FakeNetlistProvider.h"

namespace {

InstTermOccurrence occ(const std::string& inst, unsigned instId, const std::string& term,
                       unsigned termId, Direction dir, size_t bitTermCount,
                       std::optional<int> bit = std::nullopt) {
  InstTermOccurrence o;
  o.path           = {{instId, inst}};
  o.pathIds        = {instId};
  o.pathModels     = {""};
  o.term           = BitTerm{term, termId, dir, bit};
  o.bit_term_count = bitTermCount;
  return o;
}

class SchematicClicks : public ::testing::Test {
 protected:
  void SetUp() override {
    // Every frame of every test checks that reused nets are what joining
    // them again gives.
    EquipotentialView::openedViewCacheForTesting().setChecking(true);
    staleReuses = EquipotentialView::openedViewCacheForTesting().staleReuses();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1200.f, 800.f);
    io.DeltaTime   = 1.f / 60.f;
    io.IniFilename = nullptr;
    unsigned char* px; int w, h;
    io.Fonts->GetTexDataAsRGBA32(&px, &w, &h);
    EquipotentialView::setProvider(&provider);
    EquipotentialView::resetLayout();
    SelectionStore::clear();
  }

  void TearDown() override {
    EXPECT_EQ(EquipotentialView::openedViewCacheForTesting().staleReuses(), staleReuses);
    EquipotentialView::setProvider(nullptr);
    EquipotentialView::resetLayout();
    SelectionStore::clear();
    ReviewStore::clear();
    for (auto* eq : eqs) delete eq;
    ImGui::DestroyContext();
  }
  unsigned staleReuses = 0;

  void add(Equipotential eq) { eqs.push_back(new Equipotential(std::move(eq))); }

  void frame(int n = 1) {
    for (int i = 0; i < n; ++i) {
      // What a renderer backend does: text at a size not drawn before adds
      // glyphs to the atlas, which must be rebuilt before the next frame.
      unsigned char* px; int w, h;
      ImGui::GetIO().Fonts->GetTexDataAsRGBA32(&px, &w, &h);
      ImGui::NewFrame();
      ImGui::SetNextWindowPos(ImVec2(0.f, 0.f));
      ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
      ImGui::Begin("Schematic", nullptr,
                   ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
      EquipotentialView::renderSchematic(eqs);
      ImGui::End();
      ImGui::Render();
    }
  }

  const SchematicView& sv() const { return EquipotentialView::schematicForTesting(); }

  const InstanceShape* shape(const InstancePath& path) const {
    for (const auto& s : sv().instances)
      if (!s.isHierGroup && s.path == path) return &s;
    return nullptr;
  }

  const Port* pin(const InstancePath& inst, const std::string& name) const {
    const InstanceShape* s = shape(inst);
    if (!s) return nullptr;
    for (const auto& p : s->ports)
      if (p.name == name) return &p;
    return nullptr;
  }

  ImVec2 toScreen(ImVec2 world) const {
    return sv().worldToScreen(world, EquipotentialView::canvasOriginForTesting(), ImVec2());
  }

  // Middle of the pin's tick, where a user would aim.
  ImVec2 pinScreen(const InstancePath& inst, const std::string& name) const {
    const InstanceShape* s = shape(inst);
    const Port* p = pin(inst, name);
    EXPECT_NE(p, nullptr) << displayPath(inst) << "/" << name;
    if (!p) return ImVec2();
    ImVec2 a = portAnchor(*s, *p);
    return toScreen(ImVec2(a.x + (p->lx < 0.f ? -4.f : 4.f), a.y));
  }

  ImVec2 boxCenterScreen(const InstancePath& inst) const {
    const InstanceShape* s = shape(inst);
    EXPECT_NE(s, nullptr) << displayPath(inst);
    return s ? toScreen(ImVec2(s->x + s->w * 0.5f, s->y + s->h * 0.5f)) : ImVec2();
  }

  void moveTo(ImVec2 p) {
    ImGui::GetIO().AddMousePosEvent(p.x, p.y);
    frame();
  }
  void click() {
    ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, true);
    frame();
    ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
    frame();
  }
  void doubleClick() { click(); click(); }

  std::vector<nlohmann::json> sent(const std::string& request) const {
    std::vector<nlohmann::json> out;
    for (const auto& s : provider.sent) {
      auto j = nlohmann::json::parse(s);
      if (j.value("request", "") == request) out.push_back(j);
    }
    return out;
  }

  // u1.Q -> u2.A, where u2's model has 3 bit terms (A, B, Y): u2 is drawn
  // with a partial interface, and after expansion B and Y are open pins.
  void showFirstNet() {
    Equipotential e{true, {}, {}};
    e.occurrences.push_back(occ("u1", 1, "Q", 10, Direction::Output, 1));
    e.occurrences.push_back(occ("u2", 2, "A", 20, Direction::Input, 3));
    add(e);
    frame(3);
  }
  void expandU2() {
    EquipotentialView::applyInstanceExpansion(InstancePath{{2, "u2"}}, {
        {"A", Direction::Input, 20, std::nullopt},
        {"B", Direction::Input, 21, std::nullopt},
        {"Y", Direction::Output, 22, std::nullopt},
    });
    frame(2);
  }

  FakeNetlistProvider         provider;
  std::vector<Equipotential*> eqs;
};

} // namespace

TEST_F(SchematicClicks, DoubleClickOnPartialBoxRequestsItsFullInterface) {
  showFirstNet();
  ASSERT_NE(shape({{2, "u2"}}), nullptr);
  EXPECT_TRUE(shape({{2, "u2"}})->partialInterface);

  moveTo(boxCenterScreen({{2, "u2"}}));
  doubleClick();

  auto reqs = sent("expand_instance_terms");
  ASSERT_EQ(reqs.size(), 1u);
  EXPECT_EQ(readPath(reqs[0], "instance_path", "instance_id_path"), (InstancePath{{2, "u2"}}));
}

TEST_F(SchematicClicks, PartialGateSymbolLoadsItsFullInterfaceUnasked) {
  // u2 is an AND reached through one input: with no dashed border or pin
  // names on a gate, it would look like a complete one-input AND.
  Equipotential e{true, {}, {}};
  e.occurrences.push_back(occ("u1", 1, "Q", 10, Direction::Output, 1));
  e.occurrences.push_back(occ("u2", 2, "A", 20, Direction::Input, 3));
  e.occurrences.back().primitiveType = PrimitiveType::And;
  add(e);
  frame(3);

  auto reqs = sent("expand_instance_terms");
  ASSERT_EQ(reqs.size(), 1u);  // once, not every frame
  EXPECT_EQ(readPath(reqs[0], "instance_path", "instance_id_path"), (InstancePath{{2, "u2"}}));

  expandU2();
  EXPECT_FALSE(shape({{2, "u2"}})->partialInterface);
  EXPECT_NE(pin({{2, "u2"}}, "B"), nullptr);
  EXPECT_EQ(sent("expand_instance_terms").size(), 1u);
}

TEST_F(SchematicClicks, DoubleClickOnAPinIsNotABoxDoubleClick) {
  showFirstNet();
  moveTo(pinScreen({{2, "u2"}}, "A"));
  doubleClick();
  EXPECT_TRUE(sent("expand_instance_terms").empty());
  EXPECT_TRUE(sent("load_equipotential").empty());  // A's net is already shown
}

TEST_F(SchematicClicks, ExpandedInterfaceMarksPinsNotInTheViewAsOpen) {
  showFirstNet();
  expandU2();
  ASSERT_NE(pin({{2, "u2"}}, "B"), nullptr);
  EXPECT_FALSE(shape({{2, "u2"}})->partialInterface);
  EXPECT_FALSE(pin({{2, "u2"}}, "A")->open);  // on the net already shown
  EXPECT_TRUE(pin({{2, "u2"}}, "B")->open);
  EXPECT_TRUE(pin({{2, "u2"}}, "Y")->open);
}

TEST_F(SchematicClicks, HoveringAPinHighlightsIt) {
  showFirstNet();
  expandU2();
  moveTo(pinScreen({{2, "u2"}}, "B"));
  EXPECT_EQ(sv().hoveredPortId, pin({{2, "u2"}}, "B")->id);

  moveTo(boxCenterScreen({{2, "u2"}}));
  EXPECT_EQ(sv().hoveredPortId, -1);
}

TEST_F(SchematicClicks, SingleClickOnOpenPinLoadsItsNetOnce) {
  showFirstNet();
  expandU2();
  moveTo(pinScreen({{2, "u2"}}, "B"));
  click();

  auto reqs = sent("load_equipotential");
  ASSERT_EQ(reqs.size(), 1u);
  EXPECT_EQ(reqs[0]["path"], nlohmann::json::array({2}));
  EXPECT_EQ(reqs[0]["term_id"], 21);
  EXPECT_TRUE(pin({{2, "u2"}}, "B")->pending);

  // Impatient second click (or the second half of a double-click) while
  // the net is loading: nothing more is sent.
  click();
  doubleClick();
  EXPECT_EQ(sent("load_equipotential").size(), 1u);
}

TEST_F(SchematicClicks, ClickOnAPinWhoseNetIsShownSendsNothing) {
  showFirstNet();
  expandU2();
  moveTo(pinScreen({{2, "u2"}}, "A"));
  click();
  EXPECT_TRUE(provider.sent.empty());
}

namespace {
// The reply to a click on u2.B: u9 (inside module "core", so hierarchy
// frames re-lay out the whole drawing) drives it.
Equipotential u9DrivesU2B() {
  Equipotential e{true, {}, {}};
  InstTermOccurrence drv;
  drv.path = {{5, "core"}, {9, "u9"}}; drv.pathIds = {5, 9}; drv.pathModels = {"Core", ""};
  drv.term = BitTerm{"Z", 90, Direction::Output, std::nullopt};
  drv.bit_term_count = 1;
  e.occurrences.push_back(drv);
  e.occurrences.push_back(occ("u2", 2, "B", 21, Direction::Input, 3));
  return e;
}
} // namespace

TEST_F(SchematicClicks, ArrivingNetClosesThePinAndKeepsItUnderTheCursor) {
  showFirstNet();
  expandU2();
  // Zoomed out (about u2) far enough that what the net adds is on screen
  // anyway.
  moveTo(boxCenterScreen({{2, "u2"}}));
  for (int i = 0; i < 14; ++i) {
    ImGui::GetIO().AddMouseWheelEvent(0.f, -1.f);
    frame();
  }
  moveTo(pinScreen({{2, "u2"}}, "B"));
  click();
  const ImVec2 before = pinScreen({{2, "u2"}}, "B");
  const float scaleBefore = sv().transform.scale;

  add(u9DrivesU2B());
  frame(2);

  ASSERT_NE(shape({{5, "core"}, {9, "u9"}}), nullptr);
  EXPECT_FALSE(pin({{2, "u2"}}, "B")->open);
  EXPECT_FALSE(pin({{2, "u2"}}, "B")->pending);
  const ImVec2 after = pinScreen({{2, "u2"}}, "B");
  EXPECT_NEAR(after.x, before.x, 0.5f);
  EXPECT_NEAR(after.y, before.y, 0.5f);
  EXPECT_EQ(sv().transform.scale, scaleBefore);  // no re-fit zoom either
}

// The issue this guards: at the fitted zoom of two boxes, u9 lands off the
// canvas, and the view used to pan (and zoom out) to show it -- moving the
// clicked pin away from the cursor. The pin stays put; u9 is panned to by
// hand.
TEST_F(SchematicClicks, WhatAPinClickAddsOffScreenDoesNotMoveTheView) {
  showFirstNet();
  expandU2();
  moveTo(pinScreen({{2, "u2"}}, "B"));
  click();
  const ImVec2 before = pinScreen({{2, "u2"}}, "B");
  const float scaleBefore = sv().transform.scale;

  add(u9DrivesU2B());
  for (int i = 0; i < 30; ++i) {  // the frame it arrives and after
    frame();
    const ImVec2 now = pinScreen({{2, "u2"}}, "B");
    EXPECT_NEAR(now.x, before.x, 0.5f) << "frame " << i;
    EXPECT_NEAR(now.y, before.y, 0.5f) << "frame " << i;
    EXPECT_EQ(sv().transform.scale, scaleBefore) << "frame " << i;
  }
  ASSERT_NE(shape({{5, "core"}, {9, "u9"}}), nullptr);
}

// Adding a net re-lays out everything, drawn at once: no in-between frames
// (the issue's blink was every wire fading out and back in). The clicked
// pin stays under the cursor from the very frame the net arrives.
TEST_F(SchematicClicks, AClickedNetIsDrawnAtOnce) {
  showFirstNet();
  expandU2();
  moveTo(pinScreen({{2, "u2"}}, "B"));
  click();
  frame();
  const ImVec2 before = pinScreen({{2, "u2"}}, "B");

  add(u9DrivesU2B());
  frame();  // the net arrives
  ASSERT_NE(shape({{5, "core"}, {9, "u9"}}), nullptr);
  const ImVec2 now = pinScreen({{2, "u2"}}, "B");
  EXPECT_NEAR(now.x, before.x, 0.5f);
  EXPECT_NEAR(now.y, before.y, 0.5f);
  // The next frames draw the same thing: nothing is still on its way.
  const auto shapes = sv().instances;
  frame(3);
  ASSERT_EQ(sv().instances.size(), shapes.size());
  for (size_t i = 0; i < shapes.size(); ++i) {
    EXPECT_EQ(sv().instances[i].x, shapes[i].x);
    EXPECT_EQ(sv().instances[i].y, shapes[i].y);
  }
}

namespace {
// u1.Q -> u2.A and u3.Q -> u4.A, side by side: u1 and u3 in the first
// column, u2 and u4 in the second. u2's output Y is open.
void showTwoPairs(std::vector<Equipotential*>& eqs) {
  Equipotential a{true, {}, {}};
  a.occurrences.push_back(occ("u1", 1, "Q", 10, Direction::Output, 1));
  a.occurrences.push_back(occ("u2", 2, "A", 20, Direction::Input, 2));
  eqs.push_back(new Equipotential(a));
  Equipotential b{true, {}, {}};
  b.occurrences.push_back(occ("u3", 3, "Q", 30, Direction::Output, 2));
  b.occurrences.push_back(occ("u4", 4, "A", 40, Direction::Input, 1));
  eqs.push_back(new Equipotential(b));
}
// u2.Y -> u3.B: against the columns (from the second back to the first).
Equipotential u2DrivesU3B() {
  Equipotential e{true, {}, {}};
  e.occurrences.push_back(occ("u2", 2, "Y", 22, Direction::Output, 2));
  e.occurrences.push_back(occ("u3", 3, "B", 31, Direction::Input, 2));
  return e;
}
} // namespace

// The issue's video: clicking a pin whose net reaches a box already shown,
// in an earlier column, moved that box (and what it drives) to the right of
// the clicked one. Now the boxes keep their columns and order, and the net
// is drawn as a feedback wire.
TEST_F(SchematicClicks, AClickedNetAgainstTheColumnsMovesNoBox) {
  showTwoPairs(eqs);
  frame(3);
  EquipotentialView::applyInstanceExpansion(InstancePath{{2, "u2"}}, {
      {"A", Direction::Input, 20, std::nullopt},
      {"Y", Direction::Output, 22, std::nullopt},
  });
  frame(2);
  const InstancePath u1{{1, "u1"}}, u2{{2, "u2"}}, u3{{3, "u3"}}, u4{{4, "u4"}};
  ASSERT_EQ(shape(u1)->x, shape(u3)->x);
  ASSERT_EQ(shape(u2)->x, shape(u4)->x);
  ASSERT_LT(shape(u1)->x, shape(u2)->x);
  ASSERT_TRUE(pin(u2, "Y")->open);
  const bool u1Above = shape(u1)->y < shape(u3)->y;

  moveTo(pinScreen(u2, "Y"));
  click();
  const ImVec2 pinBefore = pinScreen(u2, "Y");
  add(u2DrivesU3B());
  frame(30);

  EXPECT_FALSE(pin(u2, "Y")->open);
  EXPECT_EQ(shape(u3)->x, shape(u1)->x);  // still in the first column
  EXPECT_EQ(shape(u4)->x, shape(u2)->x);
  EXPECT_LT(shape(u3)->x, shape(u2)->x);
  EXPECT_EQ(shape(u1)->y < shape(u3)->y, u1Above);
  const ImVec2 pinAfter = pinScreen(u2, "Y");
  EXPECT_NEAR(pinAfter.x, pinBefore.x, 0.5f);
  EXPECT_NEAR(pinAfter.y, pinBefore.y, 0.5f);
}

// The same net arriving without a click (a tree action, a host push, a
// headless export) gets a fresh layout: u3 goes right of u2.
TEST_F(SchematicClicks, ANetNotFromAClickIsLaidOutFresh) {
  showTwoPairs(eqs);
  frame(3);
  add(u2DrivesU3B());
  frame(3);
  EXPECT_GT(shape({{3, "u3"}})->x, shape({{2, "u2"}})->x);
}

TEST_F(SchematicClicks, ExpandingAMixedBusDrawsSymbolsOnlyOnItsTiedBits) {
  const InstancePath bus{{2, "u2"}};
  Equipotential e;
  e.found = true;
  e.occurrences.push_back(occ("u1", 1, "Q", 10, Direction::Output, 1));
  e.occurrences.push_back(occ("u2", 2, "D", 20, Direction::Input, 3, 0));
  add(e);
  for (const auto& [bit, value] : {std::pair{1, 'z'}, std::pair{2, 'x'}}) {
    Equipotential tie;
    tie.found = true;
    auto sink = occ("u2", 2, "D", 20, Direction::Input, 3, bit);
    sink.term.inlineConstant = value;
    tie.occurrences.push_back(sink);
    ConstantSource source;
    source.value = value;
    source.netId = unsigned(bit);
    tie.constantSources.push_back(source);
    add(tie);
  }
  frame(3);
  const Port* merged = pin(bus, "D[2:0]");
  ASSERT_NE(merged, nullptr);
  EXPECT_EQ(merged->inlineConstantLabel, "[2:1]=xz");  // D[0] is wired
  EXPECT_FALSE(merged->inlineConstantAll);  // its tag stays above the wire
  ASSERT_EQ(sv().nets.size(), 1u);

  moveTo(pinScreen(bus, "D[2:0]"));
  doubleClick();
  frame();
  ASSERT_TRUE(pin(bus, "D[0]") && pin(bus, "D[1]") && pin(bus, "D[2]"));
  EXPECT_EQ(pin(bus, "D[0]")->inlineConstant, 0);
  EXPECT_EQ(pin(bus, "D[1]")->inlineConstant, 'z');
  EXPECT_EQ(pin(bus, "D[2]")->inlineConstant, 'x');
  ASSERT_EQ(sv().nets.size(), 1u);
  EXPECT_EQ(sv().nets.front().dstPortId, pin(bus, "D[0]")->id);
}

// A bus with every bit tied has nothing routed to it: its tag sits level
// with the pin and touches its tick's end, rather than floating above.
TEST_F(SchematicClicks, AFullyTiedBusTagTouchesItsPin) {
  const InstancePath u2{{2, "u2"}};
  Equipotential e;
  e.found = true;
  e.occurrences.push_back(occ("u1", 1, "Q", 10, Direction::Output, 1));
  e.occurrences.push_back(occ("u2", 2, "S", 21, Direction::Input, 1));
  add(e);
  for (const auto& [bit, value] : {std::pair{0, '0'}, std::pair{1, '1'}}) {
    Equipotential tie;
    tie.found = true;
    auto sink = occ("u2", 2, "A", 20, Direction::Input, 2, bit);
    sink.term.inlineConstant = value;
    tie.occurrences.push_back(sink);
    ConstantSource source;
    source.value = value;
    source.netId = unsigned(bit);
    tie.constantSources.push_back(source);
    add(tie);
  }
  frame(3);
  const Port* a = pin(u2, "A[1:0]");
  ASSERT_NE(a, nullptr);
  EXPECT_EQ(a->inlineConstantLabel, "10");
  EXPECT_TRUE(a->inlineConstantAll);
  const auto tag = inlineConstantRect(*shape(u2), *a);
  ASSERT_TRUE(tag.has_value());
  const ImVec2 at = portAnchor(*shape(u2), *a);
  EXPECT_FLOAT_EQ(tag->x1, at.x - SchematicLayout::kPinTick);
  EXPECT_FLOAT_EQ((tag->y0 + tag->y1) * 0.5f, at.y);
}

// A wide bus tied whole reads its value as one sized hex literal (msb
// first, digits grouped by four), not a count of its tied bits; a digit
// mixing x or z with 0/1 can't be written in hex, so that bus reads its count.
TEST_F(SchematicClicks, AWideTiedBusReadsItsHexValue) {
  const auto tieBus = [&](unsigned id, const char* inst, const std::string& value) {
    const InstancePath path{{id, inst}};
    Equipotential e;
    e.found = true;
    e.occurrences.push_back(occ("u1", 1, "Q", 10, Direction::Output, 1));
    e.occurrences.push_back(occ(inst, id, "S", 21, Direction::Input, 1));
    add(e);
    const int width = int(value.size());
    for (int bit = 0; bit < width; ++bit) {
      const char v = value[size_t(width - 1 - bit)];  // msb first
      Equipotential tie;
      tie.found = true;
      auto sink = occ(inst, id, "A", 20, Direction::Input, width, bit);
      sink.term.inlineConstant = v;
      tie.occurrences.push_back(sink);
      ConstantSource source;
      source.value = v;
      source.netId = unsigned(100 + bit);
      tie.constantSources.push_back(source);
      add(tie);
    }
    return path;
  };
  const auto u2 = tieBus(2, "u2", "000011111111");
  const auto u3 = tieBus(3, "u3", "xxxx0000000011111111");
  const auto u4 = tieBus(4, "u4", "0x0000000000");
  frame(3);
  const Port* a2 = pin(u2, "A[11:0]");
  ASSERT_NE(a2, nullptr);
  EXPECT_EQ(a2->inlineConstantLabel, "12'h0ff");
  EXPECT_TRUE(a2->inlineConstantAll);
  const Port* a3 = pin(u3, "A[19:0]");
  ASSERT_NE(a3, nullptr);
  EXPECT_EQ(a3->inlineConstantLabel, "20'hx_00ff");
  const Port* a4 = pin(u4, "A[11:0]");
  ASSERT_NE(a4, nullptr);
  EXPECT_EQ(a4->inlineConstantLabel, "12 tied");
}

// A bus wire is named by every bit it carries ("q[3:0]"), not by the
// first bit's net it was merged from; bits of different nets are listed.
TEST_F(SchematicClicks, ABusWireIsNamedByAllItsBits) {
  auto bitOn = [](InstTermOccurrence o, const std::string& net, unsigned netId, int bit) {
    o.term.net = net + "[" + std::to_string(bit) + "]";
    o.term.netId = netId;
    o.term.netBit = bit;
    return o;
  };
  for (int b = 0; b < 4; ++b) {
    Equipotential e{true, {}, {}};
    e.occurrences.push_back(bitOn(occ("u1", 1, "Q", 10, Direction::Output, 4, b), "q", 5, b));
    e.occurrences.push_back(bitOn(occ("u2", 2, "D", 20, Direction::Input, 4, b), "q", 5, b));
    add(e);
  }
  // Two scalar nets into one bus pin.
  for (int b = 0; b < 2; ++b) {
    Equipotential e{true, {}, {}};
    auto drv = occ(b ? "u4" : "u3", 3u + unsigned(b), "Y", 30, Direction::Output, 1);
    drv.term.net = b ? "b" : "a";
    drv.term.netId = 7u + unsigned(b);
    auto rcv = occ("u5", 5, "A", 40, Direction::Input, 2, b);
    rcv.term.net = drv.term.net;
    rcv.term.netId = drv.term.netId;
    e.occurrences.push_back(drv);
    e.occurrences.push_back(rcv);
    add(e);
  }
  frame(3);
  std::set<std::string> names;
  for (const auto& r : sv().routes) names.insert(r.netName);
  EXPECT_TRUE(names.count("q[3:0]")) << "routes: " << names.size();
  EXPECT_FALSE(names.count("q[0]"));
  EXPECT_FALSE(names.count("q[3]"));
  EXPECT_TRUE(names.count("a") && names.count("b"));  // one tree each
}

// Issue #74: a bus stays one pin (and one wire) until double-clicked, and a
// double-click on one of its bits merges it back.
TEST_F(SchematicClicks, DoubleClickTogglesABusBetweenOnePinAndItsBits) {
  for (int b = 0; b < 2; ++b) {
    Equipotential e{true, {}, {}};
    e.occurrences.push_back(occ("u1", 1, "Q", 10, Direction::Output, 2, b));
    e.occurrences.push_back(occ("u2", 2, "D", 20, Direction::Input, 2, b));
    add(e);
  }
  frame(3);
  ASSERT_NE(pin({{2, "u2"}}, "D[1:0]"), nullptr);
  EXPECT_TRUE(pin({{2, "u2"}}, "D[1:0]")->isBus);
  ASSERT_EQ(sv().nets.size(), 1u);  // the two bits, one bus wire
  EXPECT_TRUE(sv().nets[0].isBus);

  // A click: every bit is loaded already, so nothing to do; still merged.
  moveTo(pinScreen({{2, "u2"}}, "D[1:0]"));
  click();
  frame();
  EXPECT_NE(pin({{2, "u2"}}, "D[1:0]"), nullptr);
  EXPECT_TRUE(provider.sent.empty());

  frame(30);  // long after the click above
  moveTo(pinScreen({{2, "u2"}}, "D[1:0]"));
  doubleClick();
  frame();
  EXPECT_EQ(pin({{2, "u2"}}, "D[1:0]"), nullptr);
  EXPECT_NE(pin({{2, "u2"}}, "D[0]"), nullptr);
  EXPECT_NE(pin({{2, "u2"}}, "D[1]"), nullptr);
  EXPECT_TRUE(provider.sent.empty());  // all bits were already loaded

  // The bits are bracketed together.
  EXPECT_GE(pin({{2, "u2"}}, "D[0]")->busBracket, 0);
  EXPECT_EQ(pin({{2, "u2"}}, "D[0]")->busBracket, pin({{2, "u2"}}, "D[1]")->busBracket);

  frame(30);
  moveTo(pinScreen({{2, "u2"}}, "D[1]"));
  doubleClick();
  frame();
  EXPECT_NE(pin({{2, "u2"}}, "D[1:0]"), nullptr);
  EXPECT_EQ(pin({{2, "u2"}}, "D[1]"), nullptr);
}

// A click on a box's bus pin loads every open bit's net, and the pin stays
// merged: two buses joined bit for bit are then one bus wire.
TEST_F(SchematicClicks, ClickOnABusPinLoadsEveryOpenBit) {
  showFirstNet();
  EquipotentialView::applyInstanceExpansion(InstancePath{{2, "u2"}},
      EquipotentialView::portsFromJson(nlohmann::json::parse(R"([
        {"name": "A", "child_id": 20, "direction": 0},
        {"name": "d[0]", "child_id": 30, "direction": 0, "bit": 0},
        {"name": "d[1]", "child_id": 30, "direction": 0, "bit": 1},
        {"name": "d[2]", "child_id": 30, "direction": 0, "bit": 2, "unconnected": true},
        {"name": "Y", "child_id": 22, "direction": 1}])")));
  frame(2);
  const InstancePath u2{{2, "u2"}};
  ASSERT_NE(pin(u2, "d[2:0]"), nullptr);
  EXPECT_TRUE(pin(u2, "d[2:0]")->open);

  moveTo(pinScreen(u2, "d[2:0]"));
  click();
  frame();
  auto reqs = sent("load_equipotential");
  ASSERT_EQ(reqs.size(), 2u);  // not the unconnected bit 2
  for (int b = 0; b < 2; ++b) {
    EXPECT_EQ(reqs[size_t(b)]["path"], nlohmann::json::array({2}));
    EXPECT_EQ(reqs[size_t(b)]["term_id"], 30);
    EXPECT_EQ(reqs[size_t(b)]["bit"], b);
  }
  EXPECT_TRUE(pin(u2, "d[2:0]")->pending);
  frame(30);  // not a double-click
  click();    // in flight: not sent again
  EXPECT_EQ(sent("load_equipotential").size(), 2u);

  for (int b = 0; b < 2; ++b) {
    Equipotential e{true, {}, {}};
    e.occurrences.push_back(occ("u3", 3, "Q", 40, Direction::Output, 2, b));
    e.occurrences.push_back(occ("u2", 2, "d", 30, Direction::Input, 5, b));
    add(e);
  }
  frame(3);
  ASSERT_NE(pin(u2, "d[2:0]"), nullptr);  // still one pin
  EXPECT_FALSE(pin(u2, "d[2:0]")->open);  // nothing left to load
  int busWires = 0;
  for (const auto& n : sv().nets) busWires += n.isBus;
  EXPECT_EQ(busWires, 1);
}

// The same net listed twice (e.g. a trace re-listing a net already shown)
// used to be drawn as a thick "bus" wire.
TEST_F(SchematicClicks, SameNetTwiceIsOneThinWire) {
  showFirstNet();
  Equipotential again{true, {}, {}};
  again.occurrences.push_back(occ("u1", 1, "Q", 10, Direction::Output, 1));
  again.occurrences.push_back(occ("u2", 2, "A", 20, Direction::Input, 3));
  add(again);
  frame(2);

  ASSERT_EQ(sv().nets.size(), 1u);
  EXPECT_FALSE(sv().nets[0].isBus);
}

// Only the first press of a double-click acts: double-clicking the hierarchy
// glyph used to toggle it open and straight back closed.
TEST_F(SchematicClicks, DoubleClickOnHierarchyGlyphOpensItOnce) {
  Equipotential e{true, {}, {}};
  e.occurrences.push_back(occ("u1", 1, "Q", 10, Direction::Output, 1));
  auto sub = occ("u2", 2, "A", 20, Direction::Input, 1);
  sub.has_instances = true;
  e.occurrences.push_back(sub);
  add(e);
  frame(3);
  ASSERT_NE(shape({{2, "u2"}}), nullptr);
  ASSERT_TRUE(canShowHierToggle(*shape({{2, "u2"}})));

  float x0, y0, x1, y1;
  hierToggleGlyphRect(*shape({{2, "u2"}}), x0, y0, x1, y1);
  moveTo(toScreen(ImVec2((x0 + x1) * 0.5f, (y0 + y1) * 0.5f)));
  doubleClick();

  const auto reqs = sent("load_instance_view");
  ASSERT_EQ(reqs.size(), 1u);
  EXPECT_EQ(reqs[0]["id_path"], nlohmann::json::array({2}));
  EXPECT_EQ(reqs[0]["path"], nlohmann::json::array({"u2"}));
}

// ---------------------------------------------------------------------------
// Opening a hierarchical instance (its "+"): drawn as its contents
// ---------------------------------------------------------------------------

namespace {

// u2 (model "sub", pins A and Y) holds one buffer g0: A -> g0.I, g0.O -> Y.
// As protocol.py / LocalSNLProvider answer load_instance_view.
nlohmann::json u2View() {
  return nlohmann::json::parse(R"({
    "response": "instance_view_response", "found": true, "path": ["u2"], "id_path": [2],
    "model": "sub", "instance_count": 1, "contents": true,
    "nets": [
      {"terms": [{"name": "A", "child_id": 20, "direction": 0}],
       "occurrences": [{"path": [["u2", 2, "sub"], ["g0", 5, "BUF"]], "name": "I",
                        "child_id": 0, "direction": 0, "primitive_type": "buf", "bit_term_count": 2}]},
      {"terms": [{"name": "Y", "child_id": 21, "direction": 1}],
       "occurrences": [{"path": [["u2", 2, "sub"], ["g0", 5, "BUF"]], "name": "O",
                        "child_id": 1, "direction": 1, "primitive_type": "buf", "bit_term_count": 2}]}]
  })");
}

} // namespace

class OpenInstance : public SchematicClicks {
 protected:
  // u1.Q -> u2.A, u2 hierarchical with pins A and Y.
  void showU2() {
    Equipotential e{true, {}, {}};
    e.occurrences.push_back(occ("u1", 1, "Q", 10, Direction::Output, 1));
    auto sub = occ("u2", 2, "A", 20, Direction::Input, 2);
    sub.has_instances = true;
    sub.pathModels = {"sub"};
    e.occurrences.push_back(sub);
    add(e);
    frame(3);
  }
  void open() {
    EquipotentialView::openInstance({{2, "u2"}});
    EquipotentialView::applyInstanceView(u2View());
    frame(3);
  }
  const InstanceShape* frameOf(const InstancePath& path) const {
    for (const auto& s : sv().instances)
      if (s.isHierGroup && s.path == path) return &s;
    return nullptr;
  }
  const InstanceShape* flagNamed(const std::string& name) const {
    for (const auto& s : sv().instances)
      if (s.modelName == "port" && !s.ports.empty() && s.ports[0].name == name) return &s;
    return nullptr;
  }
};

TEST_F(OpenInstance, ItsNetsAreJoinedAgainOnlyWhenTheyChange) {
  const auto& cache = EquipotentialView::openedViewCacheForTesting();
  showU2();
  const unsigned before = cache.joins();
  open();
  EXPECT_EQ(cache.joins(), before + 1);
  frame(5);
  EXPECT_EQ(cache.joins(), before + 1);  // nothing changed: reused
  // A trace reaching a shown net changes what's drawn, in the same object.
  eqs[0]->traceIds.push_back(3);
  frame(2);
  EXPECT_EQ(cache.joins(), before + 2);
  // The instance closed and opened again: another reply, joined again.
  EquipotentialView::closeInstance({{2, "u2"}});
  frame(2);
  open();
  EXPECT_EQ(cache.joins(), before + 3);
}

// What's opened inside an opened instance is drawn at once, whatever the
// frames before reused: opened, opened again on an edited design with no
// frame in between, and closed.
TEST_F(OpenInstance, AnInstanceOpenedInsideAnotherIsDrawnAsItChanges) {
  const InstancePath g0 = {{2, "u2"}, {5, "g0"}};
  auto within = [&](unsigned id, const char* name) {
    InstancePath p = g0;
    p.push_back({id, name});
    return p;
  };
  // g0's contents: one leaf on its input.
  auto openG0 = [&](unsigned leafId, const char* leaf) {
    EquipotentialView::openInstance(g0);
    EquipotentialView::applyInstanceView(
        {{"response", "instance_view_response"}, {"found", true}, {"path", {"u2", "g0"}}, {"id_path", {2, 5}},
         {"model", "BUF"}, {"instance_count", 1}, {"contents", true},
         {"nets", {{{"terms", {{{"name", "I"}, {"child_id", 0}, {"direction", 0}}}},
                    {"occurrences", {{{"path", {{"u2", 2, "sub"}, {"g0", 5, "BUF"}, {leaf, leafId, "INV"}}},
                                      {"name", "A"}, {"child_id", 0}, {"direction", 0},
                                      {"primitive_type", "inv"}, {"bit_term_count", 2}}}}}}}});
  };
  showU2();
  open();
  ASSERT_NE(shape(g0), nullptr);
  openG0(9, "z");
  frame(3);
  EXPECT_EQ(shape(g0), nullptr);
  EXPECT_NE(frameOf(g0), nullptr);
  EXPECT_NE(shape(within(9, "z")), nullptr);

  EquipotentialView::closeInstance(g0);
  openG0(11, "y");
  frame(3);
  EXPECT_EQ(shape(within(9, "z")), nullptr);
  EXPECT_NE(shape(within(11, "y")), nullptr);

  EquipotentialView::closeInstance(g0);
  frame(3);
  EXPECT_NE(shape(g0), nullptr);
  EXPECT_EQ(frameOf(g0), nullptr);
  EXPECT_EQ(shape(within(11, "y")), nullptr);
  EXPECT_NE(frameOf({{2, "u2"}}), nullptr);
}

TEST_F(OpenInstance, TheBoxIsReplacedByItsContentsInItsFrame) {
  showU2();
  ASSERT_NE(shape({{2, "u2"}}), nullptr);
  open();
  EXPECT_TRUE(EquipotentialView::isOpened({{2, "u2"}}));
  EXPECT_EQ(shape({{2, "u2"}}), nullptr);
  const InstanceShape* g0 = shape({{2, "u2"}, {5, "g0"}});
  ASSERT_NE(g0, nullptr);
  const InstanceShape* fr = frameOf({{2, "u2"}});
  ASSERT_NE(fr, nullptr);
  EXPECT_TRUE(fr->hierExpanded);  // its "-" closes it
  EXPECT_TRUE(canShowHierToggle(*fr));
  // Laid out like a trace: the buffer right of its driver, in the frame.
  const InstanceShape* u1 = shape({{1, "u1"}});
  ASSERT_NE(u1, nullptr);
  EXPECT_GT(g0->x, u1->x + u1->w);
  EXPECT_GE(g0->x, fr->x);
  EXPECT_LE(g0->x + g0->w, fr->x + fr->w);
}

TEST_F(OpenInstance, TheNetGoesOnThroughThePinAndTheOtherPinIsOnTheFramesEdge) {
  showU2();
  open();
  // u1.Q is wired to g0.I through u2.A, which has no box now: a pin on
  // the frame's edge, as when the net is reached without opening u2.
  const InstanceShape* u1 = shape({{1, "u1"}});
  const InstanceShape* g0 = shape({{2, "u2"}, {5, "g0"}});
  const InstanceShape* f2 = frameOf({{2, "u2"}});
  ASSERT_TRUE(u1 && g0 && f2);
  int outerA = -1, innerA = -1;
  for (const auto& p : f2->ports)
    if (p.framePin && p.name == "A") (p.innerFace ? innerA : outerA) = p.id;
  ASSERT_NE(outerA, -1);
  ASSERT_NE(innerA, -1);
  bool toPin = false, fromPin = false;
  for (const auto& n : sv().nets) {
    toPin   = toPin   || (n.srcInstance == u1->id && n.dstInstance == f2->id && n.dstPortId == outerA);
    fromPin = fromPin || (n.srcInstance == f2->id && n.srcPortId == innerA && n.dstInstance == g0->id);
  }
  EXPECT_TRUE(toPin);
  EXPECT_TRUE(fromPin);
  // A goes on outside: no pin of its own. Y has nothing outside: a pin on
  // the frame's right edge, where the box had it, open (its net outside
  // isn't shown), its wire from g0.O.
  EXPECT_EQ(flagNamed("A"), nullptr);
  const InstanceShape* y = flagNamed("Y");
  ASSERT_NE(y, nullptr);
  EXPECT_FALSE(y->ports[0].isInput);
  EXPECT_TRUE(y->onFrameEdge);
  EXPECT_TRUE(y->ports[0].open);
  bool toY = false;
  for (const auto& n : sv().nets) toY = toY || (n.srcInstance == g0->id && n.dstInstance == y->id);
  EXPECT_TRUE(toY);
  const InstanceShape* fr = frameOf({{2, "u2"}});
  ASSERT_NE(fr, nullptr);
  EXPECT_FLOAT_EQ(y->x, fr->x + fr->w);
  EXPECT_GT(y->y, fr->y);
  EXPECT_LT(y->y, fr->y + fr->h);
}

// Clicking a pin on the frame's edge loads the instance pin's net outside.
TEST_F(OpenInstance, ClickingAPinOnTheFramesEdgeLoadsItsNet) {
  showU2();
  open();
  const InstanceShape* y = flagNamed("Y");
  ASSERT_NE(y, nullptr);
  moveTo(toScreen(ImVec2(y->x, y->y)));
  EXPECT_EQ(sv().hoveredPortId, y->ports[0].id);
  click();
  const auto reqs = sent("load_equipotential");
  ASSERT_EQ(reqs.size(), 1u);
  EXPECT_EQ(reqs[0]["path"], nlohmann::json::array({2}));
  EXPECT_EQ(reqs[0]["term_id"], 21);
  frame();
  ASSERT_NE(flagNamed("Y"), nullptr);
  EXPECT_TRUE(flagNamed("Y")->ports[0].pending);  // filled while it loads
}

namespace {
// Show Hierarchy off for one test, back on whatever happens.
struct NoFrames {
  NoFrames() { EquipotentialView::setShowHierarchy(false); }
  ~NoFrames() { EquipotentialView::setShowHierarchy(true); }
};
} // namespace

// An opened instance's pin is a hierarchical pin, never drawn or exported
// as a top-level port, with or without frames (issue #128).
TEST_F(OpenInstance, ItsPinsAreHierarchicalPinsNotTopLevelPorts) {
  showU2();
  open();
  const InstanceShape* y = flagNamed("Y");
  ASSERT_NE(y, nullptr);
  EXPECT_TRUE(y->hierPin);
  const std::string svg = EquipotentialView::exportSvg();
  EXPECT_NE(svg.find("class=\"hier-pin\" data-name=\"Y\""), std::string::npos);
  EXPECT_NE(svg.find("data-path=\"u2\""), std::string::npos);
  EXPECT_EQ(svg.find("class=\"port\""), std::string::npos);
}

TEST_F(OpenInstance, WithoutFramesItsPinIsAnOpenHierarchicalFlag) {
  NoFrames noFrames;
  showU2();
  open();
  const InstanceShape* y = flagNamed("Y");
  ASSERT_NE(y, nullptr);
  EXPECT_TRUE(y->hierPin);
  EXPECT_FALSE(y->onFrameEdge);
  EXPECT_TRUE(y->ports[0].open);
  const std::string svg = EquipotentialView::exportSvg();
  EXPECT_NE(svg.find("class=\"hier-pin\" data-name=\"Y\""), std::string::npos);
  EXPECT_EQ(svg.find("class=\"port\""), std::string::npos);
}

// Without frames too, clicking the pin loads the instance pin's net outside.
TEST_F(OpenInstance, WithoutFramesClickingItsPinLoadsItsNet) {
  NoFrames noFrames;
  showU2();
  open();
  const InstanceShape* y = flagNamed("Y");
  ASSERT_NE(y, nullptr);
  const ImVec2 at = portAnchor(*y, y->ports[0]);
  moveTo(toScreen(ImVec2(at.x + 4.f, at.y)));  // on the output flag's body
  EXPECT_EQ(sv().hoveredPortId, y->ports[0].id);
  click();
  const auto reqs = sent("load_equipotential");
  ASSERT_EQ(reqs.size(), 1u);
  EXPECT_EQ(reqs[0]["path"], nlohmann::json::array({2}));
  EXPECT_EQ(reqs[0]["term_id"], 21);
  frame();
  ASSERT_NE(flagNamed("Y"), nullptr);
  EXPECT_TRUE(flagNamed("Y")->ports[0].pending);  // filled while it loads
}

TEST_F(OpenInstance, TheFramesGlyphClosesIt) {
  showU2();
  open();
  const InstanceShape* fr = frameOf({{2, "u2"}});
  ASSERT_NE(fr, nullptr);
  float x0, y0, x1, y1;
  hierToggleGlyphRect(*fr, x0, y0, x1, y1);
  moveTo(toScreen(ImVec2((x0 + x1) * 0.5f, (y0 + y1) * 0.5f)));
  click();
  frame(2);
  EXPECT_FALSE(EquipotentialView::isOpened({{2, "u2"}}));
  EXPECT_NE(shape({{2, "u2"}}), nullptr);
  EXPECT_EQ(shape({{2, "u2"}, {5, "g0"}}), nullptr);
  EXPECT_EQ(flagNamed("Y"), nullptr);
}

// The box's pins stay where they were, on the frame's edges, and the
// contents are wired to them -- not a sheet of port flags inside the frame.
TEST_F(OpenInstance, AnInstanceShownAloneOpensWithItsPinsOnItsFrame) {
  EquipotentialView::StartInstance start;
  start.path         = {{2, "u2"}};
  start.pathIds      = {2};
  start.pathModels   = {"sub"};
  start.hasInstances = true;
  start.ports        = { {"A", Direction::Input, 20}, {"Y", Direction::Output, 21} };
  EquipotentialView::showInstance(start);
  frame(3);
  ASSERT_NE(shape({{2, "u2"}}), nullptr);
  open();
  EXPECT_EQ(shape({{2, "u2"}}), nullptr);
  const InstanceShape* a = flagNamed("A");
  const InstanceShape* y = flagNamed("Y");
  const InstanceShape* g0 = shape({{2, "u2"}, {5, "g0"}});
  ASSERT_TRUE(a && y && g0);
  EXPECT_TRUE(a->ports[0].isInput);
  EXPECT_TRUE(a->onFrameEdge && y->onFrameEdge);
  EXPECT_TRUE(a->ports[0].open && y->ports[0].open);
  const InstanceShape* fr = frameOf({{2, "u2"}});
  ASSERT_NE(fr, nullptr);
  // Input on the left edge, then the buffer, then the output on the right.
  EXPECT_FLOAT_EQ(a->x, fr->x);
  EXPECT_FLOAT_EQ(y->x, fr->x + fr->w);
  EXPECT_LT(a->x, g0->x);
  EXPECT_GT(y->x, g0->x + g0->w);
  // Each level with the buffer pin it's wired to: straight wires.
  const Port* in  = pin({{2, "u2"}, {5, "g0"}}, "I");
  const Port* out = pin({{2, "u2"}, {5, "g0"}}, "O");
  ASSERT_TRUE(in && out);
  EXPECT_FLOAT_EQ(a->y, portAnchor(*g0, *in).y);
  EXPECT_FLOAT_EQ(y->y, portAnchor(*g0, *out).y);
}

TEST_F(OpenInstance, ADirectLiteralDrivesTheInsideFromTheInputFlag) {
  Equipotential e;
  e.found = true;
  auto sub = occ("u2", 2, "A", 20, Direction::Input, 2);
  sub.has_instances = true;
  sub.pathModels = {"sub"};
  sub.term.inlineConstant = '1';
  e.occurrences.push_back(sub);
  ConstantSource constant;
  constant.value = '1';
  constant.netId = 0;
  e.constantSources.push_back(constant);
  add(e);
  frame(3);
  ASSERT_NE(pin({{2, "u2"}}, "A"), nullptr);
  EXPECT_EQ(pin({{2, "u2"}}, "A")->inlineConstant, '1');
  EXPECT_TRUE(sv().nets.empty());

  open();
  const InstanceShape* a = flagNamed("A");
  const InstanceShape* g0 = shape({{2, "u2"}, {5, "g0"}});
  ASSERT_TRUE(a && g0);
  EXPECT_TRUE(a->onFrameEdge);
  EXPECT_EQ(a->ports[0].inlineConstant, '1');
  EXPECT_FALSE(a->ports[0].open);
  EXPECT_TRUE(std::any_of(sv().nets.begin(), sv().nets.end(), [&](const NetWire& n) {
    return n.srcInstance == a->id && n.dstInstance == g0->id;
  }));
  EXPECT_TRUE(std::none_of(sv().instances.begin(), sv().instances.end(), [](const InstanceShape& s) {
    return s.constantValue != 0;
  }));
}

namespace {
// u2's output bus Y[3:0], from one 4-bit register r0 -- `split`: its top
// bit from another cell, b0.
nlohmann::json busView(bool split = false) {
  auto reply = u2View();
  reply["nets"] = nlohmann::json::array();
  for (int b = 0; b < 4; ++b) {
    const bool other = split && b == 3;
    nlohmann::json out = nlohmann::json::parse(R"({"direction": 1, "child_id": 1, "primitive_type": "unknown",
      "bit_term_count": 4})");
    out["path"] = nlohmann::json::array({nlohmann::json::array({"u2", 2, "sub"}),
                                         nlohmann::json::array({other ? "b0" : "r0", other ? 6 : 5, "REG"})});
    out["name"] = other ? "O" : "Q";
    if (!other) out["bit"] = b;
    nlohmann::json term = nlohmann::json::parse(R"({"name": "Y", "child_id": 21, "direction": 1})");
    term["bit"] = b;
    nlohmann::json net;
    net["terms"]       = nlohmann::json::array({term});
    net["occurrences"] = nlohmann::json::array({out});
    reply["nets"].push_back(net);
  }
  return reply;
}
}  // namespace

// A bus stays one pin when its box is opened, not a pin per bit.
TEST_F(OpenInstance, ABusWithNothingOutsideIsOnePinOnTheFrame) {
  showU2();
  EquipotentialView::openInstance({{2, "u2"}});
  EquipotentialView::applyInstanceView(busView());
  frame(3);
  const InstanceShape* y = flagNamed("Y[3:0]");
  ASSERT_NE(y, nullptr);
  EXPECT_TRUE(y->onFrameEdge);
  EXPECT_TRUE(y->ports[0].isBus && y->ports[0].open);
  EXPECT_EQ(flagNamed("Y[0]"), nullptr);
  int wires = 0;
  for (const auto& n : sv().nets) wires += n.dstInstance == y->id;
  EXPECT_EQ(wires, 1);

  // A click loads every bit's net outside.
  moveTo(toScreen(ImVec2(y->x, y->y)));
  click();
  const auto reqs = sent("load_equipotential");
  ASSERT_EQ(reqs.size(), 4u);
  std::set<int> bits;
  for (const auto& r : reqs) {
    EXPECT_EQ(r["path"], nlohmann::json::array({2}));
    EXPECT_EQ(r["term_id"], 21);
    bits.insert(r["bit"].get<int>());
  }
  EXPECT_EQ(bits, (std::set<int>{0, 1, 2, 3}));
}

TEST_F(OpenInstance, ADoubleClickSplitsAndMergesABusOnTheFrame) {
  showU2();
  EquipotentialView::openInstance({{2, "u2"}});
  EquipotentialView::applyInstanceView(busView());
  frame(3);
  const InstanceShape* y = flagNamed("Y[3:0]");
  ASSERT_NE(y, nullptr);
  moveTo(toScreen(ImVec2(y->x, y->y)));
  doubleClick();
  frame(2);
  EXPECT_EQ(flagNamed("Y[3:0]"), nullptr);
  for (int b = 0; b < 4; ++b) ASSERT_NE(flagNamed("Y[" + std::to_string(b) + "]"), nullptr);
  frame(60);  // not a triple click
  const InstanceShape* y1 = flagNamed("Y[1]");
  moveTo(toScreen(ImVec2(y1->x, y1->y)));
  doubleClick();
  frame(2);
  EXPECT_NE(flagNamed("Y[3:0]"), nullptr);
  EXPECT_EQ(flagNamed("Y[1]"), nullptr);
}

// Bits from different pins never share a pin: their nets would look joined.
TEST_F(OpenInstance, ABusGoingApartIsAPinPerGroupOfBits) {
  showU2();
  EquipotentialView::openInstance({{2, "u2"}});
  EquipotentialView::applyInstanceView(busView(/*split=*/true));
  frame(3);
  EXPECT_NE(flagNamed("Y[2:0]"), nullptr);
  EXPECT_NE(flagNamed("Y[3]"), nullptr);
}

TEST_F(OpenInstance, WithoutFramesABusIsOneFlag) {
  NoFrames noFrames;
  showU2();
  EquipotentialView::openInstance({{2, "u2"}});
  EquipotentialView::applyInstanceView(busView());
  frame(3);
  const InstanceShape* y = flagNamed("Y[3:0]");
  ASSERT_NE(y, nullptr);
  EXPECT_FALSE(y->onFrameEdge);
  EXPECT_EQ(flagNamed("Y[0]"), nullptr);
  const InstanceShape* r0 = shape({{2, "u2"}, {5, "r0"}});
  ASSERT_NE(r0, nullptr);
  EXPECT_GT(y->x, r0->x + r0->w);
}

// "Go to Driver" on a wire inside a frame goes through the frame's pin to
// the pin driving the net outside, and pans to it.
TEST_F(OpenInstance, GoToDriverFollowsTheNetThroughTheFrame) {
  showU2();
  open();
  const InstanceShape* g0 = shape({{2, "u2"}, {5, "g0"}});
  ASSERT_NE(g0, nullptr);
  const SchematicView::NetRoute* inner = nullptr;
  for (const auto& r : sv().routes)
    if (r.ref.pin == "A") inner = &r;
  ASSERT_NE(inner, nullptr);
  const auto seg = inner->segments.front();
  moveTo(toScreen(ImVec2((seg.a.x + seg.b.x) * 0.5f, (seg.a.y + seg.b.y) * 0.5f)));
  ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Right, true);
  frame();
  ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Right, false);
  frame(2);
  ImGuiWindow* popup = nullptr;
  for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
    if (w->Active && (w->Flags & ImGuiWindowFlags_Popup)) popup = w;
  ASSERT_NE(popup, nullptr);
  const ImGuiID id = popup->GetID("Go to Driver");
  bool clicked = false;
  for (float y = popup->Pos.y + 2.f; y < popup->Pos.y + popup->Size.y && !clicked; y += 4.f) {
    moveTo(ImVec2(popup->Pos.x + popup->Size.x * 0.5f, y));
    frame();
    if (ImGui::GetCurrentContext()->HoveredIdPreviousFrame != id) continue;
    click();
    clicked = true;
  }
  ASSERT_TRUE(clicked);
  frame(3);
  const Port* q = pin({{1, "u1"}}, "Q");
  ASSERT_NE(q, nullptr);
  EXPECT_EQ(sv().hoveredPortId, q->id);  // stands out for a moment
  // The ring on a selected net is at the end driving it.
  const InstanceShape* u1 = shape({{1, "u1"}});
  for (const auto& r : sv().routes)
    if (r.srcInstance == u1->id) {
      EXPECT_FLOAT_EQ(r.startAt.y, portAnchor(*u1, *q).y);
      EXPECT_GT(r.startAt.x, u1->x + u1->w);
    }
}

TEST_F(OpenInstance, TooManyInstancesLeavesTheBox) {
  showU2();
  for (int i = 0; i < 3; ++i) EquipotentialView::zoomOut();
  frame(2);
  const Transform before = sv().transform;
  EquipotentialView::openInstance({{2, "u2"}});
  auto reply = u2View();
  reply["contents"] = false;
  reply["instance_count"] = 900;
  reply["nets"] = nlohmann::json::array();
  EquipotentialView::applyInstanceView(reply);
  frame(2);
  EXPECT_FALSE(EquipotentialView::isOpened({{2, "u2"}}));
  EXPECT_NE(shape({{2, "u2"}}), nullptr);
  // Its "+" is greyed and its tooltip says why; the canvas says so too,
  // for a while; and the view hasn't moved.
  EXPECT_TRUE(shape({{2, "u2"}})->openRefused);
  const std::string notice = EquipotentialView::canvasNoticeForTesting();
  EXPECT_NE(notice.find("u2"), std::string::npos) << notice;
  EXPECT_NE(notice.find("900"), std::string::npos) << notice;
  EXPECT_FLOAT_EQ(sv().transform.scale, before.scale);
  EXPECT_FLOAT_EQ(sv().transform.offset.x, before.offset.x);
  EXPECT_FLOAT_EQ(sv().transform.offset.y, before.offset.y);
  frame(60 * 7);  // past kCanvasNoticeSeconds
  EXPECT_EQ(EquipotentialView::canvasNoticeForTesting(), "");
}

namespace {
const InstancePath kBoxU2{{2, "u2"}};
InstancePath kU2G0Box() { return {{2, "u2"}, {5, "g0"}}; }
ImVec2 glyphCenter(const InstanceShape& s) {
  float x0, y0, x1, y1;
  hierToggleGlyphRect(s, x0, y0, x1, y1);
  return ImVec2((x0 + x1) * 0.5f, (y0 + y1) * 0.5f);
}
} // namespace

// The "+" straddles the box's top border, next to its first pin: hovering
// it is the glyph's (a hand, its own tooltip), never the pin's.
TEST_F(OpenInstance, HoveringTheGlyphIsNotHoveringAPin) {
  Equipotential e{true, {}, {}};
  e.occurrences.push_back(occ("u1", 1, "Q", 10, Direction::Output, 1));
  auto sub = occ("u2", 2, "A", 20, Direction::Input, 2);
  sub.has_instances = true;
  e.occurrences.push_back(sub);
  add(e);
  frame(3);
  const InstanceShape* u2 = shape(kBoxU2);
  ASSERT_NE(u2, nullptr);
  moveTo(toScreen(glyphCenter(*u2)));
  EXPECT_EQ(sv().hoveredToggleId, shape(kBoxU2)->id);
  EXPECT_EQ(sv().hoveredPortId, -1);
}

// Opening keeps the instance where it was on screen: its frame's "-" where
// the box's "+" was (under the cursor), the zoom kept when the contents
// fit -- not the whole drawing fitted again.
TEST_F(OpenInstance, OpeningKeepsTheGlyphUnderTheCursor) {
  showU2();
  for (int i = 0; i < 5; ++i) EquipotentialView::zoomOut();  // not the fitted view
  frame(2);
  const InstanceShape* u2 = shape(kBoxU2);
  ASSERT_NE(u2, nullptr);
  const ImVec2 before = toScreen(ImVec2(u2->x + u2->w, u2->y));
  const float scale = sv().transform.scale;
  moveTo(toScreen(glyphCenter(*u2)));
  click();
  ASSERT_EQ(sent("load_instance_view").size(), 1u);
  EquipotentialView::applyInstanceView(u2View());
  frame(3);
  const InstanceShape* fr = frameOf(kBoxU2);
  ASSERT_NE(fr, nullptr);
  const ImVec2 after = toScreen(ImVec2(fr->x + fr->w, fr->y));
  EXPECT_NEAR(after.x, before.x, 0.5f);
  EXPECT_NEAR(after.y, before.y, 0.5f);
  EXPECT_FLOAT_EQ(sv().transform.scale, scale);

  // Closing it puts the box's "+" back there. (Past the double-click time:
  // the "-" is where the "+" was clicked.)
  frame(30);
  moveTo(toScreen(glyphCenter(*frameOf(kBoxU2))));
  click();
  frame(2);
  EXPECT_FALSE(EquipotentialView::isOpened(kBoxU2));
  ASSERT_NE(shape(kBoxU2), nullptr);
  const ImVec2 closed = toScreen(ImVec2(shape(kBoxU2)->x + shape(kBoxU2)->w, shape(kBoxU2)->y));
  EXPECT_NEAR(closed.x, before.x, 0.5f);
  EXPECT_NEAR(closed.y, before.y, 0.5f);
  EXPECT_FLOAT_EQ(sv().transform.scale, scale);
}

// The boxes already shown keep their columns: only the opened instance
// changes. u3 is in the first column only because a pin click drew
// u2.Y -> u3.B against the columns (layout hints); opening u2 joins that
// net to g0.O inside it, and a fresh layout would move u3 right of g0.
TEST_F(OpenInstance, OpeningKeepsTheOtherBoxesInTheirColumns) {
  const InstancePath u1{{1, "u1"}}, u3{{3, "u3"}}, u4{{4, "u4"}};
  auto hier = [](InstTermOccurrence o) { o.has_instances = true; o.pathModels = {"sub"}; return o; };
  Equipotential a{true, {}, {}};
  a.occurrences.push_back(occ("u1", 1, "Q", 10, Direction::Output, 1));
  a.occurrences.push_back(hier(occ("u2", 2, "A", 20, Direction::Input, 2)));
  add(a);
  Equipotential b{true, {}, {}};
  b.occurrences.push_back(occ("u3", 3, "Q", 30, Direction::Output, 2));
  b.occurrences.push_back(occ("u4", 4, "A", 40, Direction::Input, 1));
  add(b);
  frame(3);
  EquipotentialView::applyInstanceExpansion(kBoxU2, {
      {"A", Direction::Input, 20, std::nullopt},
      {"Y", Direction::Output, 21, std::nullopt},
  });
  frame(2);
  moveTo(pinScreen(kBoxU2, "Y"));
  click();
  Equipotential y{true, {}, {}};
  y.occurrences.push_back(hier(occ("u2", 2, "Y", 21, Direction::Output, 2)));
  y.occurrences.push_back(occ("u3", 3, "B", 31, Direction::Input, 2));
  add(y);
  frame(30);
  ASSERT_EQ(shape(u3)->x, shape(u1)->x);

  open();
  ASSERT_TRUE(EquipotentialView::isOpened(kBoxU2));
  ASSERT_NE(shape(kU2G0Box()), nullptr);
  EXPECT_EQ(shape(u3)->x, shape(u1)->x);  // still in the first column
  // u4 still level with u2's contents, not pushed past u3.
  const InstanceShape* g0 = shape(kU2G0Box());
  EXPECT_LT(shape(u4)->x, g0->x + g0->w);
}

// Contents too large for the canvas at the current zoom: zoomed out just
// enough, all of the opened instance in view.
TEST_F(OpenInstance, OpeningZoomsOutOnlyAsFarAsTheContentsNeed) {
  ImGui::GetIO().DisplaySize = ImVec2(600.f, 400.f);
  showU2();
  for (int i = 0; i < 40; ++i) EquipotentialView::zoomIn();
  frame(2);
  const float scale = sv().transform.scale;
  open();  // (its "+" may be off the canvas this close: from its menu)
  const InstanceShape* fr = frameOf(kBoxU2);
  ASSERT_NE(fr, nullptr);
  EXPECT_LT(sv().transform.scale, scale);
  const ImVec2 origin = EquipotentialView::canvasOriginForTesting();
  const ImVec2 size   = EquipotentialView::canvasSizeForTesting();
  const ImVec2 lo = toScreen(ImVec2(fr->x, fr->y)), hi = toScreen(ImVec2(fr->x + fr->w, fr->y + fr->h));
  EXPECT_GE(lo.x, origin.x);
  EXPECT_GE(lo.y, origin.y);
  EXPECT_LE(hi.x, origin.x + size.x);
  EXPECT_LE(hi.y, origin.y + size.y);
}

// With Show Hierarchy off there's no frame: the contents' top-right corner
// takes the glyph's place.
TEST_F(OpenInstance, OpeningWithoutFramesKeepsTheContentsWhereTheBoxWas) {
  EquipotentialView::setShowHierarchy(false);
  showU2();
  for (int i = 0; i < 5; ++i) EquipotentialView::zoomOut();
  frame(2);
  const InstanceShape* u2 = shape(kBoxU2);
  ASSERT_NE(u2, nullptr);
  const ImVec2 before = toScreen(ImVec2(u2->x + u2->w, u2->y));
  const float scale = sv().transform.scale;
  moveTo(toScreen(glyphCenter(*u2)));
  click();
  EquipotentialView::applyInstanceView(u2View());
  frame(3);
  EXPECT_EQ(frameOf(kBoxU2), nullptr);
  ImVec2 lo(FLT_MAX, FLT_MAX), hi(-FLT_MAX, -FLT_MAX);
  for (const auto& s2 : sv().instances) {
    if (s2.path.size() < 2 || s2.path[0] != kBoxU2[0]) continue;
    ImVec2 mn, mx;
    shapeWorldExtent(s2, mn, mx);
    lo = ImVec2(std::min(lo.x, mn.x), std::min(lo.y, mn.y));
    hi = ImVec2(std::max(hi.x, mx.x), std::max(hi.y, mx.y));
  }
  EquipotentialView::setShowHierarchy(true);
  ASSERT_LT(lo.x, hi.x);
  const ImVec2 corner = toScreen(ImVec2(hi.x, lo.y));
  EXPECT_NEAR(corner.x, before.x, 0.5f);
  EXPECT_NEAR(corner.y, before.y, 0.5f);
  EXPECT_FLOAT_EQ(sv().transform.scale, scale);
}

// A box not opened hides what's inside it (#91): a net reaching inside it
// reaches its pins, and the instance is drawn once.
// ---------------------------------------------------------------------------

namespace {

// A pin of a leaf below the top: `path` is {name, id} per level.
InstTermOccurrence nestedOcc(const InstancePath& path, const std::string& term, unsigned termId,
                             Direction dir) {
  InstTermOccurrence o;
  o.path           = path;
  o.pathIds        = pathIds(path);
  o.pathModels     = std::vector<std::string>(path.size(), "");
  o.term           = BitTerm{term, termId, dir, std::nullopt};
  o.bit_term_count = 2;
  return o;
}

NetGraphNode graphNode(const InstancePath& path, const std::string& net, std::vector<size_t> occs) {
  NetGraphNode n;
  n.path        = path;
  n.net         = net;
  n.occurrences = std::move(occs);
  return n;
}

NetGraphEdge graphPort(size_t from, size_t to, const InstancePath& inst, const std::string& pin,
                       unsigned pinId, Direction dir) {
  NetGraphEdge e;
  e.port = true;
  e.from = from;
  e.to   = to;
  e.path = inst;
  e.pin  = BitTerm{pin, pinId, dir, std::nullopt};
  return e;
}

const InstancePath kU2{{2, "u2"}};
const InstancePath kU2G0{{2, "u2"}, {5, "g0"}};
const InstancePath kR{{3, "r"}};

// The net on u2.Y, as a click on that pin gets it: its driver g0.O is
// inside u2 (on u2's net o), r.A reads it at the top (net y).
Equipotential u2YNet() {
  Equipotential e{true, {}, {}};
  e.occurrences.push_back(nestedOcc(kU2G0, "O", 1, Direction::Output));
  e.occurrences.push_back(occ("r", 3, "A", 0, Direction::Input, 2));
  NetGraph g;
  g.nodes = { graphNode({}, "y", {1}), graphNode(kU2, "o", {0}) };
  g.edges = { graphPort(0, 1, kU2, "Y", 21, Direction::Output) };
  e.graph = g;
  return e;
}

} // namespace

TEST_F(OpenInstance, ClickingABoxsOutputDrawsTheBoxOnceDrivingItsReaders) {
  EquipotentialView::StartInstance start;
  start.path         = kU2;
  start.pathIds      = {2};
  start.pathModels   = {"sub"};
  start.hasInstances = true;
  start.ports        = { {"A", Direction::Input, 20}, {"Y", Direction::Output, 21} };
  EquipotentialView::showInstance(start);
  frame(3);
  moveTo(pinScreen(kU2, "Y"));
  click();
  const auto reqs = sent("load_equipotential");
  ASSERT_EQ(reqs.size(), 1u);
  EXPECT_EQ(reqs[0]["path"], nlohmann::json::array({2}));
  EXPECT_EQ(reqs[0]["term_id"], 21);
  const ImVec2 before = pinScreen(kU2, "Y");

  add(u2YNet());
  frame(3);

  // u2 once, as its box: neither the leaf inside nor a frame around it.
  int drawn = 0;
  for (const auto& s : sv().instances) drawn += s.path == kU2;
  EXPECT_EQ(drawn, 1);
  EXPECT_EQ(frameOf(kU2), nullptr);
  EXPECT_EQ(shape(kU2G0), nullptr);
  // The box's Y drives r: the clicked pin's net is in, and it stays put.
  const InstanceShape* u2 = shape(kU2);
  const InstanceShape* r  = shape(kR);
  ASSERT_TRUE(u2 && r);
  bool wired = false;
  for (const auto& n : sv().nets) wired = wired || (n.srcInstance == u2->id && n.dstInstance == r->id);
  EXPECT_TRUE(wired);
  ASSERT_NE(pin(kU2, "Y"), nullptr);
  EXPECT_FALSE(pin(kU2, "Y")->open);
  EXPECT_FALSE(pin(kU2, "Y")->pending);
  EXPECT_TRUE(pin(kU2, "A")->open);
  const ImVec2 after = pinScreen(kU2, "Y");
  EXPECT_NEAR(after.x, before.x, 0.5f);
  EXPECT_NEAR(after.y, before.y, 0.5f);
}

TEST_F(OpenInstance, ATraceIntoABoxStopsAtItsPin) {
  showU2();  // u1.Q -> u2.A, u2 a box
  TraceStore::clear();
  const int t = TraceStore::begin("r/A");
  // r.A's cone: g0.O inside u2 drives it, and g0.I is driven by u1.Q
  // through u2.A.
  Equipotential out = u2YNet();
  out.traceIds = {t};
  out.direct   = false;
  out.traceInstances[t] = { kU2G0, kR };
  Equipotential in{true, {}, {}};
  in.occurrences.push_back(occ("u1", 1, "Q", 10, Direction::Output, 1));
  in.occurrences.push_back(nestedOcc(kU2G0, "I", 0, Direction::Input));
  NetGraph g;
  g.nodes = { graphNode({}, "n", {0}), graphNode(kU2, "a", {1}) };
  g.edges = { graphPort(0, 1, kU2, "A", 20, Direction::Input) };
  in.graph    = g;
  in.traceIds = {t};
  in.direct   = false;
  in.traceInstances[t] = { InstancePath{{1, "u1"}}, kU2G0 };
  add(out);
  add(in);
  frame(3);

  int drawn = 0;
  for (const auto& s : sv().instances) drawn += s.path == kU2;
  EXPECT_EQ(drawn, 1);
  EXPECT_EQ(frameOf(kU2), nullptr);
  EXPECT_EQ(shape(kU2G0), nullptr);
  const InstanceShape* u1 = shape({{1, "u1"}});
  const InstanceShape* u2 = shape(kU2);
  const InstanceShape* r  = shape(kR);
  ASSERT_TRUE(u1 && u2 && r);
  bool intoBox = false, outOfBox = false;
  for (const auto& n : sv().nets) {
    intoBox  = intoBox  || (n.srcInstance == u1->id && n.dstInstance == u2->id);
    outOfBox = outOfBox || (n.srcInstance == u2->id && n.dstInstance == r->id);
  }
  EXPECT_TRUE(intoBox);
  EXPECT_TRUE(outOfBox);
  // The trace's wire leaves the box in the trace's color.
  bool colored = false;
  for (const auto& route : sv().routes) colored = colored || route.color == TraceStore::color(t);
  EXPECT_TRUE(colored);
  TraceStore::clear();
}

TEST_F(OpenInstance, ABoxInsideAnOpenedInstanceJoinsItsNetsThroughItsPin) {
  // u2 opened; inside it, h is a box (not opened) with g inside it, which
  // drives u2.Y through h.O; r.A reads u2.Y at the top.
  const InstancePath h{{2, "u2"}, {6, "h"}};
  const InstancePath hg{{2, "u2"}, {6, "h"}, {7, "g"}};
  showU2();
  EquipotentialView::openInstance(kU2);
  EquipotentialView::applyInstanceView(nlohmann::json::parse(R"({
    "response": "instance_view_response", "found": true, "path": ["u2"], "id_path": [2],
    "model": "sub", "instance_count": 1, "contents": true,
    "nets": [
      {"terms": [{"name": "A", "child_id": 20, "direction": 0}],
       "occurrences": [{"path": [["u2", 2, "sub"], ["h", 6, "H"]], "name": "I",
                        "child_id": 0, "direction": 0, "has_instances": true, "bit_term_count": 2}]},
      {"terms": [{"name": "Y", "child_id": 21, "direction": 1}],
       "occurrences": [{"path": [["u2", 2, "sub"], ["h", 6, "H"]], "name": "O",
                        "child_id": 1, "direction": 1, "has_instances": true, "bit_term_count": 2}]}]
  })"));
  Equipotential e{true, {}, {}};
  e.occurrences.push_back(nestedOcc(hg, "O", 1, Direction::Output));
  e.occurrences.push_back(occ("r", 3, "A", 0, Direction::Input, 2));
  NetGraph g;
  g.nodes = { graphNode({}, "y", {1}), graphNode(kU2, "y", {}), graphNode(h, "o", {0}) };
  g.edges = { graphPort(0, 1, kU2, "Y", 21, Direction::Output),
              graphPort(1, 2, h, "O", 1, Direction::Output) };
  e.graph = g;
  add(e);
  frame(3);

  // h once, as a box in u2's frame; g isn't drawn.
  int drawn = 0;
  for (const auto& s : sv().instances) drawn += s.path == h;
  EXPECT_EQ(drawn, 1);
  EXPECT_EQ(shape(hg), nullptr);
  EXPECT_NE(frameOf(kU2), nullptr);
  // h.O drives r through u2.Y: one net, so u2.Y gets no flag, but a frame
  // pin, as when the net is reached without opening u2: h.O to its inner
  // face, its outer face to r.
  const InstanceShape* hs = shape(h);
  const InstanceShape* r  = shape(kR);
  const InstanceShape* fr = frameOf(kU2);
  ASSERT_TRUE(hs && r && fr);
  int innerY = -1, outerY = -1;
  for (const auto& p : fr->ports)
    if (p.framePin && p.name == "Y") (p.innerFace ? innerY : outerY) = p.id;
  ASSERT_NE(innerY, -1);
  ASSERT_NE(outerY, -1);
  bool in = false, out = false;
  for (const auto& n : sv().nets) {
    in  = in  || (n.srcInstance == hs->id && n.dstInstance == fr->id && n.dstPortId == innerY);
    out = out || (n.srcInstance == fr->id && n.srcPortId == outerY && n.dstInstance == r->id);
  }
  EXPECT_TRUE(in);
  EXPECT_TRUE(out);
  EXPECT_EQ(flagNamed("Y"), nullptr);
}

// ---------------------------------------------------------------------------
// Starting the view from one instance (a host's focus_instance)
// ---------------------------------------------------------------------------

namespace {

// u2 shown on its own: a box (model "sub") with an input A and a 2-bit
// input bus D, nothing inside reading A or D[0].
EquipotentialView::StartInstance unusedInputsBox() {
  EquipotentialView::StartInstance start;
  start.path         = kU2;
  start.pathIds      = {2};
  start.pathModels   = {"sub"};
  start.hasInstances = true;
  start.ports        = { {"A", Direction::Input, 20}, {"D[0]", Direction::Input, 22, 0},
                         {"D[1]", Direction::Input, 22, 1}, {"Y", Direction::Output, 21} };
  return start;
}

// The reply for u2's pin `termId` (bit `bit`): its net is the top port t,
// read by the gate g0 inside the module c -- and by nothing in u2, so the
// host lists no pin there, not even the one asked about.
nlohmann::json unusedInputReply(unsigned termId, std::optional<int> bit = std::nullopt) {
  auto j = nlohmann::json::parse(R"({
    "response": "equipotential_response", "found": true,
    "terms": [{"name": "t", "child_id": 0, "direction": 0, "net": "t", "net_id": 0}],
    "occurrences": [{"path": [["c", 4, "cg"], ["g0", 6, "BUF"]], "name": "I", "child_id": 0,
                     "direction": 0, "primitive_type": "buf", "bit_term_count": 2,
                     "net": "i", "net_id": 1}],
    "graph": {
      "nodes": [{"path": [], "net": "t", "net_id": 0, "occurrences": [], "terms": [0]},
                {"path": [["c", 4, "cg"]], "net": "i", "net_id": 1, "occurrences": [0], "terms": []}],
      "edges": [{"kind": "port", "from": 0, "to": 1,
                 "pin": {"path": [["c", 4, "cg"]], "name": "i", "child_id": 0, "direction": 0}}]}
  })");
  j["start"] = {{"path", {2}}, {"term_id", termId}, {"bit", bit ? nlohmann::json(*bit) : nlohmann::json()}};
  return j;
}

} // namespace

TEST_F(OpenInstance, AClickedInputTheBoxLeavesUnusedIsWiredToItsNet) {
  EquipotentialView::showInstance(unusedInputsBox());
  frame(3);
  moveTo(pinScreen(kU2, "A"));
  click();
  ASSERT_EQ(sent("load_equipotential").size(), 1u);

  const auto reply = unusedInputReply(20);
  Equipotential eq = reply.get<Equipotential>();
  ASSERT_TRUE(EquipotentialView::addStartPin(reply, eq));
  // The pin, as the box's, on the top-level node of the net's graph.
  ASSERT_EQ(eq.occurrences.size(), 2u);
  const auto& added = eq.occurrences[1];
  EXPECT_EQ(added.path, kU2);
  EXPECT_EQ(added.pathModels, (std::vector<std::string>{"sub"}));
  EXPECT_TRUE(added.has_instances);
  EXPECT_EQ(added.term.name, "A");
  EXPECT_EQ(added.term.child_id, 20u);
  EXPECT_EQ(added.term.direction, Direction::Input);
  EXPECT_FALSE(added.term.bit.has_value());
  ASSERT_TRUE(eq.graph.has_value());
  EXPECT_EQ(eq.graph->nodes[0].occurrences, (std::vector<size_t>{1}));
  EXPECT_EQ(eq.graph->nodes[1].occurrences, (std::vector<size_t>{0}));
  // Only once.
  EXPECT_FALSE(EquipotentialView::addStartPin(reply, eq));

  add(eq);
  frame(3);
  // The port drives u2.A, which is no longer open, and g0 through c's pin.
  ASSERT_NE(pin(kU2, "A"), nullptr);
  EXPECT_FALSE(pin(kU2, "A")->open);
  EXPECT_FALSE(pin(kU2, "A")->pending);
  EXPECT_TRUE(pin(kU2, "Y")->open);
  const InstanceShape* u2 = shape(kU2);
  const InstanceShape* g0 = shape({{4, "c"}, {6, "g0"}});
  const InstanceShape* c  = frameOf({{4, "c"}});
  ASSERT_TRUE(u2 && g0 && c);
  bool toBox = false, toFrame = false;
  for (const auto& n : sv().nets) {
    toBox   = toBox   || n.dstInstance == u2->id;
    toFrame = toFrame || n.dstInstance == c->id;
  }
  EXPECT_TRUE(toBox);
  EXPECT_TRUE(toFrame);  // still split at c's pin: the graph holds every end
}

TEST_F(OpenInstance, TheReplyHandlerWiresAnUnusedInputItWasAskedAbout) {
  // As the app gets it: the reply through setupProvider()'s handler.
  GUIData gui;
  AppState state;
  state.guiData  = &gui;
  state.provider = &provider;
  setupProvider(state);
  EquipotentialView::showInstance(unusedInputsBox());
  frame(3);
  provider.deliver(unusedInputReply(20).dump());
  ASSERT_EQ(gui.equipotentials_.size(), 1u);
  EXPECT_EQ(gui.equipotentials_[0]->occurrences.size(), 2u);
  EXPECT_EQ(gui.equipotentials_[0]->occurrences.back().path, kU2);
  for (int i = 0; i < 3; ++i) {
    unsigned char* px; int w, h;
    ImGui::GetIO().Fonts->GetTexDataAsRGBA32(&px, &w, &h);
    ImGui::NewFrame();
    ImGui::Begin("Schematic");
    EquipotentialView::renderSchematic(gui.equipotentials_);
    ImGui::End();
    ImGui::Render();
  }
  ASSERT_NE(pin(kU2, "A"), nullptr);
  EXPECT_FALSE(pin(kU2, "A")->open);
  SelectionStore::setListener({});
  gui.clearEquipotentials();
  delete gui.netlist_;
}

// The top sheet asked for on load, and what a host pushed right after the
// root, through setupProvider()'s handler: the host's wins, whichever reply
// comes first.
class TopSheetOnLoad : public OpenInstance {
 protected:
  void SetUp() override {
    OpenInstance::SetUp();
    ShowNetStore::forget();
    TraceStore::clear();
    state.guiData       = &gui;
    state.provider      = &provider;
    state.showTopOnLoad = true;
    setupProvider(state);
    provider.deliver(R"({"response": "root_response", "root": {"name": "top",
      "design_ref": {"db_id": 1, "library_id": 0, "design_id": 0}, "has_terms": true,
      "has_primitives": false, "has_instances": true, "has_nets": true}})");
  }
  void TearDown() override {
    SelectionStore::setListener({});
    ShowNetStore::forget();
    TraceStore::clear();
    gui.clearEquipotentials();
    delete gui.netlist_;
    OpenInstance::TearDown();
  }
  // The host's push; returns the trace_id of the request it became.
  int push(bool trace, unsigned term = 0) {
    const char* request = trace ? "trace_driver" : "load_equipotential";
    const size_t before = sent(request).size();
    provider.deliver(nlohmann::json{{"response", "show_net"}, {"id_path", {1}}, {"path", {"u1"}},
                                    {"term_id", term}, {"label", "host"}, {"trace", trace}}.dump());
    auto reqs = sent(request);
    EXPECT_EQ(reqs.size(), before + 1);
    return reqs.empty() ? 0 : reqs.back().value("trace_id", 0);
  }
  void topView(bool automatic = true) {
    nlohmann::json j = nlohmann::json::parse(R"({"response": "top_view_response", "found": true,
      "name": "top", "instance_count": 1000, "contents": false, "nets": [],
      "ports": [{"name": "a", "child_id": 0, "direction": 0}]})");
    if (automatic) j["auto"] = true;
    provider.deliver(j.dump());
  }
  void netReply(int traceId, bool found = true) {
    nlohmann::json j = body(found);
    j["response"] = "equipotential_response";
    j["found"]    = found;
    j["trace_id"] = traceId;
    provider.deliver(j.dump());
  }
  static nlohmann::json body(bool found = true) {
    if (!found) return {{"terms", nlohmann::json::array()}, {"occurrences", nlohmann::json::array()}};
    return nlohmann::json::parse(R"({"terms": [{"name": "a", "child_id": 0, "direction": 0}],
      "occurrences": [{"path": [["u1", 1, "AND2"]], "name": "A", "child_id": 0, "direction": 0}]})");
  }
  size_t topRequests() { return sent("load_top_view").size(); }

  GUIData gui;
  AppState state;
};

TEST_F(TopSheetOnLoad, ATimingPathOnItsWayKeepsTheView) {
  provider.deliver(R"({"response": "timing_paths_response", "unit": "ns", "paths": [
    {"points": [{"pin": "u1/A", "arrival": 0.1}]}]})");
  auto reqs = sent("trace_path");
  ASSERT_EQ(reqs.size(), 1u);
  EXPECT_TRUE(state.focusTimingTab);
  topView();
  EXPECT_TRUE(state.topSkippedForHostNet);
  nlohmann::json reply = {{"response", "trace_path_response"}, {"trace_id", reqs[0]["trace_id"]},
                          {"gaps", nlohmann::json::array()},
                          {"points", {{{"found", true}, {"id_path", {1}}, {"path", {"u1"}}, {"term_id", 0}}}},
                          {"equipotentials", {body(true)}}};
  provider.deliver(reply.dump());
  EXPECT_EQ(gui.equipotentials_.size(), 1u);
  EXPECT_EQ(TraceStore::traces().size(), 1u);
  const size_t tops = sent("load_top_view").size();

  // Another path whose pins aren't in the design draws nothing: the top
  // sheet comes only for the view loaded with the design.
  ASSERT_TRUE(showTimingPath(state, 0));
  EXPECT_TRUE(gui.equipotentials_.empty());
  reply = {{"response", "trace_path_response"}, {"trace_id", sent("trace_path").back()["trace_id"]},
           {"points", {{{"found", false}, {"message", "no pin"}}}},
           {"gaps", nlohmann::json::array()}, {"equipotentials", nlohmann::json::array()}};
  provider.deliver(reply.dump());
  EXPECT_TRUE(TraceStore::traces().empty());
  EXPECT_EQ(sent("load_top_view").size(), tops);
}

TEST_F(TopSheetOnLoad, KeepsAHostNetStillOnItsWay) {
  const int id = push(false);
  topView();
  EXPECT_FALSE(EquipotentialView::hasStartShapes());
  netReply(id);
  ASSERT_EQ(gui.equipotentials_.size(), 1u);
  EXPECT_NE(TraceStore::find(id), nullptr);
  EXPECT_EQ(topRequests(), 1u);  // the one on load
}

TEST_F(TopSheetOnLoad, KeepsAHostTraceStillOnItsWay) {
  const int id = push(true);
  topView();
  provider.deliver(nlohmann::json{{"response", "trace_driver_response"}, {"trace_id", id},
                                  {"truncated", false}, {"equipotentials", {body()}}}.dump());
  ASSERT_EQ(gui.equipotentials_.size(), 1u);
  EXPECT_NE(TraceStore::find(id), nullptr);
  EXPECT_FALSE(EquipotentialView::hasStartShapes());
}

TEST_F(TopSheetOnLoad, IsDrawnWhenNothingWasPushed) {
  topView();
  EXPECT_TRUE(EquipotentialView::hasStartShapes());
}

TEST_F(TopSheetOnLoad, ComesBackWhenNoHostNetCouldBeDrawn) {
  const int first = push(false, 0), second = push(false, 1);
  topView();
  netReply(first, false);
  EXPECT_EQ(topRequests(), 1u);  // the second may still be drawn
  netReply(second, false);
  ASSERT_EQ(topRequests(), 2u);
  EXPECT_EQ(sent("load_top_view").back().value("auto", false), true);
  topView();
  EXPECT_TRUE(EquipotentialView::hasStartShapes());
}

TEST_F(TopSheetOnLoad, AskedForByTheUserStillReplacesAHostNet) {
  const int id = push(false);
  topView(false);
  EXPECT_TRUE(EquipotentialView::hasStartShapes());
  netReply(id);
  EXPECT_TRUE(gui.equipotentials_.empty());
}

// What lines of source became, through setupProvider()'s handler.
class FoundSource : public OpenInstance {
 protected:
  void SetUp() override {
    OpenInstance::SetUp();
    TraceStore::clear();
    state.guiData  = &gui;
    state.provider = &provider;
    setupProvider(state);
  }
  void TearDown() override {
    SelectionStore::setListener({});
    gui.clearEquipotentials();
    delete gui.netlist_;
    OpenInstance::TearDown();
  }
  void draw(int n = 3) {
    eqs = gui.equipotentials_;
    frame(n);
    eqs.clear();
  }
  // Always an array: {x} may also be a copy of x.
  static nlohmann::json list(nlohmann::json::initializer_list_t items) { return nlohmann::json::array(items); }
  static nlohmann::json box(nlohmann::json path) {
    return {{"path", std::move(path)}, {"primitive_type", "buf"},
            {"terms", {{{"name", "I"}, {"child_id", 0}, {"direction", 0}},
                       {{"name", "O"}, {"child_id", 1}, {"direction", 1}}}}};
  }
  // g<from>.O -> g<to>.I, both at `parent`.
  static nlohmann::json wire(const nlohmann::json& parent, unsigned from, unsigned to) {
    auto end = [&](unsigned id, const char* pin, int term) {
      auto path = parent;
      path.push_back({"g" + std::to_string(id), id, "BUF"});
      return nlohmann::json{{"path", path}, {"name", pin}, {"child_id", term}, {"direction", term}};
    };
    return {{"terms", nlohmann::json::array()}, {"occurrences", list({end(from, "O", 1), end(to, "I", 0)})}};
  }
  nlohmann::json reply(nlohmann::json instances, nlohmann::json nets) {
    return {{"response", "find_source_response"}, {"file", "/d/rtl/a.sv"}, {"line", 4},
            {"kind", "instance"}, {"referenced", true}, {"stale", false},
            {"total", instances.size()}, {"instances", instances}, {"nets", nets}};
  }
  void deliver(const nlohmann::json& j) { provider.deliver(j.dump()); }

  static inline const nlohmann::json kTop = nlohmann::json::array();
  static nlohmann::json at(nlohmann::json parent, unsigned id) {
    parent.push_back({"g" + std::to_string(id), id, "BUF"});
    return parent;
  }
  GUIData  gui;
  AppState state;
};

TEST_F(FoundSource, ReplacesTheViewWithTheInstancesAndTheirWires) {
  EquipotentialView::showInstance(unusedInputsBox());
  draw();
  deliver(reply(list({box(at(kTop, 10)), box(at(kTop, 11))}), list({wire(kTop, 10, 11)})));
  draw();
  EXPECT_EQ(shape(kU2), nullptr);
  ASSERT_NE(shape({{10, "g10"}}), nullptr);
  ASSERT_NE(shape({{11, "g11"}}), nullptr);
  EXPECT_FALSE(shape({{10, "g10"}})->selected);  // all of the view is what was found
  ASSERT_EQ(gui.equipotentials_.size(), 1u);
  ASSERT_EQ(gui.equipotentials_[0]->occurrences.size(), 2u);
  EXPECT_FALSE(pin({{10, "g10"}}, "O")->open);
  EXPECT_TRUE(pin({{10, "g10"}}, "I")->open);    // to explore on from
  EXPECT_FALSE(SelectionStore::hasSelection());
  EXPECT_EQ(EquipotentialView::canvasNoticeForTesting(), "");
}

TEST_F(FoundSource, OneInstanceIsSelected) {
  deliver(reply(list({box(at(kTop, 10))}), kTop));
  EXPECT_TRUE(SelectionStore::isSelected({{10, "g10"}}));
}

TEST_F(FoundSource, AddedToTheViewItStandsOutUntilSomethingIsSelected) {
  EquipotentialView::showInstance(unusedInputsBox());
  draw();
  auto j = reply(list({box(at(kTop, 10)), box(at(kTop, 11))}), list({wire(kTop, 10, 11)}));
  j["add"] = true;
  deliver(j);
  draw(4);
  ASSERT_NE(shape(kU2), nullptr);
  EXPECT_FALSE(shape(kU2)->selected);
  for (const InstancePath& path : {InstancePath{{10, "g10"}}, InstancePath{{11, "g11"}}}) {
    ASSERT_NE(shape(path), nullptr);
    EXPECT_TRUE(shape(path)->selected);
    const ImVec2 center = boxCenterScreen(path);
    EXPECT_TRUE(center.x > 0 && center.x < 1200 && center.y > 0 && center.y < 800);
  }
  SelectionStore::select(kU2, SelectionStore::Origin::Schematic);
  draw(1);
  EXPECT_FALSE(shape({{10, "g10"}})->selected);
  EXPECT_TRUE(shape(kU2)->selected);
}

TEST_F(FoundSource, AddedInsideABoxOpensIt) {
  showU2();
  gui.equipotentials_ = eqs;
  auto j = reply(list({box(list({{"u2", 2, "sub"}, {"g0", 5, "BUF"}}))}), kTop);
  j["add"] = true;
  deliver(j);
  ASSERT_EQ(sent("load_instance_view").size(), 1u);
  EXPECT_EQ(sent("load_instance_view")[0]["id_path"], nlohmann::json({2}));
  EquipotentialView::applyInstanceView(u2View());
  draw(4);
  EXPECT_EQ(shape(kU2), nullptr);  // opened: drawn once, as its frame
  EXPECT_NE(frameOf(kU2), nullptr);
  ASSERT_NE(shape({{2, "u2"}, {5, "g0"}}), nullptr);
  EXPECT_TRUE(shape({{2, "u2"}, {5, "g0"}})->selected);
}

TEST_F(FoundSource, DeclaredNetsAreDrawnAsAColoredTrace) {
  auto j = reply(kTop, list({wire(kTop, 10, 11)}));
  j["kind"] = "net";
  j["total"] = 1;
  deliver(j);
  ASSERT_EQ(gui.equipotentials_.size(), 1u);
  ASSERT_EQ(gui.equipotentials_[0]->traceIds.size(), 1u);
  EXPECT_EQ(TraceStore::find(gui.equipotentials_[0]->traceIds[0])->label, "a.sv:4 (net)");
}

TEST_F(FoundSource, SaysWhatItDoesNotShow) {
  EquipotentialView::showInstance(unusedInputsBox());
  deliver(reply(kTop, kTop));
  EXPECT_EQ(EquipotentialView::canvasNoticeForTesting(), "Nothing in the design comes from a.sv:4.");
  auto j = reply(kTop, kTop);
  j["referenced"] = false;
  deliver(j);
  EXPECT_EQ(EquipotentialView::canvasNoticeForTesting(), "Nothing in the design comes from /d/rtl/a.sv.");
  draw();
  EXPECT_NE(shape(kU2), nullptr);  // and the view stays
  j = reply(list({box(at(kTop, 10))}), kTop);
  j["total"] = 240;
  j["stale"] = true;
  deliver(j);
  EXPECT_EQ(EquipotentialView::canvasNoticeForTesting(),
            "Showing the first 1 of 240 instances from a.sv:4.\n"
            "a.sv changed after the design was loaded: the lines may be off.");
}

TEST_F(OpenInstance, ATraceFromABoxInputReachesTheBox) {
  // Trace to Driver from u2.A: the cone's first net lists its driver, the
  // top port t, and no pin in u2 -- a trace lists leaf pins only, the pin
  // it entered through included, and u2.A isn't one (used inside u2 or not).
  // The reply echoes the pin, and the handler adds it.
  GUIData gui;
  AppState state;
  state.guiData  = &gui;
  state.provider = &provider;
  setupProvider(state);
  EquipotentialView::showInstance(unusedInputsBox());
  frame(3);
  TraceStore::clear();
  const int t = TraceStore::begin("u2/A");
  auto reply = nlohmann::json::parse(R"({
    "response": "trace_driver_response", "truncated": false,
    "start": {"path": [2], "term_id": 20, "bit": null},
    "equipotentials": [
      {"terms": [{"name": "t", "child_id": 0, "direction": 0, "net": "t", "net_id": 0}],
       "occurrences": [],
       "graph": {"nodes": [{"path": [], "net": "t", "net_id": 0, "occurrences": [], "terms": [0]}],
                 "edges": []}}]
  })");
  reply["trace_id"] = t;
  provider.deliver(reply.dump());
  ASSERT_EQ(gui.equipotentials_.size(), 1u);
  const Equipotential& eq = *gui.equipotentials_[0];
  ASSERT_EQ(eq.occurrences.size(), 1u);
  EXPECT_EQ(eq.occurrences[0].path, kU2);
  EXPECT_EQ(eq.occurrences[0].term.child_id, 20u);
  ASSERT_TRUE(eq.graph.has_value());
  EXPECT_EQ(eq.graph->nodes[0].occurrences, (std::vector<size_t>{0}));
  // The box is on the trace: it's a gate the trace reached.
  ASSERT_TRUE(eq.traceInstances.count(t));
  EXPECT_TRUE(eq.traceInstances.at(t).count(kU2));
  for (int i = 0; i < 3; ++i) {
    unsigned char* px; int w, h;
    ImGui::GetIO().Fonts->GetTexDataAsRGBA32(&px, &w, &h);
    ImGui::NewFrame();
    ImGui::Begin("Schematic");
    EquipotentialView::renderSchematic(gui.equipotentials_);
    ImGui::End();
    ImGui::Render();
  }
  ASSERT_NE(pin(kU2, "A"), nullptr);
  EXPECT_FALSE(pin(kU2, "A")->open);
  const InstanceShape* u2 = shape(kU2);
  ASSERT_NE(u2, nullptr);
  bool toBox = false;
  for (const auto& n : sv().nets) toBox = toBox || n.dstInstance == u2->id;
  EXPECT_TRUE(toBox);
  // An older host's reply, with no "start": the net as it came.
  auto older = reply;
  older.erase("start");
  older["trace_id"] = TraceStore::begin("u2/A again");
  gui.clearEquipotentials();
  provider.deliver(older.dump());
  ASSERT_EQ(gui.equipotentials_.size(), 1u);
  EXPECT_TRUE(gui.equipotentials_[0]->occurrences.empty());
  SelectionStore::setListener({});
  gui.clearEquipotentials();
  delete gui.netlist_;
}

TEST_F(OpenInstance, AnUnusedBusBitOfABoxIsWiredAsThatBit) {
  EquipotentialView::showInstance(unusedInputsBox());
  frame(3);
  const auto reply = unusedInputReply(22, 0);
  Equipotential eq = reply.get<Equipotential>();
  ASSERT_TRUE(EquipotentialView::addStartPin(reply, eq));
  const auto& added = eq.occurrences.back();
  EXPECT_EQ(added.term.name, "D");
  EXPECT_EQ(added.term.child_id, 22u);
  EXPECT_EQ(added.term.bit, std::optional<int>(0));
  EXPECT_EQ(added.term.getString(), "D[0]");
}

TEST_F(OpenInstance, AStartPinIsOnlyAddedWhenTheNetMissesIt) {
  EquipotentialView::showInstance(unusedInputsBox());
  frame(3);
  auto tryAdd = [](const nlohmann::json& reply) {
    Equipotential eq = reply.get<Equipotential>();
    return EquipotentialView::addStartPin(reply, eq);
  };
  // Something inside the box is on the net: folding moves it onto the pin.
  auto inside = unusedInputReply(20);
  inside["occurrences"].push_back(nlohmann::json::parse(
      R"({"path": [["u2", 2, "sub"], ["g1", 7, "BUF"]], "name": "I", "child_id": 0, "direction": 0})"));
  EXPECT_FALSE(tryAdd(inside));
  // Not found, no net at all (the unconnected case), no start echoed.
  auto missing = unusedInputReply(20);
  missing["found"] = false;
  EXPECT_FALSE(tryAdd(missing));
  auto empty = unusedInputReply(20);
  empty["terms"] = nlohmann::json::array();
  empty["occurrences"] = nlohmann::json::array();
  EXPECT_FALSE(tryAdd(empty));
  auto noStart = unusedInputReply(20);
  noStart.erase("start");
  EXPECT_FALSE(tryAdd(noStart));
  // A top-level port is a term the host lists itself.
  auto port = unusedInputReply(0);
  port["start"]["path"] = nlohmann::json::array();
  EXPECT_FALSE(tryAdd(port));
  // A pin of an instance not drawn, or a term the box doesn't have.
  auto other = unusedInputReply(20);
  other["start"]["path"] = {9};
  EXPECT_FALSE(tryAdd(other));
  EXPECT_FALSE(tryAdd(unusedInputReply(99)));
}

TEST_F(OpenInstance, AStartPinWithNoGraphLevelForItDropsTheGraph) {
  // The box sits in a module the graph has no node for: the net is drawn
  // whole rather than split with an end on no node.
  auto start = unusedInputsBox();
  start.path       = {{8, "m"}, {2, "u2"}};
  start.pathIds    = {8, 2};
  start.pathModels = {"mod", "sub"};
  EquipotentialView::showInstance(start);
  frame(3);
  auto reply = unusedInputReply(20);
  reply["start"]["path"] = {8, 2};
  Equipotential eq = reply.get<Equipotential>();
  ASSERT_TRUE(EquipotentialView::addStartPin(reply, eq));
  EXPECT_FALSE(eq.graph.has_value());
  EXPECT_EQ(eq.occurrences.back().path, start.path);
}

namespace {

// An instance_resolved reply as protocol.py / LocalSNLProvider build it, for
// top/core/u7 (an AND2 with pins A, B, Y).
nlohmann::json resolvedU7() {
  return nlohmann::json::parse(R"({
    "response": "instance_resolved", "path": ["core", "u7"], "found": true,
    "instance": {
      "path": [["core", 5, "Core"], ["u7", 7, "AND2"]],
      "design_ref": {"db_id": 1, "library_id": 2, "design_id": 3},
      "primitive_type": "and",
      "has_instances": false, "source_loc": null,
      "terms": [{"name": "A", "child_id": 0, "direction": 0},
                {"name": "B", "child_id": 1, "direction": 0},
                {"name": "Y", "child_id": 2, "direction": 1}]
    }})");
}

} // namespace

TEST(StartInstance, ParsedFromAnInstanceResolvedReply) {
  auto start = EquipotentialView::startInstanceFromResolved(resolvedU7());
  ASSERT_TRUE(start.has_value());
  EXPECT_EQ(start->path, (InstancePath{{5, "core"}, {7, "u7"}}));
  EXPECT_EQ(pathNames(start->path), (std::vector<std::string>{"core", "u7"}));
  EXPECT_EQ(start->pathIds, (std::vector<unsigned>{5, 7}));
  EXPECT_EQ(start->pathModels, (std::vector<std::string>{"Core", "AND2"}));
  EXPECT_EQ(start->designRef.design_id, 3u);
  EXPECT_EQ(start->primitiveType, PrimitiveType::And);
  ASSERT_EQ(start->ports.size(), 3u);
  EXPECT_EQ(start->ports[2].name, "Y");
  EXPECT_EQ(start->ports[2].direction, Direction::Output);

  auto notFound = nlohmann::json::parse(R"({"response":"instance_resolved","path":["x"],"found":false})");
  EXPECT_FALSE(EquipotentialView::startInstanceFromResolved(notFound).has_value());
  auto top = nlohmann::json::parse(R"({"response":"instance_resolved","path":[],"found":true})");
  EXPECT_FALSE(EquipotentialView::startInstanceFromResolved(top).has_value());
}

TEST_F(SchematicClicks, StartInstanceIsDrawnAloneWithAllPinsOpen) {
  EquipotentialView::showInstance(*EquipotentialView::startInstanceFromResolved(resolvedU7()));
  frame(3);

  const InstanceShape* u7 = shape({{5, "core"}, {7, "u7"}});
  ASSERT_NE(u7, nullptr);
  EXPECT_FALSE(u7->partialInterface);  // its whole interface is shown
  EXPECT_EQ(u7->primitiveType, PrimitiveType::And);  // drawn as an AND gate
  for (auto name : {"A", "B", "Y"}) {
    ASSERT_NE(pin({{5, "core"}, {7, "u7"}}, name), nullptr) << name;
    EXPECT_TRUE(pin({{5, "core"}, {7, "u7"}}, name)->open) << name;
  }
  // Drawn inside its module's frame, like any traced leaf.
  bool framed = false;
  for (const auto& s : sv().instances) framed = framed || (s.isHierGroup && s.name == "core (Core)");
  EXPECT_TRUE(framed);
}

TEST_F(SchematicClicks, ClickingAStartInstancePinLoadsItsNetWithTheInstancePath) {
  EquipotentialView::showInstance(*EquipotentialView::startInstanceFromResolved(resolvedU7()));
  frame(3);
  moveTo(pinScreen({{5, "core"}, {7, "u7"}}, "Y"));
  click();

  auto reqs = sent("load_equipotential");
  ASSERT_EQ(reqs.size(), 1u);
  EXPECT_EQ(reqs[0]["path"], nlohmann::json::array({5, 7}));
  EXPECT_EQ(reqs[0]["term_id"], 2);
}

TEST_F(SchematicClicks, ResetLayoutDropsTheStartInstance) {
  EquipotentialView::showInstance(*EquipotentialView::startInstanceFromResolved(resolvedU7()));
  frame(2);
  ASSERT_NE(shape({{5, "core"}, {7, "u7"}}), nullptr);
  EquipotentialView::resetLayout();
  frame(2);
  EXPECT_EQ(shape({{5, "core"}, {7, "u7"}}), nullptr);
}

// The top design as a sheet (load_top_view): its ports are flags on the
// sheet's edges, open until a net reaches them.
std::vector<EquipotentialView::ExpandedPort> topPorts() {
  return EquipotentialView::portsFromJson(nlohmann::json::parse(R"([
    {"name": "a", "child_id": 0, "direction": 0},
    {"name": "b[0]", "child_id": 1, "direction": 0, "bit": 0},
    {"name": "y", "child_id": 2, "direction": 1}])"));
}

const InstanceShape* portFlag(const SchematicView& sv, const std::string& name) {
  for (const auto& s : sv.instances)
    if (s.modelName == "port" && !s.ports.empty() && s.ports[0].name == name) return &s;
  return nullptr;
}

TEST_F(SchematicClicks, TopPortsAreOpenFlagsInputsLeftOutputsRight) {
  EquipotentialView::showTopPorts(topPorts());
  EXPECT_TRUE(EquipotentialView::hasStartShapes());
  frame(3);
  for (auto name : {"a", "b[0]", "y"}) {
    const InstanceShape* f = portFlag(sv(), name);
    ASSERT_NE(f, nullptr) << name;
    EXPECT_TRUE(f->ports[0].open) << name;
  }
  EXPECT_LT(portFlag(sv(), "a")->x, portFlag(sv(), "y")->x);
  EXPECT_NE(portFlag(sv(), "a")->y, portFlag(sv(), "b[0]")->y);  // stacked, not on top of each other

  EquipotentialView::resetLayout();
  EXPECT_FALSE(EquipotentialView::hasStartShapes());
  frame(2);
  EXPECT_EQ(portFlag(sv(), "a"), nullptr);
}

TEST_F(SchematicClicks, ClickingAnOpenTopPortLoadsItsNetWithTheTopPath) {
  EquipotentialView::showTopPorts(topPorts());
  frame(3);
  const InstanceShape* b0 = portFlag(sv(), "b[0]");
  ASSERT_NE(b0, nullptr);
  const ImVec2 at = portAnchor(*b0, b0->ports[0]);
  moveTo(toScreen(ImVec2(at.x - 4.f, at.y)));  // on the input flag's body
  click();

  auto reqs = sent("load_equipotential");
  ASSERT_EQ(reqs.size(), 1u);
  EXPECT_EQ(reqs[0]["path"], nlohmann::json::array());
  EXPECT_EQ(reqs[0]["term_id"], 1);
  EXPECT_EQ(reqs[0]["bit"], 0);
  frame();
  EXPECT_TRUE(portFlag(sv(), "b[0]")->ports[0].pending);  // filled while it loads
}

TEST_F(SchematicClicks, ANetReachingATopPortReplacesItsOpenFlag) {
  EquipotentialView::showTopPorts(topPorts());
  Equipotential e{true, {}, {}};
  e.terms.push_back(BitTerm{"a", 0, Direction::Input, std::nullopt});
  e.occurrences.push_back(occ("u1", 1, "A", 10, Direction::Input, 1));
  add(e);
  frame(3);
  int flagsA = 0;
  for (const auto& s : sv().instances)
    if (s.modelName == "port" && !s.ports.empty() && s.ports[0].name == "a") ++flagsA;
  EXPECT_EQ(flagsA, 1);                                // one flag, wired
  EXPECT_FALSE(portFlag(sv(), "a")->ports[0].open);
  EXPECT_TRUE(portFlag(sv(), "y")->ports[0].open);     // the others still open
  ASSERT_EQ(sv().routes.size(), 1u);
}

TEST_F(SchematicClicks, AClickOnATopBusLoadsEveryBitAndADoubleClickShowsThem) {
  EquipotentialView::showTopPorts(EquipotentialView::portsFromJson(nlohmann::json::parse(R"([
    {"name": "d[0]", "child_id": 4, "direction": 0, "bit": 0},
    {"name": "d[1]", "child_id": 4, "direction": 0, "bit": 1},
    {"name": "d[2]", "child_id": 4, "direction": 0, "bit": 2},
    {"name": "d[3]", "child_id": 4, "direction": 0, "bit": 3}])")));
  frame(3);
  const InstanceShape* bus = portFlag(sv(), "d[3:0]");
  ASSERT_NE(bus, nullptr);
  EXPECT_TRUE(bus->ports[0].isBus);
  EXPECT_EQ(portFlag(sv(), "d[0]"), nullptr);

  // A click loads every bit's net, and the flag stays one...
  const ImVec2 at = portAnchor(*bus, bus->ports[0]);
  moveTo(toScreen(ImVec2(at.x - 4.f, at.y)));  // on the input flag's body
  click();
  frame();
  auto reqs = sent("load_equipotential");
  ASSERT_EQ(reqs.size(), 4u);
  for (int b = 0; b < 4; ++b) {
    EXPECT_EQ(reqs[size_t(b)]["path"], nlohmann::json::array());
    EXPECT_EQ(reqs[size_t(b)]["term_id"], 4);
    EXPECT_EQ(reqs[size_t(b)]["bit"], b);
  }
  EXPECT_NE(portFlag(sv(), "d[3:0]"), nullptr);
  EXPECT_EQ(portFlag(sv(), "d[0]"), nullptr);

  // ...also once the nets are drawn, bit for bit into one bus pin: every
  // bit's wire reaches it, one bus wire.
  for (int b = 0; b < 4; ++b) {
    Equipotential e{true, {}, {}};
    e.terms.push_back(BitTerm{"d", 4, Direction::Input, b});
    e.occurrences.push_back(occ("u1", 1, "A", 10, Direction::Input, 4, b));
    add(e);
  }
  frame(3);
  bus = portFlag(sv(), "d[3:0]");
  ASSERT_NE(bus, nullptr);
  EXPECT_FALSE(bus->ports[0].open);
  EXPECT_EQ(portFlag(sv(), "d[2]"), nullptr);
  ASSERT_EQ(sv().nets.size(), 1u);
  EXPECT_EQ(sv().nets[0].srcInstance, bus->id);
  EXPECT_TRUE(sv().nets[0].isBus);

  // A double-click shows the bits, one flag each...
  frame(30);  // long after the click above
  const ImVec2 at2 = portAnchor(*bus, bus->ports[0]);
  moveTo(toScreen(ImVec2(at2.x - 4.f, at2.y)));  // on the input flag's body
  doubleClick();
  frame();
  EXPECT_EQ(portFlag(sv(), "d[3:0]"), nullptr);
  for (auto name : {"d[0]", "d[1]", "d[2]", "d[3]"}) ASSERT_NE(portFlag(sv(), name), nullptr) << name;
  // ...stacked together, under one bracket named after the bus.
  ASSERT_EQ(sv().portBrackets.size(), 1u);
  EXPECT_EQ(sv().portBrackets[0].label, "d[3:0]");
  EXPECT_TRUE(sv().portBrackets[0].isInput);
  EXPECT_EQ(sv().portBrackets[0].flagIds.size(), 4u);
  std::vector<float> flagYs;
  for (auto name : {"d[0]", "d[1]", "d[2]", "d[3]"}) flagYs.push_back(portFlag(sv(), name)->y);
  std::sort(flagYs.begin(), flagYs.end());
  for (size_t i = 1; i < flagYs.size(); ++i) EXPECT_FLOAT_EQ(flagYs[i] - flagYs[i - 1], SchematicLayout::kPinPitch);
  // The bus's name runs along the bracket, turned, in exports too.
  const std::string svg = EquipotentialView::exportSvg();
  const size_t name = svg.find(">d[3:0]</text>");
  ASSERT_NE(name, std::string::npos);
  EXPECT_NE(svg.rfind("transform=\"rotate(-90 ", name), std::string::npos);

  // ...and a double-click on one merges them back.
  EquipotentialView::fitView();  // the bits spread past the canvas
  frame(30);
  const InstanceShape* d2 = portFlag(sv(), "d[2]");
  const ImVec2 at3 = portAnchor(*d2, d2->ports[0]);
  moveTo(toScreen(ImVec2(at3.x - 4.f, at3.y)));  // on the input flag's body
  doubleClick();
  frame();
  EXPECT_NE(portFlag(sv(), "d[3:0]"), nullptr);
  EXPECT_EQ(portFlag(sv(), "d[2]"), nullptr);
  EXPECT_TRUE(sv().portBrackets.empty());
  EXPECT_EQ(sent("load_equipotential").size(), 4u);  // nothing more to load
}

// A top-level bus whose bits lead to different pins isn't one flag: their
// wires would be one tree from it, drawn as if the nets were joined. Each
// bit gets its own flag, bracketed together.
TEST_F(SchematicClicks, ATopBusWhoseBitsGoApartIsAFlagPerBit) {
  for (int b = 0; b < 2; ++b) {
    Equipotential e{true, {}, {}};
    e.terms.push_back(BitTerm{"d", 4, Direction::Input, b});
    e.occurrences.push_back(occ("u" + std::to_string(b), unsigned(b + 1), "A", 10, Direction::Input, 1));
    add(e);
  }
  frame(3);
  EXPECT_EQ(portFlag(sv(), "d[1:0]"), nullptr);
  const InstanceShape* d0 = portFlag(sv(), "d[0]");
  const InstanceShape* d1 = portFlag(sv(), "d[1]");
  ASSERT_NE(d0, nullptr);
  ASSERT_NE(d1, nullptr);
  ASSERT_EQ(sv().routes.size(), 2u);  // a wire tree per bit
  ASSERT_EQ(sv().portBrackets.size(), 1u);
  EXPECT_EQ(sv().portBrackets[0].label, "d[1:0]");
}

TEST_F(SchematicClicks, AWiredBitStaysInItsBusFlag) {
  EquipotentialView::showTopPorts(EquipotentialView::portsFromJson(nlohmann::json::parse(R"([
    {"name": "d[0]", "child_id": 4, "direction": 0, "bit": 0},
    {"name": "d[1]", "child_id": 4, "direction": 0, "bit": 1},
    {"name": "d[2]", "child_id": 4, "direction": 0, "bit": 2}])")));
  Equipotential e{true, {}, {}};
  e.terms.push_back(BitTerm{"d", 4, Direction::Input, 1});
  e.occurrences.push_back(occ("u1", 1, "A", 10, Direction::Input, 1));
  add(e);
  frame(3);
  EXPECT_EQ(portFlag(sv(), "d[1]"), nullptr);
  const InstanceShape* bus = portFlag(sv(), "d[2:0]");  // one flag, every bit
  ASSERT_NE(bus, nullptr);
  EXPECT_TRUE(bus->ports[0].open);                      // bits 0 and 2 to load
  ASSERT_EQ(sv().nets.size(), 1u);                      // bit 1's wire, from it
  EXPECT_EQ(sv().nets[0].srcInstance, bus->id);

  const ImVec2 at = portAnchor(*bus, bus->ports[0]);
  moveTo(toScreen(ImVec2(at.x - 4.f, at.y)));  // on the input flag's body
  click();
  auto reqs = sent("load_equipotential");
  ASSERT_EQ(reqs.size(), 2u);
  EXPECT_EQ(reqs[0]["bit"], 0);
  EXPECT_EQ(reqs[1]["bit"], 2);
}

// An escaped instance name can contain '/': the top-level instance "a/b" and
// instance b inside a are two boxes, and each click reports its own path.
TEST_F(SchematicClicks, NamesContainingSlashesStayOneLevel) {
  Equipotential e{true, {}, {}};
  InstTermOccurrence drv = occ("a/b", 1, "Q", 10, Direction::Output, 1);
  InstTermOccurrence rcv = occ("a", 2, "A", 20, Direction::Input, 3);
  rcv.path       = {{2, "a"}, {3, "b"}};
  rcv.pathIds    = {2, 3};
  rcv.pathModels = {"", ""};
  e.occurrences  = {drv, rcv};
  add(e);
  frame(3);

  const InstanceShape* flat   = shape({{1, "a/b"}});
  const InstanceShape* nested = shape({{2, "a"}, {3, "b"}});
  ASSERT_NE(flat, nullptr);
  ASSERT_NE(nested, nullptr);
  EXPECT_NE(flat->id, nested->id);

  moveTo(boxCenterScreen(InstancePath{{1, "a/b"}}));
  click();
  EXPECT_TRUE(SelectionStore::isSelected(InstancePath{{1, "a/b"}}));

  moveTo(toScreen(ImVec2(nested->x + nested->w * 0.5f, nested->y + nested->h * 0.5f)));
  doubleClick();
  auto reqs = sent("expand_instance_terms");
  ASSERT_EQ(reqs.size(), 1u);
  EXPECT_EQ(readPath(reqs[0], "instance_path", "instance_id_path"), (InstancePath{{2, "a"}, {3, "b"}}));
  EXPECT_TRUE(SelectionStore::isSelected(InstancePath{{2, "a"}, {3, "b"}}));
}

// Anonymous instances all have the name "": two anonymous siblings are two
// boxes, each click selects its own, and requests about one carry its ids.
TEST_F(SchematicClicks, AnonymousSiblingsAreSeparateBoxes) {
  Equipotential e{true, {}, {}};
  e.occurrences.push_back(occ("", 4, "Q", 10, Direction::Output, 1));
  e.occurrences.push_back(occ("", 5, "A", 20, Direction::Input, 3));
  add(e);
  frame(3);

  const InstanceShape* a4 = shape({{4, ""}});
  const InstanceShape* a5 = shape({{5, ""}});
  ASSERT_NE(a4, nullptr);
  ASSERT_NE(a5, nullptr);
  EXPECT_NE(a4->id, a5->id);
  EXPECT_EQ(a5->name, "<#5>");

  moveTo(boxCenterScreen({{5, ""}}));
  click();
  EXPECT_TRUE(SelectionStore::isSelected(InstancePath{{5, ""}}));
  EXPECT_FALSE(SelectionStore::isSelected(InstancePath{{4, ""}}));

  doubleClick();  // a5 shows 1 of its 3 pins
  auto reqs = sent("expand_instance_terms");
  ASSERT_EQ(reqs.size(), 1u);
  EXPECT_EQ(reqs[0]["instance_id_path"], nlohmann::json::array({5}));
  EXPECT_EQ(reqs[0]["instance_path"], nlohmann::json::array({""}));

  // The reply, tagged with the echoed ids, expands a5 and not a4.
  EquipotentialView::applyInstanceExpansion(
      *readPath(reqs[0], "instance_path", "instance_id_path"),
      {{"A", Direction::Input, 20, std::nullopt},
       {"B", Direction::Input, 21, std::nullopt},
       {"Y", Direction::Output, 22, std::nullopt}});
  frame(2);
  EXPECT_NE(pin({{5, ""}}, "B"), nullptr);
  EXPECT_EQ(pin({{4, ""}}, "B"), nullptr);
}

TEST_F(SchematicClicks, ClickingABoxSelectsItAndDrawsItSelected) {
  showFirstNet();
  moveTo(boxCenterScreen({{2, "u2"}}));
  click();
  EXPECT_TRUE(SelectionStore::isSelected(InstancePath{{2, "u2"}}));
  EXPECT_EQ(SelectionStore::origin(), SelectionStore::Origin::Schematic);
  frame();
  EXPECT_TRUE(shape({{2, "u2"}})->selected);
  EXPECT_FALSE(shape({{1, "u1"}})->selected);
}

TEST_F(SchematicClicks, ClickingAPinDoesNotChangeTheSelection) {
  showFirstNet();
  expandU2();
  moveTo(pinScreen({{2, "u2"}}, "B"));
  click();
  EXPECT_FALSE(SelectionStore::hasSelection());
}

// The middle of the route's longest segment, on screen: a point on its wires
// away from the pins.
static ImVec2 wireScreen(const SchematicView& sv, const SchematicView::NetRoute& r) {
  const SchematicLayout::RouteSegment* best = nullptr;
  auto len = [](const SchematicLayout::RouteSegment& s) {
    return std::abs(s.b.x - s.a.x) + std::abs(s.b.y - s.a.y);
  };
  for (const auto& s : r.segments)
    if (!best || len(s) > len(*best)) best = &s;
  EXPECT_NE(best, nullptr);
  if (!best) return ImVec2();
  ImVec2 mid((best->a.x + best->b.x) * 0.5f, (best->a.y + best->b.y) * 0.5f);
  return sv.worldToScreen(mid, EquipotentialView::canvasOriginForTesting(), ImVec2());
}

TEST_F(SchematicClicks, ClickingAWireSelectsItsNetAndDrawsItSelected) {
  showFirstNet();
  ASSERT_EQ(sv().routes.size(), 1u);
  const SchematicNetRef net{{{1, "u1"}}, "Q", false};
  EXPECT_EQ(sv().routes[0].ref, net);
  moveTo(wireScreen(sv(), sv().routes[0]));
  click();
  EXPECT_TRUE(SelectionStore::isNetSelected(net));
  EXPECT_FALSE(SelectionStore::hasSelection());
  frame();
  EXPECT_TRUE(sv().routes[0].selected);
  // Nothing is asked of the provider: a net selection stays in the view.
  EXPECT_TRUE(sent("load_equipotential").empty());
}

namespace {
// The top-level port t, into the module c (c's net is i, id 1) to the gate
// g0 in it: with Show Hierarchy, a wire at the top and one inside c's frame.
Equipotential portIntoFrame() {
  return nlohmann::json::parse(R"({
    "response": "equipotential_response", "found": true,
    "terms": [{"name": "t", "child_id": 0, "direction": 0, "net": "t", "net_id": 0}],
    "occurrences": [{"path": [["c", 4, "cg"], ["g0", 6, "BUF"]], "name": "I", "child_id": 0,
                     "direction": 0, "primitive_type": "buf", "bit_term_count": 2,
                     "net": "i", "net_id": 1}],
    "graph": {
      "nodes": [{"path": [], "net": "t", "net_id": 0, "occurrences": [], "terms": [0]},
                {"path": [["c", 4, "cg"]], "net": "i", "net_id": 1, "occurrences": [0], "terms": []}],
      "edges": [{"kind": "port", "from": 0, "to": 1,
                 "pin": {"path": [["c", 4, "cg"]], "name": "i", "child_id": 0, "direction": 0}}]}
  })").get<Equipotential>();
}
}  // namespace

TEST_F(SchematicClicks, EachWireKnowsTheNetItDrawsInItsOwnDesign) {
  Equipotential e = portIntoFrame();
  add(e);
  frame(3);
  ASSERT_EQ(sv().routes.size(), 2u);
  std::vector<NetAddress> nets;
  for (const auto& r : sv().routes) {
    ASSERT_TRUE(r.net.has_value()) << r.netName;
    nets.push_back(*r.net);
  }
  const NetAddress top{{}, 0, std::nullopt}, inC{{{4, "c"}}, 1, std::nullopt};
  EXPECT_NE(std::find(nets.begin(), nets.end(), top), nets.end());
  EXPECT_NE(std::find(nets.begin(), nets.end(), inC), nets.end());
}

TEST_F(SchematicClicks, RightClickingAWireInAFrameOffersItsNetNotTheFrame) {
  Equipotential e = portIntoFrame();
  add(e);
  frame(3);
  const SchematicView::NetRoute* inner = nullptr;
  for (const auto& r : sv().routes)
    if (r.net && !r.net->path.empty()) inner = &r;
  ASSERT_NE(inner, nullptr);
  const SchematicNetRef ref = inner->ref;
  const ImVec2 at = wireScreen(sv(), *inner);

  // Clicks the menu's row `row` (0: the net's name, 1: Go to Driver,
  // 2: Select Across Hierarchy, 3: Show Sources, 4: Show Properties) after a right-click on the wire.
  auto menuRow = [&](int row) {
    moveTo(at);
    ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Right, true);
    frame();
    ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Right, false);
    frame();
    ImGuiContext& g = *ImGui::GetCurrentContext();
    ASSERT_FALSE(g.OpenPopupStack.empty());
    ImGuiWindow* popup = g.OpenPopupStack.back().Window;
    ASSERT_NE(popup, nullptr);
    const float rowH = ImGui::GetFontSize() + g.Style.ItemSpacing.y;
    moveTo(ImVec2(popup->DC.CursorStartPos.x + 20.f,
                  popup->DC.CursorStartPos.y + rowH * (float(row) + 0.5f)));
    click();
  };
  menuRow(3);
  EXPECT_TRUE(SelectionStore::isNetSelected(ref));
  EXPECT_FALSE(SelectionStore::hasSelection());  // not the frame
  const auto sources = sent("get_sources");
  ASSERT_EQ(sources.size(), 1u);
  EXPECT_EQ(sources[0]["kind"], "net");
  EXPECT_EQ(sources[0]["id_path"], nlohmann::json::array({4}));
  EXPECT_EQ(sources[0]["net_id"], 1);
  EXPECT_FALSE(sources[0].contains("bit"));

  menuRow(4);
  const auto props = sent("get_properties");
  ASSERT_EQ(props.size(), 1u);
  EXPECT_EQ(props[0]["kind"], "net");
  EXPECT_EQ(props[0]["id_path"], nlohmann::json::array({4}));
  EXPECT_EQ(props[0]["net_id"], 1);

  // Across the hierarchy, and back to the module's net.
  menuRow(2);
  EXPECT_TRUE(SelectionStore::isWholeNet());
  frame();
  for (const auto& r : sv().routes) EXPECT_TRUE(r.selected);
  menuRow(2);
  EXPECT_FALSE(SelectionStore::isWholeNet());
  EXPECT_TRUE(SelectionStore::isNetSelected(ref));
}

TEST_F(SchematicClicks, CtrlClickSelectsANetAcrossTheHierarchy) {
  Equipotential e = portIntoFrame();
  add(e);
  Equipotential other{true, {}, {}};
  other.occurrences.push_back(occ("u1", 1, "Q", 10, Direction::Output, 1));
  other.occurrences.push_back(occ("u2", 2, "A", 20, Direction::Input, 2));
  add(other);
  frame(3);
  ASSERT_EQ(sv().routes.size(), 3u);
  auto inC = [&]() -> const SchematicView::NetRoute& {
    for (const auto& r : sv().routes)
      if (r.net && !r.net->path.empty()) return r;
    ADD_FAILURE();
    return sv().routes[0];
  };
  auto selected = [&] {
    return std::count_if(sv().routes.begin(), sv().routes.end(), [](const auto& r) { return r.selected; });
  };
  moveTo(wireScreen(sv(), inC()));
  click();
  frame();
  EXPECT_EQ(selected(), 1);  // the net inside c only
  EXPECT_TRUE(inC().selected && inC().driverMark);
  EXPECT_FALSE(sent("net_selected").back().contains("equipotential"));

  frame(30);  // no double-click
  // Cmd on macOS, where ImGui swaps the two (and Ctrl+click right-clicks).
  const ImGuiKey mod = ImGui::GetIO().ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl;
  ImGui::GetIO().AddKeyEvent(mod, true);
  frame();
  click();
  ImGui::GetIO().AddKeyEvent(mod, false);
  frame();
  EXPECT_TRUE(SelectionStore::isWholeNet());
  EXPECT_EQ(selected(), 2);  // on both sides of c's frame, not the other net
  EXPECT_TRUE(inC().selected);
  // Ringed at its driver only, the port t.
  for (const auto& r : sv().routes) EXPECT_EQ(r.driverMark, r.ref.port) << r.ref.pin;
  EXPECT_EQ(sent("net_selected").back()["equipotential"], true);
}

// A drag with any button pans by exactly what the mouse moved, and is never
// a click: no pin's net is loaded, nothing is selected, no menu opens.
TEST_F(SchematicClicks, DraggingWithAnyButtonPansAndIsNotAClick) {
  showFirstNet();
  expandU2();
  for (ImGuiMouseButton b : {ImGuiMouseButton_Left, ImGuiMouseButton_Right, ImGuiMouseButton_Middle})
    for (bool onPin : {true, false}) {
      const ImVec2 at = onPin ? pinScreen({{2, "u2"}}, "B") : boxCenterScreen({{2, "u2"}});
      moveTo(at);
      const ImVec2 before = sv().transform.offset;
      ImGui::GetIO().AddMouseButtonEvent(b, true);
      frame();
      for (int i = 1; i <= 5; ++i) moveTo(ImVec2(at.x + 4.f * i, at.y - 3.f * i));
      EXPECT_TRUE(sv().panning());
      ImGui::GetIO().AddMouseButtonEvent(b, false);
      frame(2);
      EXPECT_FALSE(sv().panning());
      EXPECT_NEAR((before.x - sv().transform.offset.x) * sv().transform.scale, 20.f, 0.1f) << b;
      EXPECT_NEAR((before.y - sv().transform.offset.y) * sv().transform.scale, -15.f, 0.1f) << b;
      EXPECT_TRUE(ImGui::GetCurrentContext()->OpenPopupStack.empty()) << b;
    }
  EXPECT_TRUE(sent("load_equipotential").empty());
  EXPECT_FALSE(SelectionStore::hasSelection());

  // A click still acts, once its button is released.
  moveTo(pinScreen({{2, "u2"}}, "B"));
  ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, true);
  frame();
  EXPECT_TRUE(sent("load_equipotential").empty());
  ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
  frame();
  EXPECT_EQ(sent("load_equipotential").size(), 1u);
}

TEST_F(SchematicClicks, SelectingAnInstanceDropsTheNetSelectionAndBack) {
  showFirstNet();
  moveTo(wireScreen(sv(), sv().routes[0]));
  click();
  ASSERT_TRUE(SelectionStore::hasNetSelection());

  moveTo(boxCenterScreen({{2, "u2"}}));
  click();
  EXPECT_TRUE(SelectionStore::isSelected(InstancePath{{2, "u2"}}));
  EXPECT_FALSE(SelectionStore::hasNetSelection());
  frame();
  EXPECT_FALSE(sv().routes[0].selected);

  moveTo(wireScreen(sv(), sv().routes[0]));
  click();
  EXPECT_TRUE(SelectionStore::hasNetSelection());
  EXPECT_FALSE(SelectionStore::hasSelection());
  frame();
  EXPECT_FALSE(shape({{2, "u2"}})->selected);
}

TEST_F(SchematicClicks, ANetFromATopLevelPortIsNamedByThePort) {
  Equipotential e{true, {}, {}};
  e.terms.push_back(BitTerm{"a", 0, Direction::Input, std::nullopt});
  e.occurrences.push_back(occ("u1", 1, "A", 10, Direction::Input, 1));
  add(e);
  frame(3);
  ASSERT_EQ(sv().routes.size(), 1u);
  EXPECT_EQ(sv().routes[0].ref, (SchematicNetRef{{}, "a", true}));
}

TEST_F(SchematicClicks, ClickingAPinStillRunsItsActionNotANetSelection) {
  showFirstNet();
  expandU2();
  moveTo(pinScreen({{2, "u2"}}, "A"));  // the wire ends on it
  click();
  EXPECT_FALSE(SelectionStore::hasNetSelection());
}

TEST_F(SchematicClicks, ExportKeepsTheNetSelection) {
  showFirstNet();
  SelectionStore::selectNet(sv().routes[0].ref);
  moveTo(ImVec2(5.f, 5.f));  // nothing hovered
  frame();
  ASSERT_TRUE(sv().routes[0].selected);
  const std::string svg = EquipotentialView::exportSvg();
  EXPECT_NE(svg.find("rgb(20,110,235)"), std::string::npos);  // the halo
}

TEST_F(SchematicClicks, ASelectionMadeElsewhereIsDrawnInTheSchematic) {
  showFirstNet();
  SelectionStore::select(InstancePath{{1, "u1"}}, SelectionStore::Origin::Host);
  frame();
  EXPECT_TRUE(shape({{1, "u1"}})->selected);
}

// Instance names are part of the layout: the long register names of a
// synthesized design never run into a neighbor's box, its name or a wire.
namespace {

bool overlapRect(const SchematicLayout::RouteRect& a, const SchematicLayout::RouteRect& b) {
  return a.x0 < b.x1 && b.x0 < a.x1 && a.y0 < b.y1 && b.y0 < a.y1;
}

void expectNamesClear(const SchematicView& sv) {
  using SchematicLayout::RouteRect;
  std::vector<std::pair<const InstanceShape*, RouteRect>> names, boxes;
  for (const auto& s : sv.instances) {
    if (s.isHierGroup || s.w <= 0.f || s.h <= 0.f) continue;
    boxes.push_back({&s, RouteRect{s.x, s.y, s.x + s.w, s.y + s.h}});
    if (auto r = SchematicLayout::nameRect(s, instanceNameWidth)) names.push_back({&s, *r});
  }
  ASSERT_FALSE(names.empty());
  for (const auto& [owner, name] : names) {
    for (const auto& [s, box] : boxes)
      EXPECT_FALSE(overlapRect(name, box)) << owner->name << "'s name over " << s->name;
    for (const auto& [s, other] : names)
      if (s != owner) EXPECT_FALSE(overlapRect(name, other)) << owner->name << " / " << s->name;
    for (const auto& route : sv.routes)
      for (const auto& seg : route.segments) {
        const RouteRect r{std::min(seg.a.x, seg.b.x) + 0.5f, std::min(seg.a.y, seg.b.y) - 0.5f,
                          std::max(seg.a.x, seg.b.x) - 0.5f, std::max(seg.a.y, seg.b.y) + 0.5f};
        EXPECT_FALSE(overlapRect(name, r)) << "a wire through " << owner->name << "'s name";
      }
  }
}

// The fan-in cone of the README demo: three flops with long names in one
// column, each feeding a gate with a short one.
void addFlopCone(std::vector<Equipotential>& out, const std::vector<std::string>& prefix) {
  auto at = [&](const std::string& name, unsigned id, const std::string& term, unsigned termId,
                Direction dir) {
    InstTermOccurrence o = occ(name, id, term, termId, dir, 3);
    unsigned pid = 900;
    InstancePath path;
    for (const auto& p : prefix) path.push_back({pid++, p});
    path.push_back({id, name});
    o.path = path;
    o.pathIds.clear();
    for (const auto& ref : path) o.pathIds.push_back(ref.id);
    o.pathModels.assign(path.size(), "");
    return o;
  };
  auto net = [&](std::vector<InstTermOccurrence> occs) {
    Equipotential e{true, {}, {}};
    e.occurrences = std::move(occs);
    out.push_back(std::move(e));
  };
  net({at("buffer_1.Queue._T_1$_SDFFE_PP0P_", 1, "Q", 10, Direction::Output),
       at("_2678_", 2, "A", 20, Direction::Input)});
  net({at("buffer_1.Queue.value$_SDFFE_PP0P_", 3, "Q", 30, Direction::Output),
       at("_2178_", 4, "A", 40, Direction::Input)});
  net({at("buffer_1.Queue.value_1$_SDFFE_PP0P_", 5, "Q", 50, Direction::Output),
       at("_2177_", 6, "A", 60, Direction::Input)});
  net({at("_2177_", 6, "Z", 61, Direction::Output), at("_2178_", 4, "B", 41, Direction::Input)});
  net({at("_2678_", 2, "ZN", 21, Direction::Output), at("_2679_", 7, "A1", 70, Direction::Input)});
  net({at("_2178_", 4, "Z", 42, Direction::Output), at("_2679_", 7, "A2", 71, Direction::Input)});
}

} // namespace

TEST_F(SchematicClicks, LongInstanceNamesNeverOverlapAnything) {
  std::vector<Equipotential> cone;
  addFlopCone(cone, {});
  for (auto& e : cone) add(std::move(e));
  frame(3);
  expectNamesClear(sv());
}

TEST_F(SchematicClicks, LongLeafNamesInsideAModuleFrameNeverOverlapAnything) {
  std::vector<Equipotential> cone;
  addFlopCone(cone, {"core"});
  for (auto& e : cone) add(std::move(e));
  frame(3);
  bool framed = false;
  for (const auto& s : sv().instances) framed |= s.isHierGroup;
  ASSERT_TRUE(framed);
  expectNamesClear(sv());
}

// Two traces overlaid: trace A is u0.Y -> u1.A, u1.Y -> u3.A; trace B is
// u0.Y -> u2.A, u2.Y -> u3.B. Both go through u0's output net (listed once
// per trace, each with the receiver it entered through, so the two copies
// merge into one wire tree) and meet at u3.
class TraceOverlay : public SchematicClicks {
 protected:
  void SetUp() override {
    SchematicClicks::SetUp();
    TraceStore::clear();
    a = TraceStore::begin("u1/A");
    b = TraceStore::begin("u2/B");
    auto net = [](const std::string& drv, unsigned drvId, const std::string& rcv, unsigned rcvId,
                  const std::string& pin, unsigned pinId, int trace) {
      Equipotential e{true, {}, {}};
      e.occurrences.push_back(occ(drv, drvId, "Y", 9, Direction::Output, 3));
      e.occurrences.push_back(occ(rcv, rcvId, pin, pinId, Direction::Input, 3));
      e.traceIds = {trace};
      return e;
    };
    add(net("u1", 1, "u3", 3, "A", 20, a));
    add(net("u0", 0, "u1", 1, "A", 20, a));
    add(net("u2", 2, "u3", 3, "B", 21, b));
    add(net("u0", 0, "u2", 2, "A", 20, b));
    frame(3);
  }
  void TearDown() override {
    TraceStore::clear();
    SchematicClicks::TearDown();
  }

  // Instance `id` of the top design, named "u<id>".
  static InstancePath u(unsigned id) { return {{id, "u" + std::to_string(id)}}; }

  // The color of the routed tree driven by u<id>.Y.
  ImU32 routeColorFrom(unsigned id) const {
    const SchematicView::NetRoute* r = routeFrom(id);
    return r ? r->color : 0;
  }

  // The routed tree driven by u<id>.Y.
  const SchematicView::NetRoute* routeFrom(unsigned id) const {
    const InstanceShape* s = shape(u(id));
    const Port* y = pin(u(id), "Y");
    if (!s || !y) return nullptr;
    ImVec2 at = portAnchor(*s, *y);
    for (const auto& r : sv().routes)
      for (const auto& seg : r.segments)
        for (ImVec2 p : {seg.a, seg.b})
          if (std::abs(p.x - at.x) < 0.5f && std::abs(p.y - at.y) < 0.5f) return &r;
    ADD_FAILURE() << "no route from u" << id << ".Y";
    return nullptr;
  }

  int a = 0, b = 0;
};

TEST_F(TraceOverlay, EachTraceIsDrawnInItsColorAndSharedWiresInTheConvergenceColor) {
  EXPECT_EQ(routeColorFrom(1), TraceStore::color(a));
  EXPECT_EQ(routeColorFrom(2), TraceStore::color(b));
  EXPECT_EQ(routeColorFrom(0), TraceStore::convergenceColor());
}

// The shared tree is striped in the colors of the traces sharing it, in
// trace order; a tree on one trace isn't striped.
TEST_F(TraceOverlay, SharedWiresAreStripedInTheirTracesColors) {
  ASSERT_NE(routeFrom(0), nullptr);
  EXPECT_EQ(routeFrom(0)->stripeColors,
            (std::vector<ImU32>{TraceStore::color(a), TraceStore::color(b)}));
  ASSERT_NE(routeFrom(1), nullptr);
  EXPECT_TRUE(routeFrom(1)->stripeColors.empty());

  TraceStore::setVisible(b, false);
  frame(2);
  EXPECT_TRUE(routeFrom(0)->stripeColors.empty());
}

// One net on two traces, but trace B's reply listed only u0 -> u1 (it
// entered through u1.A): u2, another reader of the net, isn't on trace B.
TEST_F(SchematicClicks, OnlyGatesBothTracesListedAreConvergencePoints) {
  TraceStore::clear();
  int a = TraceStore::begin("net");
  int b = TraceStore::begin("u1/A");
  auto u = [](unsigned id) { return InstancePath{{id, "u" + std::to_string(id)}}; };
  Equipotential e{true, {}, {}};
  e.occurrences.push_back(occ("u0", 0, "Y", 9, Direction::Output, 3));
  e.occurrences.push_back(occ("u1", 1, "A", 20, Direction::Input, 3));
  e.occurrences.push_back(occ("u2", 2, "A", 20, Direction::Input, 3));
  e.traceIds = {a, b};
  e.traceInstances[a] = {u(0), u(1), u(2)};
  e.traceInstances[b] = {u(0), u(1)};
  add(e);
  frame(3);

  ASSERT_NE(shape(u(2)), nullptr);
  EXPECT_EQ(shape(u(0))->diagOutline, TraceStore::convergenceColor());
  EXPECT_EQ(shape(u(1))->diagOutline, TraceStore::convergenceColor());
  EXPECT_EQ(shape(u(2))->diagOutline, 0u);
  TraceStore::clear();
}

TEST_F(TraceOverlay, AGateBothTracesReachIsOutlined) {
  ASSERT_NE(shape(u(3)), nullptr);
  EXPECT_EQ(shape(u(3))->diagOutline, TraceStore::convergenceColor());
  EXPECT_EQ(shape(u(0))->diagOutline, TraceStore::convergenceColor());
  EXPECT_EQ(shape(u(1))->diagOutline, 0u);
}

// Hiding a trace keeps its nets in the layout (nothing moves) but faint, and
// what it shared with the other trace is that trace's alone again.
TEST_F(TraceOverlay, HidingATraceFadesItWithoutMovingAnything) {
  const ImVec2 before(shape(u(2))->x, shape(u(2))->y);
  TraceStore::setVisible(b, false);
  frame(2);

  EXPECT_EQ(shape(u(2))->x, before.x);
  EXPECT_EQ(shape(u(2))->y, before.y);
  EXPECT_LT(routeColorFrom(2) >> IM_COL32_A_SHIFT & 0xFF, 255u);
  EXPECT_EQ(routeColorFrom(0), TraceStore::color(a));
  EXPECT_EQ(shape(u(3))->diagOutline, 0u);
}

// A net that isn't on any trace keeps the plain wire color.
TEST_F(SchematicClicks, ANetShownOnItsOwnIsNotColored) {
  showFirstNet();
  ASSERT_EQ(sv().routes.size(), 1u);
  EXPECT_EQ(sv().routes[0].color, NetWire{}.color);
}

TEST_F(SchematicClicks, EmptySchematicExportsNothing) {
  frame();
  EXPECT_EQ(EquipotentialView::exportSvg(), "");
}

TEST_F(SchematicClicks, ExportsTheWholeSheetAsSvgWithRealText) {
  showFirstNet();
  const std::string svg = EquipotentialView::exportSvg();
  ASSERT_FALSE(svg.empty());
  EXPECT_EQ(svg.rfind("<?xml", 0), 0u);
  EXPECT_NE(svg.find("<svg xmlns=\"http://www.w3.org/2000/svg\""), std::string::npos);
  EXPECT_EQ(svg.substr(svg.size() - 7), "</svg>\n");
  // Names are text, pinned to the width the layout measured.
  EXPECT_NE(svg.find(">u1</text>"), std::string::npos);
  EXPECT_NE(svg.find(">u2</text>"), std::string::npos);
  EXPECT_NE(svg.find("textLength=\""), std::string::npos);

  // The sheet is the schematic's bounds plus the margin, whatever the zoom.
  ImVec2 lo, hi;
  ASSERT_TRUE(sv().computeWorldBounds(lo, hi));
  char size[96];
  std::snprintf(size, sizeof(size), "viewBox=\"0 0 %g %g\"",
                std::round((hi.x - lo.x + 48.f) * 100.f) / 100.f,
                std::round((hi.y - lo.y + 48.f) * 100.f) / 100.f);
  EXPECT_NE(svg.find(size), std::string::npos) << size;
}

TEST_F(SchematicClicks, ExportLeavesOutHoverFeedback) {
  showFirstNet();
  moveTo(pinScreen({{2, "u2"}}, "A"));           // hovered pin
  frame();
  ASSERT_GE(sv().hoveredPortId, 0);
  const std::string svg = EquipotentialView::exportSvg();
  EXPECT_EQ(svg.find("rgb(20,110,235)"), std::string::npos);  // hover blue
}

TEST_F(SchematicClicks, ExportKeepsTheInstanceSelection) {
  showFirstNet();
  moveTo(ImVec2(5.f, 5.f));  // nothing hovered
  SelectionStore::select(InstancePath{{1, "u1"}}, SelectionStore::Origin::Tree);
  frame();
  ASSERT_TRUE(shape({{1, "u1"}})->selected);
  const std::string svg = EquipotentialView::exportSvg();
  EXPECT_NE(svg.find("rgb(20,110,235)"), std::string::npos);  // the outline
}

TEST_F(SchematicClicks, ExportEscapesNames) {
  Equipotential e{true, {}, {}};
  e.occurrences.push_back(occ("a<b&c", 1, "Q", 10, Direction::Output, 1));
  e.occurrences.push_back(occ("u2", 2, "A", 20, Direction::Input, 1));
  add(e);
  frame(3);
  const std::string svg = EquipotentialView::exportSvg();
  EXPECT_NE(svg.find(">a&lt;b&amp;c</text>"), std::string::npos);
  EXPECT_EQ(svg.find("a<b"), std::string::npos);
}

// Keyboard and View-menu zoom keep the canvas center still (they used to
// zoom about the canvas's top-left corner, so the drawing slid away).
namespace {
ImVec2 canvasCenter() {
  const ImVec2 o = EquipotentialView::canvasOriginForTesting(), sz = EquipotentialView::canvasSizeForTesting();
  return ImVec2(o.x + sz.x * 0.5f, o.y + sz.y * 0.5f);
}
ImVec2 screenToWorld(const SchematicView& sv, ImVec2 p) {
  const ImVec2 o = EquipotentialView::canvasOriginForTesting();
  const Transform& t = sv.transform;
  return ImVec2((p.x - o.x - t.screenOrigin.x) / t.scale + t.offset.x,
                (p.y - o.y - t.screenOrigin.y) / t.scale + t.offset.y);
}
} // namespace

namespace {
bool drawingInCanvas(const SchematicView& sv) {
  ImVec2 lo, hi;
  if (!sv.computeWorldBounds(lo, hi)) return false;
  const ImVec2 o = EquipotentialView::canvasOriginForTesting(), sz = EquipotentialView::canvasSizeForTesting();
  const ImVec2 a = sv.worldToScreen(lo, o, sz), b = sv.worldToScreen(hi, o, sz);
  return a.x >= o.x && a.y >= o.y && b.x <= o.x + sz.x && b.y <= o.y + sz.y;
}
} // namespace

TEST_F(SchematicClicks, ResizingTheCanvasFitsTheDrawingAgain) {
  showFirstNet();
  const float wide = sv().transform.scale;
  ImGui::GetIO().DisplaySize = ImVec2(400.f, 800.f);
  frame(3);
  EXPECT_LT(sv().transform.scale, wide);
  EXPECT_TRUE(drawingInCanvas(sv()));
  ImGui::GetIO().DisplaySize = ImVec2(1200.f, 800.f);
  frame(3);
  EXPECT_FLOAT_EQ(sv().transform.scale, wide);
}

TEST_F(SchematicClicks, AFitFillsMostOfANarrowCanvas) {
  ImGui::GetIO().DisplaySize = ImVec2(220.f, 800.f);
  showFirstNet();
  EXPECT_TRUE(drawingInCanvas(sv()));
  ImVec2 lo, hi;
  ASSERT_TRUE(sv().computeWorldBounds(lo, hi));
  EXPECT_GE((hi.x - lo.x) * sv().transform.scale, 0.75f * EquipotentialView::canvasSizeForTesting().x);
}

TEST_F(SchematicClicks, ResizingTheCanvasKeepsAViewTheUserMoved) {
  showFirstNet();
  EquipotentialView::zoomIn();
  frame(2);
  const Transform moved = sv().transform;
  ImGui::GetIO().DisplaySize = ImVec2(400.f, 800.f);
  frame(3);
  EXPECT_EQ(sv().transform.scale, moved.scale);
  EXPECT_EQ(sv().transform.offset.x, moved.offset.x);
  EXPECT_EQ(sv().transform.offset.y, moved.offset.y);
  // Fit makes it follow the canvas again.
  EquipotentialView::fitView();
  frame(2);
  const float narrow = sv().transform.scale;
  ImGui::GetIO().DisplaySize = ImVec2(1200.f, 800.f);
  frame(3);
  EXPECT_GT(sv().transform.scale, narrow);
}

TEST_F(SchematicClicks, ResizingTheCanvasKeepsAScrolledView) {
  showFirstNet();
  const float before = sv().transform.offset.x;
  const ImVec2 o = EquipotentialView::canvasOriginForTesting(), sz = EquipotentialView::canvasSizeForTesting();
  moveTo(ImVec2(o.x + sz.x * 0.8f, o.y + sz.y + ImGui::GetFrameHeight() * 0.5f));  // the bottom scrollbar
  click();
  const Transform moved = sv().transform;
  ASSERT_NE(moved.offset.x, before);
  ImGui::GetIO().DisplaySize = ImVec2(700.f, 800.f);
  frame(3);
  EXPECT_EQ(sv().transform.scale, moved.scale);
  EXPECT_EQ(sv().transform.offset.x, moved.offset.x);
}

TEST_F(SchematicClicks, ResizingTheCanvasKeepsAnObjectGoneTo) {
  showFirstNet();
  EquipotentialView::focusObject({{{1, "u1"}}, std::nullopt, std::nullopt});
  frame(2);
  const Transform shown = sv().transform;
  ImGui::GetIO().DisplaySize = ImVec2(400.f, 800.f);
  frame(3);
  EXPECT_EQ(sv().transform.scale, shown.scale);
  EXPECT_EQ(sv().transform.offset.x, shown.offset.x);
}

// Zoom to Module fits a part of the drawing: the same part again.
TEST(SchematicFit, ResizingFitsTheSameRectUnlessTheViewMoved) {
  SchematicView view;
  view.requestFitRect(ImVec2(100.f, 100.f), ImVec2(300.f, 200.f));
  view.updateFitIfNeeded({}, ImVec2(1000.f, 1000.f), 0.f);
  EXPECT_FLOAT_EQ(view.transform.scale, std::min(5.f, view.maxScale));
  view.updateFitIfNeeded({}, ImVec2(400.f, 1000.f), 0.f);
  EXPECT_FLOAT_EQ(view.transform.scale, 2.f);
  EXPECT_FLOAT_EQ(view.transform.offset.x, 100.f);
  view.transform.offset.x = 150.f;  // kept in place for a pin click
  view.updateFitIfNeeded({}, ImVec2(200.f, 1000.f), 0.f);
  EXPECT_FLOAT_EQ(view.transform.scale, 2.f);
  EXPECT_FLOAT_EQ(view.transform.offset.x, 150.f);
}

// A sheet too large to be seen whole at minScale: fitting shows all of it,
// and zooming out goes past that, but not forever.
TEST_F(SchematicClicks, ALargeDrawingCanBeZoomedOutToSeeItWhole) {
  frame();  // the font the drawing is measured with
  SchematicView view;
  InstanceShape a, b;
  a.id = 1; a.w = a.h = 100.f;
  b.id = 2; b.x = 50000.f; b.y = 30000.f; b.w = b.h = 100.f;
  view.instances = {a, b};
  const ImVec2 canvas(1000.f, 800.f);
  view.requestFit(true);
  view.updateFitIfNeeded({}, canvas, 40.f);
  const float whole = view.transform.scale;
  EXPECT_LT(whole, view.minScale);
  const ImVec2 lo = view.worldToScreen({0.f, 0.f}, {}, canvas);
  const ImVec2 hi = view.worldToScreen({50100.f, 30100.f}, {}, canvas);
  EXPECT_GE(lo.x, 0.f); EXPECT_GE(lo.y, 0.f);
  EXPECT_LE(hi.x, canvas.x); EXPECT_LE(hi.y, canvas.y);

  // From closer in, back out past the whole drawing, and no further.
  view.transform.scale = 1.f;
  for (int i = 0; i < 200; ++i) view.zoomBy(0.9f, ImVec2(500.f, 400.f));
  EXPECT_LT(view.transform.scale, whole);
  EXPECT_GT(view.transform.scale, 0.4f * whole);
  // Zooming in from there is a step, not a jump back to minScale.
  const float out = view.transform.scale;
  view.zoomBy(1.1f, ImVec2(500.f, 400.f));
  EXPECT_FLOAT_EQ(view.transform.scale, 1.1f * out);

  // A small drawing stops at minScale, as ever.
  view.instances = {a};
  view.transform.scale = 1.f;
  for (int i = 0; i < 200; ++i) view.zoomBy(0.9f, ImVec2(500.f, 400.f));
  EXPECT_FLOAT_EQ(view.transform.scale, view.minScale);
}

TEST_F(SchematicClicks, KeyboardZoomKeepsTheCanvasCenterStill) {
  showFirstNet();
  moveTo(canvasCenter());
  const ImVec2 world = screenToWorld(sv(), canvasCenter());
  const float scaleBefore = sv().transform.scale;

  ImGui::GetIO().AddKeyEvent(ImGuiKey_Equal, true);
  frame(10);
  ImGui::GetIO().AddKeyEvent(ImGuiKey_Equal, false);
  frame();

  EXPECT_GT(sv().transform.scale, scaleBefore);
  const ImVec2 after = toScreen(world);
  EXPECT_NEAR(after.x, canvasCenter().x, 0.5f);
  EXPECT_NEAR(after.y, canvasCenter().y, 0.5f);
}

TEST_F(SchematicClicks, MenuZoomKeepsTheCanvasCenterStill) {
  showFirstNet();
  const ImVec2 world = screenToWorld(sv(), canvasCenter());
  const float scaleBefore = sv().transform.scale;

  EquipotentialView::zoomOut();
  frame(2);

  EXPECT_LT(sv().transform.scale, scaleBefore);
  const ImVec2 after = toScreen(world);
  EXPECT_NEAR(after.x, canvasCenter().x, 0.5f);
  EXPECT_NEAR(after.y, canvasCenter().y, 0.5f);
}

// With Ctrl (Cmd on macOS) held, "=" is the app's Zoom In shortcut
// (AppLogic.cpp): the canvas must not zoom on its own as well.
TEST_F(SchematicClicks, BareKeyZoomIgnoresCtrlChords) {
  showFirstNet();
  moveTo(canvasCenter());
  const float scaleBefore = sv().transform.scale;

  ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, true);
  ImGui::GetIO().AddKeyEvent(ImGuiKey_Equal, true);
  frame(10);
  ImGui::GetIO().AddKeyEvent(ImGuiKey_Equal, false);
  ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, false);
  frame();

  EXPECT_EQ(sv().transform.scale, scaleBefore);
}

namespace {
// One open thread on the term `termId` of the instance `idPath` ({} = a
// top-level port), as the host pushes it.
void reviewOnTerm(std::vector<unsigned> idPath, unsigned termId, const std::string& terminal) {
  nlohmann::json thread = {
      {"id", "t1"}, {"author", "Jane"}, {"status", "open"}, {"severity", "error"},
      {"anchor", {{"kind", "term"}, {"id_path", idPath}, {"term_id", termId},
                  {"terminal", terminal}}},
      {"resolution", {{"state", "exact"}, {"id_path", idPath}}},
      {"comments", nlohmann::json::array({{{"author", "Jane"}, {"text", "glitch here"}}})}};
  ReviewStore::setResponse({{"response", "review_response"}, {"writable", true},
                            {"threads", nlohmann::json::array({thread})}});
}
}  // namespace

TEST_F(SchematicClicks, APinWithAnOpenThreadHasABadgeThatOpensIt) {
  reviewOnTerm({2}, 20, "A");
  showFirstNet();
  const Port* a = pin({{2, "u2"}}, "A");
  ASSERT_NE(a, nullptr);
  EXPECT_EQ(a->reviewOpen, 1);
  EXPECT_EQ(a->reviewColor, DiagnosisStore::colorForSeverity(DiagnosisSeverity::Error));
  EXPECT_EQ(pin({{1, "u1"}}, "Q")->reviewOpen, 0);

  const auto badges = sv().reviewBadges(EquipotentialView::canvasOriginForTesting(), ImVec2());
  ASSERT_EQ(badges.size(), 1u);
  EXPECT_EQ(badges[0].portId, a->id);

  // Clicking it opens the thread in the Review tab, and does nothing else.
  ReviewView::takeFocusRequest();
  moveTo(badges[0].center);
  click();
  EXPECT_EQ(ReviewView::selectedThread(), "t1");
  EXPECT_TRUE(ReviewView::takeFocusRequest());
  EXPECT_TRUE(provider.sent.empty());
  EXPECT_FALSE(SelectionStore::hasSelection());

  // It's in the export too.
  EXPECT_NE(EquipotentialView::exportSvg().find(">1</text>"), std::string::npos);
}

TEST_F(SchematicClicks, ATopLevelPortWithAnOpenThreadHasABadge) {
  reviewOnTerm({}, 5, "q");
  Equipotential e{true, {}, {}};
  e.occurrences.push_back(occ("u1", 1, "Q", 10, Direction::Output, 1));
  e.terms.push_back(BitTerm{"q", 5, Direction::Output, std::nullopt});
  add(e);
  frame(3);
  const auto badges = sv().reviewBadges(EquipotentialView::canvasOriginForTesting(), ImVec2());
  ASSERT_EQ(badges.size(), 1u);
  const InstanceShape* flag = sv().findInstanceById(badges[0].instanceId);
  ASSERT_NE(flag, nullptr);
  EXPECT_EQ(flag->modelName, "port");
  EXPECT_EQ(badges[0].portId, flag->ports[0].id);
}

namespace {
bool onCanvas(ImVec2 p) {
  const ImVec2 o = EquipotentialView::canvasOriginForTesting();
  const ImVec2 s = EquipotentialView::canvasSizeForTesting();
  return p.x >= o.x && p.y >= o.y && p.x <= o.x + s.x && p.y <= o.y + s.y;
}
}  // namespace

TEST_F(SchematicClicks, FocusingAShownPinPansToItAndHighlightsIt) {
  showFirstNet();
  // Scroll far away: nothing on the canvas.
  auto& t = const_cast<SchematicView&>(sv()).transform;
  t.offset = ImVec2(t.offset.x + 5000.f, t.offset.y + 5000.f);
  frame();
  ASSERT_FALSE(onCanvas(pinScreen({{2, "u2"}}, "A")));

  EquipotentialView::focusObject({{{2, "u2"}}, 20u, std::nullopt});
  frame();
  EXPECT_TRUE(onCanvas(pinScreen({{2, "u2"}}, "A")));
  EXPECT_EQ(sv().hoveredPortId, pin({{2, "u2"}}, "A")->id);
  EXPECT_TRUE(provider.sent.empty());  // already shown: nothing loaded
}

TEST_F(SchematicClicks, FocusingAShownInstancePansToIt) {
  showFirstNet();
  auto& t = const_cast<SchematicView&>(sv()).transform;
  t.offset = ImVec2(t.offset.x - 5000.f, t.offset.y);
  frame();
  ASSERT_FALSE(onCanvas(boxCenterScreen({{1, "u1"}})));
  EquipotentialView::focusObject({{{1, "u1"}}, std::nullopt, std::nullopt});
  frame();
  EXPECT_TRUE(onCanvas(boxCenterScreen({{1, "u1"}})));
  EXPECT_TRUE(provider.sent.empty());
}

TEST_F(SchematicClicks, FocusingSomethingOnAShownNetNeverAddsToTheView) {
  showFirstNet();
  auto& t = const_cast<SchematicView&>(sv()).transform;
  t.offset = ImVec2(t.offset.x + 5000.f, t.offset.y);
  frame();
  // A pin inside u1, drawn as a box: u1 is what there is to show.
  EquipotentialView::focusShown({{{1, "u1"}, {7, "g"}}, 70u, std::nullopt});
  frame(3);
  EXPECT_TRUE(onCanvas(boxCenterScreen({{1, "u1"}})));
  // Nothing drawn around it: the view stays.
  const ImVec2 before = t.offset;
  EquipotentialView::focusShown({{{8, "u8"}}, std::nullopt, std::nullopt});
  frame(3);
  EXPECT_EQ(t.offset.x, before.x);
  EXPECT_TRUE(provider.sent.empty());
}

TEST_F(SchematicClicks, FocusingAPinNotShownAddsItsNetThenPansToIt) {
  showFirstNet();
  EquipotentialView::focusObject({{{3, "u3"}}, 30u, 2});
  frame(3);
  auto reqs = sent("load_equipotential");
  ASSERT_EQ(reqs.size(), 1u);  // once, however many frames
  EXPECT_EQ(reqs[0]["path"], nlohmann::json::array({3}));
  EXPECT_EQ(reqs[0]["term_id"], 30);
  EXPECT_EQ(reqs[0]["bit"], 2);

  // The net arrives (added to the view, which keeps u1 and u2).
  Equipotential e{true, {}, {}};
  e.occurrences.push_back(occ("u9", 9, "Y", 90, Direction::Output, 1));
  e.occurrences.push_back(occ("u3", 3, "D", 30, Direction::Input, 4, 2));
  add(e);
  frame(2);
  ASSERT_NE(shape({{1, "u1"}}), nullptr);
  ASSERT_NE(pin({{3, "u3"}}, "D[2]"), nullptr);
  EXPECT_TRUE(onCanvas(pinScreen({{3, "u3"}}, "D[2]")));
  EXPECT_EQ(sv().hoveredPortId, pin({{3, "u3"}}, "D[2]")->id);
}

TEST_F(SchematicClicks, FocusingAnInstanceNotShownAddsItInsteadOfReplacingTheView) {
  showFirstNet();
  EquipotentialView::focusObject({{{5, "u5"}}, std::nullopt, std::nullopt});
  frame(2);
  auto reqs = sent("resolve_instance");
  ASSERT_EQ(reqs.size(), 1u);
  EXPECT_EQ(reqs[0]["id_path"], nlohmann::json::array({5}));
  // Its instance_resolved is to be added (AppLogic doesn't reset the view).
  EXPECT_TRUE(EquipotentialView::takeAddOnResolve({{5, "u5"}}));
  EXPECT_FALSE(EquipotentialView::takeAddOnResolve({{5, "u5"}}));
}

TEST_F(SchematicClicks, FocusingAnInstancesWholeTermAddsTheInstance) {
  // No bit: maybe a whole bus, which has no one net to load.
  showFirstNet();
  EquipotentialView::focusObject({{{5, "u5"}}, 7u, std::nullopt});
  frame();
  EXPECT_TRUE(sent("load_equipotential").empty());
  EXPECT_EQ(sent("resolve_instance").size(), 1u);
}

// An operator gate's terms are unnamed: its pins are labeled by term id,
// and the pins of its full interface (from instance_resolved) are the same
// pins as the ones its loaded nets drew, not new ones.
TEST_F(SchematicClicks, AnUnnamedGatesPinsAreLabeledByIdAndNotDuplicated) {
  Equipotential e{true, {}, {}};
  e.occurrences.push_back(occ("u1", 1, "Q", 10, Direction::Output, 1));
  e.occurrences.push_back(occ("g", 2, "", 1, Direction::Input, 3, 0));  // and_2's input bus, bit 0
  add(e);
  frame(3);
  ASSERT_NE(pin({{2, "g"}}, "<pin #1>[0]"), nullptr);

  auto start = EquipotentialView::startInstanceFromResolved(nlohmann::json::parse(R"({
    "found": true, "instance": {"path": [["g", 2, "and_2"]], "primitive_type": "and",
      "terms": [{"name": "", "child_id": 0, "direction": 1},
                {"name": "[0]", "child_id": 1, "bit": 0, "direction": 0},
                {"name": "[1]", "child_id": 1, "bit": 1, "direction": 0}]}})"));
  ASSERT_TRUE(start);
  EXPECT_EQ(start->ports[0].name, "<pin #0>");
  EXPECT_EQ(start->ports[1].name, "<pin #1>[0]");
  EquipotentialView::applyInstanceExpansion({{2, "g"}}, start->ports);
  frame(2);
  const InstanceShape* g = shape({{2, "g"}});
  ASSERT_NE(g, nullptr);
  // The output, and the input bus shown merged: two pins, none twice.
  ASSERT_EQ(g->ports.size(), 2u);
  EXPECT_NE(pin({{2, "g"}}, "<pin #0>"), nullptr);
  const Port* bus = pin({{2, "g"}}, "<pin #1>[1:0]");
  ASSERT_NE(bus, nullptr);
  EXPECT_TRUE(bus->isBus);
}

namespace {
nlohmann::json pinReply(bool found, std::vector<unsigned> path, unsigned termId) {
  return {{"response", "equipotential_response"}, {"found", found},
          {"start", {{"path", path}, {"term_id", termId}, {"bit", nullptr}}}};
}
}  // namespace

// A pin the host found with nothing on its net -- no net at all, or a net
// holding only it -- is drawn not connected, and clicking it asks nothing.
TEST_F(SchematicClicks, APinWithNothingOnItsNetIsMarkedNotConnected) {
  showFirstNet();
  expandU2();
  moveTo(pinScreen({{2, "u2"}}, "B"));
  click();
  ASSERT_EQ(sent("load_equipotential").size(), 1u);
  ASSERT_TRUE(pin({{2, "u2"}}, "B")->pending);

  // u2.B: no net, so an empty net.
  EXPECT_TRUE(EquipotentialView::noteUnconnectedReply(pinReply(true, {2}, 21),
                                                      Equipotential{true, {}, {}}));
  // u2.Y: alone on its net.
  Equipotential alone{true, {}, {}};
  alone.occurrences.push_back(occ("u2", 2, "Y", 22, Direction::Output, 3));
  EXPECT_TRUE(EquipotentialView::noteUnconnectedReply(pinReply(true, {2}, 22), alone));
  frame(2);
  for (const char* name : {"B", "Y"}) {
    const Port* p = pin({{2, "u2"}}, name);
    ASSERT_NE(p, nullptr);
    EXPECT_TRUE(p->unconnected) << name;
    EXPECT_FALSE(p->open) << name;
    EXPECT_FALSE(p->pending) << name;
  }
  EXPECT_FALSE(pin({{2, "u2"}}, "A")->unconnected);

  // Nothing more to load from it.
  provider.sent.clear();
  moveTo(pinScreen({{2, "u2"}}, "B"));
  click();
  EXPECT_TRUE(sent("load_equipotential").empty());
}

// An expansion reply flags the pins nothing else is connected to: they're
// drawn not connected at once, with no click to find out.
TEST_F(SchematicClicks, AnExpandedPinFlaggedUnconnectedIsCrossedAtOnce) {
  showFirstNet();
  EquipotentialView::applyInstanceExpansion(InstancePath{{2, "u2"}},
      EquipotentialView::portsFromJson(nlohmann::json::parse(R"([
        {"name": "A", "child_id": 20, "direction": 0},
        {"name": "B", "child_id": 21, "direction": 0, "unconnected": true},
        {"name": "Y", "child_id": 22, "direction": 1}])")));
  frame(2);
  const Port* b = pin({{2, "u2"}}, "B");
  ASSERT_NE(b, nullptr);
  EXPECT_TRUE(b->unconnected);
  EXPECT_FALSE(b->open);
  EXPECT_FALSE(pin({{2, "u2"}}, "A")->unconnected);

  provider.sent.clear();
  moveTo(pinScreen({{2, "u2"}}, "B"));
  click();
  EXPECT_TRUE(sent("load_equipotential").empty());
}

// A bus whose every bit is unconnected is crossed while merged; one with a
// bit still to load stays open.
TEST_F(SchematicClicks, AMergedBusIsCrossedOnlyWhenEveryBitIsUnconnected) {
  showFirstNet();
  EquipotentialView::applyInstanceExpansion(InstancePath{{2, "u2"}},
      EquipotentialView::portsFromJson(nlohmann::json::parse(R"([
        {"name": "d[0]", "child_id": 30, "direction": 0, "bit": 0, "unconnected": true},
        {"name": "d[1]", "child_id": 30, "direction": 0, "bit": 1, "unconnected": true},
        {"name": "e[0]", "child_id": 31, "direction": 0, "bit": 0, "unconnected": true},
        {"name": "e[1]", "child_id": 31, "direction": 0, "bit": 1},
        {"name": "Y", "child_id": 22, "direction": 1}])")));
  frame(2);
  const InstanceShape* box = shape({{2, "u2"}});
  ASSERT_NE(box, nullptr);
  const Port *d = nullptr, *e = nullptr;
  for (const auto& p : box->ports) {
    if (p.name.rfind("d", 0) == 0) d = &p;
    if (p.name.rfind("e", 0) == 0) e = &p;
  }
  ASSERT_NE(d, nullptr);
  ASSERT_NE(e, nullptr);
  EXPECT_TRUE(d->isBus);
  EXPECT_TRUE(d->unconnected);
  EXPECT_FALSE(d->open);
  EXPECT_FALSE(e->unconnected);
  EXPECT_TRUE(e->open);
}

TEST_F(SchematicClicks, OnlyAFoundPinAloneOnItsNetIsNotConnected) {
  showFirstNet();
  expandU2();
  // Not found (bad ids): unknown, not "not connected".
  EXPECT_FALSE(EquipotentialView::noteUnconnectedReply(pinReply(false, {2}, 21),
                                                       Equipotential{true, {}, {}}));
  // Something else on the net: connected.
  Equipotential net{true, {}, {}};
  net.occurrences.push_back(occ("u2", 2, "B", 21, Direction::Input, 3));
  net.occurrences.push_back(occ("u9", 9, "Y", 90, Direction::Output, 1));
  EXPECT_FALSE(EquipotentialView::noteUnconnectedReply(pinReply(true, {2}, 21), net));
  // No echo (another request kind): nothing to say.
  EXPECT_FALSE(EquipotentialView::noteUnconnectedReply({{"response", "equipotential_response"}},
                                                       Equipotential{true, {}, {}}));
  frame(2);
  EXPECT_TRUE(pin({{2, "u2"}}, "B")->open);
  EXPECT_FALSE(pin({{2, "u2"}}, "B")->unconnected);
}

// ---------------------------------------------------------------------------
// Frame pins: a net with a graph is wired through pins on its frames' edges.
// ---------------------------------------------------------------------------
namespace {

NetGraphEdge framePort(size_t from, size_t to, InstancePath frame, const std::string& model,
                       const std::string& pin, unsigned id, Direction dir) {
  NetGraphEdge e;
  e.from       = from;
  e.to         = to;
  e.path       = std::move(frame);
  e.pathModels = {model};
  e.pin        = BitTerm{pin, id, dir, std::nullopt};
  return e;
}

const InstanceShape* frameShape(const SchematicView& sv, const InstancePath& path) {
  for (const auto& s : sv.instances)
    if (s.isHierGroup && s.path == path) return &s;
  return nullptr;
}

const Port* framePinPort(const InstanceShape& f, const std::string& name, bool inner) {
  for (const auto& p : f.ports)
    if (p.framePin && p.name == name && p.innerFace == inner) return &p;
  return nullptr;
}

} // namespace

TEST_F(SchematicClicks, ANetEntersAModuleFrameThroughAPinOnItsEdge) {
  // u1.Y at the top drives m/g.A, through m's pin i.
  const InstancePath m{{5, "m"}};
  Equipotential e{true, {}, {}};
  e.occurrences.push_back(occ("u1", 1, "Y", 1, Direction::Output, 2));
  InstTermOccurrence g = occ("g", 0, "A", 0, Direction::Input, 2);
  g.path       = {{5, "m"}, {0, "g"}};
  g.pathIds    = {5, 0};
  g.pathModels = {"mid", "RCV"};
  e.occurrences.push_back(g);
  NetGraph graph;
  graph.nodes = { {{}, "n", {0}, {}}, {m, "i", {1}, {}} };
  graph.edges = { framePort(0, 1, m, "mid", "i", 0, Direction::Input) };
  e.graph = graph;
  add(e);
  frame(3);

  const InstanceShape* f = frameShape(sv(), m);
  ASSERT_NE(f, nullptr);
  const Port* outer = framePinPort(*f, "i", false);
  const Port* inner = framePinPort(*f, "i", true);
  ASSERT_NE(outer, nullptr);
  ASSERT_NE(inner, nullptr);
  EXPECT_LT(outer->lx, 0.f);  // signal flowing in: the left edge
  const ImVec2 at = portAnchor(*f, *outer);
  EXPECT_FLOAT_EQ(at.x, f->x);
  // Level with the pin it leads to inside: a straight inner wire.
  const InstancePath gPath{{5, "m"}, {0, "g"}};
  EXPECT_FLOAT_EQ(at.y, portAnchor(*shape(gPath), *pin(gPath, "A")).y);
  // Two wire trees, one each side of the frame's edge: no wire crosses it
  // anywhere else.
  ASSERT_EQ(sv().routes.size(), 2u);
  int outside = 0, inside = 0;
  for (const auto& r : sv().routes) {
    float lo = 1e30f, hi = -1e30f;
    for (const auto& s : r.segments) {
      lo = std::min({lo, s.a.x, s.b.x});
      hi = std::max({hi, s.a.x, s.b.x});
    }
    if (hi <= f->x + 1e-3f) ++outside;
    if (lo >= f->x - 1e-3f) ++inside;
  }
  EXPECT_EQ(outside, 1);
  EXPECT_EQ(inside, 1);
}

namespace {
// d[bit] at the top drives <reader>.A[bit] in m, through m's pin i[bit].
Equipotential busBitIntoModule(int bit, const std::string& reader, unsigned readerId) {
  const InstancePath m{{5, "m"}};
  const std::string sel = "[" + std::to_string(bit) + "]";
  Equipotential e{true, {}, {}};
  e.terms.push_back(BitTerm{"d", 0, Direction::Input, bit});
  InstTermOccurrence g = occ(reader, readerId, "A", 0, Direction::Input, 8, bit);
  g.path       = {{5, "m"}, {readerId, reader}};
  g.pathIds    = {5, readerId};
  g.pathModels = {"mid", "RCV"};
  e.occurrences.push_back(g);
  NetGraph graph;
  graph.nodes = { {{}, "d" + sel, {}, {0}}, {m, "i" + sel, {0}, {}} };
  graph.edges = { framePort(0, 1, m, "mid", "i", 0, Direction::Input) };
  graph.edges[0].pin.bit = bit;
  e.graph = graph;
  return e;
}

std::set<std::string> outerFramePins(const InstanceShape& f) {
  std::set<std::string> names;
  for (const auto& p : f.ports)
    if (p.framePin && !p.innerFace) names.insert(p.name);
  return names;
}

std::set<std::string> flagNames(const SchematicView& sv) {
  std::set<std::string> names;
  for (const auto& s : sv.instances)
    if (s.modelName == "port") names.insert(s.ports[0].name);
  return names;
}
} // namespace

TEST_F(SchematicClicks, ABusCrossesAModulesFrameThroughOnePin) {
  for (int bit = 0; bit < 4; ++bit) add(busBitIntoModule(bit, "g", 0));
  frame(3);
  const InstanceShape* f = frameShape(sv(), {{5, "m"}});
  ASSERT_NE(f, nullptr);
  EXPECT_EQ(outerFramePins(*f), std::set<std::string>{"i[3:0]"});
  EXPECT_EQ(flagNames(sv()), std::set<std::string>{"d[3:0]"});
  // One bus wire each side of the edge.
  ASSERT_EQ(sv().routes.size(), 2u);
  for (const auto& r : sv().routes) EXPECT_TRUE(r.isBus);
}

TEST_F(SchematicClicks, BusNamesKeepOffFramePinNames) {
  // Buses named after the module's long pins: the names on their wires, on
  // both sides of the frame's edge, cover neither the pins' nor each other;
  // one with no room for that is left out.
  for (int buses : {1, 3}) {
    EquipotentialView::resetLayout();
    for (auto* eq : eqs) delete eq;
    eqs.clear();
    for (int bus = 0; bus < buses; ++bus)
      for (int bit = 0; bit < 4; ++bit) {
        const std::string sel = "[" + std::to_string(bit) + "]";
        const std::string name = "long_bus_name_" + std::to_string(bus) + "_i";
        Equipotential e = busBitIntoModule(bit, "g", 0);
        e.terms[0].name = name;
        e.terms[0].child_id = unsigned(bus);
        e.terms[0].net = name + sel;
        e.terms[0].netId = unsigned(bus);
        e.terms[0].netBit = bit;
        e.occurrences[0].term.net = name + sel;
        e.occurrences[0].term.netId = 10u + unsigned(bus);
        e.occurrences[0].term.netBit = bit;
        e.occurrences[0].term.name = "A" + std::to_string(bus);
        e.occurrences[0].term.child_id = unsigned(bus);
        e.graph->nodes[0].net = e.graph->nodes[1].net = name + sel;
        e.graph->edges[0].pin.name = name;
        e.graph->edges[0].pin.child_id = unsigned(bus);
        add(e);
      }
    frame(3);
    const std::string svg = EquipotentialView::exportSvg();
    struct Text { std::string s; float x, y, w, h; };
    std::vector<Text> texts;
    const std::regex re("<text x=\"([-0-9.]+)\" y=\"([-0-9.]+)\"[^>]*font-size=\"([-0-9.]+)\"[^>]*textLength=\"([-0-9.]+)\"[^>]*>([^<]*)<");
    for (std::sregex_iterator it(svg.begin(), svg.end(), re), end; it != end; ++it)
      if ((*it)[5].str().rfind("long_bus_name_", 0) == 0)
        texts.push_back({(*it)[5], std::stof((*it)[1]), std::stof((*it)[2]), std::stof((*it)[4]), std::stof((*it)[3])});
    // Per bus the flag's name and the frame pin's; with room for it, one on
    // the wire outside too (the wire inside is shorter than its name).
    if (buses == 1) EXPECT_EQ(texts.size(), 3u) << svg;
    else EXPECT_GE(texts.size(), 2u * size_t(buses)) << svg;
    for (size_t i = 0; i < texts.size(); ++i)
      for (size_t j = i + 1; j < texts.size(); ++j) {
        const Text &a = texts[i], &b = texts[j];
        const bool apart = a.x + a.w <= b.x || b.x + b.w <= a.x || std::abs(a.y - b.y) >= 0.75f * std::min(a.h, b.h);
        EXPECT_TRUE(apart) << a.s << " at " << a.x << "," << a.y << " covers " << b.s << " at " << b.x << "," << b.y;
      }
    // Nor does one under its wire read as the next wire's.
    for (const Text& t : texts)
      for (const auto& r : sv().routes)
        for (const auto& seg : r.segments) {
          const float below = seg.a.y - t.y;
          if (std::abs(seg.a.y - seg.b.y) > 0.5f || below < 0.f || below > 0.5f * t.h) continue;
          if (std::min(seg.a.x, seg.b.x) >= t.x + t.w || std::max(seg.a.x, seg.b.x) <= t.x) continue;
          EXPECT_EQ(r.netName, t.s);
        }
  }
}

TEST_F(SchematicClicks, ABusWhoseBitsGoApartInsideAModuleIsAPinPerGroup) {
  // d[3:2] to g and d[1:0] to h: two nets' wires are never one tree, on
  // the frame's edge or, outside it, on the sheet's.
  for (int bit = 0; bit < 4; ++bit) add(bit < 2 ? busBitIntoModule(bit, "h", 1) : busBitIntoModule(bit, "g", 0));
  frame(3);
  const InstanceShape* f = frameShape(sv(), {{5, "m"}});
  ASSERT_NE(f, nullptr);
  EXPECT_EQ(outerFramePins(*f), (std::set<std::string>{"i[1:0]", "i[3:2]"}));
  EXPECT_EQ(flagNames(sv()), (std::set<std::string>{"d[1:0]", "d[3:2]"}));
  EXPECT_EQ(sv().routes.size(), 4u);
  // The two flags are still one bus: under its bracket.
  ASSERT_EQ(sv().portBrackets.size(), 1u);
  EXPECT_EQ(sv().portBrackets[0].label, "d[3:0]");
}

TEST_F(SchematicClicks, AFeedThroughModuleIsAnEmptyFrameTheWireCrosses) {
  // u1.Y -> t.i, assigned to t.o -> u2.A: nothing of t is drawn but its frame.
  const InstancePath t{{7, "t"}};
  Equipotential e{true, {}, {}};
  e.occurrences.push_back(occ("u1", 1, "Y", 1, Direction::Output, 2));
  e.occurrences.push_back(occ("u2", 2, "A", 0, Direction::Input, 2));
  NetGraph graph;
  graph.nodes = { {{}, "n", {0}, {}}, {t, "i", {}, {}}, {t, "o", {}, {}}, {{}, "m", {1}, {}} };
  graph.edges = { framePort(0, 1, t, "thru", "i", 0, Direction::Input),
                  NetGraphEdge{ false, 1, 2, {}, {}, {} },
                  framePort(3, 2, t, "thru", "o", 1, Direction::Output) };
  e.graph = graph;
  add(e);
  frame(3);

  const InstanceShape* f = frameShape(sv(), t);
  ASSERT_NE(f, nullptr);
  EXPECT_EQ(f->name, "t (thru)");
  const Port* in  = framePinPort(*f, "i", false);
  const Port* out = framePinPort(*f, "o", false);
  ASSERT_NE(in, nullptr);
  ASSERT_NE(out, nullptr);
  EXPECT_LT(in->lx, 0.f);
  EXPECT_GT(out->lx, 0.f);
  // Between the driver and the reader.
  EXPECT_GT(f->x, shape(InstancePath{{1, "u1"}})->x);
  EXPECT_LT(f->x + f->w, shape(InstancePath{{2, "u2"}})->x);
  // Three trees: in, across, out -- the one across straight from i to o.
  ASSERT_EQ(sv().routes.size(), 3u);
  const float y = portAnchor(*f, *in).y;
  EXPECT_FLOAT_EQ(portAnchor(*f, *out).y, y);
  bool across = false;
  for (const auto& r : sv().routes) {
    bool flat = !r.segments.empty();
    float lo = 1e30f, hi = -1e30f;
    for (const auto& s : r.segments) {
      flat = flat && std::abs(s.a.y - y) < 1e-3f && std::abs(s.b.y - y) < 1e-3f;
      lo = std::min({lo, s.a.x, s.b.x});
      hi = std::max({hi, s.a.x, s.b.x});
    }
    across = across || (flat && std::abs(lo - f->x) < 1e-3f && std::abs(hi - (f->x + f->w)) < 1e-3f);
  }
  EXPECT_TRUE(across);
}

TEST_F(SchematicClicks, AModuleWhoseReadersAreSummarizedGetsNoEmptyFrame) {
  // u1.Y drives u2..u4 at the top and one flop in each of x and y. With two
  // sinks drawn, the rest -- x's and y's flops among them -- are one summary
  // at the top: the net is drawn whole, so x and y get no frame (an empty
  // one would float there, unwired).
  const ViewOptions saved = ViewOptions::current();
  ViewOptions::current().maxSinks = 2;
  auto rcv = [](InstancePath path, const std::string& name, unsigned id) {
    InstTermOccurrence o = occ(name, id, "CK", 0, Direction::Input, 2);
    o.path.clear();
    o.pathIds.clear();
    o.pathModels.clear();
    for (const auto& r : path) {
      o.path.push_back(r);
      o.pathIds.push_back(r.id);
      o.pathModels.push_back("mod");
    }
    o.path.push_back({id, name});
    o.pathIds.push_back(id);
    o.pathModels.push_back("DFF");
    return o;
  };
  const InstancePath x{{8, "x"}}, y{{9, "y"}};
  Equipotential e{true, {}, {}};
  e.occurrences.push_back(occ("u1", 1, "Y", 1, Direction::Output, 2));
  e.occurrences.push_back(rcv({}, "u2", 2));
  e.occurrences.push_back(rcv({}, "u3", 3));
  e.occurrences.push_back(rcv({}, "u4", 4));
  e.occurrences.push_back(rcv(x, "f", 0));
  e.occurrences.push_back(rcv(y, "f", 0));
  NetGraph graph;
  graph.nodes = { {{}, "n", {0, 1, 2, 3}, {}}, {x, "c", {4}, {}}, {y, "c", {5}, {}} };
  graph.edges = { framePort(0, 1, x, "mod", "c", 0, Direction::Input),
                  framePort(0, 2, y, "mod", "c", 0, Direction::Input) };
  e.graph = graph;
  add(e);
  frame(3);
  ViewOptions::current() = saved;

  int summaries = 0;
  for (const auto& s : sv().instances) summaries += s.isSummary;
  EXPECT_EQ(summaries, 1);
  EXPECT_EQ(frameShape(sv(), x), nullptr);
  EXPECT_EQ(frameShape(sv(), y), nullptr);
  EXPECT_EQ(sv().routes.size(), 1u);
}

TEST_F(SchematicClicks, ANetWithoutAGraphCrossesFramesAsBefore) {
  // The same net as above with no graph: no frame pin, one wire tree.
  Equipotential e{true, {}, {}};
  e.occurrences.push_back(occ("u1", 1, "Y", 1, Direction::Output, 2));
  InstTermOccurrence g = occ("g", 0, "A", 0, Direction::Input, 2);
  g.path       = {{5, "m"}, {0, "g"}};
  g.pathIds    = {5, 0};
  g.pathModels = {"mid", "RCV"};
  e.occurrences.push_back(g);
  add(e);
  frame(3);
  const InstanceShape* f = frameShape(sv(), InstancePath{{5, "m"}});
  ASSERT_NE(f, nullptr);
  EXPECT_TRUE(f->ports.empty());
  EXPECT_EQ(sv().routes.size(), 1u);
}

// ---------------------------------------------------------------------------
// Pin ticks: a pin's tick is drawn kPinTick out of its box, and a vertical
// wire must never run under one -- the wire would seem to meet the tick
// halfway rather than at its tip.
// ---------------------------------------------------------------------------
namespace {

void expectNoTrunkUnderAPinTick(const SchematicView& sv) {
  using SchematicLayout::kPinTick;
  for (const auto& route : sv.routes)
    for (const auto& seg : route.segments) {
      if (std::abs(seg.a.x - seg.b.x) > 1e-3f || std::abs(seg.a.y - seg.b.y) < 1e-3f) continue;
      const float x = seg.a.x, y0 = std::min(seg.a.y, seg.b.y), y1 = std::max(seg.a.y, seg.b.y);
      for (const auto& s : sv.instances) {
        if (s.isHierGroup || s.w <= 0.f || s.h <= 0.f) continue;
        for (const auto& p : s.ports) {
          if (p.framePin) continue;
          const ImVec2 at = portAnchor(s, p);
          const float lo = p.lx < 0.f ? at.x - kPinTick : at.x;
          const float hi = p.lx < 0.f ? at.x : at.x + kPinTick;
          EXPECT_FALSE(x > lo + 0.5f && x < hi - 0.5f && at.y >= y0 - 0.5f && at.y <= y1 + 0.5f)
              << "a vertical wire at x=" << x << " under " << s.name << "." << p.name << "'s tick";
        }
      }
    }
}

// An occurrence of a leaf inside module m.
InstTermOccurrence inM(const std::string& inst, unsigned instId, const std::string& term,
                       unsigned termId, Direction dir) {
  InstTermOccurrence o = occ(inst, instId, term, termId, dir, 4);
  o.path       = {{5, "m"}, {instId, inst}};
  o.pathIds    = {5, instId};
  o.pathModels = {"mid", ""};
  return o;
}

} // namespace

TEST_F(SchematicClicks, AWireIntoAModuleFrameNextToALeafReachesThePinTips) {
  // As reported on a real design: u1.Y at the top drives a top-level leaf
  // t and enters m through its pin "reset" to r0.B and r1.B. t and m are
  // in one column, t about as wide as m's edge to its leaves: the strip
  // free of boxes over the whole sheet is a sliver next to r0 and r1.
  const InstancePath m{{5, "m"}};
  const unsigned n = 2;
  Equipotential reset{true, {}, {}};
  reset.occurrences.push_back(occ("u1", 1, "Y", 1, Direction::Output, 2));
  reset.occurrences.push_back(occ("t", 2, "A", 0, Direction::Input, 2));
  reset.occurrences.push_back(inM("r0", 30, "B", 2, Direction::Input));
  reset.occurrences.push_back(inM("r1", 31, "B", 2, Direction::Input));
  NetGraph graph;
  graph.nodes = { {{}, "rst", {0, 1}, {}}, {m, "reset", {2, 3}, {}} };
  graph.edges = { framePort(0, 1, m, "mid", "reset", 0, Direction::Input) };
  reset.graph = graph;
  add(reset);
  frame(3);

  const InstanceShape* f = frameShape(sv(), m);
  ASSERT_NE(f, nullptr);
  ASSERT_NE(framePinPort(*f, "reset", true), nullptr);
  const InstanceShape* t = shape(InstancePath{{2, "t"}});
  ASSERT_NE(t, nullptr);
  EXPECT_FLOAT_EQ(t->x, f->x);  // the arrangement that made the sliver
  expectNoTrunkUnderAPinTick(sv());
  // Every receiver pin is reached by a wire ending at it (not one passing
  // under its tick): a horizontal segment ending on the pin's anchor.
  for (unsigned r = 0; r < n; ++r) {
    const InstancePath p{{5, "m"}, {30 + r, "r" + std::to_string(r)}};
    for (const std::string& term : {std::string("B")}) {
      const Port* port = pin(p, term);
      ASSERT_NE(port, nullptr) << "r" << r << "." << term;
      const ImVec2 at = portAnchor(*shape(p), *port);
      bool reached = false;
      for (const auto& route : sv().routes)
        for (const auto& s : route.segments)
          for (const ImVec2& e : {s.a, s.b})
            if (std::abs(e.x - at.x) < 1e-3f && std::abs(e.y - at.y) < 1e-3f &&
                std::abs(s.a.y - s.b.y) < 1e-3f && std::abs(s.a.x - s.b.x) >= SchematicLayout::kPinTick)
              reached = true;
      EXPECT_TRUE(reached) << "r" << r << "." << term;
    }
  }
}

TEST_F(SchematicClicks, NoTrunkRunsUnderAPinTickInAFlatOrFramedCone) {
  for (const std::vector<std::string>& prefix : {std::vector<std::string>{}, std::vector<std::string>{"core"}}) {
    EquipotentialView::resetLayout();
    for (auto* eq : eqs) delete eq;
    eqs.clear();
    std::vector<Equipotential> cone;
    addFlopCone(cone, prefix);
    for (auto& e : cone) add(std::move(e));
    frame(3);
    expectNoTrunkUnderAPinTick(sv());
  }
}

// ---------------------------------------------------------------------------
// Constant sources (SchematicLayout::addConstantSources()): a net a
// structural constant drives, as the hosts send it ("constant",
// "constant_sources"; tests/data/constant_protocol_cases.json), draws the
// constant as its driver, wired to every sink.
// ---------------------------------------------------------------------------
namespace {

Equipotential parseNet(const char* text) { return nlohmann::json::parse(text).get<Equipotential>(); }

// `wire mask = 1'b0; ... ~mask`: naja's equipotential holds the inverter's
// input only (TraverseAssigns crossed the assign), plus its constant.
constexpr const char* kZeroIntoInverter = R"({"found": true, "terms": [],
  "occurrences": [{"path": [["inv0", 6, "INV"]], "child_id": 0, "name": "A", "direction": 0,
                   "primitive_type": "inv", "bit_term_count": 2, "net": "mask", "net_id": 9}],
  "graph": {"nodes": [{"path": [], "net": "mask", "net_id": 9, "occurrences": [0], "terms": []},
                      {"path": [], "net": "", "net_id": 0, "occurrences": [], "terms": [], "constant": "0"}],
            "edges": [{"kind": "assign", "from": 1, "to": 0}]},
  "constant": "0", "constant_sources": [{"value": "0", "path": [], "net": "", "net_id": 0}]})";

std::vector<const InstanceShape*> constantShapes(const SchematicView& sv) {
  std::vector<const InstanceShape*> out;
  for (const auto& s : sv.instances)
    if (s.constantValue) out.push_back(&s);
  return out;
}

bool near(ImVec2 a, ImVec2 b) { return std::abs(a.x - b.x) < 0.5f && std::abs(a.y - b.y) < 0.5f; }

// Whether a drawn wire tree starts at `from`'s pin and reaches `to`'s pin
// `toPin`: its driver is `from`, and one of its segments ends at each pin.
bool wired(const SchematicView& sv, const InstanceShape& from, const InstanceShape& to,
           const std::string& toPin) {
  const Port* src = from.ports.empty() ? nullptr : &from.ports[0];
  const Port* dst = nullptr;
  for (const auto& p : to.ports) if (p.name == toPin) dst = &p;
  if (!src || !dst) return false;
  const ImVec2 a = portAnchor(from, *src), b = portAnchor(to, *dst);
  for (const auto& r : sv.routes) {
    if (r.ref.path != from.path) continue;
    bool hasA = false, hasB = false;
    for (const auto& s : r.segments) {
      hasA = hasA || near(s.a, a) || near(s.b, a);
      hasB = hasB || near(s.a, b) || near(s.b, b);
    }
    if (hasA && hasB) return true;
  }
  return false;
}

} // namespace

TEST_F(SchematicClicks, AConstantZeroDrivesTheInverterItFeeds) {
  add(parseNet(kZeroIntoInverter));
  frame(3);
  const auto sources = constantShapes(sv());
  ASSERT_EQ(sources.size(), 1u);
  const InstanceShape& src = *sources[0];
  EXPECT_EQ(src.constantValue, '0');
  EXPECT_EQ(src.primitiveType, PrimitiveType::Constant);
  ASSERT_EQ(src.ports.size(), 1u);
  EXPECT_EQ(src.ports[0].name, "1'b0");
  EXPECT_EQ(src.ports[0].direction, Direction::Output);
  EXPECT_GT(src.ports[0].lx, 0.f);  // its output, on the right
  EXPECT_TRUE(SchematicLayout::isConstantSourcePath(src.path));
  EXPECT_TRUE(src.path.size() == 1);  // in the top, where the constant is
  const InstanceShape* inv = shape({{6, "inv0"}});
  ASSERT_NE(inv, nullptr);
  EXPECT_TRUE(wired(sv(), src, *inv, "A"));
  // Left of what it drives, like any driver.
  EXPECT_LT(src.x + src.w, inv->x);
}

TEST_F(SchematicClicks, AConstantOneFeedingSeveralSinksIsTheirOneDriver) {
  add(parseNet(R"({"found": true, "terms": [],
    "occurrences": [
      {"path": [["r1", 7, "RCV"]], "child_id": 0, "name": "A", "direction": 0, "bit_term_count": 1},
      {"path": [["r2", 8, "RCV"]], "child_id": 0, "name": "A", "direction": 0, "bit_term_count": 1},
      {"path": [["rb1", 15, "RCV"]], "child_id": 0, "name": "A", "direction": 0, "bit_term_count": 1}],
    "constant": "1", "constant_sources": [{"value": "1", "path": [], "net": "", "net_id": 1}]})"));
  frame(3);
  const auto sources = constantShapes(sv());
  ASSERT_EQ(sources.size(), 1u);
  EXPECT_EQ(sources[0]->constantValue, '1');
  for (const auto& [id, name] : std::vector<std::pair<unsigned, std::string>>{{7, "r1"}, {8, "r2"}, {15, "rb1"}}) {
    const InstanceShape* sink = shape({{id, name}});
    ASSERT_NE(sink, nullptr) << name;
    EXPECT_TRUE(wired(sv(), *sources[0], *sink, "A")) << name;
  }
}

TEST_F(SchematicClicks, MixedBusBitsKeepTheirOwnConstants) {
  // `assign m = 2'b10`: m[0] is on the 0 net, m[1] on the 1 net.
  add(parseNet(R"({"found": true, "terms": [],
    "occurrences": [{"path": [["rb0", 14, "RCV"]], "child_id": 0, "name": "A", "direction": 0,
                     "bit_term_count": 1, "net": "m[0]", "net_id": 15, "net_bit": 0}],
    "constant": "0", "constant_sources": [{"value": "0", "path": [], "net": "", "net_id": 0}]})"));
  add(parseNet(R"({"found": true, "terms": [],
    "occurrences": [{"path": [["rb1", 15, "RCV"]], "child_id": 0, "name": "A", "direction": 0,
                     "bit_term_count": 1, "net": "m[1]", "net_id": 15, "net_bit": 1}],
    "constant": "1", "constant_sources": [{"value": "1", "path": [], "net": "", "net_id": 1}]})"));
  frame(3);
  const auto sources = constantShapes(sv());
  ASSERT_EQ(sources.size(), 2u);
  const InstanceShape* rb0 = shape({{14, "rb0"}});
  const InstanceShape* rb1 = shape({{15, "rb1"}});
  ASSERT_TRUE(rb0 && rb1);
  for (const auto* s : sources) {
    const InstanceShape* sink = s->constantValue == '0' ? rb0 : rb1;
    const InstanceShape* other = s->constantValue == '0' ? rb1 : rb0;
    EXPECT_TRUE(wired(sv(), *s, *sink, "A")) << s->constantValue;
    EXPECT_FALSE(wired(sv(), *s, *other, "A")) << s->constantValue;
  }
  EXPECT_NE(sources[0]->constantValue, sources[1]->constantValue);
}

TEST_F(SchematicClicks, XAndZConstantsAreSourcesAnUndrivenNetIsNot) {
  add(parseNet(R"({"found": true, "terms": [],
    "occurrences": [{"path": [["rx", 9, "RCV"]], "child_id": 0, "name": "A", "direction": 0, "bit_term_count": 1}],
    "constant": "x", "constant_sources": [{"value": "x", "path": [], "net": "", "net_id": 17}]})"));
  add(parseNet(R"({"found": true, "terms": [],
    "occurrences": [{"path": [["rz", 10, "RCV"]], "child_id": 0, "name": "A", "direction": 0, "bit_term_count": 1}],
    "constant": "Z", "constant_sources": [{"value": "Z", "path": [], "net": "", "net_id": 18}]})"));
  // An undriven net: a sink and nothing else, no constant.
  add(parseNet(R"({"found": true, "terms": [],
    "occurrences": [{"path": [["ru", 11, "RCV"]], "child_id": 0, "name": "A", "direction": 0, "bit_term_count": 1},
                    {"path": [["rv", 12, "RCV"]], "child_id": 0, "name": "A", "direction": 0, "bit_term_count": 1}]})"));
  frame(3);
  std::map<char, const InstanceShape*> byValue;
  for (const auto* s : constantShapes(sv())) byValue[s->constantValue] = s;
  ASSERT_EQ(byValue.size(), 2u);
  ASSERT_TRUE(byValue.count('x') && byValue.count('z'));
  EXPECT_TRUE(wired(sv(), *byValue['x'], *shape({{9, "rx"}}), "A"));
  EXPECT_TRUE(wired(sv(), *byValue['z'], *shape({{10, "rz"}}), "A"));
  // Nothing drives the undriven net: no route starts at a constant there.
  for (const auto* s : constantShapes(sv())) {
    EXPECT_FALSE(wired(sv(), *s, *shape({{11, "ru"}}), "A"));
    EXPECT_FALSE(wired(sv(), *s, *shape({{12, "rv"}}), "A"));
  }
}

TEST_F(SchematicClicks, AnOrdinaryNetGetsNoConstantSource) {
  showFirstNet();
  EXPECT_TRUE(constantShapes(sv()).empty());
}

TEST_F(SchematicClicks, AMessageWithoutConstantMetadataStillLoads) {
  // An older host: no "constant", no "constant_sources", no node constant.
  const Equipotential eq = parseNet(R"({"found": true, "terms": [],
    "occurrences": [{"path": [["u1", 1, "M"]], "child_id": 10, "name": "Q", "direction": 1, "bit_term_count": 1},
                    {"path": [["u2", 2, "M"]], "child_id": 20, "name": "A", "direction": 0, "bit_term_count": 1}],
    "graph": {"nodes": [{"path": [], "net": "n", "net_id": 3, "occurrences": [0, 1], "terms": []}], "edges": []}})");
  EXPECT_EQ(eq.constant, 0);
  EXPECT_TRUE(eq.constantSources.empty());
  ASSERT_TRUE(eq.graph);
  EXPECT_EQ(eq.graph->nodes[0].constant, 0);
  add(eq);
  frame(3);
  EXPECT_TRUE(constantShapes(sv()).empty());
  ASSERT_TRUE(shape({{1, "u1"}}) && shape({{2, "u2"}}));
  EXPECT_TRUE(wired(sv(), *shape({{1, "u1"}}), *shape({{2, "u2"}}), "A"));
}

TEST_F(SchematicClicks, ClickingAConstantSourceAsksTheHostNothing) {
  add(parseNet(kZeroIntoInverter));
  frame(3);
  const auto sources = constantShapes(sv());
  ASSERT_EQ(sources.size(), 1u);
  const InstanceShape src = *sources[0];
  provider.sent.clear();
  const ImVec2 a = portAnchor(src, src.ports[0]);
  moveTo(toScreen(ImVec2(a.x + 4.f, a.y)));
  click();
  moveTo(toScreen(ImVec2(src.x + src.w * 0.3f, src.y + src.h * 0.5f)));
  click();
  doubleClick();
  for (const auto& s : provider.sent) {
    const auto j = nlohmann::json::parse(s);
    // Its made-up path never reaches the host.
    const auto path = readPath(j);
    EXPECT_FALSE(path && SchematicLayout::isConstantSourcePath(*path)) << s;
    EXPECT_NE(j.value("request", ""), "load_equipotential") << s;
    EXPECT_NE(j.value("request", ""), "instance_selected") << s;
  }
  EXPECT_FALSE(SelectionStore::hasSelection());
}

TEST_F(SchematicClicks, AConstantInAModuleIsDrawnInItsFrame) {
  // `tie_hi ts(.o(sub_o)); RCV rs(.A(sub_o))`, ts assigning 1'b1 to o: the
  // constant is inside ts, reached through its pin o.
  EquipotentialView::setShowHierarchy(true);
  add(parseNet(R"({"found": true, "terms": [],
    "occurrences": [{"path": [["rs", 13, "RCV"]], "child_id": 0, "name": "A", "direction": 0,
                     "bit_term_count": 2, "net": "sub_o", "net_id": 14}],
    "graph": {"nodes": [
        {"path": [], "net": "sub_o", "net_id": 14, "occurrences": [0], "terms": []},
        {"path": [["ts", 12, "tie_hi"]], "net": "o", "net_id": 2, "occurrences": [], "terms": []},
        {"path": [["ts", 12, "tie_hi"]], "net": "", "net_id": 1, "occurrences": [], "terms": [], "constant": "1"}],
      "edges": [
        {"kind": "port", "from": 0, "to": 1,
         "pin": {"name": "o", "child_id": 0, "path": [["ts", 12, "tie_hi"]], "direction": 1}},
        {"kind": "assign", "from": 2, "to": 1}]},
    "constant": "1",
    "constant_sources": [{"value": "1", "path": [["ts", 12, "tie_hi"]], "net": "", "net_id": 1}]})"));
  frame(3);
  const auto sources = constantShapes(sv());
  ASSERT_EQ(sources.size(), 1u);
  const InstanceShape& src = *sources[0];
  ASSERT_EQ(src.path.size(), 2u);
  EXPECT_EQ(src.path[0].id, 12u);  // under ts
  EXPECT_TRUE(SchematicLayout::shownName(src, [](const std::string& s) { return 7.f * float(s.size()); }).empty());
  const InstanceShape* frame = nullptr;
  for (const auto& s : sv().instances)
    if (s.isHierGroup && s.path == InstancePath{{12, "ts"}}) frame = &s;
  ASSERT_NE(frame, nullptr) << "ts gets a frame";
  EXPECT_GE(src.x, frame->x);
  EXPECT_LE(src.x + src.w, frame->x + frame->w);
  EXPECT_GE(src.y, frame->y);
  EXPECT_LE(src.y + src.h, frame->y + frame->h);
  // Its wire leaves ts through a frame pin (o), on to rs.A.
  const InstanceShape* rs = shape({{13, "rs"}});
  ASSERT_NE(rs, nullptr);
  bool reachesRs = false, crossesEdgeOnce = false;
  for (const auto& r : sv().routes)
    for (const auto& s : r.segments) {
      const ImVec2 a = portAnchor(*rs, rs->ports[0]);
      reachesRs = reachesRs || near(s.a, a) || near(s.b, a);
    }
  for (const auto& s : sv().instances)
    for (const auto& p : s.ports)
      if (p.framePin && p.name == "o") crossesEdgeOnce = true;
  EXPECT_TRUE(reachesRs);
  EXPECT_TRUE(crossesEdgeOnce);
}

TEST_F(SchematicClicks, AConstantReplyIsNotAnUnconnectedPin) {
  const nlohmann::json reply = nlohmann::json::parse(kZeroIntoInverter);
  nlohmann::json withStart = reply;
  withStart["start"] = {{"path", {6}}, {"term_id", 0}};
  EXPECT_FALSE(EquipotentialView::noteUnconnectedReply(withStart, withStart.get<Equipotential>()));
  // The same pin alone on a net nothing drives is not connected.
  nlohmann::json alone = withStart;
  alone.erase("constant");
  alone.erase("constant_sources");
  alone.erase("graph");
  EXPECT_TRUE(EquipotentialView::noteUnconnectedReply(alone, alone.get<Equipotential>()));
}

TEST_F(SchematicClicks, ASampledZeroIsNoConstant) {
  // A captured value of 0 on an ordinary net labels its wire; it never
  // makes the net structurally constant.
  showFirstNet();
  std::string error;
  ASSERT_TRUE(SignalValueStore::setResponse(nlohmann::json::parse(R"({
    "response": "signal_values_response", "time": "5", "unit": "ns",
    "items": [{"id_path": [1], "term_id": 10, "value": "0", "label": "q"}]})"), &error)) << error;
  frame(3);
  bool labeled = false;
  for (const auto& r : sv().routes) labeled = labeled || r.label == "q = 0";
  EXPECT_TRUE(labeled) << "the overlay still labels the sampled net";
  EXPECT_TRUE(constantShapes(sv()).empty());
  SignalValueStore::clear();
}

TEST_F(SchematicClicks, ACapturedBusReadsAsOneValueAndNewValuesMoveNothing) {
  // Values given by net name: a merged bus wire reads all its bits, and a
  // click on it tells the host which captured signal it is.
  for (int bit = 0; bit < 8; ++bit) {
    Equipotential e{true, {}, {}};
    const std::string at = "[" + std::to_string(bit) + "]";
    e.occurrences.push_back(occ("u1", 1, "Q", 10, Direction::Output, 8, bit));
    e.occurrences.push_back(occ("u2", 2, "D", 20, Direction::Input, 8, bit));
    for (auto& o : e.occurrences) {
      o.term.net    = "data" + at;
      o.term.netId  = 7;
      o.term.netBit = bit;
    }
    add(std::move(e));
  }
  auto sample = [&](const std::string& value) {
    std::string error;
    ASSERT_TRUE(SignalValueStore::setResponse({{"time", "5"}, {"unit", "ns"},
        {"items", {{{"path", nlohmann::json::array()}, {"net", "data"}, {"msb", 7}, {"lsb", 0}, {"value", value}}}}},
        &error)) << error;
    frame(3);
  };
  sample("10100101");
  ASSERT_EQ(sv().routes.size(), 1u);
  EXPECT_EQ(sv().routes[0].labelText, "0xa5");
  const float x = shape({{2, "u2"}})->x;
  sample("00010001");
  EXPECT_EQ(sv().routes[0].labelText, "0x11");
  EXPECT_EQ(shape({{2, "u2"}})->x, x);

  moveTo(wireScreen(sv(), sv().routes[0]));
  click();
  const auto notes = sent("net_selected");
  ASSERT_EQ(notes.size(), 1u);
  EXPECT_EQ(notes[0]["net_id"], 7);
  EXPECT_FALSE(notes[0].contains("bit"));
  EXPECT_EQ(notes[0]["signal"], (nlohmann::json{{"path", nlohmann::json::array()}, {"net", "data"}}));

  // Show Value As > ASCII, in the wire's menu.
  auto clickItem = [&](const char* label) {
    ImGuiContext& g = *ImGui::GetCurrentContext();
    if (g.OpenPopupStack.empty()) return false;
    ImGuiWindow* menu = g.OpenPopupStack.back().Window;
    if (!menu) return false;
    const ImGuiID id = menu->GetID(label);
    for (float y = menu->Pos.y + 2.f; y < menu->Pos.y + menu->Size.y; y += 4.f) {
      moveTo(ImVec2(menu->Pos.x + 30.f, y));
      frame();
      if (g.HoveredIdPreviousFrame != id) continue;
      click();
      frame(2);
      return true;
    }
    return false;
  };
  auto openMenu = [&] {
    moveTo(wireScreen(sv(), sv().routes[0]));
    ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Right, true);
    frame();
    ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Right, false);
    frame(2);
  };
  openMenu();
  ASSERT_TRUE(clickItem("Show Value As"));
  ASSERT_TRUE(clickItem("ASCII"));
  const auto chosen = sent("value_format_selected");
  ASSERT_EQ(chosen.size(), 1u);
  EXPECT_EQ(chosen[0]["format"], "ascii");
  EXPECT_EQ(chosen[0]["signals"],
            nlohmann::json::array({{{"path", nlohmann::json::array()}, {"net", "data"}}}));
  sample("01001000");
  EXPECT_EQ(sv().routes[0].labelText, "\"H\"");
  const float asciiX = shape({{2, "u2"}})->x;
  sample("0100100X");
  EXPECT_EQ(sv().routes[0].labelText, "0x4x");
  EXPECT_EQ(shape({{2, "u2"}})->x, asciiX) << "hex for unknown bits has its room too";
  EXPECT_NE(sv().exportSvg().find("0x4x"), std::string::npos);
  sample("01001000");
  EXPECT_NE(sv().exportSvg().find("&quot;H&quot;"), std::string::npos);

  SignalValueStore::clear();
  SignalValueStore::clearFormats();
}

TEST_F(SchematicClicks, AWireWithNoCapturedBusOffersNoValueFormat) {
  showFirstNet();
  moveTo(wireScreen(sv(), sv().routes[0]));
  ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Right, true);
  frame();
  ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Right, false);
  frame(2);
  ImGuiContext& g = *ImGui::GetCurrentContext();
  ASSERT_FALSE(g.OpenPopupStack.empty());
  ImGuiWindow* menu = g.OpenPopupStack.back().Window;
  const ImGuiID id = menu->GetID("Show Value As");
  for (float y = menu->Pos.y + 2.f; y < menu->Pos.y + menu->Size.y; y += 4.f) {
    moveTo(ImVec2(menu->Pos.x + 30.f, y));
    frame();
    EXPECT_NE(g.HoveredIdPreviousFrame, id);
  }
}


// ---------------------------------------------------------------------------
// Exploring from the top or from inside a module draws the same (issue #128)
// ---------------------------------------------------------------------------

namespace {

// u1.Q -> u2.A -> g0 (a buffer in u2) -> u2.Y -> u3.D, as a host answers:
// each net with its graph, and u2's view with each pin's net.
nlohmann::json netIntoU2() {
  return nlohmann::json::parse(R"({
    "response": "equipotential_response", "found": true, "terms": [],
    "occurrences": [
      {"path": [["u1", 1, "DRV"]], "name": "Q", "child_id": 10, "direction": 1, "bit_term_count": 1,
       "net": "n1", "net_id": 7},
      {"path": [["u2", 2, "sub"], ["g0", 5, "BUF"]], "name": "I", "child_id": 0, "direction": 0,
       "primitive_type": "buf", "bit_term_count": 2, "net": "a", "net_id": 1}],
    "graph": {"nodes": [{"path": [], "net": "n1", "net_id": 7, "occurrences": [0], "terms": []},
                        {"path": [["u2", 2, "sub"]], "net": "a", "net_id": 1, "occurrences": [1], "terms": []}],
              "edges": [{"kind": "port", "from": 0, "to": 1,
                         "pin": {"path": [["u2", 2, "sub"]], "name": "A", "child_id": 20, "direction": 0}}]}})");
}
// The same net on the top sheet (load_top_view): one level, u2 a box, no graph.
nlohmann::json topSheetNetIntoU2() {
  return nlohmann::json::parse(R"({
    "terms": [],
    "occurrences": [
      {"path": [["u1", 1, "DRV"]], "name": "Q", "child_id": 10, "direction": 1, "bit_term_count": 1,
       "net": "n1", "net_id": 7},
      {"path": [["u2", 2, "sub"]], "name": "A", "child_id": 20, "direction": 0, "has_instances": true,
       "bit_term_count": 2, "net": "n1", "net_id": 7}]})");
}
nlohmann::json netOutOfU2() {
  return nlohmann::json::parse(R"({
    "response": "equipotential_response", "found": true, "terms": [],
    "occurrences": [
      {"path": [["u2", 2, "sub"], ["g0", 5, "BUF"]], "name": "O", "child_id": 1, "direction": 1,
       "primitive_type": "buf", "bit_term_count": 2, "net": "y", "net_id": 2},
      {"path": [["u3", 3, "RCV"]], "name": "D", "child_id": 0, "direction": 0, "bit_term_count": 1,
       "net": "n2", "net_id": 8}],
    "graph": {"nodes": [{"path": [["u2", 2, "sub"]], "net": "y", "net_id": 2, "occurrences": [0], "terms": []},
                        {"path": [], "net": "n2", "net_id": 8, "occurrences": [1], "terms": []}],
              "edges": [{"kind": "port", "from": 1, "to": 0,
                         "pin": {"path": [["u2", 2, "sub"]], "name": "Y", "child_id": 21, "direction": 1}}]}})");
}
nlohmann::json u2ViewWithNets() {
  return nlohmann::json::parse(R"({
    "response": "instance_view_response", "found": true, "path": ["u2"], "id_path": [2],
    "model": "sub", "instance_count": 1, "contents": true,
    "nets": [
      {"terms": [{"name": "A", "child_id": 20, "direction": 0, "net": "a", "net_id": 1}],
       "occurrences": [{"path": [["u2", 2, "sub"], ["g0", 5, "BUF"]], "name": "I", "child_id": 0,
                        "direction": 0, "primitive_type": "buf", "bit_term_count": 2, "net": "a", "net_id": 1}]},
      {"terms": [{"name": "Y", "child_id": 21, "direction": 1, "net": "y", "net_id": 2}],
       "occurrences": [{"path": [["u2", 2, "sub"], ["g0", 5, "BUF"]], "name": "O", "child_id": 1,
                        "direction": 1, "primitive_type": "buf", "bit_term_count": 2, "net": "y", "net_id": 2}]}]
  })");
}

} // namespace

class TopDownBottomUp : public OpenInstance {
 protected:
  void clearView() {
    for (auto* eq : eqs) delete eq;
    eqs.clear();
    EquipotentialView::resetLayout();
    provider.sent.clear();
    frame(2);
  }
  const InstanceShape* frameU2() const { return frameOf(kU2); }
  // From the top: the top sheet's net from u1 to u2's box; open u2 with
  // its "+"; click the pin u2.Y left open on its frame and get its net.
  std::string fromTheTop() {
    Equipotential sheet = topSheetNetIntoU2().get<Equipotential>();
    sheet.found = true;
    add(sheet);
    frame(3);
    const InstanceShape* box = shape(kU2);
    EXPECT_NE(box, nullptr);
    if (!box) return "";
    moveTo(toScreen(glyphCenter(*box)));
    click();
    EXPECT_EQ(sent("load_instance_view").size(), 1u);
    EquipotentialView::applyInstanceView(u2ViewWithNets());
    frame(3);
    const InstanceShape* y = flagNamed("Y");
    EXPECT_NE(y, nullptr);
    if (!y) return "";
    moveTo(toScreen(ImVec2(y->x, y->y)));
    click();
    EXPECT_EQ(sent("load_equipotential").size(), 1u);
    add(netOutOfU2().get<Equipotential>());
    frame(3);
    return EquipotentialView::exportSvg();
  }
  // From inside: g0's two nets (its pins clicked), then the "+" on the
  // frame they put around it opens u2 whole.
  std::string fromInside() {
    add(netIntoU2().get<Equipotential>());
    frame(3);
    add(netOutOfU2().get<Equipotential>());
    frame(3);
    const InstanceShape* fr = frameU2();
    EXPECT_NE(fr, nullptr);
    if (!fr) return "";
    EXPECT_TRUE(canShowHierToggle(*fr));
    EXPECT_FALSE(fr->hierExpanded);  // a "+": u2 isn't opened
    moveTo(toScreen(glyphCenter(*fr)));
    click();
    EXPECT_EQ(sent("load_instance_view").size(), 1u);
    EquipotentialView::applyInstanceView(u2ViewWithNets());
    frame(3);
    EXPECT_TRUE(EquipotentialView::isOpened(kU2));
    return EquipotentialView::exportSvg();
  }
};

// Opened from the top, u2's pins A and Y are frame pins once both nets are
// in, as when the same nets are reached from inside u2 without opening it.
TEST_F(TopDownBottomUp, AnOpenedInstanceKeepsItsFramePins) {
  fromTheTop();
  const InstanceShape* fr = frameU2();
  ASSERT_NE(fr, nullptr);
  EXPECT_TRUE(fr->hierExpanded);
  std::set<std::string> pins;
  for (const auto& p : fr->ports)
    if (p.framePin && !p.innerFace) pins.insert(p.name);
  EXPECT_EQ(pins, (std::set<std::string>{"A", "Y"}));
  EXPECT_EQ(flagNamed("Y"), nullptr);  // its net outside is in: no open pin left
}

// Captured values at an opened instance's pins, next to their names: both on
// its frame pins and on a pin with nothing outside in view.
TEST_F(TopDownBottomUp, AnOpenedInstancesPinsShowTheirCapturedValues) {
  auto sample = [&](const char* a, const char* y) {
    std::string error;
    ASSERT_TRUE(SignalValueStore::setResponse({{"time", "5"}, {"unit", "ns"},
        {"items", {{{"path", {"u2"}}, {"net", "a"}, {"value", a}},
                   {{"path", {"u2"}}, {"net", "y"}, {"value", y}}}}}, &error)) << error;
    frame(3);
  };
  sample("1", "0");
  Equipotential sheet = topSheetNetIntoU2().get<Equipotential>();
  sheet.found = true;
  add(sheet);
  EquipotentialView::openInstance({{2, "u2"}});
  EquipotentialView::applyInstanceView(u2ViewWithNets());
  frame(3);
  auto framePin = [&](const std::string& name) -> const Port* {
    const InstanceShape* fr = frameU2();
    if (fr)
      for (const auto& p : fr->ports)
        if (p.framePin && !p.innerFace && p.name == name) return &p;
    return nullptr;
  };
  ASSERT_NE(framePin("A"), nullptr);
  EXPECT_EQ(framePin("A")->edgeValue, "1");
  const InstanceShape* y = flagNamed("Y");
  ASSERT_NE(y, nullptr);
  EXPECT_EQ(y->ports[0].edgeValue, "0");

  // The wire inside, from the frame pin, is u2's net a.
  const SchematicView::NetRoute* inside = nullptr;
  for (const auto& r : sv().routes)
    if (r.netName == "a") inside = &r;
  ASSERT_NE(inside, nullptr);
  EXPECT_EQ(inside->valueText, "1");
  ASSERT_TRUE(inside->signal);
  EXPECT_EQ(*inside->signal, (SignalValueStore::Signal{{"u2"}, "a"}));

  // Both nets in: Y is a frame pin too. A new sample moves nothing.
  add(netOutOfU2().get<Equipotential>());
  frame(3);
  ASSERT_NE(framePin("Y"), nullptr);
  EXPECT_EQ(framePin("Y")->edgeValue, "0");
  const float x = shape({{3, "u3"}})->x;
  sample("X", "1");
  EXPECT_EQ(framePin("A")->edgeValue, "X");
  EXPECT_EQ(framePin("Y")->edgeValue, "1");
  EXPECT_EQ(shape({{3, "u3"}})->x, x);

  SignalValueStore::clear();
  frame(3);
  EXPECT_EQ(framePin("A")->edgeValue, "");
  EXPECT_EQ(framePin("A")->edgeValueW, 0.f);
}

// A bus merged on the frame's edge reads as one value.
TEST_F(OpenInstance, ACapturedBusOnTheFramesEdgeReadsAsOneValue) {
  showU2();
  nlohmann::json view = busView();
  for (auto& net : view["nets"])
    for (auto& term : net["terms"]) {
      if (!term.contains("bit")) continue;
      term["net"]     = "y[" + std::to_string(term["bit"].get<int>()) + "]";
      term["net_id"]  = 4;
      term["net_bit"] = term["bit"];
    }
  std::string error;
  ASSERT_TRUE(SignalValueStore::setResponse({{"time", "5"}, {"unit", "ns"},
      {"items", {{{"path", nlohmann::json::array({"u2"})}, {"net", "y"}, {"msb", 3}, {"lsb", 0},
                  {"value", "1010"}}}}}, &error)) << error;
  EquipotentialView::openInstance({{2, "u2"}});
  EquipotentialView::applyInstanceView(view);
  frame(3);
  const InstanceShape* y = flagNamed("Y[3:0]");
  ASSERT_NE(y, nullptr);
  EXPECT_EQ(y->ports[0].edgeValue, "0xa");
  EXPECT_NE(sv().exportSvg().find("0xa"), std::string::npos);
  SignalValueStore::clear();
}

TEST_F(TopDownBottomUp, AFrameReachedFromInsideOpensWithItsPlus) {
  const std::string svg = fromInside();
  EXPECT_NE(svg, "");
  const InstanceShape* fr = frameU2();
  ASSERT_NE(fr, nullptr);
  EXPECT_TRUE(fr->hierExpanded);  // now a "-"
}

// The same drawing either way: the same shapes, pins, frame pins, labels
// and wires, in the same order. Coordinates aside: the boxes kept in place
// as each step is laid out (layout hints) depend on the steps taken, by a
// fraction of a pixel here.
TEST_F(TopDownBottomUp, BothWaysDrawTheSame) {
  auto shapeOf = [](const std::string& svg) {
    return std::regex_replace(svg, std::regex(R"(-?[0-9]+(\.[0-9]+)?)"), "#");
  };
  const std::string top = fromTheTop();
  clearView();
  const std::string inside = fromInside();
  ASSERT_NE(top, "");
  EXPECT_EQ(shapeOf(top), shapeOf(inside));
  EXPECT_NE(top.find("class=\"module\""), std::string::npos);
}

// ---------------------------------------------------------------------------
// RTL expression groups (View > Group RTL Expressions, ExpressionGroups.h)
// ---------------------------------------------------------------------------
namespace {
InstTermOccurrence opPin(const std::string& inst, unsigned instId, PrimitiveType type, const std::string& term,
                         unsigned termId, Direction dir, const std::string& net, unsigned netId) {
  InstTermOccurrence o = occ(inst, instId, term, termId, dir, 2);
  o.primitiveType = type;
  o.has_sources   = true;
  o.term.net      = net;
  o.term.netId    = netId;
  return o;
}
}  // namespace

// x (another statement) -> a -> r (one statement: r's range contains a's)
// -> the flop q. Off by default: no ranges asked for, every operator drawn.
TEST_F(SchematicClicks, RtlExpressionsGroupIntoOneBoxAndExpandInPlace) {
  const auto Or = PrimitiveType::Or;
  Equipotential w{true, {}, {}}, t{true, {}, {}}, p{true, {}, {}};
  w.occurrences = { opPin("x", 1, PrimitiveType::And, "Y", 0, Direction::Output, "w", 7),
                    opPin("a", 2, Or, "A", 1, Direction::Input, "w", 7) };
  t.occurrences = { opPin("a", 2, Or, "Y", 0, Direction::Output, "t", 8),
                    opPin("r", 3, Or, "A", 1, Direction::Input, "t", 8) };
  p.occurrences = { opPin("r", 3, Or, "Y", 0, Direction::Output, "p", 9),
                    opPin("q", 4, PrimitiveType::Dff, "D", 1, Direction::Input, "p", 9) };
  add(w); add(t); add(p);
  frame(3);
  EXPECT_TRUE(sent("get_source_ranges").empty());
  ASSERT_NE(shape({{2, "a"}}), nullptr);

  ViewOptions::current().groupExpressions = true;
  frame(3);
  // One request for every operator with sources, never the flop; asked once.
  auto asked = sent("get_source_ranges");
  ASSERT_EQ(asked.size(), 1u);
  EXPECT_EQ(asked[0]["instances"], nlohmann::json::parse("[[1], [2], [3]]"));
  EXPECT_NE(shape({{2, "a"}}), nullptr);  // no ranges yet: drawn as they are

  EquipotentialView::applySourceRanges(nlohmann::json::parse(R"({"instances": [
      {"id_path": [1], "found": true, "origins": [{"file": "/s/f.sv", "line": 4, "column": 1, "end_line": 4, "end_column": 9}]},
      {"id_path": [2], "found": true, "origins": [{"file": "/s/f.sv", "line": 5, "column": 20, "end_line": 5, "end_column": 30}]},
      {"id_path": [3], "found": true, "origins": [{"file": "/s/f.sv", "line": 5, "column": 10, "end_line": 5, "end_column": 30}]}]})"));
  frame(3);
  EXPECT_EQ(shape({{2, "a"}}), nullptr);
  EXPECT_EQ(shape({{3, "r"}}), nullptr);
  EXPECT_NE(shape({{1, "x"}}), nullptr);
  EXPECT_NE(shape({{4, "q"}}), nullptr);
  const InstanceShape* box = nullptr;
  for (const auto& s : sv().instances)
    if (isExpressionPath(s.path)) box = &s;
  ASSERT_NE(box, nullptr);
  EXPECT_EQ(box->name, "f.sv:5");
  EXPECT_FALSE(box->partialInterface);
  std::set<std::string> pins;
  for (const auto& port : box->ports) pins.insert(port.name);
  EXPECT_EQ(pins, (std::set<std::string>{ "w", "p" }));
  EXPECT_EQ(sent("get_source_ranges").size(), 1u);

  // A double-click on the box draws its operators again.
  const InstancePath boxPath = box->path;
  moveTo(boxCenterScreen(boxPath));
  doubleClick();
  frame(2);
  EXPECT_NE(shape({{2, "a"}}), nullptr);
  EXPECT_NE(shape({{3, "r"}}), nullptr);
  EXPECT_EQ(shape(boxPath), nullptr);
  // Nothing asked of the host for the box (the gates' own interfaces are).
  for (const auto& req : sent("expand_instance_terms"))
    EXPECT_LT(req["instance_id_path"].back().get<unsigned>(), kExpressionIdBase) << req.dump();

  ViewOptions::current().groupExpressions = false;
}

// A net's selection goes by net ids, so it survives what changes the pins
// its wires start from. u1.Q -n1-> u2.A and u2.Y[3:0] -n2[3:0]-> u3.A[3:0];
// in u2 (hierarchical), A feeds g0 on net a, and Y is driven on net y by
// r0 -- `split`: its top bit by b0.
class NetSelection : public OpenInstance {
 protected:
  static nlohmann::json pinJson(nlohmann::json path, const char* name, unsigned id, int direction,
                                const char* net, unsigned netId, int bit = -1) {
    nlohmann::json p{{"path", path}, {"name", name}, {"child_id", id}, {"direction", direction},
                     {"primitive_type", "unknown"}, {"bit_term_count", 8}, {"net", net}, {"net_id", netId}};
    if (bit >= 0) {
      p["bit"] = p["net_bit"] = bit;
      p["net"] = std::string(net) + "[" + std::to_string(bit) + "]";
    }
    return p;
  }
  static nlohmann::json level(const char* name, unsigned id, const char* model) { return {name, id, model}; }
  static nlohmann::json at(std::initializer_list<nlohmann::json> levels) {
    auto path = nlohmann::json::array();
    for (const auto& l : levels) path.push_back(l);
    return path;
  }
  void showNets() {
    auto net = [&](std::initializer_list<nlohmann::json> pins) {
      nlohmann::json body{{"terms", nlohmann::json::array()}, {"occurrences", nlohmann::json::array()}};
      for (const auto& p : pins) body["occurrences"].push_back(p);
      for (auto& o : body["occurrences"])
        if (o["path"][0][0] == "u2") o["has_instances"] = true;
      add(body.get<Equipotential>());
    };
    const auto u2 = level("u2", 2, "sub");
    net({pinJson(at({level("u1", 1, "DRV")}), "Q", 10, 1, "n1", 1), pinJson(at({u2}), "A", 20, 0, "n1", 1)});
    for (int b = 0; b < 4; ++b)
      net({pinJson(at({u2}), "Y", 21, 1, "n2", 2, b),
           pinJson(at({level("u3", 3, "REG")}), "A", 30, 0, "n2", 2, b)});
    frame(3);
  }
  void openU2(bool split) {
    const auto u2 = level("u2", 2, "sub");
    nlohmann::json reply = u2View();
    reply["nets"] = nlohmann::json::array();
    auto net = [&](nlohmann::json term, nlohmann::json occ) {
      term.erase("path");
      reply["nets"].push_back({{"terms", nlohmann::json::array({term})},
                               {"occurrences", nlohmann::json::array({occ})}});
    };
    net(pinJson({}, "A", 20, 0, "a", 0), pinJson(at({u2, level("g0", 5, "BUF")}), "I", 0, 0, "a", 0));
    for (int b = 0; b < 4; ++b) {
      const bool other = split && b == 3;
      auto occ = pinJson(at({u2, level(other ? "b0" : "r0", other ? 7 : 6, "REG")}), other ? "O" : "Q", 1, 1, "y", 1, b);
      if (other) occ.erase("bit");
      net(pinJson({}, "Y", 21, 1, "y", 1, b), occ);
    }
    EquipotentialView::openInstance({{2, "u2"}});
    EquipotentialView::applyInstanceView(reply);
    frame(3);
  }
  void closeU2() {
    EquipotentialView::closeInstance({{2, "u2"}});
    frame(3);
  }
  // A wire tree of net `id` in the design at `path`.
  const SchematicView::NetRoute* wire(const InstancePath& path, unsigned id, std::optional<int> bit = std::nullopt) const {
    for (const auto& r : sv().routes)
      for (const auto& n : r.nets)
        if (n.path == path && n.netId == id && (!bit || n.bit == bit)) return &r;
    return nullptr;
  }
  // Clicks the wire, with Ctrl (Cmd on macOS) for the whole net.
  void clickWire(const SchematicView::NetRoute* r, bool whole) {
    ASSERT_NE(r, nullptr);
    const size_t index = size_t(r - sv().routes.data());
    frame(30);  // no double-click
    r = &sv().routes[index];  // rebuilt each frame, in the same order
    // A point of the wire out of every pin's reach (these wires are short)
    // and nearer to it than to the wire past a frame's pin.
    std::vector<const std::vector<SchematicLayout::RouteSegment>*> wires;
    for (const auto& route : sv().routes) wires.push_back(&route.segments);
    std::optional<ImVec2> clear;
    for (const auto& seg : r->segments)
      for (int i = 0; i < 19 && !clear; ++i) {  // from its middle out, ends excluded
        const float f = 0.5f + (i % 2 ? 0.05f : -0.05f) * float((i + 1) / 2);
        const ImVec2 p(seg.a.x + (seg.b.x - seg.a.x) * f, seg.a.y + (seg.b.y - seg.a.y) * f);
        const auto hit = SchematicInteraction::pickWire(wires, p, sv().transform.scale);
        if (hit && &sv().routes[*hit] == r &&
            !SchematicInteraction::pickPin(sv().instances, p, sv().transform.scale)) clear = p;
      }
    ASSERT_TRUE(clear.has_value());
    moveTo(toScreen(*clear));
    const ImGuiKey mod = ImGui::GetIO().ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl;
    if (whole) ImGui::GetIO().AddKeyEvent(mod, true);
    frame();
    click();
    if (whole) ImGui::GetIO().AddKeyEvent(mod, false);
    frame(2);
    ASSERT_TRUE(SelectionStore::hasNetSelection());
    ASSERT_EQ(SelectionStore::isWholeNet(), whole);
  }
  // The nets drawn selected, as "<path>#<net id>", and how many trees are
  // ringed as the driving end.
  std::set<std::string> selectedNets() const {
    std::set<std::string> out;
    for (const auto& r : sv().routes)
      if (r.selected)
        for (const auto& n : r.nets) out.insert(displayPath(n.path) + "#" + std::to_string(n.netId));
    return out;
  }
  int rings() const {
    return int(std::count_if(sv().routes.begin(), sv().routes.end(), [](const auto& r) { return r.driverMark; }));
  }
  const InstancePath top{}, u2{{2, "u2"}};
  using Nets = std::set<std::string>;
  const std::string t = displayPath(InstancePath{}), in = displayPath(InstancePath{{2, "u2"}});
};

TEST_F(NetSelection, AWholeNetGoesOnInsideAnInstanceOnceOpened) {
  showNets();
  clickWire(wire(top, 1), true);
  EXPECT_EQ(selectedNets(), (Nets{t + "#1"}));
  openU2(false);
  EXPECT_EQ(selectedNets(), (Nets{t + "#1", in + "#0"}));
  EXPECT_EQ(rings(), 1);
  EXPECT_TRUE(wire(top, 1)->driverMark);
}

TEST_F(NetSelection, AWholeNetClickedInsideStaysSelectedOnceClosedAndReopened) {
  showNets();
  openU2(false);
  clickWire(wire(u2, 0), true);
  EXPECT_EQ(selectedNets(), (Nets{t + "#1", in + "#0"}));
  closeU2();
  EXPECT_EQ(selectedNets(), (Nets{t + "#1"}));
  openU2(false);
  EXPECT_EQ(selectedNets(), (Nets{t + "#1", in + "#0"}));
}

TEST_F(NetSelection, AWholeBusStaysSelectedWhenTheFrameSplitsIt) {
  showNets();
  clickWire(wire(top, 2), true);
  openU2(true);
  ASSERT_NE(wire(top, 2, 0), wire(top, 2, 3));  // two trees now
  EXPECT_EQ(selectedNets(), (Nets{t + "#2", in + "#1"}));
  for (int b = 0; b < 4; ++b) {
    ASSERT_TRUE(wire(top, 2, b) && wire(u2, 1, b)) << b;
    EXPECT_TRUE(wire(top, 2, b)->selected && wire(u2, 1, b)->selected) << b;
  }
  EXPECT_EQ(rings(), 2);  // r0 and b0 drive it, not the frame's pins
  closeU2();
  EXPECT_EQ(selectedNets(), (Nets{t + "#2"}));
  EXPECT_EQ(rings(), 1);
}

TEST_F(NetSelection, OneBitOfASplitBusIsSelectedAlone) {
  showNets();
  openU2(true);
  clickWire(wire(u2, 1, 3), true);
  EXPECT_TRUE(wire(u2, 1, 3)->selected && wire(top, 2, 3)->selected);
  EXPECT_FALSE(wire(u2, 1, 0)->selected || wire(top, 2, 0)->selected);
}

// A plain click selects the net in one module, and only there.
TEST_F(NetSelection, AModulesNetStaysSelectedInThatModuleOnly) {
  showNets();
  clickWire(wire(top, 2), false);
  openU2(true);
  EXPECT_EQ(selectedNets(), (Nets{t + "#2"}));
  closeU2();
  EXPECT_EQ(selectedNets(), (Nets{t + "#2"}));

  openU2(false);
  clickWire(wire(u2, 0), false);
  EXPECT_EQ(selectedNets(), (Nets{in + "#0"}));
  closeU2();
  EXPECT_EQ(selectedNets(), Nets{});  // not drawn
  openU2(false);
  EXPECT_EQ(selectedNets(), (Nets{in + "#0"}));
}

TEST_F(NetSelection, SelectingSomethingElseForgetsTheNets) {
  showNets();
  clickWire(wire(top, 1), true);
  clickWire(wire(top, 2), true);
  EXPECT_EQ(selectedNets(), (Nets{t + "#2"}));
  SelectionStore::select({{1, "u1"}}, SelectionStore::Origin::Schematic);
  frame();
  EXPECT_EQ(selectedNets(), Nets{});
  EXPECT_TRUE(SelectionStore::selectedNets().empty());
  clickWire(wire(top, 1), true);
  SelectionStore::clear();  // as a new design does
  frame();
  EXPECT_EQ(selectedNets(), Nets{});
  EXPECT_TRUE(SelectionStore::selectedNets().empty());
}

// Pins reach over most of a short wire: a Ctrl+click there is the wire's,
// a plain click still the pin's.
TEST_F(NetSelection, CtrlClickOnAWiresEndOverAPinSelectsTheNet) {
  showNets();
  const auto& seg = wire(top, 1)->segments.front();
  const ImVec2 end = seg.a;
  ASSERT_TRUE(SchematicInteraction::pickPin(sv().instances, end, sv().transform.scale).has_value());
  moveTo(toScreen(end));
  click();
  EXPECT_FALSE(SelectionStore::hasNetSelection());
  frame(30);  // no double-click
  const ImGuiKey mod = ImGui::GetIO().ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl;
  ImGui::GetIO().AddKeyEvent(mod, true);
  frame();
  click();
  ImGui::GetIO().AddKeyEvent(mod, false);
  frame();
  EXPECT_TRUE(SelectionStore::isWholeNet());
  EXPECT_EQ(selectedNets(), (Nets{t + "#1"}));
}
