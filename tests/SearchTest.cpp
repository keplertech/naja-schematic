// The instance search: SearchStore (when a search is sent, which reply
// counts) and the Find Instance window driven through a headless ImGui
// context, as EquipotentialViewTest does.
#include "NamePattern.h"
#include "SearchStore.h"
#include "SearchView.h"
#include "SelectionStore.h"

#include <imgui.h>
#include <imgui_internal.h>
#include <nlohmann/json.hpp>

#include <gtest/gtest.h>

#include "FakeNetlistProvider.h"

using json = nlohmann::json;

namespace {

void resetStore() {
  SearchStore::setQuery({}, 0.0);
  SearchStore::clear();
}

json reply(int id, size_t total = 2) {
  return {{"response", "search_response"}, {"search_id", id}, {"total", total},
          {"results", {{{"path", {"u1", "state"}}, {"id_path", {1, 4}}, {"model_name", "DFF"}},
                       {{"path", {""}}, {"id_path", {6}}, {"model_name", "alu"}}}}};
}

TEST(NamePatternTest, TextGlobAndCase) {
  EXPECT_TRUE(NamePattern("").matches("x"));
  EXPECT_TRUE(NamePattern("TA_").matches("data_q"));
  EXPECT_FALSE(NamePattern("TA_", true).matches("data_q"));
  EXPECT_FALSE(NamePattern("longer").matches("long"));
  EXPECT_TRUE(NamePattern("*_q").matches("a_q_q"));
  EXPECT_FALSE(NamePattern("?_q").matches("ab_q"));
  EXPECT_TRUE(NamePattern("*a").matches("*ba"));  // a '*' in the name itself
  EXPECT_TRUE(NamePattern("State").isExactly("state"));
  EXPECT_FALSE(NamePattern("state").isExactly("state_reg"));
  EXPECT_FALSE(NamePattern("stat?").isExactly("stat?"));
}

TEST(SearchStoreTest, TypingSendsOneSearchAtATime) {
  resetStore();
  EXPECT_FALSE(SearchStore::nextRequest(10.0));  // nothing asked
  SearchStore::setQuery({"st"}, 10.0);
  EXPECT_FALSE(SearchStore::nextRequest(10.05));
  SearchStore::setQuery({"sta"}, 10.06);
  EXPECT_FALSE(SearchStore::nextRequest(10.15));  // counted from the last letter
  auto first = SearchStore::nextRequest(10.3);
  ASSERT_TRUE(first);
  EXPECT_EQ((*first)["request"], "search_instances");
  EXPECT_EQ((*first)["pattern"], "sta");
  EXPECT_EQ((*first)["match"], "name");
  EXPECT_FALSE(SearchStore::upToDate());

  // Typed on while the host searches: sent once it has answered.
  SearchStore::setQuery({"stat"}, 10.4);
  EXPECT_FALSE(SearchStore::nextRequest(11.0));
  SearchStore::setResponse(reply((*first)["search_id"]));
  EXPECT_EQ(SearchStore::results().size(), 2u);  // shown meanwhile
  EXPECT_FALSE(SearchStore::upToDate());
  auto second = SearchStore::nextRequest(11.0);
  ASSERT_TRUE(second);
  EXPECT_EQ((*second)["pattern"], "stat");
  SearchStore::setResponse(reply((*first)["search_id"], 99));  // stale
  EXPECT_EQ(SearchStore::total(), 2u);
  SearchStore::setResponse(reply((*second)["search_id"], 45210));
  EXPECT_EQ(SearchStore::total(), 45210u);
  EXPECT_TRUE(SearchStore::upToDate());
  EXPECT_EQ(SearchStore::results()[0].path, (InstancePath{{1, "u1"}, {4, "state"}}));
  EXPECT_EQ(SearchStore::results()[0].modelName, "DFF");
}

TEST(SearchStoreTest, AnUnansweredSearchDoesNotBlockTheNext) {
  resetStore();
  SearchStore::setQuery({"a"}, 0.0);
  ASSERT_TRUE(SearchStore::nextRequest(1.0));
  SearchStore::setQuery({"ab"}, 2.0);
  EXPECT_FALSE(SearchStore::nextRequest(3.0));
  EXPECT_TRUE(SearchStore::nextRequest(2.0 + SearchStore::kReplyTimeout));
}

TEST(SearchStoreTest, ANewDesignIsSearchedAgain) {
  resetStore();
  SearchStore::setQuery({"a"}, 0.0);
  auto old = SearchStore::nextRequest(1.0);
  ASSERT_TRUE(old);
  SearchStore::clear();
  SearchStore::setResponse(reply((*old)["search_id"]));  // the old design's
  EXPECT_TRUE(SearchStore::results().empty());
  auto again = SearchStore::nextRequest(1.0);
  ASSERT_TRUE(again);
  EXPECT_EQ((*again)["pattern"], "a");
}

TEST(SearchStoreTest, AnEmptyPatternDropsTheResults) {
  resetStore();
  SearchStore::setQuery({"a"}, 0.0);
  auto req = SearchStore::nextRequest(1.0);
  SearchStore::setQuery({}, 1.5);
  SearchStore::setResponse(reply((*req)["search_id"]));
  EXPECT_TRUE(SearchStore::results().empty());
  EXPECT_FALSE(SearchStore::nextRequest(9.0));
}

class FindInstance : public ::testing::Test {
 protected:
  void SetUp() override {
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1200.f, 800.f);
    io.DeltaTime   = 1.f / 60.f;
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;  // as both apps
    unsigned char* px; int w, h;
    io.Fonts->GetTexDataAsRGBA32(&px, &w, &h);
    resetStore();
    SelectionStore::clear();
    SearchView::open();
    frame(3);
  }
  void TearDown() override {
    press(ImGuiKey_Escape);
    resetStore();
    SelectionStore::clear();
    ImGui::DestroyContext();
  }
  void frame(int n = 1) {
    for (int i = 0; i < n; ++i) {
      ImGui::NewFrame();
      SearchView::render(&provider);
      ImGui::Render();
    }
  }
  void press(ImGuiKey key) {
    ImGui::GetIO().AddKeyEvent(key, true);
    frame();
    ImGui::GetIO().AddKeyEvent(key, false);
    frame(2);
  }
  // Types `text` and answers the search it sends.
  void search(const char* text) {
    ImGui::GetIO().AddInputCharactersUTF8(text);
    frame(20);
    ASSERT_EQ(provider.sent.size(), 1u);
    const json req = json::parse(provider.sent[0]);
    EXPECT_EQ(req["pattern"], text);
    SearchStore::setResponse(reply(req["search_id"]));
    frame(2);
  }
  FakeNetlistProvider provider;
};

