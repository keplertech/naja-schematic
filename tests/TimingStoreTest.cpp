// TimingStore: parsing a timing engine's paths, the trace_path request and
// its reply, and the styling of the path drawn (docs/timing_paths.md). Then
// the "Timing" tab, drawn headless.
#include "TimingStore.h"

#include <imgui.h>
#include <nlohmann/json.hpp>
#include <gtest/gtest.h>

#include "AppFont.h"
#include "SelectionStore.h"
#include "ShowNetStore.h"
#include "StyleStore.h"
#include "TimingView.h"
#include "TraceStore.h"

using nlohmann::json;

namespace {

class TimingStoreTest : public ::testing::Test {
 protected:
  void SetUp() override { reset(); }
  void TearDown() override { reset(); }
  static void reset() {
    TimingStore::clear();
    TraceStore::clear();
    StyleStore::clear();
    SelectionStore::clear();
  }
  // Two cells and a register's input: 0.1 and 0.4 at the outputs.
  static json paths() {
    return json::parse(R"({"unit": "ns", "source": "engine", "separator": ".", "paths": [
      {"slack": -0.5, "points": [
        {"pin": "u1.Y", "delay": 0.1}, {"pin": "u2.A", "arrival": 0.15},
        {"pin": "u2.Y", "arrival": 0.55}, "r.D"]},
      {"name": "other", "points": [{"id_path": [3], "term_id": 2, "bit": 1}]}]})");
  }
  static json point(unsigned id, unsigned term, bool driver) {
    json p = {{"found", true}, {"id_path", {id}}, {"path", {"u" + std::to_string(id)}},
              {"term_id", term}, {"terminal", "T"}, {"model", "M"}};
    if (driver) p["driver"] = true;
    return p;
  }
  static json reply(int traceId) {
    return {{"response", "trace_path_response"}, {"trace_id", traceId}, {"gaps", json::array()},
            {"equipotentials", json::array()},
            {"points", {point(1, 1, true), point(2, 0, false), point(2, 1, true), point(9, 0, false)}}};
  }
  static int traceOf(const std::optional<json>& request) { return request->at("trace_id").get<int>(); }
};

TEST_F(TimingStoreTest, ParsesPathsAndDefaults) {
  EXPECT_EQ(TimingStore::setPaths(paths()), 0u);
  ASSERT_EQ(TimingStore::paths().size(), 2u);
  const auto& path = TimingStore::paths()[0];
  EXPECT_EQ(path.slack, -0.5);
  EXPECT_EQ(path.label(), "u1.Y -> r.D");
  EXPECT_EQ(path.points[0].delay, 0.1);
  EXPECT_FALSE(path.points[1].delay);                      // nothing to subtract from
  EXPECT_DOUBLE_EQ(path.points[2].delay.value(), 0.55 - 0.15);
  EXPECT_EQ(path.points[3].address, json({{"pin", "r.D"}}));
  EXPECT_EQ(TimingStore::paths()[1].label(), "other");
  EXPECT_EQ(TimingStore::paths()[1].endpoint, "<#3>/<pin #2>[1]");
  EXPECT_EQ(TimingStore::unit(), "ns");
  EXPECT_EQ(TimingStore::source(), "engine");
}

TEST_F(TimingStoreTest, ThePathToDraw) {
  json j = paths();
  j["show"] = 1;
  EXPECT_EQ(TimingStore::setPaths(j), 1u);
  j["show"] = nullptr;
  EXPECT_FALSE(TimingStore::setPaths(j));
  std::vector<std::string> errors;
  j["show"] = 2;
  EXPECT_FALSE(TimingStore::setPaths(j, &errors));
  EXPECT_EQ(errors.size(), 1u);
  EXPECT_EQ(TimingStore::setPaths(paths()["paths"]), 0u);  // a bare array
  EXPECT_FALSE(TimingStore::setPaths(json::array()));
}

TEST_F(TimingStoreTest, AMalformedPathKeepsTheOthersNumbers) {
  std::vector<std::string> errors;
  TimingStore::setPaths(json::parse(R"([3, {"points": [true, "a"]}, {"slack": "x"}])"), &errors);
  EXPECT_EQ(errors.size(), 3u);
  ASSERT_EQ(TimingStore::paths().size(), 3u);
  EXPECT_FALSE(TimingStore::request(0));
  EXPECT_FALSE(TimingStore::request(7));
  EXPECT_TRUE(TimingStore::request(1));
}

TEST_F(TimingStoreTest, RequestsAPathAndTakesItsReply) {
  TimingStore::setPaths(paths());
  const auto request = TimingStore::request(0);
  ASSERT_TRUE(request);
  EXPECT_EQ((*request)["request"], "trace_path");
  EXPECT_EQ((*request)["separator"], ".");
  EXPECT_EQ((*request)["points"].size(), 4u);
  EXPECT_TRUE(TimingStore::pending());
  EXPECT_EQ(TimingStore::takeReply(reply(traceOf(request) + 1)), -1);  // another's

  json answer = reply(traceOf(request));
  answer["points"][1] = {{"found", false}, {"message", "no pin u2.A"}};
  answer["gaps"]      = {2};
  EXPECT_EQ(TimingStore::takeReply(answer), traceOf(request));
  EXPECT_FALSE(TimingStore::pending());
  const auto& points = TimingStore::paths()[0].points;
  EXPECT_TRUE(points[0].resolved && points[0].driver);
  EXPECT_EQ(points[0].model, "M");
  EXPECT_FALSE(points[1].resolved);
  EXPECT_TRUE(points[2].gapAfter);
  EXPECT_EQ(TimingStore::problems().size(), 2u);
}

