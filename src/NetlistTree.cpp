#include "NetlistTree.h"

#include <algorithm>
#include <cctype>
#include <iterator>

#include <imgui.h>
#include <imgui_internal.h>

#include "Console.h"
#include "DiagnosisStore.h"
#include "EquipotentialView.h"
#include "INetlistProvider.h"
#include "ReviewStore.h"
#include "ReviewView.h"
#include "SelectionStore.h"
#include "Theme.h"
#include "TraceStore.h"

namespace {

// Hover help for the "(replace view)" / "(add to view)" menu entries.
void viewModeTooltip(bool clearView) {
  if (!ImGui::IsItemHovered()) return;
  ImGui::SetTooltip(clearView ? "Clears the schematic (and its traces) first"
                              : "Keeps what the schematic already shows");
}

// "Show Sources" (when the provider flagged the object) and "Show
// Properties" for the object `address` names (kind, path/id_path,
// term_id/net_id and terminal/net, bit): get_sources and get_properties
// take the same address. The id is what the host resolves (an unnamed
// term or net has no other name); the name is for older hosts.
void inspectMenuItems(INetlistProvider* provider, json address, bool hasSources) {
  if (hasSources && ImGui::MenuItem("Show Sources")) {
    address["request"] = "get_sources";
    provider->send(address.dump());
  }
  if (ImGui::MenuItem("Show Properties")) {
    address["request"] = "get_properties";
    provider->send(address.dump());
  }
}

// What a review thread on this row anchors to, and the threads already on
// it (ReviewStore, matched by ids). A net row whose host sent no net_id has
// neither. `label` names the object in the Add Comment dialog.
struct ReviewTarget {
  std::optional<json> anchor;
  std::vector<const ReviewThread*> threads;
  std::string label;
};

}  // namespace

static ReviewTarget reviewTarget(const NetlistTreeNode& node) {
  ReviewTarget target;
  const InstancePath path = node.getInstancePath();
  const std::optional<int> bit = node.isBusBit() ? std::optional<int>(node.getBusBit())
                                                 : std::nullopt;
  if (node.isInstanceNode()) {
    target.anchor = ReviewStore::instanceAnchor(path);
    target.threads = ReviewStore::instanceThreads(path);
    target.label = displayPath(path);
  } else if (node.isBitTerm() || node.isBus()) {
    target.anchor = ReviewStore::termAnchor(path, node.getChildID(), node.getTermBaseName(), bit);
    target.threads = ReviewStore::termThreads(path, node.getChildID(), bit);
    target.label = node.getLabel();
  } else if ((node.isBitNet() || node.isBusNet()) && node.getNetID()) {
    target.anchor = ReviewStore::netAnchor(path, *node.getNetID(), node.getNetBaseName(), bit);
    target.threads = ReviewStore::netThreads(path, *node.getNetID(), bit);
    target.label = node.getLabel();
  }
  if (target.anchor) {
    std::string where = displayPath(path);
    if (!node.isInstanceNode() && !where.empty()) target.label = where + "/" + target.label;
    if (target.label.empty()) target.label = "the top design";
  }
  return target;
}

void NetlistTree::createRootNode(
  const std::string& name,
  const DesignRef& design_ref,
  bool hasTerms,
  bool hasPrimitives,
  bool hasInstances,
  bool hasNets,
  bool hasSources) {
  root_ = new NetlistTreeInstanceNode(this, name, design_ref, hasTerms, hasPrimitives, hasInstances, hasNets, hasSources);
}

namespace {

// The selected row must stand out more than the row under the mouse. The
// default theme does the opposite (hovered at 80% opacity, selected at 31%),
// so after a context-menu click the row under the closed menu looked
// selected. Here the selection takes the strong accent and hover a faint
// one, both from the current theme. Pops 2 colors.
void pushRowColors() {
  const ImGuiStyle& style = ImGui::GetStyle();
  ImVec4 accent = style.Colors[ImGuiCol_HeaderHovered];
  ImVec4 faint  = accent;
  accent.w = 0.85f;
  faint.w  = 0.22f;
  ImGui::PushStyleColor(ImGuiCol_Header, accent);
  ImGui::PushStyleColor(ImGuiCol_HeaderHovered, faint);
}

}  // namespace

void NetlistTree::render() {
  // A selection made elsewhere (schematic click, host focus_instance) is
  // revealed here; one made by clicking this tree is already visible.
  if (SelectionStore::revision() != seenSelectionRevision_) {
    seenSelectionRevision_ = SelectionStore::revision();
    highlighted_.reset();
    if (SelectionStore::hasSelection() &&
        SelectionStore::origin() != SelectionStore::Origin::Tree)
      reveal(SelectionStore::selected());
  }
  advanceReveal();
  rowsDrawn_ = 0;
  rowsVisited_ = 0;
  rowOrder_.clear();
  if (root_) {
    pushRowColors();
    root_->render(treeView_);
    ImGui::PopStyleColor(2);
  } else {
    ImGui::Text("Loading Root Node...");
  }
}

bool NetlistTree::showsInTree(const NetlistTreeGroupNode& group) {
  switch (group.getType()) {
    case NetlistTreeGroupNode::Type::Terms: return showTermsInTree;
    case NetlistTreeGroupNode::Type::Nets:  return showNetsInTree;
    case NetlistTreeGroupNode::Type::Primitives: return showPrimitivesInTree;
    default:                                return true;
  }
}

