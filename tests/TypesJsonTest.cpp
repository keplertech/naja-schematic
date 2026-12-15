#include "Types.h"

#include <gtest/gtest.h>

// Unnamed terms (naja's operator gates) are shown by id, never by "".
TEST(TermNames, AnUnnamedTermIsShownByItsId) {
  EXPECT_EQ(displayTermName("A", 3), "A");
  EXPECT_EQ(displayTermName("", 3), "<pin #3>");
  EXPECT_EQ(displayNetName("", 5), "<net #5>");
  EXPECT_EQ((BitTerm{"", 0, Direction::Output, std::nullopt}).getString(), "<pin #0>");
  EXPECT_EQ((BitTerm{"", 1, Direction::Input, 2}).getString(), "<pin #1>[2]");
  EXPECT_EQ((BitTerm{"D", 1, Direction::Input, 2}).getString(), "D[2]");
  // An expanded term's label already carries its bit.
  EXPECT_EQ(displayPinLabel("[2]", 1), "<pin #1>[2]");
  EXPECT_EQ(displayPinLabel("", 0), "<pin #0>");
  EXPECT_EQ(displayPinLabel("D[2]", 1), "D[2]");
}

TEST(DesignRefJson, ParsesAllFields) {
  json j = {{"db_id", 1}, {"library_id", 2}, {"design_id", 3}};
  DesignRef d = j.get<DesignRef>();
  EXPECT_EQ(d.db_id, 1);
  EXPECT_EQ(d.library_id, 2);
  EXPECT_EQ(d.design_id, 3);
}

TEST(DesignRefJson, ThrowsOnMissingField) {
  json j = {{"db_id", 1}, {"library_id", 2}};
  EXPECT_THROW(j.get<DesignRef>(), json::exception);
}

TEST(InstanceResponseJson, ParsesWithoutSources) {
  json j = {
    {"name", "u1"},
    {"model_name", "AND2"},
    {"child_id", 7},
    {"design_ref", {{"db_id", 1}, {"library_id", 2}, {"design_id", 3}}},
    {"has_primitives", true},
    {"has_instances", false},
    {"has_terms", true},
    {"has_nets", true},
  };
  InstanceResponseJson r = j.get<InstanceResponseJson>();
  EXPECT_EQ(r.name, "u1");
  EXPECT_EQ(r.model_name, "AND2");
  EXPECT_EQ(r.child_id, 7u);
  EXPECT_TRUE(r.has_primitives);
  EXPECT_FALSE(r.has_instances);
  EXPECT_TRUE(r.has_terms);
  EXPECT_TRUE(r.has_nets);
  EXPECT_FALSE(r.has_sources);
}

TEST(InstanceResponseJson, ParsesHasSources) {
  json j = {
    {"design_ref", {{"db_id", 1}, {"library_id", 2}, {"design_id", 3}}},
    {"has_primitives", false},
    {"has_instances", false},
    {"has_terms", false},
    {"has_nets", false},
    {"has_sources", true},
  };
  EXPECT_TRUE(j.get<InstanceResponseJson>().has_sources);
}

TEST(SourceRefJson, ParsesAReference) {
  SourceRef r = parseSourceRef(json::parse(R"({"role": "origin", "index": 1,
    "file": "rtl/alu.v", "line": 2, "column": 14, "end_line": 2, "end_column": 24,
    "provider": "yosys", "language": "", "representation": ""})"));
  EXPECT_EQ(r.role, "origin");
  EXPECT_EQ(r.index, 1u);
  EXPECT_EQ(r.file, "rtl/alu.v");
  EXPECT_EQ(r.line, 2u);
  EXPECT_EQ(r.column, 14u);
  EXPECT_EQ(r.endLine, 2u);
  EXPECT_EQ(r.endColumn, 24u);
  EXPECT_EQ(r.provider, "yosys");
  EXPECT_EQ(r.language, "");
  EXPECT_EQ(sourceRefLocation(r), "rtl/alu.v:2:14");
}