TEST_F(TimingStoreTest, AReplyNotWantedAnyMoreIsDropped) {
  TimingStore::setPaths(paths());
  const int first = traceOf(TimingStore::request(0));
  const int second = traceOf(TimingStore::request(1));
  EXPECT_FALSE(TraceStore::find(first));  // no row for a path never drawn
  EXPECT_EQ(TimingStore::takeReply(reply(first)), -1);
  EXPECT_TRUE(TimingStore::pending());
  ShowNetStore::forget();  // the view is cleared
  EXPECT_FALSE(TimingStore::pending());
  EXPECT_FALSE(TraceStore::find(second));
  EXPECT_EQ(TimingStore::takeReply(reply(second)), -1);
}

TEST_F(TimingStoreTest, DelaysStyleThePathWhileItsTraceIsShown) {
  const InstancePath u1{{1, "u1"}}, u2{{2, "u2"}};
  auto alpha = [](const InstancePath& p) { return StyleStore::instanceStyle(p).fill >> IM_COL32_A_SHIFT; };
  TimingStore::setPaths(paths());
  const auto request = TimingStore::request(0);
  TimingStore::syncStyles();
  EXPECT_EQ(alpha(u1), 0u);  // not there yet
  const int trace = TimingStore::takeReply(reply(traceOf(request)));
  TimingStore::syncStyles();
  EXPECT_GT(alpha(u1), 0u);
  EXPECT_GT(alpha(u2), alpha(u1));  // the slower, the darker
  EXPECT_TRUE(StyleStore::instanceStyle({{9, "r"}}).empty());

  Equipotential net;
  InstTermOccurrence driver;
  driver.path = u2;
  driver.term = BitTerm{"Y", 1, Direction::Output, std::nullopt};
  net.occurrences.push_back(driver);
  EXPECT_EQ(StyleStore::netStyle(net).label, "+0.400 ns");
  EXPECT_TRUE(StyleStore::netStyle(net).annotation);

  // The host's styling wins, field by field.
  StyleStore::setStyles(StyleStore::parse(json::parse(R"([{"id_path": [2], "fill": "#112233"},
    {"kind": "net", "id_path": [2], "term_id": 1, "label": "mine"}])")));
  EXPECT_EQ(StyleStore::instanceStyle(u2).fill, IM_COL32(0x11, 0x22, 0x33, 255));
  EXPECT_EQ(StyleStore::netStyle(net).label, "mine");
  EXPECT_FALSE(StyleStore::netStyle(net).annotation);
  StyleStore::setStyles({});

  TraceStore::setVisible(trace, false);
  TimingStore::syncStyles();
  EXPECT_EQ(alpha(u2), 0u);
  TraceStore::setVisible(trace, true);
  TimingStore::syncStyles();
  EXPECT_GT(alpha(u2), 0u);
  TraceStore::remove(trace);
  TimingStore::syncStyles();
  EXPECT_EQ(alpha(u2), 0u);
}

// The tab, clicked through ImGui's IO with no render backend.
class TimingTab : public TimingStoreTest {
 protected:
  void SetUp() override {
    TimingStoreTest::SetUp();
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1200, 400);
    io.DeltaTime   = 1.f / 60.f;
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    addAppFont(io.Fonts);
  }
  void TearDown() override {
    ImGui::DestroyContext();
    TimingStoreTest::TearDown();
  }
  TimingView::Action frame() {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(1200, 400));
    ImGui::Begin("w", nullptr, ImGuiWindowFlags_NoDecoration);
    const auto action = TimingView::render();
    ImGui::End();
    ImGui::EndFrame();
    return action;
  }
  // The actions of the frames of one click at `at`.
  TimingView::Action click(ImVec2 at, int times = 1) {
    TimingView::Action all;
    auto& io = ImGui::GetIO();
    auto step = [&] {
      auto a = frame();
      if (a.showPath) all.showPath = a.showPath;
      if (a.goTo) all.goTo = a.goTo;
    };
    io.AddMousePosEvent(at.x, at.y);
    step();
    for (int i = 0; i < times; ++i)
      for (bool down : {true, false}) { io.AddMouseButtonEvent(0, down); step(); }
    return all;
  }
  // The middle of a pane's row, its header row being 0.
  ImVec2 row(float x, int index) {
    const float h = ImGui::GetFontSize() + 2 * ImGui::GetStyle().CellPadding.y;
    return {x, ImGui::GetStyle().WindowPadding.y + ImGui::GetTextLineHeightWithSpacing() +
               ImGui::GetStyle().CellPadding.y + (float(index) + 0.5f) * h};
  }
};

TEST_F(TimingTab, AClickDrawsAPathAndSelectsACell) {
  TimingStore::setPaths(paths());
  frame();
  frame();
  EXPECT_FALSE(frame().showPath);
  const auto shown = click(row(60, 2));
  ASSERT_TRUE(shown.showPath);
  EXPECT_EQ(*shown.showPath, 1u);

  TimingStore::takeReply(reply(traceOf(TimingStore::request(0))));
  frame();
  frame();
  click(row(580, 3));  // the third point, u2's output
  EXPECT_TRUE(SelectionStore::isSelected({{2, "u2"}}));
  const auto went = click(row(580, 1), 2);
  ASSERT_TRUE(went.goTo);
  EXPECT_EQ(went.goTo->path, (InstancePath{{1, "u1"}}));
  EXPECT_EQ(went.goTo->termId, 1u);
}

} // namespace