void NetlistTree::renderFilterMenu() {
  // What's checked, or "Modules" for the module hierarchy alone.
  std::string preview;
  for (auto [shown, name] : {std::pair{showTermsInTree, "Pins"}, std::pair{showNetsInTree, "Nets"},
                             std::pair{showPrimitivesInTree, "Primitives"}})
    if (shown) preview += (preview.empty() ? "" : ", ") + std::string(name);
  if (preview.empty()) preview = "Modules";
  const ImGuiStyle& style = ImGui::GetStyle();
  const float width = ImGui::CalcTextSize(preview.c_str()).x + ImGui::GetFrameHeight() +
                      2.f * style.FramePadding.x;
  ImGui::SameLine();
  // Right-aligned, unless the panel is too narrow for it.
  const float avail = ImGui::GetContentRegionAvail().x;
  if (avail > width) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + avail - width);
  ImGui::SetNextItemWidth(width);
  if (ImGui::BeginCombo("##TreeShow", preview.c_str())) {
    // The menu stays open, to set several together.
    ImGui::PushItemFlag(ImGuiItemFlags_AutoClosePopups, false);
    ImGui::MenuItem("Pins", nullptr, &showTermsInTree);
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Each instance's Pins group (the top's Ports).\n"
                        "Unchecked, the tree shows only the hierarchy; the\n"
                        "selected instance's pins stay in the panel below.");
    ImGui::MenuItem("Nets", nullptr, &showNetsInTree);
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Each instance's Nets group.\n"
                        "Unchecked, the selected instance's nets stay in the\n"
                        "panel below.");
    ImGui::MenuItem("Primitives", nullptr, &showPrimitivesInTree);
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Each instance's Primitives group (its leaf cells).\n"
                        "Unchecked, the tree is the module hierarchy alone.");
    ImGui::PopItemFlag();
    ImGui::EndCombo();
  }
  if (ImGui::IsItemHovered() && !ImGui::IsPopupOpen("##TreeShow"))
    ImGui::SetTooltip("What the tree shows under each instance");
}

void NetlistTree::renderRows(const std::vector<NetlistTreeNode*>& rows, float width,
                             RevealView& view, const RowPositions* positions) {
  if (rows.empty()) return;
  NetlistTree* tree = rows.front()->getTree();
  // The rows drawn wherever they are, by index in `rows`: found by id, from
  // the few the view knows of, never by looking at every row.
  std::vector<size_t> exceptions;
  auto except = [&](unsigned guiID) {
    if (positions) {
      if (auto it = positions->find(guiID); it != positions->end())
        exceptions.push_back(it->second);
      return;
    }
    NetlistTreeNode* node = tree->getNode(guiID);
    if (node && node->levelIndex_ < rows.size() && rows[node->levelIndex_] == node)
      exceptions.push_back(node->levelIndex_);
  };
  for (unsigned id : view.open) except(id);
  for (unsigned id : view.forceOpen) except(id);
  if (view.scrollTo) except(*view.scrollTo);
  if (view.menuRow) except(*view.menuRow);
  std::sort(exceptions.begin(), exceptions.end());
  exceptions.erase(std::unique(exceptions.begin(), exceptions.end()), exceptions.end());

  ImGuiWindow* window = ImGui::GetCurrentWindow();
  // A closed row is one line of text (TreeNodeEx with no frame padding).
  const float step = ImGui::GetTextLineHeightWithSpacing();
  const float spacing = ImGui::GetStyle().ItemSpacing.y;
  const float clipTop = window->ClipRect.Min.y, clipBottom = window->ClipRect.Max.y;
  float y = ImGui::GetCursorScreenPos().y;
  float skipped = 0.f;  // height of the rows stepped over, not yet placed
  auto skip = [&](size_t n) {
    skipped += float(n) * step;
    y += float(n) * step;
  };
  auto draw = [&](NetlistTreeNode* row) {
    if (skipped > 0.f) ImGui::Dummy(ImVec2(width, skipped - spacing));
    skipped = 0.f;
    row->render(view);
    y = ImGui::GetCursorScreenPos().y;
  };
  size_t i = 0;
  auto next = exceptions.begin();
  while (i < rows.size()) {
    // Rows i..end-1 are closed, one line each: step over those wholly
    // above the window at once, draw those in it, step over the rest.
    const size_t end = next != exceptions.end() ? *next : rows.size();
    if (y + step <= clipTop) {
      const size_t above = std::min(end - i, static_cast<size_t>((clipTop - y) / step));
      skip(above);
      i += above;
    }
    for (; i < end && y < clipBottom; ++i) {
      ++tree->rowsVisited_;
      if (y + step <= clipTop) skip(1);  // rounding left one above
      else draw(rows[i]);
    }
    skip(end - i);
    i = end;
    if (next != exceptions.end()) {
      ++tree->rowsVisited_;
      draw(rows[i++]);
      ++next;
    }
  }
  if (skipped > 0.f) ImGui::Dummy(ImVec2(width, skipped - spacing));
}

void NetlistTree::reveal(const InstancePath& path, std::optional<RevealLeaf> leaf) {
  revealPath_ = path;
  revealLeaf_ = leaf;
  highlighted_.reset();
  seenSelectionRevision_ = SelectionStore::revision();
}

NetlistTreeNode* NetlistTree::highlightedNode() const {
  return highlighted_ ? getNode(*highlighted_) : nullptr;
}

