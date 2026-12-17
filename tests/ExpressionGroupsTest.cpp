#include "ExpressionGroups.h"


#include <gtest/gtest.h>

using nlohmann::json;

namespace {

// In module m (id 1): a statement `pending = |irq ...` lowered to three
// OR gates (a, b feeding the root r) whose ranges the root's contains, fed
// by x (an AND of another statement) and read by a flop q whose range (its
// always block) contains them all. Ids are naja's within m.
const InstanceRef kM{ 1, "m" };
InstancePath at(unsigned id, const std::string& name) { return { kM, InstanceRef{ id, name } }; }
const InstancePath kA = at(10, "a"), kB = at(11, "b"), kR = at(12, "r"), kX = at(13, "x"), kQ = at(14, "q");

InstTermOccurrence pin(const InstancePath& path, PrimitiveType type, const std::string& term, unsigned termId,
                       std::optional<int> bit, Direction dir, const std::string& net, unsigned netId,
                       std::optional<int> netBit = std::nullopt) {
  InstTermOccurrence o;
  o.path          = path;
  o.pathIds       = pathIds(path);
  o.pathModels    = { "M", "op" };
  o.primitiveType = type;
  o.has_sources   = true;
  o.term          = BitTerm{ term, termId, dir, bit };
  o.term.net      = net;
  o.term.netId    = netId;
  o.term.netBit   = netBit;
  return o;
}
InstTermOccurrence out(const InstancePath& p, PrimitiveType t, const std::string& net, unsigned netId) {
  return pin(p, t, "Y", 0, std::nullopt, Direction::Output, net, netId);
}
InstTermOccurrence in(const InstancePath& p, PrimitiveType t, int bit, const std::string& net, unsigned netId,
                      std::optional<int> netBit = std::nullopt) {
  return pin(p, t, "A", 1, bit, Direction::Input, net, netId, netBit);
}

Equipotential net(std::vector<InstTermOccurrence> occs) {
  Equipotential eq;
  eq.found       = true;
  eq.occurrences = std::move(occs);
  return eq;
}

SourceRange range(int line, int col, int endLine, int endCol, const std::string& file = "/src/f.sv") {
  return SourceRange{ file, line, col, endLine, endCol };
}

struct Fixture {
  std::vector<Equipotential> nets;
  SourceRanges ranges;

  Fixture() {
    const auto Or = PrimitiveType::Or;
    nets.push_back(net({ out(kX, PrimitiveType::And, "w", 5), in(kA, Or, 0, "w", 5) }));      // 0: into the group
    nets.push_back(net({ out(kA, Or, "t1", 6), in(kR, Or, 0, "t1", 6) }));                    // 1: inside
    nets.push_back(net({ out(kB, Or, "t2", 7), in(kR, Or, 1, "t2", 7) }));                    // 2: inside
    nets.push_back(net({ out(kR, Or, "pending", 8),                                           // 3: out of it
                         pin(kQ, PrimitiveType::Dff, "D", 0, std::nullopt, Direction::Input, "pending", 8) }));
    Equipotential irq;                                                                        // 4: a bus in
    irq.found = true;
    irq.terms = { BitTerm{ "irq", 3, Direction::Input, 0 } };
    irq.occurrences = { in(kB, Or, 0, "irq[0]", 9, 0) };
    nets.push_back(irq);
    irq.terms = { BitTerm{ "irq", 3, Direction::Input, 1 } };
    irq.occurrences = { in(kB, Or, 1, "irq[1]", 9, 1), in(kA, Or, 1, "irq[1]", 9, 1) };
    nets.push_back(irq);                                                                      // 5: read twice
    ranges[kA] = { range(5, 20, 5, 30) };
    ranges[kB] = { range(5, 20, 5, 30) };
    ranges[kR] = { range(5, 20, 5, 30), range(5, 10, 5, 30) };
    ranges[kX] = { range(4, 5, 4, 20) };
    ranges[kQ] = { range(2, 1, 9, 1) };
  }
  std::vector<const Equipotential*> view() const {
    std::vector<const Equipotential*> v;
    for (const auto& eq : nets) v.push_back(&eq);
    return v;
  }
  ExpressionPlan plan(const std::set<InstancePath>& expanded = {}) const {
    return planExpressionGroups(view(), ranges, expanded, [](const InstancePath&) { return kExpressionIdBase; });
  }
};

std::vector<InstancePath> members(const ExpressionPlan& plan) {
  return plan.groups.empty() ? std::vector<InstancePath>{} : plan.groups.front().members;
}

}  // namespace

