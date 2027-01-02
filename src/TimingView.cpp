#include "TimingView.h"

#include <algorithm>
#include <string>

#include <imgui.h>

#include "SelectionStore.h"
#include "Theme.h"
#include "TimingStore.h"

namespace {

constexpr ImGuiTableFlags kTableFlags = ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_RowBg |
                                        ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY;
constexpr ImGuiSelectableFlags kRowFlags = ImGuiSelectableFlags_SpanAllColumns |
                                           ImGuiSelectableFlags_AllowDoubleClick;

void numberCell(int column, const std::optional<double>& value, bool sign = false) {
  if (ImGui::TableSetColumnIndex(column) && value) ImGui::Text(sign ? "%+.3f" : "%.3f", *value);
}

// A hierarchical name cut to the cell's width, keeping its end: the cell and
// pin, which tell two rows apart.
std::string tail(const std::string& name) {
  const float width = ImGui::GetContentRegionAvail().x;
  if (ImGui::CalcTextSize(name.c_str()).x <= width) return name;
  size_t from = 0;
  while (from < name.size() && ImGui::CalcTextSize(("..." + name.substr(from)).c_str()).x > width) {
    ++from;
    while (from < name.size() && (name[from] & 0xC0) == 0x80) ++from;  // whole UTF-8 characters
  }
  return "..." + name.substr(from);
}

void textCell(int column, const std::string& text) {
  if (ImGui::TableSetColumnIndex(column)) ImGui::TextUnformatted(text.c_str());
}

std::string withUnit(const char* name) {
  return TimingStore::unit().empty() ? name : std::string(name) + " (" + TimingStore::unit() + ")";
}

void renderPaths(TimingView::Action& action) {
  const auto& paths = TimingStore::paths();
  if (!ImGui::BeginTable("##TimingPaths", 5, kTableFlags)) return;
  const float em = ImGui::GetFontSize();
  ImGui::TableSetupScrollFreeze(0, 1);
  ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, 2.f * em);
  ImGui::TableSetupColumn(withUnit("Slack").c_str(), ImGuiTableColumnFlags_WidthFixed, 5.5f * em);
  ImGui::TableSetupColumn("To", ImGuiTableColumnFlags_WidthStretch, 3.f);
  ImGui::TableSetupColumn("From", ImGuiTableColumnFlags_WidthStretch, 3.f);
  ImGui::TableSetupColumn("Group", ImGuiTableColumnFlags_WidthStretch, 1.5f);
  ImGui::TableHeadersRow();
  ImGuiListClipper clipper;
  clipper.Begin(static_cast<int>(paths.size()));
  while (clipper.Step())
    for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
      const auto& path = paths[size_t(i)];
      ImGui::PushID(i);
      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      const bool isCurrent = TimingStore::current() == size_t(i);
      ImGui::BeginDisabled(path.points.empty());
      if (ImGui::Selectable(std::to_string(i + 1).c_str(), isCurrent, ImGuiSelectableFlags_SpanAllColumns))
        action.showPath = size_t(i);
      ImGui::EndDisabled();
      ImGui::SetItemTooltip("%s%s%s\nClick: draw it in place of the view", path.label().c_str(),
                            path.check.empty() ? "" : "\nCheck: ", path.check.c_str());
      const bool violated = path.slack && *path.slack < 0;
      if (violated) ImGui::PushStyleColor(ImGuiCol_Text, theme().errorText);
      numberCell(1, path.slack, true);
      if (violated) ImGui::PopStyleColor();
      ImGui::TableSetColumnIndex(2);
      ImGui::TextUnformatted(tail(path.endpoint).c_str());
      ImGui::TableSetColumnIndex(3);
      ImGui::TextUnformatted(tail(path.startpoint).c_str());
      textCell(4, path.group);
      ImGui::PopID();
    }
  ImGui::EndTable();
}

