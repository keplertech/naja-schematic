#include "SearchView.h"

#include <algorithm>
#include <string>

#include <imgui.h>

#include "EquipotentialView.h"
#include "INetlistProvider.h"
#include "SearchStore.h"
#include "SelectionStore.h"

namespace {

bool     g_open       = false;
bool     g_focusInput = false;
// The row the arrow keys move, in the results of g_revision; -1: none.
int      g_current    = -1;
bool     g_scrollToCurrent = false;
unsigned g_revision   = 0;

void select(int row) {
  g_current = row;
  SelectionStore::select(SearchStore::results()[row].path, SelectionStore::Origin::Host);
}

void showInSchematic(int row) {
  select(row);
  EquipotentialView::focusObject({SearchStore::results()[row].path, std::nullopt, std::nullopt});
}

std::string withSeparators(size_t n) {
  std::string digits = std::to_string(n);
  for (int at = static_cast<int>(digits.size()) - 3; at > 0; at -= 3) digits.insert(at, ",");
  return digits;
}

// Up/Down pressed in the pattern's box: the row to move by.
int historyCallback(ImGuiInputTextCallbackData* data) {
  *static_cast<int*>(data->UserData) = data->EventKey == ImGuiKey_UpArrow ? -1 : 1;
  return 0;
}

void renderQuery() {
  SearchStore::Query query = SearchStore::query();
  const int rows = static_cast<int>(SearchStore::results().size());

  if (g_focusInput) {
    ImGui::SetKeyboardFocusHere();
    g_focusInput = false;
  }
  char buffer[512];
  buffer[query.pattern.copy(buffer, sizeof(buffer) - 1)] = '\0';
  int move = 0;
  ImGui::SetNextItemWidth(-1);
  const bool enter = ImGui::InputTextWithHint(
      "##Pattern", "Instance name (* ? wildcards)", buffer, sizeof(buffer),
      ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll |
          ImGuiInputTextFlags_CallbackHistory,
      historyCallback, &move);
  // Under the mouse only: over the results otherwise, all the while one types.
  if (!ImGui::IsItemActive() &&
      ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_NoNavOverride))
    ImGui::SetTooltip("Finds the instances whose name contains this text, at any level;\n"
                      "with * or ?, the names the whole pattern matches (\"*_reg\", \"u?\").\n"
                      "Up / Down: select a match.  Enter: show it in the schematic.");
  query.pattern = buffer;
  if (move != 0 && rows > 0) {
    select(std::clamp(g_current + move, 0, rows - 1));
    g_scrollToCurrent = true;
  }
  if (enter) {
    // The first match when none was picked; the box keeps the keyboard.
    if (rows > 0 && SearchStore::upToDate()) showInSchematic(std::max(g_current, 0));
    ImGui::SetKeyboardFocusHere(-1);
  }

  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted("Match");
  ImGui::SameLine();
  if (ImGui::RadioButton("Name", !query.byModel)) query.byModel = false;
  ImGui::SameLine();
  if (ImGui::RadioButton("Model", query.byModel)) query.byModel = true;
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Match the module or cell instantiated instead: every\n"
                      "instance of the models with a matching name");
  ImGui::SameLine(0.f, ImGui::GetFontSize());
  ImGui::Checkbox("Case-sensitive", &query.caseSensitive);
  ImGui::SameLine();
  ImGui::Checkbox("Primitives", &query.primitives);
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Find primitive instances (cells, operators) too,\nnot only modules");
  SearchStore::setQuery(query, ImGui::GetTime());
}

void renderStatus() {
  const size_t shown = SearchStore::results().size(), total = SearchStore::total();
  if (SearchStore::query().pattern.empty())
    ImGui::TextDisabled("Type part of a name");
  else if (total == 0)
    ImGui::TextDisabled(SearchStore::upToDate() ? "No instance matches" : "Searching...");
  else if (shown < total)
    ImGui::TextDisabled("First %s of %s instances", withSeparators(shown).c_str(),
                        withSeparators(total).c_str());
  else
    ImGui::TextDisabled("%s instance%s", withSeparators(total).c_str(), total == 1 ? "" : "s");
}