void NetlistTree::advanceReveal() {
  if (!revealPath_ || !root_) return;
  NetlistTreeNode* node = root_;
  std::vector<NetlistTreeNode*> toOpen;
  // Where the tree stops: the parent of an instance in a hidden group (a
  // primitive with Primitives unchecked). The walk goes on for the
  // selection panel, which shows it either way.
  NetlistTreeNode* treeStop = nullptr;
  for (const auto& ref : *revealPath_) {
    node->expand();  // an instance node's groups are created locally
    std::vector<NetlistTreeGroupNode*> groups;
    for (auto* child : *node->children_) {
      auto* g = dynamic_cast<NetlistTreeGroupNode*>(child);
      if (g && (g->getType() == NetlistTreeGroupNode::Type::Instances ||
                g->getType() == NetlistTreeGroupNode::Type::Primitives))
        groups.push_back(g);
    }
    NetlistTreeNode* next = nullptr;
    NetlistTreeGroupNode* via = nullptr;
    for (auto* g : groups) {
      if (!g->children_) continue;
      for (auto* c : *g->children_) {
        auto* inst = dynamic_cast<NetlistTreeInstanceNode*>(c);
        if (inst && inst->getChildID() == ref.id) { next = inst; via = g; break; }
      }
      if (next) break;
    }
    if (!next) {
      // Not among the loaded levels: load the ones still missing and wait.
      bool waiting = false;
      for (auto* g : groups) {
        if (g->children_) continue;
        if (!g->hasRequestedChildren_) {
          g->hasRequestedChildren_ = true;
          g->sendLoadRequest();
        }
        waiting = true;
      }
      if (!waiting) {
        Console::Error("Cannot reveal instance: no '" + displayName(ref) + "' under " +
                       (node->getInstancePath().empty() ? node->getLabel()
                                                        : displayPath(node->getInstancePath())));
        revealPath_.reset();
        revealLeaf_.reset();
      }
      return;
    }
    if (!treeStop) {
      if (via->isInline()) {
        toOpen.push_back(node);
      } else if (showsInTree(*via)) {
        toOpen.push_back(node);
        toOpen.push_back(via);
      } else {
        treeStop = node;
      }
    }
    node = next;
  }
  NetlistTreeNode* target = treeStop ? treeStop : node;
  if (revealLeaf_) {
    // On into the instance's Terms or Nets group, to the row.
    const bool isTerm = revealLeaf_->kind == RevealLeaf::Kind::Term;
    const auto type = isTerm ? NetlistTreeGroupNode::Type::Terms : NetlistTreeGroupNode::Type::Nets;
    node->expand();
    NetlistTreeGroupNode* group = nullptr;
    for (auto* child : *node->children_) {
      auto* g = dynamic_cast<NetlistTreeGroupNode*>(child);
      if (g && g->getType() == type) { group = g; break; }
    }
    if (group && !group->children_) {
      if (!group->hasRequestedChildren_) {
        group->hasRequestedChildren_ = true;
        group->sendLoadRequest();
      }
      return;  // wait for its rows
    }
    NetlistTreeNode* row = nullptr;
    if (group) {
      for (auto* c : *group->children_) {
        const bool match = isTerm ? (c->isBitTerm() || c->isBus()) && c->getChildID() == revealLeaf_->id
                                  : c->getNetID() == revealLeaf_->id;
        if (match) { row = c; break; }
      }
    }
    if (!row) {
      Console::Error(std::string("Cannot reveal ") + (isTerm ? "term" : "net") + " #" +
                     std::to_string(revealLeaf_->id) + " in " +
                     (node->getInstancePath().empty() ? node->getLabel()
                                                      : displayPath(node->getInstancePath())));
    } else {
      NetlistTreeNode* leaf = row;
      if (revealLeaf_->bit && (row->isBus() || row->isBusNet())) {
        row->expand();
        for (auto* b : *row->children_) {
          if (b->isBusBit() && b->getBusBit() == *revealLeaf_->bit) {
            leaf = b;
            break;
          }
        }
      }
      // A group hidden from the tree: the tree stops at the instance, the
      // row is shown in the selection panel only.
      if (!treeStop && showsInTree(*group)) {
        toOpen.push_back(node);
        toOpen.push_back(group);
        if (leaf != row) toOpen.push_back(row);
        target = leaf;
      }
      highlighted_ = leaf->guiID_;
      // The selection panel shows the instance's rows at its top level:
      // only a bus row to open there.
      // (Its open rows and menu stay: they're ImGui's state, not the
      // reveal's.)
      panelView_.forceOpen.clear();
      if (leaf != row) panelView_.forceOpen.insert(row->guiID_);
      panelView_.scrollTo = leaf->guiID_;
    }
  }
  for (auto* n : toOpen) treeView_.forceOpen.insert(n->guiID_);
  treeView_.scrollTo = target->guiID_;
  revealPath_.reset();
  revealLeaf_.reset();
}

NetlistTreeNode* NetlistTree::findInstance(const InstancePath& path) const {
  if (foundPath_ && foundAtNextID_ == nextGUIID_ && *foundPath_ == path) return found_;
  NetlistTreeNode* node = root_;
  for (const auto& ref : path) {
    if (!node || !node->children_) return nullptr;
    NetlistTreeNode* next = nullptr;
    for (auto* group : *node->children_) {
      if (!group->children_) continue;
      for (auto* c : *group->children_) {
        auto* inst = dynamic_cast<NetlistTreeInstanceNode*>(c);
        if (inst && inst->getChildID() == ref.id) { next = inst; break; }
      }
      if (next) break;
    }
    node = next;
  }
  foundPath_     = path;
  foundAtNextID_ = nextGUIID_;
  found_         = node;
  return node;
}

void NetlistTree::insertNodeInMap(NetlistTreeNode* node) {
  node->guiID_ = nextGUIID_;
  nodes_[nextGUIID_++] = node;
}

NetlistTreeNode* NetlistTree::getNode(unsigned guiID) const {
  auto it = nodes_.find(guiID);
  return (it != nodes_.end()) ? it->second : nullptr;
}

std::string NetlistTreeInstanceNode::getLabel() const {
  if (isRoot()) return name_.empty() ? "<unnamed root>" : name_;
  std::string label = displayName({childID_, name_});
  if (!modelName_.empty()) label += " (" + modelName_ + ")";
  return label;
}

void NetlistTreeNode::getPath(NetlistTree::Path& path) const {
  getParent()->getPath(path);
}

InstancePath NetlistTreeNode::getInstancePath() const {
  auto* parent = getParent();
  return parent ? parent->getInstancePath() : InstancePath();
}

NetlistTreeNode* NetlistTree::selectionPanelInstance() const {
  return SelectionStore::hasSelection() ? findInstance(SelectionStore::selected()) : root_;
}

void NetlistTree::renderSelectionPanel() {
  rowsDrawn_ = 0;
  rowsVisited_ = 0;
  rowOrder_.clear();
  if (!root_) {
    ImGui::TextDisabled("Loading...");
    return;
  }
  NetlistTreeNode* node = selectionPanelInstance();
  if (!node) {
    ImGui::TextDisabled("Loading %s...", displayPath(SelectionStore::selected()).c_str());
    return;
  }
  auto* inst = node->getInstanceNode();
  if (inst->isRoot()) {
    ImGui::TextUnformatted(inst->getLabel().c_str());
    if (!SelectionStore::hasSelection()) {
      ImGui::SameLine();
      ImGui::TextDisabled("(top: select an instance to see its own)");
    }
  } else {
    ImGui::TextUnformatted(displayPath(inst->getInstancePath()).c_str());
    if (!inst->getModelName().empty()) {
      ImGui::SameLine();
      ImGui::TextDisabled("(%s)", inst->getModelName().c_str());
    }
  }
  renderPanelFilters();
  ImGui::BeginChild("##Rows", ImVec2(0, 0), false, ImGuiWindowFlags_HorizontalScrollbar);
  pushRowColors();
  renderPanelRows(inst);
  ImGui::PopStyleColor(2);
  ImGui::EndChild();
}