TEST(SourceRefJson, MissingCoordinatesStayUnknown) {
  // Unknown is 0 and an end is never made up from the start.
  SourceRef r = parseSourceRef(json{{"role", "declaration"}, {"file", "top.sv"}, {"line", 42}});
  EXPECT_FALSE(r.index.has_value());
  EXPECT_EQ(r.line, 42u);
  EXPECT_EQ(r.endLine, 0u);
  EXPECT_EQ(r.column, 0u);
  EXPECT_EQ(r.endColumn, 0u);
  EXPECT_EQ(sourceRefLocation(r), "top.sv:42");
  EXPECT_EQ(sourceRefLocation(parseSourceRef(json::object())), "<unknown file>");
}

TEST(TermsResponseJson, ParsesHasSources) {
  TermsResponseJson t = json::parse(R"({"gui_id": 1, "children": [
    {"name": "a", "child_id": 0, "direction": 0, "msb": 1, "lsb": 0, "has_sources": true},
    {"name": "y", "child_id": 1, "direction": 1}]})").get<TermsResponseJson>();
  EXPECT_TRUE(t.children[0].has_sources);
  EXPECT_FALSE(t.children[1].has_sources);
}

TEST(NetsResponseJson, ParsesHasSources) {
  NetsResponseJson n = json::parse(R"({"gui_id": 1, "children": [
    {"name": "s", "msb": 1, "lsb": 0, "has_sources": true}, {"name": "n1"}]})").get<NetsResponseJson>();
  EXPECT_TRUE(n.children[0].has_sources);
  EXPECT_FALSE(n.children[1].has_sources);
}

TEST(InstanceResponseJson, MissingNameDefaultsEmpty) {
  json j = {
    {"design_ref", {{"db_id", 1}, {"library_id", 2}, {"design_id", 3}}},
    {"has_primitives", false},
    {"has_instances", false},
    {"has_terms", false},
    {"has_nets", false},
  };
  InstanceResponseJson r = j.get<InstanceResponseJson>();
  EXPECT_EQ(r.name, "");
  EXPECT_EQ(r.child_id, 0u);
}

// A tree level sends each model's fields once, in "models"; a child names
// its entry by index and carries only its own name, id and has_sources.
TEST(InstancesResponseJson, ChildrenTakeTheirModelsFieldsFromTheTable) {
  json j = json::parse(R"({"gui_id": 5,
    "models": [
      {"model_name": "AND2", "primitive_type": "and",
       "design_ref": {"db_id": 1, "library_id": 2, "design_id": 3},
       "has_terms": true, "has_primitives": false, "has_instances": false, "has_nets": false},
      {"model_name": "sub", "primitive_type": "unknown",
       "design_ref": {"db_id": 1, "library_id": 1, "design_id": 9},
       "has_terms": true, "has_primitives": true, "has_instances": true, "has_nets": true,
       "blackbox": "user"}],
    "children": [
      {"name": "g0", "child_id": 0, "model": 0, "has_sources": true},
      {"name": "u_sub", "child_id": 4, "model": 1},
      {"name": "", "child_id": 7, "model": 0}]})");
  InstancesResponseJson r = j.get<InstancesResponseJson>();
  EXPECT_EQ(r.gui_id, 5);
  ASSERT_EQ(r.children.size(), 3u);

  const auto& g0 = r.children[0];
  EXPECT_EQ(g0.name, "g0");
  EXPECT_EQ(g0.child_id, 0u);
  EXPECT_EQ(g0.model_name, "AND2");
  EXPECT_EQ(g0.primitive_type, PrimitiveType::And);
  EXPECT_EQ(g0.design_ref.design_id, 3);
  EXPECT_TRUE(g0.has_terms);
  EXPECT_FALSE(g0.has_instances);
  EXPECT_TRUE(g0.has_sources);
  EXPECT_EQ(g0.blackbox, BlackBoxKind::None);

  const auto& sub = r.children[1];
  EXPECT_EQ(sub.name, "u_sub");
  EXPECT_EQ(sub.child_id, 4u);
  EXPECT_EQ(sub.model_name, "sub");
  EXPECT_EQ(sub.design_ref.design_id, 9);
  EXPECT_TRUE(sub.has_instances);
  EXPECT_TRUE(sub.has_nets);
  EXPECT_FALSE(sub.has_sources);
  EXPECT_EQ(sub.blackbox, BlackBoxKind::User);

  // The same model again: its fields, not the previous child's own ones.
  const auto& anon = r.children[2];
  EXPECT_EQ(anon.name, "");
  EXPECT_EQ(anon.child_id, 7u);
  EXPECT_EQ(anon.model_name, "AND2");
  EXPECT_FALSE(anon.has_sources);
}