void renderResults(INetlistProvider* provider) {
  const auto& results = SearchStore::results();
  if (!ImGui::BeginTable("##Results", 3,
                         ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable |
                             ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_ScrollY))
    return;
  ImGui::TableSetupScrollFreeze(0, 1);
  ImGui::TableSetupColumn("Instance", ImGuiTableColumnFlags_WidthStretch, 3.f);
  ImGui::TableSetupColumn("Model", ImGuiTableColumnFlags_WidthStretch, 3.f);
  ImGui::TableSetupColumn("In", ImGuiTableColumnFlags_WidthStretch, 4.f);
  ImGui::TableHeadersRow();

  ImGuiListClipper clipper;
  clipper.Begin(static_cast<int>(results.size()));
  if (g_scrollToCurrent && g_current >= 0) clipper.IncludeItemByIndex(g_current);
  while (clipper.Step()) {
    for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
      const auto& result = results[row];
      ImGui::TableNextRow();
      ImGui::TableNextColumn();
      ImGui::PushID(row);
      if (ImGui::Selectable("##Row", row == g_current,
                            ImGuiSelectableFlags_SpanAllColumns |
                                ImGuiSelectableFlags_AllowDoubleClick)) {
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) showInSchematic(row);
        else                                                    select(row);
      }
      if (g_scrollToCurrent && row == g_current) {
        ImGui::SetScrollHereY();
        g_scrollToCurrent = false;
      }
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_NoNavOverride))
        ImGui::SetTooltip("%s\n(%s)", displayPath(result.path).c_str(), result.modelName.c_str());
      if (ImGui::BeginPopupContextItem("##Menu")) {
        if (ImGui::MenuItem("Show in Schematic (add to view)")) showInSchematic(row);
        if (ImGui::MenuItem("Show in Schematic (replace view)")) {
          // instance_resolved starts the view over from the instance alone.
          select(row);
          nlohmann::json req;
          req["request"] = "resolve_instance";
          writePath(req, result.path);
          provider->send(req.dump());
        }
        if (ImGui::MenuItem("Copy Path")) ImGui::SetClipboardText(displayPath(result.path).c_str());
        ImGui::EndPopup();
      }
      ImGui::PopID();
      ImGui::SameLine(0.f, 0.f);
      ImGui::TextUnformatted(displayName(result.path.back()).c_str());
      ImGui::TableNextColumn();
      ImGui::TextUnformatted(result.modelName.c_str());
      ImGui::TableNextColumn();
      if (result.path.size() == 1)
        ImGui::TextDisabled("(top)");
      else
        ImGui::TextUnformatted(
            displayPath(InstancePath(result.path.begin(), result.path.end() - 1)).c_str());
    }
  }
  ImGui::EndTable();
}

}  // namespace

void SearchView::open() {
  g_open       = true;
  g_focusInput = true;
}

bool SearchView::isOpen() { return g_open; }

void SearchView::render(INetlistProvider* provider) {
  if (!g_open) return;
  if (g_revision != SearchStore::revision()) {
    g_revision = SearchStore::revision();
    g_current  = -1;
    g_scrollToCurrent = false;
  }
  const float em = ImGui::GetFontSize();
  // First opened at the bottom right, over the tabs: it drives the tree and
  // the schematic, which stay in view.
  const ImGuiViewport* screen = ImGui::GetMainViewport();
  const ImVec2 corner(screen->WorkPos.x + screen->WorkSize.x, screen->WorkPos.y + screen->WorkSize.y);
  ImGui::SetNextWindowPos(ImVec2(corner.x - em, corner.y - em), ImGuiCond_FirstUseEver, ImVec2(1, 1));
  ImGui::SetNextWindowSize(ImVec2(std::min(em * 40, screen->WorkSize.x - 2 * em),
                                  std::min(em * 17, screen->WorkSize.y - 2 * em)),
                           ImGuiCond_FirstUseEver);
  if (g_focusInput) ImGui::SetNextWindowFocus();
  if (ImGui::Begin("Find Instance", &g_open, ImGuiWindowFlags_NoSavedSettings)) {
    // Before the box, which Escape would first put back as it was.
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) &&
        ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
      g_open = false;
    } else {
      renderQuery();
      renderStatus();
      renderResults(provider);
    }
  }
  ImGui::End();
  if (auto req = SearchStore::nextRequest(ImGui::GetTime())) provider->send(req->dump());
}