TEST(ExpressionGroups, ContainedRangesOfConnectedOperatorsAreOneGroup) {
  Fixture f;
  const ExpressionPlan plan = f.plan();
  ASSERT_EQ(plan.groups.size(), 1u);
  const ExpressionGroup& g = plan.groups.front();
  EXPECT_EQ(g.members, (std::vector<InstancePath>{ kA, kB, kR }));
  // The root drives no other member and carries the statement's range.
  EXPECT_EQ(g.key, kR);
  EXPECT_EQ(g.span, range(5, 10, 5, 30));
  EXPECT_EQ(g.label, "f.sv:5");
  // A box in m, at a made-up path.
  ASSERT_EQ(g.path.size(), 2u);
  EXPECT_EQ(g.path.front(), kM);
  EXPECT_TRUE(isExpressionPath(g.path));
  EXPECT_EQ(g.pathModels, (std::vector<std::string>{ "M", "expression" }));
  EXPECT_EQ(plan.byPath.count(g.path), 1u);
}

TEST(ExpressionGroups, AnOperatorOfAnotherStatementStaysOut) {
  Fixture f;  // x (4:5-20) feeds a, but a's range doesn't contain it
  EXPECT_EQ(f.plan().groupOf.count(kX), 0u);
}

TEST(ExpressionGroups, AFlopIsNeverGrouped) {
  Fixture f;  // q's always block contains every range
  EXPECT_EQ(f.plan().groupOf.count(kQ), 0u);
  EXPECT_FALSE(isExpressionOperator(PrimitiveType::Dff));
  EXPECT_FALSE(isExpressionOperator(PrimitiveType::ScanDff));
  EXPECT_FALSE(isExpressionOperator(PrimitiveType::Unknown));
}

TEST(ExpressionGroups, ASharedLineAloneDoesNotGroup) {
  Fixture f;
  f.ranges[kA] = { range(5, 40, 5, 50) };  // same line as r, not inside it
  EXPECT_EQ(members(f.plan()), (std::vector<InstancePath>{ kB, kR }));
}

TEST(ExpressionGroups, ARangeWithNoEndIsUnknown) {
  Fixture f;
  f.ranges[kA] = { SourceRange{ "/src/f.sv", 5, 20, 0, 0 } };
  f.ranges[kB].clear();  // asked, none recorded
  EXPECT_TRUE(f.plan().groups.empty());
}

TEST(ExpressionGroups, AnotherFileDoesNotContain) {
  Fixture f;
  f.ranges[kA] = { range(5, 20, 5, 30, "/src/g.sv") };
  EXPECT_EQ(members(f.plan()), (std::vector<InstancePath>{ kB, kR }));
}

TEST(ExpressionGroups, OperatorsOfAnotherInstanceAreApart) {
  Fixture f;
  // b moved into another instance of the same module: same ranges, apart.
  const InstancePath other{ InstanceRef{ 2, "m2" }, InstanceRef{ 11, "b" } };
  for (auto& eq : f.nets)
    for (auto& o : eq.occurrences)
      if (o.path == kB) { o.path = other; o.pathIds = pathIds(other); }
  f.ranges[other] = f.ranges[kB];
  EXPECT_EQ(members(f.plan()), (std::vector<InstancePath>{ kA, kR }));
}

TEST(ExpressionGroups, NoRangesNoGroups) {
  Fixture f;
  f.ranges.clear();
  EXPECT_TRUE(f.plan().groups.empty());
}

TEST(ExpressionGroups, CandidatesAreOperatorsWithSources) {
  Fixture f;
  f.nets[0].occurrences[0].has_sources = false;  // x
  const auto c = expressionCandidates(f.view());
  EXPECT_EQ(c, (std::vector<InstancePath>{ kA, kR, kB }));  // first seen; not x, not the flop
}

TEST(ExpressionGroups, NetsInsideAGroupAreDropped) {
  Fixture f;
  const ExpressionPlan plan = f.plan();
  for (size_t i : { 1u, 2u }) {
    auto grouped = groupExpressionNet(f.nets[i], plan);
    ASSERT_TRUE(grouped);
    EXPECT_TRUE(grouped->occurrences.empty());
    EXPECT_TRUE(grouped->terms.empty());
  }
}