// A child naming no entry of the table (or none at all) is dropped, not
// shown with made-up fields.
TEST(InstancesResponseJson, AChildWithNoModelIsDropped) {
  json j = json::parse(R"({"gui_id": 2,
    "models": [{"model_name": "INV", "design_ref": {"db_id": 1, "library_id": 1, "design_id": 1},
                "has_terms": true, "has_primitives": false, "has_instances": false, "has_nets": false}],
    "children": [{"name": "a", "child_id": 0, "model": 1},
                 {"name": "b", "child_id": 1},
                 {"name": "c", "child_id": 2, "model": 0}]})");
  InstancesResponseJson r = j.get<InstancesResponseJson>();
  ASSERT_EQ(r.children.size(), 1u);
  EXPECT_EQ(r.children[0].name, "c");
  EXPECT_EQ(r.children[0].model_name, "INV");
}

TEST(InstancesResponseJson, MissingChildrenIsEmpty) {
  json j = {{"gui_id", 5}};
  InstancesResponseJson r = j.get<InstancesResponseJson>();
  EXPECT_TRUE(r.children.empty());
}

TEST(TermsResponseJson, ParsesScalarAndBusTerms) {
  json j = {
    {"gui_id", 1},
    {"children", json::array({
      {{"name", "q"}, {"child_id", 1}, {"direction", 1}},
      {{"name", "d"}, {"child_id", 2}, {"direction", 0}, {"msb", 7}, {"lsb", 0}},
    })},
  };
  TermsResponseJson r = j.get<TermsResponseJson>();
  ASSERT_EQ(r.children.size(), 2u);

  const auto& scalar = r.children[0];
  EXPECT_EQ(scalar.name, "q");
  EXPECT_EQ(scalar.direction, Direction::Output);
  EXPECT_FALSE(scalar.msb.has_value());
  EXPECT_FALSE(scalar.lsb.has_value());

  const auto& bus = r.children[1];
  EXPECT_EQ(bus.direction, Direction::Input);
  ASSERT_TRUE(bus.msb.has_value());
  ASSERT_TRUE(bus.lsb.has_value());
  EXPECT_EQ(*bus.msb, 7);
  EXPECT_EQ(*bus.lsb, 0);
}

TEST(NetsResponseJson, ParsesScalarAndBusNets) {
  json j = {
    {"gui_id", 1},
    {"children", json::array({
      {{"name", "n1"}},
      {{"name", "NBUS"}, {"msb", 7}, {"lsb", 0}},
    })},
  };
  NetsResponseJson r = j.get<NetsResponseJson>();
  ASSERT_EQ(r.children.size(), 2u);

  const auto& scalar = r.children[0];
  EXPECT_EQ(scalar.name, "n1");
  EXPECT_FALSE(scalar.msb.has_value());
  EXPECT_FALSE(scalar.lsb.has_value());

  const auto& bus = r.children[1];
  EXPECT_EQ(bus.name, "NBUS");
  ASSERT_TRUE(bus.msb.has_value());
  ASSERT_TRUE(bus.lsb.has_value());
  EXPECT_EQ(*bus.msb, 7);
  EXPECT_EQ(*bus.lsb, 0);
}