bool NetlistTree::nameMatches(const std::string& name, const std::string& pattern) {
  if (pattern.empty()) return true;
  auto lower = [](char ch) { return static_cast<char>(std::tolower(static_cast<unsigned char>(ch))); };
  if (pattern.find_first_of("*?") == std::string::npos) {
    auto it = std::search(name.begin(), name.end(), pattern.begin(), pattern.end(),
                          [&](char a, char b) { return lower(a) == lower(b); });
    return it != name.end();
  }
  // Glob over the whole name: the classic greedy match, backtracking to
  // the last '*'.
  size_t n = 0, p = 0, star = std::string::npos, mark = 0;
  while (n < name.size()) {
    if (p < pattern.size() && (pattern[p] == '?' || lower(pattern[p]) == lower(name[n]))) {
      ++n; ++p;
    } else if (p < pattern.size() && pattern[p] == '*') {
      star = p++;
      mark = n;
    } else if (star != std::string::npos) {
      p = star + 1;
      n = ++mark;
    } else {
      return false;
    }
  }
  while (p < pattern.size() && pattern[p] == '*') ++p;
  return p == pattern.size();
}

void NetlistTree::renderPanelFilters() {
  const ImGuiStyle& style = ImGui::GetStyle();
  // The "Show" dropdown, as the tree's: what's checked, "All" or "None".
  struct Kind { const char* name; bool* shown; const char* glyph; const char* tip; };
  const Kind kinds[] = {
    {"Inputs", &panelShowInputs, NetlistTreeTermNode::directionGlyph(Direction::Input),
     "Input pins (the top's input ports)"},
    {"Outputs", &panelShowOutputs, NetlistTreeTermNode::directionGlyph(Direction::Output),
     "Output pins (the top's output ports)"},
    {"Inouts", &panelShowInouts, NetlistTreeTermNode::directionGlyph(Direction::Inout),
     "Inout pins (the top's inout ports)"},
    {"Internal", &panelShowInternal, nullptr,
     "Internal nets: the nets on no port (a port's net is its port)"},
  };
  std::string preview;
  size_t checked = 0;
  for (const auto& k : kinds)
    if (*k.shown) {
      preview += (preview.empty() ? "" : ", ") + std::string(k.name);
      ++checked;
    }
  if (checked == std::size(kinds)) preview = "All";
  else if (checked == 0) preview = "None";
  const float comboWidth = ImGui::CalcTextSize(preview.c_str()).x + ImGui::GetFrameHeight() +
                           2.f * style.FramePadding.x;

  // The name filter takes the rest of the line.
  char buffer[256];
  const size_t n = std::min(panelFilter.size(), sizeof(buffer) - 1);
  panelFilter.copy(buffer, n);
  buffer[n] = '\0';
  ImGui::SetNextItemWidth(std::max(ImGui::GetFontSize() * 6.f,
                                   ImGui::GetContentRegionAvail().x - comboWidth -
                                       style.ItemSpacing.x));
  if (ImGui::InputTextWithHint("##SignalFilter", "Filter (* ? wildcards)", buffer,
                               sizeof(buffer)))
    panelFilter = buffer;
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("Shows the signals whose name contains this text, case-insensitive;\n"
                      "with * or ?, the names the whole pattern matches (\"*_q\", \"d?\")");

  ImGui::SameLine();
  ImGui::SetNextItemWidth(comboWidth);
  if (ImGui::BeginCombo("##SignalShow", preview.c_str())) {
    // The menu stays open, to set several together.
    ImGui::PushItemFlag(ImGuiItemFlags_AutoClosePopups, false);
    for (const auto& k : kinds) {
      const std::string label = k.glyph ? std::string(k.glyph) + " " + k.name : k.name;
      ImGui::MenuItem(label.c_str(), nullptr, k.shown);
      if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", k.tip);
    }
    ImGui::PopItemFlag();
    ImGui::EndCombo();
  }
  if (ImGui::IsItemHovered() && !ImGui::IsPopupOpen("##SignalShow"))
    ImGui::SetTooltip("Which signals the list shows");
}

void NetlistTree::renderPanelRows(NetlistTreeNode* instance) {
  instance->expand();  // an instance node's groups are created locally
  NetlistTreeNode* terms = nullptr;
  NetlistTreeNode* nets = nullptr;
  for (auto* child : *instance->children_) {
    auto* g = dynamic_cast<NetlistTreeGroupNode*>(child);
    if (!g) continue;
    if (g->getType() == NetlistTreeGroupNode::Type::Terms) terms = g;
    if (g->getType() == NetlistTreeGroupNode::Type::Nets) nets = g;
  }
  bool loading = false;
  for (auto* group : {terms, nets}) {
    if (!group || group->children_) continue;
    if (!group->hasRequestedChildren_) {
      group->hasRequestedChildren_ = true;
      group->sendLoadRequest();
    }
    loading = true;
  }
  // The row a leaf reveal ended on (a bus bit: its bus), drawn whatever
  // the filters say.
  NetlistTreeNode* revealed = highlightedNode();
  if (revealed && revealed->isBusBit()) revealed = revealed->getParent();
  PanelRows& cache = panelRows_;
  const size_t termCount = terms && terms->children_ ? terms->children_->size() : 0;
  const size_t netCount  = nets && nets->children_ ? nets->children_->size() : 0;
  if (!cache.valid || cache.terms != terms || cache.nets != nets ||
      cache.termCount != termCount || cache.netCount != netCount ||
      cache.filter != panelFilter || cache.inputs != panelShowInputs ||
      cache.outputs != panelShowOutputs || cache.inouts != panelShowInouts ||
      cache.internal != panelShowInternal || cache.revealed != revealed) {
    cache = PanelRows{terms, nets, termCount, netCount, panelFilter, panelShowInputs,
                      panelShowOutputs, panelShowInouts, panelShowInternal, revealed, true,
                      {}, {}, 0};
    auto matches = [](const NetlistTreeNode* row) {
      const std::string name = row->isBitNet() || row->isBusNet() ? row->getNetBaseName()
                                                                  : row->getTermBaseName();
      return nameMatches(name.empty() ? row->getLabel() : name, panelFilter);
    };
    if (termCount) {
      for (auto* row : *terms->children_) {
        ++cache.total;
        bool shown = false;
        if (auto* term = dynamic_cast<NetlistTreeTermNode*>(row)) {
          switch (term->getDirection()) {
            case Direction::Input:  shown = panelShowInputs; break;
            case Direction::Output: shown = panelShowOutputs; break;
            case Direction::Inout:  shown = panelShowInouts; break;
          }
        }
        if ((shown && matches(row)) || row == revealed) {
          cache.positions.emplace(row->guiID_, cache.rows.size());
          cache.rows.push_back(row);
        }
      }
    }
    if (netCount) {
      for (auto* row : *nets->children_) {
        auto* net = dynamic_cast<NetlistTreeNetNode*>(row);
        if (net && net->isPort() && row != revealed) continue;  // listed as its port
        ++cache.total;
        if ((panelShowInternal && matches(row)) || row == revealed) {
          cache.positions.emplace(row->guiID_, cache.rows.size());
          cache.rows.push_back(row);
        }
      }
    }
  }
  const std::vector<NetlistTreeNode*>& rows = cache.rows;
  const size_t total = cache.total;
  const float width = std::max(terms ? terms->childWidth_ : 0.f,
                               nets ? nets->childWidth_ : 0.f);
  if (!rows.empty()) renderRows(rows, width, panelView_, &cache.positions);
  if (loading) {
    ImGui::TextDisabled("Loading...");
  } else if (rows.empty()) {
    ImGui::TextDisabled(total == 0 ? "No signals." : "No signal matches the filters.");
  }
}