TEST_F(FindInstance, TypingThenArrowsAndEnterSelect) {
  search("state");
  EXPECT_FALSE(SelectionStore::hasSelection());
  press(ImGuiKey_DownArrow);
  EXPECT_TRUE(SelectionStore::isSelected({{1, "u1"}, {4, "state"}}));
  press(ImGuiKey_DownArrow);
  EXPECT_TRUE(SelectionStore::isSelected({{6, ""}}));
  press(ImGuiKey_DownArrow);  // the last one: stays
  EXPECT_TRUE(SelectionStore::isSelected({{6, ""}}));
  press(ImGuiKey_UpArrow);
  EXPECT_TRUE(SelectionStore::isSelected({{1, "u1"}, {4, "state"}}));
  press(ImGuiKey_Enter);
  EXPECT_TRUE(SelectionStore::isSelected({{1, "u1"}, {4, "state"}}));
  // The box kept the keyboard, and the pattern.
  press(ImGuiKey_DownArrow);
  EXPECT_TRUE(SelectionStore::isSelected({{6, ""}}));
  EXPECT_EQ(SearchStore::query().pattern, "state");
  EXPECT_EQ(provider.sent.size(), 1u);
}

TEST_F(FindInstance, EnterTakesTheFirstMatch) {
  search("state");
  press(ImGuiKey_Enter);
  EXPECT_TRUE(SelectionStore::isSelected({{1, "u1"}, {4, "state"}}));
}

TEST_F(FindInstance, AClickSelectsARow) {
  search("state");
  ImGuiWindow* window = ImGui::FindWindowByName("Find Instance");
  ASSERT_NE(window, nullptr);
  ImGuiWindow* table = nullptr;
  for (ImGuiWindow* child : window->DC.ChildWindows)
    if (std::string(child->Name).find("Results") != std::string::npos) table = child;
  ASSERT_NE(table, nullptr);
  // Header, then the rows, all one line tall.
  const float row = ImGui::GetFontSize() + 2 * ImGui::GetStyle().CellPadding.y;
  ImGuiIO& io = ImGui::GetIO();
  io.AddMousePosEvent(table->Pos.x + 40.f, table->Pos.y + 2.5f * row);
  frame();
  io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
  frame();
  io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
  frame(2);
  EXPECT_TRUE(SelectionStore::isSelected({{6, ""}}));
}

TEST_F(FindInstance, EscapeClosesAndKeepsThePattern) {
  search("state");
  press(ImGuiKey_Escape);
  EXPECT_FALSE(SearchView::isOpen());
  EXPECT_EQ(SearchStore::query().pattern, "state");
  SearchView::open();
  frame(3);
  EXPECT_TRUE(SearchView::isOpen());
  EXPECT_EQ(SearchStore::results().size(), 2u);
  // Selected, so typing replaces it.
  ImGui::GetIO().AddInputCharactersUTF8("x");
  frame(2);
  EXPECT_EQ(SearchStore::query().pattern, "x");
}

}  // namespace
