#include "EquipotentialTreeView.h"

#include <cstdint>
#include <map>
#include <string>

#include <imgui.h>

#include "EquipotentialTree.h"
#include "NetlistTree.h"
#include "SelectionStore.h"
#include "Theme.h"

namespace {

using Tree   = EquipotentialTree;
using Target = EquipotentialView::FocusTarget;

// The trees of the nets listed last frame, by Equipotential::serial: a clock
// net may have tens of thousands of pins.
std::map<std::uint64_t, Tree> g_trees;

constexpr ImGuiTreeNodeFlags kRowFlags =
    ImGuiTreeNodeFlags_SpanAllColumns | ImGuiTreeNodeFlags_OpenOnArrow;

ImU32 pinColor(const Tree::Pin& pin) {
  if (pin.driver) return theme().driverText;
  if (pin.kind == Tree::PinKind::ModulePort) return ImGui::GetColorU32(ImGuiCol_Text);
  return pin.direction == Direction::Inout ? theme().inoutText : theme().receiverText;
}

std::string directionText(const Tree::Pin& pin) {
  if (pin.kind == Tree::PinKind::Constant) return "Constant, driver";
  std::string text = pin.directionStatus == DirectionStatus::Unknown ? "Unknown" : toString(pin.direction);
  if (pin.directionStatus == DirectionStatus::Inferred) text += " (inferred)";
  if (pin.driver) text += ", driver";
  return text;
}

const char* kindText(Tree::PinKind kind) {
  switch (kind) {
    case Tree::PinKind::TopPort:    return "Port of the top design";
    case Tree::PinKind::ModulePort: return "Pin of the module: the net crosses its boundary here";
    case Tree::PinKind::Constant:   return "A constant drives the net";
    case Tree::PinKind::Instance:   break;
  }
  return nullptr;
}

// The click and double-click of the row just drawn.
void handleRow(const InstancePath& path, const Target& target, std::optional<Target>& goTo) {
  if (!ImGui::IsItemHovered()) return;
  if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen())
    SelectionStore::select(path, SelectionStore::Origin::Equipotential);
  if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) goTo = target;
}

void renderPin(const Tree::Module& module, const Tree::Pin& pin, std::optional<Target>& goTo) {
  ImGui::TableNextRow();
  ImGui::TableSetColumnIndex(0);
  ImGuiTreeNodeFlags flags = kRowFlags | ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
  if (pin.kind == Tree::PinKind::Instance && SelectionStore::isSelected(pin.path))
    flags |= ImGuiTreeNodeFlags_Selected;
  const char* glyph = pin.kind == Tree::PinKind::Constant
                          ? "=" : NetlistTreeTermNode::directionGlyph(pin.direction);
  ImGui::PushStyleColor(ImGuiCol_Text, pinColor(pin));
  ImGui::TreeNodeEx("##pin", flags, "%s %s", glyph, pin.label.c_str());
  ImGui::PopStyleColor();
  handleRow(pin.path, {pin.path, pin.termId, pin.bit}, goTo);
  if (const char* kind = kindText(pin.kind)) ImGui::SetItemTooltip("%s", kind);
  ImGui::TableSetColumnIndex(1);
  ImGui::TextUnformatted(pin.model.c_str());
  // The module's row names its net; a pin's own only tells one of several.
  ImGui::TableSetColumnIndex(2);
  if (module.nets.size() > 1) ImGui::TextUnformatted(pin.net.c_str());
  ImGui::TableSetColumnIndex(3);
  ImGui::TextUnformatted(directionText(pin).c_str());
}

void renderContents(const Tree& tree, const Tree::Module& module, std::optional<Target>& goTo);