TEST(EquipotentialJson, ParsesTermsAndOccurrences) {
  json j = {
    {"terms", json::array({
      {{"name", "q"}, {"child_id", 5}, {"direction", 1}, {"bit", 3}},
    })},
    {"occurrences", json::array({
      {
        {"path", json::array({json::array({"u1", 4}), json::array({"u2", 9})})},
        {"name", "d"},
        {"child_id", 2},
        {"direction", 0},
        {"has_instances", true},
        {"design_ref", {{"db_id", 1}, {"library_id", 1}, {"design_id", 1}}},
      },
    })},
  };
  Equipotential e = j.get<Equipotential>();

  ASSERT_EQ(e.terms.size(), 1u);
  EXPECT_EQ(e.terms[0].name, "q");
  EXPECT_EQ(e.terms[0].child_id, 5u);  // the port's id, which a click on its flag sends
  ASSERT_TRUE(e.terms[0].bit.has_value());
  EXPECT_EQ(*e.terms[0].bit, 3);

  ASSERT_EQ(e.occurrences.size(), 1u);
  const auto& occ = e.occurrences[0];
  EXPECT_EQ(occ.path, (InstancePath{{4, "u1"}, {9, "u2"}}));
  EXPECT_EQ(pathNames(occ.path), (std::vector<std::string>{"u1", "u2"}));
  EXPECT_EQ(occ.pathIds, (std::vector<unsigned>{4u, 9u}));
  EXPECT_EQ(occ.term.name, "d");
  EXPECT_TRUE(occ.has_instances);
  // Two-element path entries (no model name) still line up with path.
  EXPECT_EQ(occ.pathModels, (std::vector<std::string>{"", ""}));
}

TEST(EquipotentialJson, ParsesEachPinsNet) {
  json j = {
    {"terms", json::array({
      {{"name", "en"}, {"child_id", 1}, {"direction", 0}, {"net", "en"}, {"net_id", 4}},
    })},
    {"occurrences", json::array({
      {{"path", json::array({json::array({"u1", 0, "FDRE"})})}, {"name", "Q"}, {"child_id", 2},
       {"direction", 1}, {"net", "q[3]"}, {"net_id", 7}},
      // An unconnected pin, or an older host: no net.
      {{"path", json::array({json::array({"u2", 1, "FDRE"})})}, {"name", "D"}, {"child_id", 0},
       {"direction", 0}},
    })},
  };
  Equipotential e = j.get<Equipotential>();
  ASSERT_TRUE(e.terms[0].net);
  EXPECT_EQ(*e.terms[0].net, "en");
  EXPECT_EQ(e.terms[0].netId, 4u);
  ASSERT_TRUE(e.occurrences[0].term.net);
  EXPECT_EQ(*e.occurrences[0].term.net, "q[3]");
  EXPECT_EQ(e.occurrences[0].term.netId, 7u);
  EXPECT_FALSE(e.occurrences[1].term.net);
}

TEST(EquipotentialJson, ParsesPathModelNames) {
  json j = {
    {"terms", json::array()},
    {"occurrences", json::array({
      {
        {"path", json::array({json::array({"core", 1, "m_jtag_tap"}),
                              json::array({"u2", 9, "AND2"})})},
        {"name", "A"},
        {"child_id", 0},
        {"direction", 0},
      },
    })},
  };
  Equipotential e = j.get<Equipotential>();
  ASSERT_EQ(e.occurrences.size(), 1u);
  EXPECT_EQ(pathNames(e.occurrences[0].path), (std::vector<std::string>{"core", "u2"}));
  EXPECT_EQ(e.occurrences[0].pathModels, (std::vector<std::string>{"m_jtag_tap", "AND2"}));
}

// Documents current behavior: occurrences parsing is nested inside the
// "terms is an array" check in Types.cpp, so a response with occurrences
// but no terms key parses to an empty Equipotential rather than throwing
// or populating occurrences.
TEST(EquipotentialJson, OccurrencesIgnoredWhenTermsKeyMissing) {
  json j = {
    {"occurrences", json::array({
      {{"name", "d"}, {"child_id", 2}},
    })},
  };
  Equipotential e = j.get<Equipotential>();
  EXPECT_TRUE(e.terms.empty());
  EXPECT_TRUE(e.occurrences.empty());
}

