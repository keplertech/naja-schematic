#include "EquipotentialTree.h"

#include <algorithm>
#include <map>

namespace {

using Tree = EquipotentialTree;

struct Builder {
  Tree tree;
  std::map<InstancePath, size_t> index;

  // The module at the first `depth` levels of `path`, made with those around
  // it when it's new. `models` names each level's model ("" or short: unknown).
  size_t module(const InstancePath& path, size_t depth, const std::vector<std::string>& models) {
    const InstancePath at(path.begin(), path.begin() + depth);
    const std::string model = depth > 0 && depth <= models.size() ? models[depth - 1] : "";
    if (auto it = index.find(at); it != index.end()) {
      if (tree.modules[it->second].model.empty()) tree.modules[it->second].model = model;
      return it->second;
    }
    const size_t parent = depth > 0 ? module(path, depth - 1, models) : 0;
    const size_t i = tree.modules.size();
    index.emplace(at, i);
    tree.modules.emplace_back();
    tree.modules[i].path  = at;
    tree.modules[i].model = model;
    if (depth > 0) tree.modules[parent].modules.push_back(i);
    return i;
  }

  void addNet(size_t module, const std::string& net) {
    auto& nets = tree.modules[module].nets;
    if (!net.empty() && std::find(nets.begin(), nets.end(), net) == nets.end()) nets.push_back(net);
  }

  void addPin(size_t module, Tree::Pin pin) {
    addNet(module, pin.net);
    tree.modules[module].pins.push_back(std::move(pin));
  }
};

std::string netLabel(const std::string& net, std::optional<unsigned> id) {
  return net.empty() && !id ? "" : displayNetLabel(net, id.value_or(0));
}

Tree::Pin makePin(Tree::PinKind kind, const InstancePath& path, const BitTerm& term) {
  Tree::Pin pin;
  pin.kind            = kind;
  pin.path            = path;
  pin.label           = term.getString();
  pin.direction       = term.direction;
  pin.directionStatus = term.directionStatus;
  pin.termId          = term.child_id;
  pin.bit             = term.bit;
  return pin;
}

int pinRank(const Tree::Pin& pin) {
  return pin.driver ? 0 : pin.kind == Tree::PinKind::ModulePort ? 1 : 2;
}

}  // namespace

EquipotentialTree EquipotentialTree::build(const Equipotential& eq) {
  Builder b;
  b.module({}, 0, {});  // the top

  if (eq.graph) {
    for (const auto& node : eq.graph->nodes)
      b.addNet(b.module(node.path, node.path.size(), node.pathModels), netLabel(node.net, node.netId));
    for (const auto& edge : eq.graph->edges) {
      if (!edge.port || edge.path.empty()) continue;
      b.addPin(b.module(edge.path, edge.path.size(), edge.pathModels),
               makePin(PinKind::ModulePort, edge.path, edge.pin));
    }
  }

  for (const auto& source : eq.constantSources) {
    Pin pin;
    pin.kind   = PinKind::Constant;
    pin.path   = source.path;
    pin.label  = std::string("1'b") + source.value;
    pin.net    = netLabel(source.net, source.netId);
    pin.driver = true;
    b.addPin(b.module(source.path, source.path.size(), source.pathModels), std::move(pin));
  }
  for (const auto& term : eq.terms) {
    Pin pin = makePin(PinKind::TopPort, {}, term);
    if (term.net) pin.net = displayNetLabel(*term.net, term.netId);
    pin.driver = term.direction == Direction::Input;
    b.tree.readers += term.direction == Direction::Output;
    b.addPin(0, std::move(pin));
  }
  for (const auto& occ : eq.occurrences) {
    if (occ.path.empty()) continue;
    Pin pin = makePin(PinKind::Instance, occ.path, occ.term);
    pin.label = displayName(occ.path.back()) + "/" + pin.label;
    if (occ.pathModels.size() == occ.path.size()) pin.model = occ.pathModels.back();
    if (occ.term.net) pin.net = displayNetLabel(*occ.term.net, occ.term.netId);
    pin.driver = occ.term.direction == Direction::Output;
    b.tree.readers += occ.term.direction == Direction::Input;
    b.addPin(b.module(occ.path, occ.path.size() - 1, occ.pathModels), std::move(pin));
  }

  Tree& tree = b.tree;
  // A module comes after those around it, so backwards is innermost first.
  for (size_t i = tree.modules.size(); i-- > 0;) {
    Module& m = tree.modules[i];
    std::stable_sort(m.pins.begin(), m.pins.end(),
                     [](const Pin& x, const Pin& y) { return pinRank(x) < pinRank(y); });
    std::stable_partition(m.modules.begin(), m.modules.end(),
                          [&](size_t sub) { return tree.modules[sub].holdsDriver; });
    m.holdsDriver = (!m.pins.empty() && m.pins.front().driver) ||
                    (!m.modules.empty() && tree.modules[m.modules.front()].holdsDriver);
  }

  auto inModule = [](const Module& m, const std::string& what) {
    return m.path.empty() ? what : displayPath(m.path) + "/" + what;
  };
  const Module* outermost = nullptr;
  const Pin*    first     = nullptr;
  const Module* firstIn   = nullptr;
  for (const auto& m : tree.modules) {
    if (!m.nets.empty() && (!outermost || m.path.size() < outermost->path.size())) outermost = &m;
    for (const auto& pin : m.pins) {
      if (!first) { first = &pin; firstIn = &m; }
      if (!pin.driver) continue;
      if (tree.drivers++ == 0) tree.driver = inModule(m, pin.label);
    }
  }
  if (outermost)  tree.name = inModule(*outermost, outermost->nets.front());
  else if (first) tree.name = inModule(*firstIn, first->label);
  return std::move(b.tree);
}