void NetlistTreeNode::render(NetlistTree::RevealView& view) {
  expand();
  NetlistTree* tree = getTree();
  ++tree->rowsDrawn_;
  tree->rowOrder_.push_back(guiID_);
  ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth;
  if (isLeaf()) {
    flags = flags | ImGuiTreeNodeFlags_Leaf;
  }
  if ((isInstanceNode() && SelectionStore::isSelected(getInstancePath())) ||
      tree->highlighted_ == guiID_) {
    flags = flags | ImGuiTreeNodeFlags_Selected;
  }
  if (view.forceOpen.erase(guiID_)) {
    ImGui::SetNextItemOpen(true);
  }
  if (getColor() != 0) {
    ImGui::PushStyleColor(ImGuiCol_Text, getColor());
  }
  // The row's own width (label and badge, from its indent), measured as the
  // window's content extent over just this row: renderRows() keeps the
  // content as wide as the widest row of a level when it steps over them.
  ImGuiWindow* window = ImGui::GetCurrentWindow();
  const float rowX = window->DC.CursorPos.x;
  const float maxX = window->DC.CursorMaxPos.x;
  window->DC.CursorMaxPos.x = rowX;
  const char* glyph = rowGlyph();
  auto isOpen = glyph ? ImGui::TreeNodeEx((void*)(intptr_t)guiID_, flags, "%s %s", glyph,
                                          getLabel().c_str())
                      : ImGui::TreeNodeEx((void*)(intptr_t)guiID_, flags, "%s", getLabel().c_str());
  if (getColor() != 0) {
    ImGui::PopStyleColor();
  }
  const ImGuiID rowID = ImGui::GetItemID();
  // What renderRows() reads instead of ImGui's storage: a row's open state
  // changes only here, while it's drawn.
  if (!isLeaf()) {
    if (isOpen) view.open.insert(guiID_);
    else view.open.erase(guiID_);
  }
  if (view.scrollTo == guiID_) {
    ImGui::SetScrollHereY(0.5f);
    view.scrollTo.reset();
  }
  // Clicking an instance's label (not its open/close arrow) selects it.
  if (isInstanceNode() && ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen()) {
    SelectionStore::select(getInstancePath(), SelectionStore::Origin::Tree);
  }
  const ReviewTarget review = reviewTarget(*this);
  if (ImGui::IsItemHovered()) {
    auto diagnostics = getDiagnostics();
    const bool unknownCell = isInstanceNode() &&
                             getInstanceNode()->getBlackbox() == BlackBoxKind::Unknown;
    if (!diagnostics.empty() || !review.threads.empty() || unknownCell) {
      ImGui::BeginTooltip();
      if (unknownCell)
        ImGui::TextDisabled("Unknown cell: no loaded library or source defines it");
      for (const auto* d : diagnostics) {
        ImGui::TextColored(ImColor(DiagnosisStore::colorForSeverity(d->severity)).Value,
                           "[%s] %s", toString(d->severity), d->message.c_str());
        if (!d->source.empty()) ImGui::TextDisabled("source: %s", d->source.c_str());
      }
      ReviewView::threadsTooltip(review.threads);
      ImGui::EndTooltip();
    }
  }
  if (isBitTerm()) {
    if (ImGui::BeginPopupContextItem()) {
      for (bool clearView : {true, false}) {
        bool clicked = ImGui::MenuItem(clearView ? "Show Equipotential (replace view)"
                                                 : "Show Equipotential (add to view)");
        viewModeTooltip(clearView);
        if (!clicked) continue;
        NetlistTree::Path path;
        getPath(path);
        std::string label = displayTermName(getTermBaseName(), getChildID());
        if (isBusBit()) label += "[" + std::to_string(getBusBit()) + "]";
        getTree()->sendLoadEquipotential(
          path,
          NetlistTree::TermID{getChildID(), isBusBit(), getBusBit()},
          traceLabel(getInstancePath(), label) + " (net)", clearView);
      }
      for (bool clearView : {true, false}) {
        bool clicked = ImGui::MenuItem(clearView ? "Trace to Driver (replace view)"
                                                 : "Trace to Driver (add to view)");
        viewModeTooltip(clearView);
        if (!clicked) continue;
        NetlistTree::Path path;
        getPath(path);
        std::string label = displayTermName(getTermBaseName(), getChildID());
        if (isBusBit()) label += "[" + std::to_string(getBusBit()) + "]";
        getTree()->sendTraceDriver(
          path, getChildID(),
          isBusBit() ? std::vector<int>{getBusBit()} : std::vector<int>{},
          traceLabel(getInstancePath(), label), clearView);
      }
      json req;
      req["kind"]     = "term";
      writePath(req, getInstancePath());
      req["terminal"] = getTermBaseName();
      req["term_id"]  = getChildID();
      if (isBusBit()) req["bit"] = getBusBit();
      inspectMenuItems(getTree()->getProvider(), req, hasSources());
      if (review.anchor) ReviewView::commentMenuItem(*review.anchor, review.label);
      ImGui::EndPopup();
    }
  } else if (isBus()) {
    if (ImGui::BeginPopupContextItem()) {
      // No bus-level Show Equipotential or Trace to Driver for now: both
      // work one bit at a time, from the bit rows.
      json req;
      req["kind"]     = "term";
      writePath(req, getInstancePath());
      req["terminal"] = getTermBaseName();
      req["term_id"]  = getChildID();
      inspectMenuItems(getTree()->getProvider(), req, hasSources());
      if (review.anchor) ReviewView::commentMenuItem(*review.anchor, review.label);
      ImGui::EndPopup();
    }
  } else if (isBitNet() || isBusNet()) {
    if (ImGui::BeginPopupContextItem()) {
      json req;
      req["kind"] = "net";
      writePath(req, getInstancePath());
      req["net"]  = getNetBaseName();
      if (auto netId = getNetID()) req["net_id"] = *netId;
      if (isBusBit()) req["bit"] = getBusBit();
      inspectMenuItems(getTree()->getProvider(), req, hasSources());
      if (review.anchor) ReviewView::commentMenuItem(*review.anchor, review.label);
      ImGui::EndPopup();
    }
  } else if (isInstanceNode()) {
    if (ImGui::BeginPopupContextItem()) {
      if (isRoot()) {
        // The top design has no box of its own: it's the sheet itself, its
        // ports on the edges -- with what's inside when it's small enough
        // to draw at once, else only its ports, to explore from.
        bool clicked = ImGui::MenuItem("Show Contents in Schematic (replace view)");
        if (ImGui::IsItemHovered())
          ImGui::SetTooltip("Clears the schematic and draws everything the top contains,\n"
                            "up to %u instances (beyond that, only its ports)",
                            EquipotentialView::kMaxTopViewInstances);
        if (clicked) EquipotentialView::requestTopView(true, false);
        clicked = ImGui::MenuItem("Show Ports in Schematic (replace view)");
        if (ImGui::IsItemHovered())
          ImGui::SetTooltip("Clears the schematic and draws the top's ports,\n"
                            "each open: click one to add its net");
        if (clicked) EquipotentialView::requestTopView(false, false);
      } else {
        bool clicked = ImGui::MenuItem("Show in Schematic (replace view)");
        viewModeTooltip(true);
        if (clicked) getTree()->sendShowInstance(getInstancePath());
      }
      json req;
      req["kind"] = "instance";
      writePath(req, getInstancePath());
      inspectMenuItems(getTree()->getProvider(), req, hasSources());
      if (review.anchor) ReviewView::commentMenuItem(*review.anchor, review.label);
      ImGui::EndPopup();
    }
  }
  // Open review threads on this object: their count, in the worst
  // severity's color (the popups and tooltip above are other windows, so
  // this still follows the row's label).
  if (const size_t open = ReviewStore::openCount(review.threads)) {
    ImGui::SameLine();
    ImGui::TextColored(ImColor(ReviewStore::openColor(review.threads)).Value, "[%zu]", open);
  }
  if (ImGui::IsPopupOpen(rowID, ImGuiPopupFlags_None)) view.menuRow = guiID_;
  else if (view.menuRow == guiID_) view.menuRow.reset();
  if (NetlistTreeNode* parent = getParent())
    parent->childWidth_ = std::max(parent->childWidth_, window->DC.CursorMaxPos.x - rowX);
  window->DC.CursorMaxPos.x = std::max(maxX, window->DC.CursorMaxPos.x);
  if (isOpen and not isLeaf()) {
    if (children_ != nullptr && isInstanceNode()) {
      // The sub-instances first, then the groups the Show menu keeps
      // (Pins, Nets, Primitives) last: the Instances group has no row of
      // its own, so each level of the hierarchy is one indent deeper, not
      // two, and the module hierarchy reads straight down.
      // The instances are drawn from their group's own list, never
      // copied: a gate-level module has hundreds of thousands.
      NetlistTreeNode* instances = nullptr;
      Children groups;
      bool loading = false;
      for (auto* child : *children_) {
        auto* g = dynamic_cast<NetlistTreeGroupNode*>(child);
        if (g && g->isInline()) {
          if (g->children_) {
            instances = g;
          } else {
            loading = true;
            if (!g->hasRequestedChildren_) {
              g->hasRequestedChildren_ = true;
              g->sendLoadRequest();
            }
          }
        } else if (!g || NetlistTree::showsInTree(*g)) {
          groups.push_back(child);
        }
      }
      if (instances)
        NetlistTree::renderRows(*instances->children_, instances->childWidth_, view);
      if (loading) {
        ImGui::TreeNodeEx("Loading...", ImGuiTreeNodeFlags_Leaf);
        ImGui::TreePop();
      }
      // At most three (Pins, Nets, Primitives), drawn wherever they are.
      for (auto* group : groups) group->render(view);
    } else if (children_ != nullptr) {
      NetlistTree::renderRows(*children_, childWidth_, view);
    } else {
      auto flags = ImGuiTreeNodeFlags_Leaf;
      ImGui::TreeNodeEx("Loading...", flags);
      if (not hasRequestedChildren_) {
        hasRequestedChildren_ = true;
        sendLoadRequest();
      }
      ImGui::TreePop();
    }
  }
  if (isOpen) {
    ImGui::TreePop();
  }
}