TEST(DiagnosisItemJson, ParsesInstanceKindWithDefaults) {
  json j = {
    {"path", json::array({"u1", "u2"})},
    {"severity", "error"},
    {"message", "stuck-at-0"},
    {"source", "kepler-formal"},
  };
  DiagnosisItem d = j.get<DiagnosisItem>();
  EXPECT_EQ(d.kind, DiagnosisKind::Instance);
  EXPECT_EQ(d.path, (std::vector<std::string>{"u1", "u2"}));
  EXPECT_FALSE(d.idPath.has_value());  // a name-only item, as before id_path
  EXPECT_EQ(d.terminal, "");
  EXPECT_EQ(d.severity, DiagnosisSeverity::Error);
  EXPECT_EQ(d.message, "stuck-at-0");
  EXPECT_EQ(d.source, "kepler-formal");
}

TEST(DiagnosisItemJson, ParsesNetKindAndUnknownSeverityDefaultsInfo) {
  json j = {
    {"kind", "net"},
    {"terminal", "Q"},
    {"severity", "not-a-real-severity"},
  };
  DiagnosisItem d = j.get<DiagnosisItem>();
  EXPECT_EQ(d.kind, DiagnosisKind::Net);
  EXPECT_EQ(d.terminal, "Q");
  EXPECT_EQ(d.severity, DiagnosisSeverity::Info);
  EXPECT_TRUE(d.path.empty());
}

TEST(DiagnosisItemJson, ParsesIdPath) {
  DiagnosisItem d = json::parse(R"({"path": ["", ""], "id_path": [1, 0]})").get<DiagnosisItem>();
  ASSERT_TRUE(d.idPath.has_value());
  EXPECT_EQ(*d.idPath, (std::vector<unsigned>{1, 0}));
  EXPECT_EQ(d.path, (std::vector<std::string>{"", ""}));

  // id_path alone is enough.
  d = json::parse(R"({"id_path": [3]})").get<DiagnosisItem>();
  EXPECT_EQ(*d.idPath, (std::vector<unsigned>{3}));
  EXPECT_TRUE(d.path.empty());

  // [] is the top design, not "no id_path".
  d = json::parse(R"({"id_path": []})").get<DiagnosisItem>();
  ASSERT_TRUE(d.idPath.has_value());
  EXPECT_TRUE(d.idPath->empty());
}

TEST(DiagnosisItemJson, ParsesTermIdAndBit) {
  DiagnosisItem d = json::parse(R"({"kind": "net", "id_path": [0], "term_id": 2, "bit": 1})")
                        .get<DiagnosisItem>();
  EXPECT_EQ(d.termId, std::optional<unsigned>(2));
  EXPECT_EQ(d.bit, std::optional<int>(1));
  EXPECT_EQ(d.terminal, "");
  d = json::parse(R"({"kind": "net", "terminal": "Q", "term_id": -1})").get<DiagnosisItem>();
  EXPECT_FALSE(d.termId.has_value());
  EXPECT_FALSE(d.bit.has_value());
}

TEST(DiagnosisItemJson, MalformedIdPathIsIgnored) {
  for (const char* bad : {R"({"path": ["u1"], "id_path": [-1]})",
                          R"({"path": ["u1"], "id_path": ["1"]})",
                          R"({"path": ["u1"], "id_path": [true]})",
                          R"({"path": ["u1"], "id_path": [1.5]})",
                          R"({"path": ["u1"], "id_path": 1})"}) {
    DiagnosisItem d = json::parse(bad).get<DiagnosisItem>();
    EXPECT_FALSE(d.idPath.has_value()) << bad;
    EXPECT_EQ(d.path, (std::vector<std::string>{"u1"})) << bad;
  }
}