void renderPoints(const TimingPath& path, TimingView::Action& action) {
  // A cell selected elsewhere (the schematic, the tree) is scrolled to.
  static unsigned seenRevision = 0;
  const bool scroll = SelectionStore::revision() != seenRevision;
  seenRevision = SelectionStore::revision();

  if (!ImGui::BeginTable("##TimingPoints", 7, kTableFlags)) return;
  const float em = ImGui::GetFontSize();
  // No column for what the engine didn't say.
  auto fixed = [&](auto given) {
    return std::any_of(path.points.begin(), path.points.end(), given)
               ? ImGuiTableColumnFlags_WidthFixed
               : ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_Disabled;
  };
  ImGui::TableSetupScrollFreeze(0, 1);
  ImGui::TableSetupColumn("Pin", ImGuiTableColumnFlags_WidthStretch, 3.f);
  ImGui::TableSetupColumn("Cell", ImGuiTableColumnFlags_WidthStretch, 2.f);
  ImGui::TableSetupColumn("Edge", fixed([](const TimingPoint& p) { return !p.edge.empty(); }), 2.5f * em);
  ImGui::TableSetupColumn("Delay", ImGuiTableColumnFlags_WidthFixed, 4.f * em);
  ImGui::TableSetupColumn(withUnit("Arrival").c_str(), ImGuiTableColumnFlags_WidthFixed, 5.5f * em);
  ImGui::TableSetupColumn("Slew", fixed([](const TimingPoint& p) { return p.slew.has_value(); }), 4.f * em);
  ImGui::TableSetupColumn("Load", fixed([](const TimingPoint& p) { return p.load.has_value(); }), 4.f * em);
  ImGui::TableHeadersRow();
  bool scrolled = false;
  for (size_t i = 0; i < path.points.size(); ++i) {
    const auto& p = path.points[i];
    ImGui::PushID(static_cast<int>(i));
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    const bool isSelected = p.resolved && !p.path.empty() && SelectionStore::isSelected(p.path);
    const bool problem = !p.resolved && !p.problem.empty();
    if (problem) ImGui::PushStyleColor(ImGuiCol_Text, theme().errorText);
    if (ImGui::Selectable((tail(p.label) + "###pin").c_str(), isSelected, kRowFlags) && p.resolved) {
      SelectionStore::select(p.path, SelectionStore::Origin::Equipotential);
      seenRevision = SelectionStore::revision();  // ours: the row is in sight
      if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
        action.goTo = EquipotentialView::FocusTarget{p.path, p.termId, p.bit};
    }
    if (problem) ImGui::PopStyleColor();
    ImGui::SetItemTooltip("%s%s%s%s%s", p.label.c_str(), p.model.empty() ? "" : "\n", p.model.c_str(),
                          problem ? ("\n" + p.problem).c_str() : "",
                          p.gapAfter ? "\nThe design has no connection from here to the path's next cell" : "");
    if (isSelected && scroll && !scrolled) {
      ImGui::SetScrollHereY();
      scrolled = true;
    }
    textCell(1, p.model);
    textCell(2, p.edge);
    numberCell(3, p.delay, true);
    numberCell(4, p.arrival);
    numberCell(5, p.slew);
    numberCell(6, p.load);
    if (p.gapAfter) ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, (theme().errorText & 0x00FFFFFFu) | 0x30000000u);
    ImGui::PopID();
  }
  ImGui::EndTable();
}

}  // namespace

TimingView::Action TimingView::render() {
  Action action;
  const auto& paths = TimingStore::paths();
  size_t violated = 0;
  for (const auto& p : paths) violated += p.slack && *p.slack < 0;
  std::string summary = std::to_string(paths.size()) + (paths.size() == 1 ? " path" : " paths");
  if (violated) summary += ", " + std::to_string(violated) + " violated";
  if (!TimingStore::source().empty()) summary += " - " + TimingStore::source();
  ImGui::TextDisabled("%s", summary.c_str());
  if (const auto problems = TimingStore::problems(); !problems.empty()) {
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Text, theme().errorText);
    ImGui::Text("%zu problem%s on the path drawn", problems.size(), problems.size() == 1 ? "" : "s");
    ImGui::PopStyleColor();
    std::string all;
    for (size_t i = 0; i < problems.size() && i < 10; ++i) all += (i ? "\n" : "") + problems[i];
    ImGui::SetItemTooltip("%s", all.c_str());
  }
  if (!ImGui::BeginTable("##TimingPanes", 2, ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV))
    return action;
  ImGui::TableSetupColumn("##paths", ImGuiTableColumnFlags_WidthStretch, 1.f);
  ImGui::TableSetupColumn("##points", ImGuiTableColumnFlags_WidthStretch, 1.2f);
  ImGui::TableNextRow();
  ImGui::TableSetColumnIndex(0);
  const float height = std::max(ImGui::GetContentRegionAvail().y - ImGui::GetStyle().CellPadding.y * 2.f,
                                ImGui::GetFontSize() * 6.f);
  if (ImGui::BeginChild("##PathsPane", ImVec2(0, height))) renderPaths(action);
  ImGui::EndChild();
  ImGui::TableSetColumnIndex(1);
  if (ImGui::BeginChild("##PointsPane", ImVec2(0, height))) {
    if (const auto current = TimingStore::current()) renderPoints(paths[*current], action);
    else ImGui::TextDisabled("Click a path to draw it.");
  }
  ImGui::EndChild();
  ImGui::EndTable();
  return action;
}
