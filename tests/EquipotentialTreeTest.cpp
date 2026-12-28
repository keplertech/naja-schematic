// The Equipotential tab: a net as a tree of the hierarchy it goes through
// (EquipotentialTree), and its rows driven through a headless ImGui context.
#include "AppLogic.h"
#include "EquipotentialTree.h"
#include "EquipotentialTreeView.h"
#include "FakeNetlistProvider.h"
#include "GUIData.h"
#include "SelectionStore.h"

#include <imgui.h>
#include <nlohmann/json.hpp>

#include <gtest/gtest.h>

using json = nlohmann::json;

namespace {

using PinKind = EquipotentialTree::PinKind;

// Top net d[3], driven by a flop in u_core (its net q[3]) and read by a gate
// at the top and one in u_core/u_alu (net a[3]).
json reply() {
  json core = {"u_core", 1, "Core"}, alu = {"u_alu", 2, "Alu"};
  auto pin = [](json path, const char* name, int id, int direction, const char* net) {
    return json{{"path", path}, {"name", name}, {"child_id", id}, {"direction", direction},
                {"net", net}, {"net_id", 0}, {"net_bit", 3}};
  };
  return {
    {"found", true},
    {"terms", {{{"name", "d_out"}, {"child_id", 0}, {"direction", 1}, {"bit", 3}}}},
    {"occurrences", {pin({core, alu, {"u_and", 5, "AND2"}}, "A", 0, 0, "a[3]"),
                     pin({{"u_buf", 4, "BUF"}}, "I", 0, 0, "d[3]"),
                     pin({core, {"u_reg", 3, "DFF"}}, "Q", 2, 1, "q[3]")}},
    {"graph", {
      {"nodes", {{{"path", json::array()}, {"net", "d[3]"}, {"net_id", 0}, {"bit", 3},
                  {"occurrences", {1}}, {"terms", {0}}},
                 {{"path", {core}}, {"net", "q[3]"}, {"net_id", 0}, {"bit", 3},
                  {"occurrences", {2}}, {"terms", json::array()}},
                 {{"path", {core, alu}}, {"net", "a[3]"}, {"net_id", 0}, {"bit", 3},
                  {"occurrences", {0}}, {"terms", json::array()}}}},
      {"edges", {{{"kind", "port"}, {"from", 0}, {"to", 1},
                  {"pin", {{"path", {core}}, {"name", "q_o"}, {"child_id", 7}, {"direction", 1}, {"bit", 3}}}},
                 {{"kind", "port"}, {"from", 1}, {"to", 2},
                  {"pin", {{"path", {core, alu}}, {"name", "a_i"}, {"child_id", 8}, {"direction", 0}, {"bit", 3}}}}}}}}};
}

std::vector<std::string> labels(const EquipotentialTree::Module& m) {
  std::vector<std::string> out;
  for (const auto& p : m.pins) out.push_back(p.label);
  return out;
}
using Labels = std::vector<std::string>;

TEST(EquipotentialTreeTest, NestsPinsAndModulePinsByHierarchy) {
  const auto tree = EquipotentialTree::build(reply().get<Equipotential>());
  EXPECT_EQ(tree.name, "d[3]");
  EXPECT_EQ(tree.driver, "u_core/u_reg/Q");
  EXPECT_EQ(tree.drivers, 1u);
  EXPECT_EQ(tree.readers, 3u);

  const auto& top = tree.modules[0];
  EXPECT_EQ(labels(top), (Labels{"d_out[3]", "u_buf/I"}));
  EXPECT_EQ(top.pins[0].kind, PinKind::TopPort);
  EXPECT_FALSE(top.pins[0].driver);
  ASSERT_EQ(top.modules.size(), 1u);

  const auto& core = tree.modules[top.modules[0]];
  EXPECT_EQ(core.model, "Core");
  EXPECT_EQ(core.nets, (Labels{"q[3]"}));
  EXPECT_EQ(labels(core), (Labels{"u_reg/Q", "q_o[3]"}));  // the driver first
  EXPECT_TRUE(core.pins[0].driver);
  EXPECT_EQ(core.pins[0].model, "DFF");
  EXPECT_EQ(core.pins[1].kind, PinKind::ModulePort);
  EXPECT_FALSE(core.pins[1].driver);
  ASSERT_EQ(core.modules.size(), 1u);

  const auto& alu = tree.modules[core.modules[0]];
  EXPECT_EQ(alu.nets, (Labels{"a[3]"}));
  EXPECT_EQ(labels(alu), (Labels{"a_i[3]", "u_and/A"}));
}

TEST(EquipotentialTreeTest, WithoutAGraphNestsByThePinsPaths) {
  json j = reply();
  j.erase("graph");
  const auto tree = EquipotentialTree::build(j.get<Equipotential>());
  EXPECT_EQ(tree.name, "d[3]");
  ASSERT_EQ(tree.modules[0].modules.size(), 1u);
  const auto& core = tree.modules[tree.modules[0].modules[0]];
  EXPECT_EQ(core.model, "Core");
  EXPECT_EQ(core.nets, (Labels{"q[3]"}));
  EXPECT_EQ(labels(core), (Labels{"u_reg/Q"}));
}

TEST(EquipotentialTreeTest, AModuleOnlyGoneThroughIsListed) {
  json j = reply();
  j["occurrences"] = json::array({j["occurrences"][1]});
  for (auto& node : j["graph"]["nodes"]) node["occurrences"] = json::array();
  const auto tree = EquipotentialTree::build(j.get<Equipotential>());
  EXPECT_EQ(tree.driver, "");
  const auto& core = tree.modules[tree.modules[0].modules.at(0)];
  EXPECT_EQ(labels(core), (Labels{"q_o[3]"}));
}

TEST(EquipotentialTreeTest, AnonymousSiblingsStayApartAndTheDriversModuleIsFirst) {
  auto pin = [](int module, int direction) {
    return json{{"path", {{"", module, "M"}, {"g", 0, "BUF"}}}, {"name", "p"}, {"child_id", 0},
                {"direction", direction}};
  };
  const json j = {{"found", true}, {"terms", json::array()}, {"occurrences", {pin(1, 0), pin(2, 1)}}};
  const auto tree = EquipotentialTree::build(j.get<Equipotential>());
  ASSERT_EQ(tree.modules[0].modules.size(), 2u);
  EXPECT_EQ(tree.modules[tree.modules[0].modules[0]].path.back().id, 2u);
  EXPECT_EQ(tree.name, "<#1>/g/p");  // no net name sent: a pin's
}

TEST(EquipotentialTreeTest, AConstantIsADriver) {
  json j = reply();
  j.erase("graph");
  j["occurrences"].erase(2);
  j["constant"] = "0";
  j["constant_sources"] = json::array({{{"value", "0"}, {"path", {{"u_core", 1, "Core"}}}, {"net", ""}, {"net_id", 9}}});
  const auto tree = EquipotentialTree::build(j.get<Equipotential>());
  EXPECT_EQ(tree.driver, "u_core/1'b0");
  const auto& core = tree.modules[tree.modules[0].modules.at(0)];
  EXPECT_EQ(core.pins.at(0).kind, PinKind::Constant);
  EXPECT_FALSE(core.pins[0].termId);
}

class EquipotentialTab : public ::testing::Test {
 protected:
  void SetUp() override {
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1200.f, 800.f);
    io.DeltaTime   = 1.f / 60.f;
    io.IniFilename = nullptr;
    unsigned char* px; int w, h;
    io.Fonts->GetTexDataAsRGBA32(&px, &w, &h);
    SelectionStore::clear();
  }
  void TearDown() override {
    SelectionStore::clear();
    ImGui::DestroyContext();
  }
  void frame() {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(1200, 800));
    ImGui::Begin("tab", nullptr, ImGuiWindowFlags_NoTitleBar);
    top = ImGui::GetCursorScreenPos().y;
    if (auto go = EquipotentialTreeView::render(shown)) goTo = go;
    bottom = ImGui::GetCursorScreenPos().y;
    ImGui::End();
    ImGui::Render();
  }
  // Rows of text, each with the table's cell padding; 0 is the header.
  float rowHeight() const { return ImGui::GetFontSize() + 2 * ImGui::GetStyle().CellPadding.y; }
  int rows() const { return static_cast<int>((bottom - top) / rowHeight()); }
  void click(int row) {
    ImGuiIO& io = ImGui::GetIO();
    io.AddMousePosEvent(200.f, top + (row + 0.5f) * rowHeight());
    frame();
    for (bool down : {true, false}) {
      io.AddMouseButtonEvent(ImGuiMouseButton_Left, down);
      frame();
    }
  }
  std::vector<Equipotential*> shown;
  std::optional<EquipotentialView::FocusTarget> goTo;
  float top = 0.f, bottom = 0.f;
};