// The net's structure across the hierarchy ("graph"): nodes with the
// indices of their pins in the body, port edges with their pin.
TEST(EquipotentialJson, ParsesTheNetGraph) {
  json j = json::parse(R"({
    "terms": [ {"name": "a", "child_id": 0, "direction": 0} ],
    "occurrences": [ {"path": [["u_mid", 1, "mid"], ["g", 0, "RCV"]], "name": "A", "child_id": 0, "direction": 0} ],
    "graph": {
      "nodes": [ {"path": [], "net": "a", "occurrences": [], "terms": [0]},
                 {"path": [["u_mid", 1, "mid"]], "net": "i", "bit": 3, "occurrences": [0], "terms": []} ],
      "edges": [ {"kind": "port", "from": 0, "to": 1,
                  "pin": {"path": [["u_mid", 1, "mid"]], "name": "d", "child_id": 2, "direction": 0, "bit": 3}},
                 {"kind": "assign", "from": 1, "to": 1} ] } })");
  Equipotential e = j.get<Equipotential>();
  ASSERT_TRUE(e.graph.has_value());
  ASSERT_EQ(e.graph->nodes.size(), 2u);
  EXPECT_TRUE(e.graph->nodes[0].path.empty());
  EXPECT_EQ(e.graph->nodes[0].terms, std::vector<size_t>{0});
  EXPECT_EQ(e.graph->nodes[1].path, (InstancePath{{1, "u_mid"}}));
  EXPECT_EQ(e.graph->nodes[1].net, "i");
  EXPECT_EQ(e.graph->nodes[1].occurrences, std::vector<size_t>{0});
  ASSERT_EQ(e.graph->edges.size(), 2u);
  const auto& port = e.graph->edges[0];
  EXPECT_TRUE(port.port);
  EXPECT_EQ(port.from, 0u);
  EXPECT_EQ(port.to, 1u);
  EXPECT_EQ(port.path, (InstancePath{{1, "u_mid"}}));
  EXPECT_EQ(port.pathModels, std::vector<std::string>{"mid"});
  EXPECT_EQ(port.pin.child_id, 2u);
  EXPECT_EQ(port.pin.getString(), "d[3]");
  EXPECT_FALSE(e.graph->edges[1].port);
}

// A graph that doesn't fit its body (an index past its lists) is dropped:
// the net is drawn whole.
TEST(EquipotentialJson, DropsAGraphThatDoesNotFitItsBody) {
  json j = json::parse(R"({ "terms": [], "occurrences": [],
    "graph": {"nodes": [{"path": [], "occurrences": [0], "terms": []}], "edges": []} })");
  EXPECT_FALSE(j.get<Equipotential>().graph.has_value());
  json k = json::parse(R"({ "terms": [], "occurrences": [],
    "graph": {"nodes": [{"path": []}], "edges": [{"kind": "assign", "from": 0, "to": 1}]} })");
  EXPECT_FALSE(k.get<Equipotential>().graph.has_value());
  json none = json::parse(R"({ "terms": [], "occurrences": [] })");
  EXPECT_FALSE(none.get<Equipotential>().graph.has_value());
}

TEST(EquipotentialJson, AnonymousInstancesKeepTheirIds) {
  json j = json::parse(R"({"terms": [], "occurrences": [
      {"path": [["", 0, "mid"], ["", 1, "LEAF"]], "name": "A", "child_id": 0, "direction": 0},
      {"path": [["", 1, "mid"], ["", 1, "LEAF"]], "name": "A", "child_id": 0, "direction": 0}]})");
  Equipotential e = j.get<Equipotential>();
  ASSERT_EQ(e.occurrences.size(), 2u);
  EXPECT_EQ(e.occurrences[0].path, (InstancePath{{0, ""}, {1, ""}}));
  EXPECT_EQ(e.occurrences[1].path, (InstancePath{{1, ""}, {1, ""}}));
  EXPECT_NE(e.occurrences[0].path, e.occurrences[1].path);
}

// ---------------------------------------------------------------------------
// Instance paths
// ---------------------------------------------------------------------------

TEST(InstancePathJson, WritesNamesAndIdsAsParallelLists) {
  const InstancePath path{{2, "a/b"}, {0, ""}, {5, "u1"}};
  json j;
  writePath(j, path);
  EXPECT_EQ(j["path"], json::array({"a/b", "", "u1"}));
  EXPECT_EQ(j["id_path"], json::array({2, 0, 5}));
  EXPECT_EQ(readPath(j), path);

  json tagged;
  writePath(tagged, path, "instance_path", "instance_id_path");
  EXPECT_EQ(tagged["instance_id_path"], json::array({2, 0, 5}));
  auto back = readPath(tagged, "instance_path", "instance_id_path");
  ASSERT_TRUE(back.has_value());
  EXPECT_EQ(pathNames(*back), (std::vector<std::string>{"a/b", "", "u1"}));
}