void renderModule(const Tree& tree, const Tree::Module& module, std::optional<Target>& goTo) {
  ImGui::PushID(static_cast<int>(module.path.back().id));
  ImGui::TableNextRow();
  ImGui::TableSetColumnIndex(0);
  ImGuiTreeNodeFlags flags = kRowFlags | ImGuiTreeNodeFlags_DefaultOpen;
  if (SelectionStore::isSelected(module.path)) flags |= ImGuiTreeNodeFlags_Selected;
  const bool open = ImGui::TreeNodeEx("##module", flags, "%s", displayName(module.path.back()).c_str());
  handleRow(module.path, {module.path, std::nullopt, std::nullopt}, goTo);
  ImGui::TableSetColumnIndex(1);
  ImGui::TextUnformatted(module.model.c_str());
  ImGui::TableSetColumnIndex(2);
  std::string nets;
  for (const auto& net : module.nets) nets += (nets.empty() ? "" : ", ") + net;
  ImGui::TextUnformatted(nets.c_str());
  if (open) {
    renderContents(tree, module, goTo);
    ImGui::TreePop();
  }
  ImGui::PopID();
}

void renderContents(const Tree& tree, const Tree::Module& module, std::optional<Target>& goTo) {
  ImGui::PushID("pins");
  ImGuiListClipper clipper;
  clipper.Begin(static_cast<int>(module.pins.size()));
  while (clipper.Step())
    for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
      ImGui::PushID(i);
      renderPin(module, module.pins[i], goTo);
      ImGui::PopID();
    }
  ImGui::PopID();
  for (size_t sub : module.modules) renderModule(tree, tree.modules[sub], goTo);
}

std::string netSummary(const Tree& tree) {
  std::string text = tree.driver.empty() ? "no driver listed" : "driver: " + tree.driver;
  if (tree.drivers > 1) text += " (+" + std::to_string(tree.drivers - 1) + ")";
  return text + ", " + std::to_string(tree.readers) + (tree.readers == 1 ? " reader" : " readers") + " listed";
}

}  // namespace

std::optional<Target> EquipotentialTreeView::render(const std::vector<Equipotential*>& equipotentials) {
  std::map<std::uint64_t, Tree> trees;
  for (const Equipotential* eq : equipotentials) {
    if (!eq) continue;
    if (auto known = g_trees.extract(eq->serial)) trees.insert(std::move(known));
    else trees.emplace(eq->serial, Tree::build(*eq));
  }
  g_trees = std::move(trees);

  std::optional<Target> goTo;
  if (g_trees.empty()) {
    ImGui::TextDisabled("No net shown yet: click an open pin, or right-click a pin and choose Show Equipotential.");
    return goTo;
  }
  if (!ImGui::BeginTable("eq_tree", 4,
                         ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable))
    return goTo;
  ImGui::TableSetupColumn("Net / Instance / Pin", ImGuiTableColumnFlags_WidthStretch, 5.f);
  ImGui::TableSetupColumn("Model",     ImGuiTableColumnFlags_WidthStretch, 2.f);
  ImGui::TableSetupColumn("Local Net", ImGuiTableColumnFlags_WidthStretch, 2.f);
  ImGui::TableSetupColumn("Direction", ImGuiTableColumnFlags_WidthStretch, 1.5f);
  ImGui::TableHeadersRow();

  bool first = true;
  for (const Equipotential* eq : equipotentials) {
    if (!eq) continue;
    const Tree& tree = g_trees.at(eq->serial);
    ImGui::PushID(reinterpret_cast<void*>(static_cast<std::uintptr_t>(eq->serial)));
    ImGui::TableNextRow(ImGuiTableRowFlags_None);
    ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, ImGui::GetColorU32(ImGuiCol_TableHeaderBg));
    ImGui::TableSetColumnIndex(0);
    ImGui::SetNextItemOpen(first, ImGuiCond_Once);
    first = false;
    // A click anywhere on the row opens or closes it: a net is no instance.
    const bool open = ImGui::TreeNodeEx("##net", ImGuiTreeNodeFlags_SpanAllColumns, "%s", tree.name.c_str());
    const std::string summary = netSummary(tree);
    ImGui::SetItemTooltip("%s\n%s", tree.name.c_str(), summary.c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("%s", summary.c_str());
    if (open) {
      renderContents(tree, tree.modules[0], goTo);
      ImGui::TreePop();
    }
    ImGui::PopID();
  }
  ImGui::EndTable();
  return goTo;
}