NetlistTreeInstanceNode::NetlistTreeInstanceNode(
    NetlistTree* tree,
    const std::string& name,
    const DesignRef& designRef,
    bool hasTerms,
    bool hasPrimitives,
    bool hasInstances,
    bool hasNets,
    bool hasSources):
    NetlistTreeNode(tree),
    isRoot_(true), name_(name),
    childID_(0),designRef_(designRef),
    hasTerms_(hasTerms), hasPrimitives_(hasPrimitives), hasInstances_(hasInstances),
    hasNets_(hasNets),
    hasSources_(hasSources)
{}

NetlistTreeInstanceNode::NetlistTreeInstanceNode(
    NetlistTreeNode* parent,
    const std::string& name,
    const std::string& modelName,
    unsigned childID,
    const DesignRef& designRef,
    bool hasTerms,
    bool hasPrimitives,
    bool hasInstances,
    bool hasNets,
    bool hasSources):
    NetlistTreeNode(parent),
    isRoot_(false), name_(name), modelName_(modelName),
    childID_(childID), designRef_(designRef),
    hasTerms_(hasTerms), hasPrimitives_(hasPrimitives), hasInstances_(hasInstances),
    hasNets_(hasNets),
    hasSources_(hasSources)
{}

void NetlistTreeInstanceNode::getPath(NetlistTree::Path& path) const {
  if (isRoot()) {
    path = NetlistTree::Path();
    return;
  } else {
    getParent()->getPath(path);
  }
  path.push_back(childID_);
}