TEST(InstancePathJson, ReadingNeedsWellFormedIds) {
  EXPECT_FALSE(readPath(json::parse(R"({"path": ["u1"]})")).has_value());
  EXPECT_FALSE(readPath(json::parse(R"({"path": ["u1"], "id_path": [1, 2]})")).has_value());
  EXPECT_FALSE(readPath(json::parse(R"({"id_path": [-1]})")).has_value());
  EXPECT_FALSE(readPath(json::parse(R"({"id_path": ["1"]})")).has_value());
  // Names are optional: only for display.
  auto idsOnly = readPath(json::parse(R"({"id_path": [7]})"));
  ASSERT_TRUE(idsOnly.has_value());
  EXPECT_EQ(pathIds(*idsOnly), (std::vector<unsigned>{7}));
  auto top = readPath(json::parse(R"({"path": [], "id_path": []})"));
  ASSERT_TRUE(top.has_value());
  EXPECT_TRUE(top->empty());
}

TEST(InstancePath, IdIsTheIdentityAndNameTheLabel) {
  EXPECT_EQ((InstanceRef{3, "u1"}), (InstanceRef{3, "renamed"}));
  EXPECT_NE((InstanceRef{3, ""}), (InstanceRef{4, ""}));
  EXPECT_LT((InstanceRef{3, "z"}), (InstanceRef{4, "a"}));
  EXPECT_EQ(displayPath(InstancePath{{2, "a/b"}, {0, ""}}), "a/b/<#0>");
  EXPECT_EQ(displayName(InstanceRef{9, ""}), "<#9>");
}

TEST(GeometryHelpers, HierToggleGlyphRectStraddlesTheTopRightCorner) {
  InstanceShape inst;
  inst.x = 100.0f;
  inst.y = 50.0f;
  inst.w = 80.0f;
  inst.h = 40.0f;

  float x0, y0, x1, y1;
  hierToggleGlyphRect(inst, x0, y0, x1, y1);

  EXPECT_FLOAT_EQ(x1 - x0, 16.0f);
  EXPECT_FLOAT_EQ(y1 - y0, 16.0f);
  // Straddling the top border near the right corner, inside the box's width.
  EXPECT_LT(y0, inst.y);
  EXPECT_GT(y1, inst.y);
  EXPECT_GT(x0, inst.x + inst.w * 0.5f);
  EXPECT_LE(x1, inst.x + inst.w);
}

TEST(GeometryHelpers, CanShowHierToggleRequiresChildrenAndMinSize) {
  InstanceShape inst;
  inst.hasChildren = true;
  inst.w = 40.0f;
  inst.h = 30.0f;
  EXPECT_TRUE(canShowHierToggle(inst));

  inst.hasChildren = false;
  EXPECT_FALSE(canShowHierToggle(inst));

  inst.hasChildren = true;
  inst.w = 39.0f;
  EXPECT_FALSE(canShowHierToggle(inst));
}

// An unknown cell's pins: the direction sent is the inferred one (or Inout),
// "direction_status" says which; "blackbox" names the kind of black box.
TEST(UnknownCells, OccurrencesCarryDirectionStatusAndBlackBoxKind) {
  json j = json::parse(R"({"terms": [{"name": "a", "child_id": 0, "direction": 0}],
    "occurrences": [
      {"path": [["u0", 0, "UBUF"]], "name": "X", "child_id": 1, "direction": 1,
       "direction_status": "inferred", "blackbox": "unknown"},
      {"path": [["m0", 7, "UMYST"]], "name": "P", "child_id": 0, "direction": 2,
       "direction_status": "unknown", "blackbox": "unknown"},
      {"path": [["bb", 5, "UBB"]], "name": "a", "child_id": 0, "direction": 0,
       "blackbox": "user"}]})");
  Equipotential e = j.get<Equipotential>();
  EXPECT_EQ(e.terms[0].directionStatus, DirectionStatus::Declared);
  ASSERT_EQ(e.occurrences.size(), 3u);
  EXPECT_EQ(e.occurrences[0].term.direction, Direction::Output);
  EXPECT_EQ(e.occurrences[0].term.directionStatus, DirectionStatus::Inferred);
  EXPECT_EQ(e.occurrences[0].blackbox, BlackBoxKind::Unknown);
  EXPECT_EQ(e.occurrences[1].term.direction, Direction::Inout);
  EXPECT_EQ(e.occurrences[1].term.directionStatus, DirectionStatus::Unknown);
  EXPECT_EQ(e.occurrences[2].term.directionStatus, DirectionStatus::Declared);
  EXPECT_EQ(e.occurrences[2].blackbox, BlackBoxKind::User);
}

