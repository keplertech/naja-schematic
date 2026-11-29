#include "DirectionInference.h"

#include <vector>

#include "SNLBitNet.h"
#include "SNLBitTerm.h"
#include "SNLDesign.h"
#include "SNLInstance.h"
#include "SNLInstTerm.h"

using namespace naja::NL;

namespace {
using Direction = SNLTerm::Direction;
}

DirectionInference::DirectionInference(const SNLDesign* top) {
  if (!top) return;

  // The designs with nets under the top (cells have none), each once.
  std::vector<const SNLDesign*> designs;
  std::set<const SNLDesign*> seen;
  std::vector<const SNLDesign*> pending{top};
  while (!pending.empty()) {
    const SNLDesign* design = pending.back();
    pending.pop_back();
    if (!seen.insert(design).second) continue;
    if (design->isPrimitive() || design->isBlackBox()) continue;
    designs.push_back(design);
    for (auto* inst : design->getInstances()) pending.push_back(inst->getModel());
  }

  // Only the nets holding a pin naja left Undefined can teach anything.
  std::vector<const SNLBitNet*> nets;
  for (auto* design : designs)
    for (auto* net : design->getBitNets())
      for (auto* it : net->getInstTerms())
        if (it->getBitTerm()->getDirection() == Direction::Undefined) {
          nets.push_back(net);
          break;
        }
  if (nets.empty()) return;

  auto known = [&](const SNLBitTerm* term) -> Direction {
    const Direction declared = term->getDirection();
    if (declared != Direction::Undefined) return declared;
    auto it = decided_.find(term);
    if (it == decided_.end() || it->second == Inferred::Unknown) return Direction::Undefined;
    return it->second == Inferred::Input ? Direction::Input : Direction::Output;
  };

  // Every pass reads only what the passes before it decided, so the result
  // doesn't depend on the order nets are visited in.
  for (;;) {
    std::map<const SNLBitTerm*, std::pair<bool, bool>> votes;  // (input, output)
    for (auto* net : nets) {
      size_t drivers = net->isConstant0() || net->isConstant1() ? 1 : 0;
      size_t readers = 0;
      bool inout = false;
      std::vector<const SNLBitTerm*> unknown;
      for (auto* component : net->getComponents()) {
        if (auto* it = dynamic_cast<const SNLInstTerm*>(component)) {
          const SNLBitTerm* term = it->getBitTerm();
          switch (known(term)) {
            case Direction::Output: ++drivers; break;
            case Direction::Input:  ++readers; break;
            case Direction::InOut:  inout = true; break;
            default:                unknown.push_back(term); break;
          }
        } else if (auto* port = dynamic_cast<const SNLBitTerm*>(component)) {
          // The net's design's own port, seen from inside: an input drives
          // the net, an output reads it.
          switch (port->getDirection()) {
            case Direction::Input:  ++drivers; break;
            case Direction::Output: ++readers; break;
            default:                inout = true; break;
          }
        }
      }
      if (unknown.empty()) continue;
      if (drivers > 0) {
        for (auto* term : unknown) votes[term].first = true;
      } else if (!inout && readers > 0 && unknown.size() == 1) {
        votes[unknown.front()].second = true;
      }
    }
    bool learned = false;
    for (const auto& [term, vote] : votes) {
      if (decided_.count(term)) continue;  // a conflict, for good
      decided_[term] = vote.first && vote.second ? Inferred::Unknown
                     : vote.first                ? Inferred::Input
                                                 : Inferred::Output;
      learned = learned || !(vote.first && vote.second);
    }
    if (!learned) break;
  }
}

DirectionInference::Inferred DirectionInference::direction(const SNLBitTerm* term) const {
  auto it = decided_.find(term);
  return it == decided_.end() ? Inferred::Unknown : it->second;
}