TEST_F(EquipotentialTab, OnlyTheFirstNetIsOpenAndANetRowTogglesIt) {
  auto a = reply().get<Equipotential>(), b = reply().get<Equipotential>();
  shown = {&a, &b};
  frame(); frame();
  // Header, net, d_out, u_buf/I, u_core, u_reg/Q, q_o, u_alu, a_i, u_and/A; net.
  EXPECT_EQ(rows(), 11);
  click(1);
  frame();
  EXPECT_EQ(rows(), 3);
  EXPECT_FALSE(SelectionStore::hasSelection());
}

TEST_F(EquipotentialTab, ASelectionMadeHereDoesNotBringPropertiesForward) {
  GUIData gui;
  FakeNetlistProvider provider;
  AppState state;
  state.guiData  = &gui;
  state.provider = &provider;
  setupProvider(state);
  const std::string reply = R"({"response":"properties_response","subject":"x","properties":[]})";
  SelectionStore::select({{1, "u1"}}, SelectionStore::Origin::Equipotential);
  provider.deliver(reply);
  EXPECT_FALSE(state.focusPropertiesTab);
  provider.deliver(reply);  // one asked for from a menu
  EXPECT_TRUE(state.focusPropertiesTab);
  state.focusPropertiesTab = false;
  SelectionStore::select({{2, "u2"}}, SelectionStore::Origin::Schematic);
  provider.deliver(reply);
  EXPECT_TRUE(state.focusPropertiesTab);
  SelectionStore::setListener(nullptr);
}

TEST_F(EquipotentialTab, AClickSelectsAndADoubleClickGoesToThePin) {
  auto a = reply().get<Equipotential>();
  shown = {&a};
  frame(); frame();
  click(5);  // u_core's u_reg/Q
  EXPECT_EQ(displayPath(SelectionStore::selected()), "u_core/u_reg");
  EXPECT_FALSE(goTo);
  click(5);
  ASSERT_TRUE(goTo);
  EXPECT_EQ(displayPath(goTo->path), "u_core/u_reg");
  EXPECT_EQ(goTo->termId, 2u);

  for (int i = 0; i < 60; ++i) frame();  // past the double-click time
  goTo.reset();
  click(7);  // the module u_alu: selected, still open
  click(7);
  ASSERT_TRUE(goTo);
  EXPECT_EQ(displayPath(goTo->path), "u_core/u_alu");
  EXPECT_FALSE(goTo->termId);
  EXPECT_EQ(rows(), 10);
}

}  // namespace