TEST(UnknownCells, InstanceEntriesCarryTheBlackBoxKind) {
  json j = {
    {"design_ref", {{"db_id", 1}, {"library_id", 2}, {"design_id", 3}}},
    {"has_primitives", false}, {"has_instances", false},
    {"has_terms", true}, {"has_nets", false}, {"blackbox", "unknown"},
  };
  EXPECT_EQ(j.get<InstanceResponseJson>().blackbox, BlackBoxKind::Unknown);
  j.erase("blackbox");
  EXPECT_EQ(j.get<InstanceResponseJson>().blackbox, BlackBoxKind::None);
}

// Constant drivers ("constant", "constant_sources", a graph node's
// "constant"): parsed when sent, nothing when not (an older host), and a
// malformed source skipped without losing the rest of the net.
TEST(EquipotentialJson, ReadsConstantSources) {
  const auto eq = nlohmann::json::parse(R"({"found": true, "terms": [],
    "occurrences": [{"path": [["rb1", 15, "RCV"]], "child_id": 0, "name": "A", "direction": 0}],
    "graph": {"nodes": [{"path": [["ts", 12, "tie_hi"]], "net": "", "net_id": 1, "occurrences": [], "terms": [],
                         "constant": "1"}], "edges": []},
    "constant": "1",
    "constant_sources": [
      {"value": "1", "path": [["ts", 12, "tie_hi"]], "net": "", "net_id": 1},
      {"value": "X", "path": [], "net": "m[1]", "net_id": 15, "net_bit": 1},
      {"value": "2", "path": []},
      {"value": "0", "path": "top"},
      "z"]})").get<Equipotential>();
  EXPECT_EQ(eq.constant, '1');
  ASSERT_EQ(eq.constantSources.size(), 2u);
  const ConstantSource& a = eq.constantSources[0];
  EXPECT_EQ(a.value, '1');
  EXPECT_EQ(a.path, (InstancePath{{12, "ts"}}));
  EXPECT_EQ(a.pathModels, std::vector<std::string>{"tie_hi"});
  EXPECT_EQ(a.net, "");
  EXPECT_EQ(a.netId, 1u);
  EXPECT_FALSE(a.netBit);
  const ConstantSource& b = eq.constantSources[1];
  EXPECT_EQ(b.value, 'x');  // either case on the wire
  EXPECT_TRUE(b.path.empty());
  EXPECT_EQ(b.net, "m[1]");
  EXPECT_EQ(b.netBit, 1);
  ASSERT_TRUE(eq.graph);
  EXPECT_EQ(eq.graph->nodes[0].constant, '1');
  EXPECT_EQ(eq.graph->nodes[0].pathModels, std::vector<std::string>{"tie_hi"});
  ASSERT_EQ(eq.occurrences.size(), 1u);
}

TEST(EquipotentialJson, AnOlderNetHasNoConstant) {
  const auto eq = nlohmann::json::parse(R"({"found": true, "terms": [],
    "occurrences": [{"path": [["u", 1]], "child_id": 0, "name": "A", "direction": 0}]})").get<Equipotential>();
  EXPECT_EQ(eq.constant, 0);
  EXPECT_TRUE(eq.constantSources.empty());
  EXPECT_EQ(constantValueFromString("1"), '1');
  EXPECT_EQ(constantValueFromString("z"), 'z');
  EXPECT_EQ(constantValueFromString("unavailable"), 0);
  EXPECT_EQ(constantValueFromString(""), 0);
}