InstancePath NetlistTreeInstanceNode::getInstancePath() const {
  if (isRoot()) return {};
  InstancePath path = getParent() ? getParent()->getInstancePath() : InstancePath();
  path.push_back({childID_, name_});
  return path;
}

ImU32 NetlistTreeInstanceNode::getColor() const {
  if (isRoot()) return 0;
  return DiagnosisStore::instanceColor(getInstancePath());
}

std::vector<const DiagnosisItem*> NetlistTreeInstanceNode::getDiagnostics() const {
  if (isRoot()) return {};
  return DiagnosisStore::instanceDiagnostics(getInstancePath());
}

NetlistTreeGroupNode::NetlistTreeGroupNode(
  NetlistTreeNode* parent,
  Type type): NetlistTreeNode(parent), type_(type) {
}

std::string NetlistTreeGroupNode::getLabel() const {
  switch (type_) {
    case Type::Terms:
      // A design's own terms are its ports; an instance's, its pins.
      return getParent()->isRoot() ? "Ports" : "Pins";
    case Type::Nets:
      return "Nets";
    case Type::Primitives:
      return "Primitives";
    case Type::Instances:
      return "Instances";
    default:
      return "Unknown Group";
  }
}

DesignRef NetlistTreeNode::getDesignRef() const {
  return getParent()->getDesignRef();
}

NetlistTreeInstanceNode* NetlistTreeNode::getInstanceNode() const {
  return getParent()->getInstanceNode();
}

void NetlistTreeGroupNode::sendLoadRequest() const {
  Console::Log("Sending load request for group: " + getLabel());
  std::string request;
  switch (type_) {
    case Type::Terms:
      request = R"({"request":"load_terms",)";
      break;
    case Type::Nets:
      request = R"({"request":"load_nets",)";
      break;
    case Type::Primitives:
      request = R"({"request":"load_primitives",)";
      break;
    case Type::Instances:
      request = R"({"request":"load_instances",)";
      break;
    default:
      Console::Error("Unknown group type for load request");
      return;
  }
  request += R"("gui_id":)" + std::to_string(guiID_) + ",";
  auto designRef = getDesignRef();
  request += R"("design_ref":{"db_id":)" +
        std::to_string(designRef.db_id) +
        R"(,"library_id":)" +
        std::to_string(designRef.library_id) +
        R"(,"design_id":)" +
        std::to_string(designRef.design_id) +
        R"(}})";
  Console::Log("Sending load request: " + request);
  getTree()->getProvider()->send(request);
}

NetlistTreeTermNode::NetlistTreeTermNode(
  NetlistTreeNode* parent,
  const std::string& name,
  unsigned childID,
  Direction direction,
  std::optional<int> msb,
  std::optional<int> lsb,
  bool hasSources):
  NetlistTreeNode(parent), name_(name), childID_(childID), direction_(direction), msb_(msb), lsb_(lsb),
  hasSources_(hasSources) {
  if (not msb_.has_value() or not lsb_.has_value()) { //scalar
    children_ = new Children();
  }
}

bool NetlistTreeTermNode::isTopTerm() const {
  return getInstanceNode()->isRoot();
}

size_t NetlistTreeTermNode::getWidth() const {
  return std::abs(msb_.value_or(0) - lsb_.value_or(0)) + 1;
}

std::vector<int> NetlistTreeTermNode::busBits() const {
  std::vector<int> bits;
  if (msb_.has_value() and lsb_.has_value()) {
    int msb = msb_.value();
    int lsb = lsb_.value();
    auto width = getWidth();
    bits.reserve(width);
    for (size_t i=0; i<width; i++) {
      bits.push_back((msb>lsb)?msb-int(i):msb+int(i));
    }
  }
  return bits;
}

void NetlistTreeTermNode::expand() {
  if (children_ == nullptr) {
    children_ = new Children();
    for (int bit : busBits()) {
      addChild(new NetlistTreeBusTermBitNode(
        this,
        bit
      ));
    }
  }
}

std::string NetlistTreeTermNode::getLabel() const {
  std::string name = displayTermName(name_, childID_);
  if (not isBitTerm()) {
    name += "[" + std::to_string(msb_.value()) + ":" + std::to_string(lsb_.value()) + "]";
  }
  return name;
}

const char* NetlistTreeTermNode::directionGlyph(Direction direction) {
  switch (direction) {
    case Direction::Input:  return "\xe2\x86\x90";  // U+2190
    case Direction::Output: return "\xe2\x86\x92";  // U+2192
    case Direction::Inout:  return "\xe2\x86\x94";  // U+2194
  }
  return "";
}

ImU32 NetlistTreeTermNode::getColor() const {
  switch (direction_) {
    case Direction::Input:
      return isTopTerm() ? theme().driverText : theme().receiverText;
    case Direction::Output:
      return isTopTerm() ? theme().receiverText : theme().driverText;
    case Direction::Inout:
      return theme().inoutText;
    default:
      return 0;
  }
}

NetlistTreeBusTermBitNode::NetlistTreeBusTermBitNode(
  NetlistTreeTermNode* parent,
  int bit
): NetlistTreeNode(parent), bit_(bit)
{}

std::string NetlistTreeBusTermBitNode::getLabel() const {
  return std::to_string(bit_);
}

NetlistTreeNetNode::NetlistTreeNetNode(
  NetlistTreeNode* parent,
  const std::string& name,
  std::optional<int> msb,
  std::optional<int> lsb,
  bool hasSources,
  std::optional<unsigned> netID,
  bool isPort):
  NetlistTreeNode(parent), name_(name), msb_(msb), lsb_(lsb), hasSources_(hasSources),
  netID_(netID), isPort_(isPort) {
  if (not msb_.has_value() or not lsb_.has_value()) { //scalar
    children_ = new Children();
  }
}