TEST(ExpressionGroups, CrossingNetsReachTheBoxPins) {
  Fixture f;
  const ExpressionPlan plan = f.plan();
  const InstancePath box = plan.groups.front().path;

  auto in0 = groupExpressionNet(f.nets[0], plan);
  ASSERT_TRUE(in0);
  ASSERT_EQ(in0->occurrences.size(), 2u);
  EXPECT_EQ(in0->occurrences[0].path, kX);  // outside: as it was
  const auto& w = in0->occurrences[1];
  EXPECT_EQ(w.path, box);
  EXPECT_EQ(w.term.name, "w");  // named after its net
  EXPECT_EQ(w.term.direction, Direction::Input);
  EXPECT_EQ(w.pathIds, pathIds(kA));  // pin actions act on a's pin
  EXPECT_EQ(w.term.child_id, 1u);
  EXPECT_EQ(w.primitiveType, PrimitiveType::Unknown);
  EXPECT_EQ(w.pathModels.back(), "expression");

  auto outNet = groupExpressionNet(f.nets[3], plan);
  ASSERT_TRUE(outNet);
  ASSERT_EQ(outNet->occurrences.size(), 2u);
  EXPECT_EQ(outNet->occurrences[0].path, box);
  EXPECT_EQ(outNet->occurrences[0].term.name, "pending");
  EXPECT_EQ(outNet->occurrences[0].term.direction, Direction::Output);
  EXPECT_EQ(outNet->occurrences[1].path, kQ);

  // A bus net's bit is the bus's bit on the box, so the bits merge.
  auto bit0 = groupExpressionNet(f.nets[4], plan);
  ASSERT_TRUE(bit0);
  EXPECT_EQ(bit0->occurrences[0].term.getString(), "irq[0]");
  EXPECT_EQ(bit0->terms.size(), 1u);  // the top port stays
}

TEST(ExpressionGroups, AnOutsideNetReadTwiceIsOnePin) {
  Fixture f;
  const ExpressionPlan plan = f.plan();
  Equipotential eq = f.nets[5];
  NetGraph graph;
  graph.nodes.push_back(NetGraphNode{ { kM }, "irq[1]", { 0, 1 }, {}, 9u, 1, {}, 0 });
  eq.graph = graph;
  eq.traceIds = { 4 };
  eq.traceInstances[4] = { kA, kB };
  auto grouped = groupExpressionNet(eq, plan);
  ASSERT_TRUE(grouped);
  ASSERT_EQ(grouped->occurrences.size(), 1u);
  EXPECT_EQ(grouped->occurrences[0].term.getString(), "irq[1]");
  // The graph names the one pin left; the trace reached the box.
  ASSERT_TRUE(grouped->graph);
  EXPECT_EQ(grouped->graph->nodes[0].occurrences, (std::vector<size_t>{ 0 }));
  EXPECT_EQ(grouped->traceInstances[4], (std::set<InstancePath>{ plan.groups.front().path }));
}

TEST(ExpressionGroups, TheBoxHasItsWholeInterface) {
  Fixture f;
  const ExpressionPlan plan = f.plan();
  std::vector<Equipotential> grouped;
  for (const auto& eq : f.nets)
    if (auto g = groupExpressionNet(eq, plan)) grouped.push_back(std::move(*g));
  countExpressionPins(grouped, plan);
  // w, irq[0], irq[1] in; pending out.
  for (const auto& eq : grouped)
    for (const auto& o : eq.occurrences)
      if (o.path == plan.groups.front().path) EXPECT_EQ(o.bit_term_count, 4u);
}

TEST(ExpressionGroups, AnExpandedGroupIsDrawnAsItsOperators) {
  Fixture f;
  const ExpressionPlan plan = f.plan({ kR });
  ASSERT_EQ(plan.groups.size(), 1u);
  EXPECT_TRUE(plan.groups.front().expanded);
  EXPECT_TRUE(plan.byPath.empty());
  EXPECT_EQ(plan.collapsedGroupOf(kA), nullptr);
  for (const auto& eq : f.nets) EXPECT_FALSE(groupExpressionNet(eq, plan));
}

TEST(ExpressionGroups, ReadsSourceRangesReplies) {
  SourceRanges ranges;
  readSourceRanges(json::parse(R"({"response": "source_ranges_response", "instances": [
      {"id_path": [1, 10], "found": true, "origins": [
        {"file": "/src/f.sv", "line": 5, "column": 20, "end_line": 5, "end_column": 30}]},
      {"id_path": [1, 99], "found": false}]})"),
                   ranges);
  ASSERT_EQ(ranges.size(), 2u);
  EXPECT_EQ(ranges[kA], (std::vector<SourceRange>{ range(5, 20, 5, 30) }));
  // Not found: recorded with none, so it isn't asked about again.
  EXPECT_TRUE(ranges[(InstancePath{ kM, InstanceRef{ 99, "" } })].empty());
}

TEST(ExpressionGroups, RangeContainment) {
  EXPECT_TRUE(range(5, 10, 5, 30).contains(range(5, 10, 5, 30)));
  EXPECT_TRUE(range(3, 1, 7, 2).contains(range(5, 10, 5, 30)));
  EXPECT_FALSE(range(5, 10, 5, 30).contains(range(5, 9, 5, 30)));
  EXPECT_FALSE(range(5, 10, 5, 30).contains(range(5, 10, 6, 1)));
}