size_t NetlistTreeNetNode::getWidth() const {
  return std::abs(msb_.value_or(0) - lsb_.value_or(0)) + 1;
}

std::vector<int> NetlistTreeNetNode::busBits() const {
  std::vector<int> bits;
  if (msb_.has_value() and lsb_.has_value()) {
    int msb = msb_.value();
    int lsb = lsb_.value();
    auto width = getWidth();
    bits.reserve(width);
    for (size_t i=0; i<width; i++) {
      bits.push_back((msb>lsb)?msb-int(i):msb+int(i));
    }
  }
  return bits;
}

void NetlistTreeNetNode::expand() {
  if (children_ == nullptr) {
    children_ = new Children();
    for (int bit : busBits()) {
      addChild(new NetlistTreeBusNetBitNode(
        this,
        bit
      ));
    }
  }
}

std::string NetlistTreeNetNode::getLabel() const {
  // An unnamed net shows its id when the host sent it, like a term.
  std::string name = netID_ ? displayNetName(name_, *netID_)
                            : (name_.empty() ? std::string("<unnamed>") : name_);
  if (not isBitNet()) {
    name += "[" + std::to_string(msb_.value()) + ":" + std::to_string(lsb_.value()) + "]";
  }
  return name;
}

NetlistTreeBusNetBitNode::NetlistTreeBusNetBitNode(
  NetlistTreeNetNode* parent,
  int bit
): NetlistTreeNode(parent), bit_(bit)
{}

std::string NetlistTreeBusNetBitNode::getLabel() const {
  return std::to_string(bit_);
}

void NetlistTreeNode::createChildren() {
  children_ = new Children();
}

void NetlistTreeNode::addChild(NetlistTreeNode* child) {
  child->levelIndex_ = children_->size();
  children_->push_back(child);
}

void NetlistTreeInstanceNode::expand() {
  if (children_ != nullptr) {
    return;
  }
  children_ = new Children();
  if (hasTerms_) {
    addChild(new NetlistTreeGroupNode(this, NetlistTreeGroupNode::Type::Terms));
  }
  if (hasNets_) {
    addChild(new NetlistTreeGroupNode(this, NetlistTreeGroupNode::Type::Nets));
  }
  if (hasPrimitives_) {
    addChild(new NetlistTreeGroupNode(this, NetlistTreeGroupNode::Type::Primitives));
  }
  if (hasInstances_) {
    addChild(new NetlistTreeGroupNode(this, NetlistTreeGroupNode::Type::Instances));
  }
}

void NetlistTreeNode::createTermNode(
  const std::string& name,
  unsigned childID,
  Direction direction,
  std::optional<int> msb,
  std::optional<int> lsb,
  bool hasSources) {
  //this should be a group node of type Terms
  addChild(new NetlistTreeTermNode(this, name, childID, direction, msb, lsb, hasSources));
}

void NetlistTreeNode::createNetNode(
  const std::string& name,
  std::optional<int> msb,
  std::optional<int> lsb,
  bool hasSources,
  std::optional<unsigned> netID,
  bool isPort) {
  //this should be a group node of type Nets
  addChild(new NetlistTreeNetNode(this, name, msb, lsb, hasSources, netID, isPort));
}

void NetlistTreeNode::createInstanceNode(
  const std::string& name,
  const std::string& modelName,
  unsigned childID,
  const DesignRef& design_ref,
  bool hasTerms,
  bool hasPrimitives,
  bool hasInstances,
  bool hasNets,
  bool hasSources,
  BlackBoxKind blackbox) {
  auto node = new NetlistTreeInstanceNode(
    this, name, modelName,
    childID,
    design_ref,
    hasTerms, hasPrimitives, hasInstances, hasNets, hasSources);
  node->setBlackbox(blackbox);
  addChild(node);
}

NetlistTreeNode::NetlistTreeNode(NetlistTree* tree): parent_(tree) {
  tree->insertNodeInMap(this);
}

NetlistTreeNode::NetlistTreeNode(NetlistTreeNode* parent): parent_(parent) {
  getTree()->insertNodeInMap(this);
}

NetlistTreeNode* NetlistTreeNode::getParent() const {
  if (isRoot()) {
    return nullptr;
  }
  return static_cast<NetlistTreeNode*>(parent_);
}

NetlistTree* NetlistTreeNode::getTree() const {
  if (isRoot()) {
    return static_cast<NetlistTree*>(parent_);
  }
  return getParent()->getTree();
}

void NetlistTree::sendLoadEquipotential(const NetlistTree::Path& path, const TermID& termID,
                                        const std::string& label, bool clearView) const {
  // Clear first: clearing the view also forgets its traces.
  if (clearView && onEquipotentialRequest_) onEquipotentialRequest_();
  json req;
  req["request"] = "load_equipotential";
  req["path"]    = path;
  req["term_id"] = termID.id;
  if (termID.isBusBit) req["bit"] = termID.busBit;
  if (!label.empty()) req["trace_id"] = TraceStore::begin(label);
  Console::Log("Sending load equipotential request: " + req.dump());
  ws_->send(req.dump());
}

void NetlistTree::sendShowInstance(const InstancePath& path) const {
  json req;
  req["request"] = "resolve_instance";
  writePath(req, path);
  ws_->send(req.dump());
}

void NetlistTree::sendTraceDriver(const NetlistTree::Path& path, unsigned termChildID,
                                  const std::vector<int>& bits, const std::string& label,
                                  bool clearView) const {
  // Clear first: clearing the view also forgets its traces.
  if (clearView && onEquipotentialRequest_) onEquipotentialRequest_();
  json req;
  req["request"]  = "trace_driver";
  req["path"]     = path;
  req["term_id"]  = termChildID;
  // One bit: same shape as load_equipotential. Several: a "bits" list.
  if (bits.size() == 1)      req["bit"]  = bits.front();
  else if (bits.size() > 1)  req["bits"] = bits;
  req["trace_id"] = TraceStore::begin(label);
  Console::Log("Sending trace driver request: " + req.dump());
  ws_->send(req.dump());
}
