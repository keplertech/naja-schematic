// LocalSNLProvider against the wire-protocol cases shared with protocol.py
// (tests/data/*_protocol_cases.json, also run by python/tests: e.g.
// test_anonymous_instances.py, test_source_references.py,
// test_gate_polarity.py): both backends must give the same answers,
// notably for anonymous instances addressed by id_path and for source
// references.
#include "LocalSNLProvider.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>
#include <gtest/gtest.h>

#include "NLUniverse.h"
#include "NLDB.h"
#include "NLLibrary.h"
#include "SNLBusNet.h"
#include "SNLBusNetBit.h"
#include "SNLBusTerm.h"
#include "SNLBusTermBit.h"
#include "SNLDesign.h"
#include "SNLDesignModeling.h"
#include "SNLInstance.h"
#include "SNLInstTerm.h"
#include "SNLRTLInfos.h"
#include "SNLScalarNet.h"
#include "SNLScalarTerm.h"
#include "SNLLibertyConstructor.h"
#include "SNLSVConstructor.h"
#include "SNLVRLConstructor.h"
#include "NajaVersion.h"

using json = nlohmann::json;
using namespace naja::NL;

namespace {

json loadSpec(const std::string& name) {
  std::ifstream in(std::string(NAJA_SCHEMATIC_TEST_DATA) + "/" + name);
  return json::parse(in);
}

SNLTerm::Direction direction(const std::string& d) {
  if (d == "output") return SNLTerm::Direction::Output;
  if (d == "inout")  return SNLTerm::Direction::InOut;
  return SNLTerm::Direction::Input;
}

// A role by its wire name ("clock", "async_reset", ...; protocol_cases.py's _ROLES).
SNLDesignModeling::SNLTermRole termRole(const std::string& name) {
  using Role = SNLDesignModeling::SNLTermRole;
  static const std::map<std::string, Role> roles{
    {"clock", Role::Clock}, {"data_input", Role::DataInput}, {"data_output", Role::DataOutput},
    {"async_reset", Role::AsyncReset}, {"async_set", Role::AsyncSet},
    {"sync_reset", Role::SyncReset}, {"sync_set", Role::SyncSet}, {"enable", Role::Enable},
    {"scan_input", Role::ScanInput}, {"scan_enable", Role::ScanEnable},
    {"async_load", Role::AsyncLoad}, {"async_load_data", Role::AsyncLoadData},
    {"memory_write_enable", Role::MemoryWriteEnable}};
  return roles.at(name);
}

// [name, direction] for a scalar term, [name, direction, msb, lsb] for a
// bus; "" for the name: an unnamed scalar term (as naja's operator gates).
void createTerms(SNLDesign* d, const json& terms) {
  for (const auto& t : terms) {
    const std::string name = t[0];
    if (t.size() == 4)
      SNLBusTerm::create(d, direction(t[1]), t[2].get<int>(), t[3].get<int>(), NLName(name));
    else
      SNLScalarTerm::create(d, direction(t[1]), name.empty() ? NLName() : NLName(name));
  }
}

// A term named in a spec: by name, or by id (a number: an unnamed term).
SNLBitTerm* scalarTerm(const SNLDesign* d, const json& term) {
  if (term.is_number_integer())
    return d->getScalarTerm(static_cast<NLID::DesignObjectID>(term.get<unsigned>()));
  return d->getScalarTerm(NLName(term.get<std::string>()));
}

// Loads the spec'd gate-level Verilog, or RTL with "systemverilog" (same as
// load_verilog_design() on the
// Python side): from `root` as the current directory, so recorded paths
// stay relative, Yosys src decoding on, unknown designs allowed when the
// spec says "allow_unknown_designs", into a DB of its own. Returns the top
// and every model below it by name.
std::map<std::string, SNLDesign*> loadVerilogDesign(NLDB* db, const json& spec,
                                                    const std::filesystem::path& root) {
  // "liberty": the cell library, loaded first (as the CLIs do).
  if (spec.contains("liberty")) {
    auto* prims = NLLibrary::create(db, NLLibrary::Type::Primitives, NLName("case_prims"));
    std::vector<std::filesystem::path> paths;
    for (const auto& f : spec["liberty"]) paths.push_back(root / f.get<std::string>());
    SNLLibertyConstructor(prims).construct(paths);
  }
  auto* lib = NLLibrary::create(db, NLName("case_work"));
  auto previous = std::filesystem::current_path();
  std::filesystem::current_path(root);
  if (spec.contains("systemverilog")) {
    SNLSVConstructor::ConstructOptions options;
    options.diagnosticsReportPath.reset();
    SNLSVConstructor(lib).construct(
      std::vector<std::filesystem::path>{spec["systemverilog"].get<std::string>()}, options);
  } else {
    SNLVRLConstructor ctor(lib);
    ctor.config_.yosysSourceAttributes_ = true;
    ctor.config_.blackboxUnknownModules_ = spec.value("allow_unknown_designs", false);
    ctor.construct(std::vector<std::filesystem::path>{spec["verilog"].get<std::string>()});
  }
  std::filesystem::current_path(previous);
  std::map<std::string, SNLDesign*> designs;
  std::vector<SNLDesign*> pending{lib->getSNLDesign(NLName(spec["top"].get<std::string>()))};
  while (!pending.empty()) {
    auto* design = pending.back();
    pending.pop_back();
    if (!designs.emplace(design->getName().getString(), design).second) continue;
    for (auto* inst : design->getInstances()) pending.push_back(inst->getModel());
  }
  return designs;
}

// Builds the spec'd netlist (same as build_design() on the Python side):
// instances in list order, so their ids are their list indices.
std::map<std::string, SNLDesign*> buildDesign(NLDB* db, const json& spec) {
  std::map<std::string, SNLDesign*> designs;
  auto* prims = NLLibrary::create(db, NLLibrary::Type::Primitives, NLName("case_prims"));
  for (const auto& p : spec["primitives"]) {
    auto* d = SNLDesign::create(prims, SNLDesign::Type::Primitive, NLName(p["name"].get<std::string>()));
    createTerms(d, p["terms"]);
    const json roles = p.value("roles", json::object());  // (kept alive: items() refers to it)
    for (const auto& [term, role] : roles.items())
      SNLDesignModeling::setTermRole(d->getScalarTerm(NLName(term)), termRole(role.get<std::string>()));
    // "clock_arcs": a sequential cell, its inputs sampled on its clock and
    // its outputs launched from it.
    if (p.contains("clock_arcs")) {
      const json& arcs = p["clock_arcs"];
      auto* clock = d->getScalarTerm(NLName(arcs["clock"].get<std::string>()));
      auto terms = [&](const json& names) {
        SNLDesignModeling::BitTerms bits;
        for (const auto& n : names) bits.push_back(d->getScalarTerm(NLName(n.get<std::string>())));
        return bits;
      };
      SNLDesignModeling::addInputsToClockArcs(terms(arcs["inputs"]), clock);
      SNLDesignModeling::addClockToOutputsArcs(clock, terms(arcs["outputs"]));
    }
    designs[p["name"]] = d;
  }
  auto* lib = NLLibrary::create(db, NLName("case_work"));
  for (const auto& s : spec["designs"]) {
    auto* d = SNLDesign::create(lib, NLName(s["name"].get<std::string>()));
    createTerms(d, s["terms"]);
    std::vector<SNLInstance*> instances;
    for (const auto& i : s["instances"]) {
      const std::string name = i[0];
      auto* inst = SNLInstance::create(d, designs.at(i[1]), name.empty() ? NLName() : NLName(name));
      EXPECT_EQ(inst->getID(), instances.size());
      instances.push_back(inst);
    }
    for (const auto& n : s["nets"]) {
      if (n.contains("msb")) {
        SNLBusNet::create(d, n["msb"].get<int>(), n["lsb"].get<int>(),
                          NLName(n["name"].get<std::string>()));
        continue;
      }
      const std::string netName = n["name"];
      auto* net = SNLScalarNet::create(d, netName.empty() ? NLName() : NLName(netName));
      // "term": the design's term on the net, or a list of them (a
      // feed-through: two ports on one net).
      const json terms = n.value("term", json::array());
      for (const auto& term : terms.is_string() ? json::array({terms}) : terms)
        d->getScalarTerm(NLName(term.get<std::string>()))->setNet(net);
      for (const auto& pin : n.value("pins", json::array())) {
        auto* inst = instances.at(pin[0].get<size_t>());
        inst->getInstTerm(scalarTerm(inst->getModel(), pin[1]))->setNet(net);
      }
    }
    designs[s["name"]] = d;
  }
  return designs;
}

json designRef(const SNLDesign* d) {
  return {{"db_id", d->getDB()->getID()},
          {"library_id", d->getLibrary()->getID()},
          {"design_id", d->getID()}};
}

json substitute(const json& v, const std::map<std::string, SNLDesign*>& designs) {
  const std::string prefix = "$design:";
  if (v.is_string() && v.get<std::string>().rfind(prefix, 0) == 0)
    return designRef(designs.at(v.get<std::string>().substr(prefix.size())));
  if (v.is_object()) {
    json out = json::object();
    for (auto it = v.begin(); it != v.end(); ++it) out[it.key()] = substitute(it.value(), designs);
    return out;
  }
  if (v.is_array()) {
    json out = json::array();
    for (const auto& e : v) out.push_back(substitute(e, designs));
    return out;
  }
  return v;
}

// Same rule as matches() in the Python runner: every key of `expected` in
// `actual` with that value, lists element-wise with the same length. Returns
// the first mismatch, "" if none.
std::string matches(const json& expected, const json& actual, const std::string& where) {
  if (expected.is_object()) {
    if (!actual.is_object()) return where + ": expected an object, got " + actual.dump();
    for (auto it = expected.begin(); it != expected.end(); ++it) {
      if (it.value() == "$absent") {
        if (actual.contains(it.key())) return where + ": unexpected " + it.key() + " in " + actual.dump();
        continue;
      }
      if (!actual.contains(it.key())) return where + ": missing " + it.key();
      auto err = matches(it.value(), actual[it.key()], where + "." + it.key());
      if (!err.empty()) return err;
    }
    return "";
  }
  if (expected.is_array()) {
    if (!actual.is_array() || actual.size() != expected.size())
      return where + ": expected " + expected.dump() + ", got " + actual.dump();
    for (size_t i = 0; i < expected.size(); ++i) {
      auto err = matches(expected[i], actual[i], where + "[" + std::to_string(i) + "]");
      if (!err.empty()) return err;
    }
    return "";
  }
  // nlohmann compares numbers across signed/unsigned, but not bool with int.
  if (expected != actual) return where + ": expected " + expected.dump() + ", got " + actual.dump();
  return "";
}

std::string matchesUnordered(const json& expected, const json& actual, const std::string& where) {
  if (!actual.is_array() || actual.size() != expected.size())
    return where + ": expected " + expected.dump() + ", got " + actual.dump();
  std::vector<json> left(actual.begin(), actual.end());
  for (const auto& e : expected) {
    auto hit = std::find_if(left.begin(), left.end(),
                            [&](const json& a) { return matches(e, a, "").empty(); });
    if (hit == left.end()) return where + ": nothing left matches " + e.dump();
    left.erase(hit);
  }
  return "";
}

// One case file: its design built in a DB of its own, served by a provider
// of its own (with the file's source root, if any).
struct CaseSuite {
  json                              spec;
  std::map<std::string, SNLDesign*> designs;
  LocalSNLProvider*                 provider = nullptr;
  json                              replies = json::array();

  explicit CaseSuite(const std::string& file): spec(loadSpec(file)) {
    if (!NLUniverse::get()) NLUniverse::create();
    auto* db = NLDB::create(NLUniverse::get());
    const std::string data = NAJA_SCHEMATIC_TEST_DATA;
    designs = spec["design"].contains("verilog") || spec["design"].contains("systemverilog")
      ? loadVerilogDesign(db, spec["design"], data + "/" + spec["source_root"].get<std::string>())
      : buildDesign(db, spec["design"]);
    auto* top = designs.at(spec["design"]["top"]);
    db->setTopDesign(top);
    NLUniverse::get()->setTopDesign(top);
    provider = new LocalSNLProvider();
    provider->setDB(db);
    if (spec.contains("source_root"))
      provider->addSourceRoot(data + "/" + spec["source_root"].get<std::string>());
    for (const auto& m : spec.value("source_map", json::array()))
      provider->addSourceMap(m[0].get<std::string>(), data + "/" + m[1].get<std::string>());
    provider->on_message([this](const std::string& msg) { replies.push_back(json::parse(msg)); });
  }

  json ask(const json& request) {
    replies = json::array();
    provider->send(request.dump());
    return replies;
  }

  void runCases() {
    ASSERT_FALSE(spec["cases"].empty());
    for (const auto& c : spec["cases"]) {
      SCOPED_TRACE(c["name"].get<std::string>());
      json got    = ask(substitute(c["request"], designs));
      json expect = c["expect"];
      for (const auto& key : c.value("unordered", json::array())) {
        ASSERT_FALSE(got.empty());
        json expectedList = expect[0][key.get<std::string>()];
        expect[0].erase(key.get<std::string>());
        EXPECT_EQ(matchesUnordered(expectedList, got[0].value(key.get<std::string>(), json()),
                                   "replies[0]." + key.get<std::string>()), "");
      }
      EXPECT_EQ(matches(expect, got, "replies"), "");
      for (const auto& key : c.value("absent", json::array())) {
        ASSERT_FALSE(got.empty());
        EXPECT_FALSE(got[0].contains(key.get<std::string>())) << key << " in " << got[0].dump();
      }
    }
  }
};

class ProviderProtocol : public ::testing::Test {
 protected:
  static void SetUpTestSuite() { suite_ = new CaseSuite("anonymous_protocol_cases.json"); }
  static CaseSuite* suite_;
  LocalSNLProvider* provider_ = suite_->provider;
};

CaseSuite* ProviderProtocol::suite_ = nullptr;

class SourceProtocol : public ::testing::Test {
 protected:
  static void SetUpTestSuite() { suite_ = new CaseSuite("source_protocol_cases.json"); }
  static CaseSuite* suite_;
};

CaseSuite* SourceProtocol::suite_ = nullptr;

class GzipSourceProtocol : public ::testing::Test {
 protected:
  static void SetUpTestSuite() { suite_ = new CaseSuite("gzip_source_protocol_cases.json"); }
  static CaseSuite* suite_;
};

CaseSuite* GzipSourceProtocol::suite_ = nullptr;

class FindSourceProtocol : public ::testing::Test {
 protected:
  static void SetUpTestSuite() { suite_ = new CaseSuite("find_source_protocol_cases.json"); }
  static CaseSuite* suite_;

  json find(unsigned line) {
    return suite_->ask({{"request", "find_source"}, {"file", "design.sv"}, {"line", line}}).at(0);
  }
};

CaseSuite* FindSourceProtocol::suite_ = nullptr;

class RoleProtocol : public ::testing::Test {
 protected:
  static void SetUpTestSuite() { suite_ = new CaseSuite("role_protocol_cases.json"); }
  static CaseSuite* suite_;
};

CaseSuite* RoleProtocol::suite_ = nullptr;

class TopViewProtocol : public ::testing::Test {
 protected:
  static void SetUpTestSuite() { suite_ = new CaseSuite("top_view_protocol_cases.json"); }
  static CaseSuite* suite_;
};

CaseSuite* TopViewProtocol::suite_ = nullptr;

class SearchProtocol : public ::testing::Test {
 protected:
  static void SetUpTestSuite() { suite_ = new CaseSuite("search_protocol_cases.json"); }
  static CaseSuite* suite_;
};

CaseSuite* SearchProtocol::suite_ = nullptr;

class CrossingProtocol : public ::testing::Test {
 protected:
  static void SetUpTestSuite() { suite_ = new CaseSuite("crossing_protocol_cases.json"); }
  static CaseSuite* suite_;
};

CaseSuite* CrossingProtocol::suite_ = nullptr;

class CrossingAssignProtocol : public ::testing::Test {
 protected:
  static void SetUpTestSuite() { suite_ = new CaseSuite("crossing_assign_protocol_cases.json"); }
  static CaseSuite* suite_;
};

CaseSuite* CrossingAssignProtocol::suite_ = nullptr;

class UnknownCellProtocol : public ::testing::Test {
 protected:
  static void SetUpTestSuite() { suite_ = new CaseSuite("unknown_cell_protocol_cases.json"); }
  static CaseSuite* suite_;
};

CaseSuite* UnknownCellProtocol::suite_ = nullptr;

class GatePolarityProtocol : public ::testing::Test {
 protected:
  static void SetUpTestSuite() { suite_ = new CaseSuite("gate_polarity_protocol_cases.json"); }
  static CaseSuite* suite_;
};

CaseSuite* GatePolarityProtocol::suite_ = nullptr;

class MuxAdderProtocol : public ::testing::Test {
 protected:
  static void SetUpTestSuite() { suite_ = new CaseSuite("mux_adder_protocol_cases.json"); }
  static CaseSuite* suite_;
};

CaseSuite* MuxAdderProtocol::suite_ = nullptr;

class UnnamedTermProtocol : public ::testing::Test {
 protected:
  static void SetUpTestSuite() { suite_ = new CaseSuite("unnamed_term_protocol_cases.json"); }
  static CaseSuite* suite_;
};

CaseSuite* UnnamedTermProtocol::suite_ = nullptr;

class ConstantProtocol : public ::testing::Test {
 protected:
  static void SetUpTestSuite() { suite_ = new CaseSuite("constant_protocol_cases.json"); }
  static CaseSuite* suite_;
};

CaseSuite* ConstantProtocol::suite_ = nullptr;

class InlineConstantProtocol : public ::testing::Test {
 protected:
  static void SetUpTestSuite() { suite_ = new CaseSuite("inline_constant_protocol_cases.json"); }
  static CaseSuite* suite_;
};

CaseSuite* InlineConstantProtocol::suite_ = nullptr;

class TimingPathProtocol : public ::testing::Test {
 protected:
  static void SetUpTestSuite() { suite_ = new CaseSuite("timing_path_protocol_cases.json"); }
  static CaseSuite* suite_;
};

CaseSuite* TimingPathProtocol::suite_ = nullptr;

} // namespace

TEST_F(ProviderProtocol, AnswersEverySharedCaseLikeProtocolPy) {
  suite_->runCases();
}

TEST_F(SourceProtocol, AnswersEverySharedCaseLikeProtocolPy) {
  suite_->runCases();
}

// What lines of a source file became (find_source):
// find_source_protocol_cases.json.
TEST_F(FindSourceProtocol, AnswersEverySharedCaseLikeProtocolPy) {
  suite_->runCases();
}

// As test_the_wires_between_what_was_found in test_find_source.py.
TEST_F(FindSourceProtocol, SendsTheWiresBetweenWhatWasFound) {
  const json nets = find(8)["nets"];
  EXPECT_EQ(nets.size(), 16u);  // ~b to the and: 8 bits, in both instances
  for (const auto& net : nets) {
    EXPECT_EQ(net["occurrences"].size(), 2u);
    EXPECT_TRUE(net["terms"].empty());
  }
}

// As test_a_declared_net_comes_whole.
TEST_F(FindSourceProtocol, SendsADeclaredNetWhole) {
  const json reply = find(3);  // sum
  EXPECT_EQ(reply["kind"], "net");
  EXPECT_EQ(reply["total"], 2);
  EXPECT_EQ(reply["nets"].size(), 16u);
  for (const auto& net : reply["nets"]) EXPECT_EQ(net["occurrences"].size(), 2u);  // add, mux
  EXPECT_EQ(find(11)["nets"].size(), 27u);  // the top's ports: 1 + 1 + 8 + 8 + 8 + 1
}

// The top design as a sheet (load_top_view): top_view_protocol_cases.json.
TEST_F(TopViewProtocol, AnswersEverySharedCaseLikeProtocolPy) {
  suite_->runCases();
}

// Instances by name or model (search_instances): search_protocol_cases.json.
TEST_F(SearchProtocol, AnswersEverySharedCaseLikeProtocolPy) {
  suite_->runCases();
}

// A net's structure across the hierarchy ("graph"):
// crossing_protocol_cases.json and crossing_assign_protocol_cases.json.
TEST_F(CrossingProtocol, AnswersEverySharedCaseLikeProtocolPy) {
  suite_->runCases();
}

TEST_F(CrossingAssignProtocol, AnswersEverySharedCaseLikeProtocolPy) {
  suite_->runCases();
}

// Unknown cells, and pin directions inferred from the netlist:
// unknown_cell_protocol_cases.json.
TEST_F(UnknownCellProtocol, AnswersEverySharedCaseLikeProtocolPy) {
  suite_->runCases();
}

// Unnamed terms and nets, by term_id/net_id:
// unnamed_term_protocol_cases.json.
TEST_F(UnnamedTermProtocol, AnswersEverySharedCaseLikeProtocolPy) {
  suite_->runCases();
}

// --trace/--equipotential name a pin by "term_id" too: the only name an
// unnamed one has.
TEST_F(UnnamedTermProtocol, TermRequestTakesATermId) {
  std::string error;
  auto req = suite_->provider->termRequest(json{{"id_path", {1}}, {"term_id", 2}}, error);
  ASSERT_TRUE(req) << error;
  EXPECT_EQ((*req)["path"], json::array({1}));
  EXPECT_EQ((*req)["term_id"], 2);
  EXPECT_FALSE(suite_->provider->termRequest(json{{"id_path", {1}}, {"term_id", 9}}, error));
  EXPECT_EQ(error, "no term with id 9");
  EXPECT_FALSE(suite_->provider->termRequest(json{{"id_path", {1}}, {"term_id", -1}}, error));
  EXPECT_EQ(LocalSNLProvider::termLabel(json{{"id_path", {1}}, {"term_id", 2}}), "<#1>.<pin #2>");
}

// Constant drivers (structural 0/1/x/z nets, through assigns, bus bits and
// a module port): constant_protocol_cases.json.
TEST_F(ConstantProtocol, AnswersEverySharedCaseLikeProtocolPy) {
  suite_->runCases();
}

TEST_F(InlineConstantProtocol, AnswersEverySharedCaseLikeProtocolPy) {
  suite_->runCases();
}

// Term roles (group_by "role"): role_protocol_cases.json.
TEST_F(RoleProtocol, AnswersEverySharedCaseLikeProtocolPy) {
  suite_->runCases();
}

// Gates with inverted inputs, in their Liberty-written form:
// gate_polarity_protocol_cases.json.
TEST_F(GatePolarityProtocol, AnswersEverySharedCaseLikeProtocolPy) {
  suite_->runCases();
}

// Mux pins and adder cells: mux_adder_protocol_cases.json.
TEST_F(TimingPathProtocol, AnswersEverySharedCaseLikeProtocolPy) {
  suite_->runCases();
}

TEST_F(MuxAdderProtocol, AnswersEverySharedCaseLikeProtocolPy) {
  suite_->runCases();
}

// What a frontend predating typed references leaves: only the unclassified
// legacy location, listed as such (protocol.py: test_legacy_location_...).
// On the anonymous-instance design, which has no source information.
TEST_F(ProviderProtocol, ListsTheLegacyLocationWhenNoTypedReference) {
  auto* mid = suite_->designs.at("mid");
  auto* net = mid->getNet(NLName("o"));
  SNLRTLInfos::create(net)->setSourceLoc({NLName("a.sv"), 3, 4, 5, 0});
  json reply = suite_->ask({{"request", "get_sources"}, {"kind", "net"},
                            {"id_path", {0}}, {"net", "o"}})[0];
  json nets = suite_->ask({{"request", "load_nets"}, {"gui_id", 0},
                           {"design_ref", designRef(mid)}})[0];
  net->getRTLInfos()->destroy();
  EXPECT_EQ(reply["sources"], json::parse(R"([{"role": "legacy", "file": "a.sv",
    "line": 3, "column": 5, "end_line": 4, "end_column": 0,
    "provider": "", "language": "", "representation": ""}])"));
  EXPECT_FALSE(nets["children"][0].contains("has_sources"));  // net i
  EXPECT_EQ(nets["children"][1]["has_sources"], true);         // net o
  EXPECT_EQ(nets["children"][1]["net_id"], net->getID());     // what reviews anchor by
}

// A big file (a gate-level netlist) only sends the lines around the reference.
TEST_F(SourceProtocol, SendsAWindowOfALargeFile) {
  auto dir = std::filesystem::temp_directory_path() / "naja_schematic_big_source";
  std::filesystem::create_directories(dir);
  {
    std::ofstream out(dir / "big.v");
    for (int n = 1; n <= 200000; ++n) out << "line " << n << " ..........................\n";
  }
  auto* top = suite_->designs.at("top");
  auto* infos = top->getRTLInfos();
  auto saved = *infos->getSourceDeclaration();
  SNLSourceReference ref = saved;
  ref.range.file = NLName((dir / "big.v").string());
  ref.range.line = 100000;
  ref.range.endLine = 100002;
  infos->setSourceDeclaration(ref);
  json reply = suite_->ask({{"request", "load_source"}, {"kind", "instance"},
                            {"id_path", json::array()}, {"role", "declaration"}})[0];
  infos->setSourceDeclaration(saved);
  std::filesystem::remove_all(dir);
  EXPECT_EQ(reply["found"], true);
  EXPECT_EQ(reply["stale"], true);  // written after the design was loaded
  EXPECT_EQ(reply["truncated"], true);
  EXPECT_EQ(reply["first_line"], 99500);
  std::string text = reply["text"];
  EXPECT_EQ(text.rfind("line 99500 ", 0), 0u);
  EXPECT_EQ(std::count(text.begin(), text.end(), '\n'), 100502 - 99500 + 1);
}

// A gzip-compressed netlist is read as the text it holds, never sent as
// its compressed bytes: gzip_source_protocol_cases.json.
TEST_F(GzipSourceProtocol, AnswersEverySharedCaseLikeProtocolPy) {
  suite_->runCases();
}

// The top's declaration pointed at `file` for one load_source.
static json loadDeclarationFrom(CaseSuite* suite, const std::filesystem::path& file,
                                std::uint64_t line) {
  auto* infos = suite->designs.at("top")->getRTLInfos();
  auto saved = *infos->getSourceDeclaration();
  SNLSourceReference ref = saved;
  ref.range.file = NLName(file.string());
  ref.range.line = line;
  ref.range.endLine = line + 2;
  infos->setSourceDeclaration(ref);
  json reply = suite->ask({{"request", "load_source"}, {"kind", "instance"},
                           {"id_path", json::array()}, {"role", "declaration"}})[0];
  infos->setSourceDeclaration(saved);
  return reply;
}

// A big gzip file: its size on disk is no guide, its text is, so only the
// lines around the reference are sent, as for a plain file. A truncated one
// is not sent at all.
TEST_F(GzipSourceProtocol, SendsAWindowOfALargeCompressedFileAndNothingOfADamagedOne) {
  auto dir = std::filesystem::temp_directory_path() / "naja_schematic_big_gz_source";
  std::filesystem::create_directories(dir);
  {
    std::ofstream out(dir / "big.v");
    for (int n = 1; n <= 200000; ++n) out << "line " << n << " ..........................\n";
  }
  const std::string gz = (dir / "big.v.gz").string();
  ASSERT_EQ(std::system(("gzip -c '" + (dir / "big.v").string() + "' > '" + gz + "'").c_str()), 0);
  ASSERT_LT(std::filesystem::file_size(gz), 4u * 1024 * 1024);  // small on disk

  json reply = loadDeclarationFrom(suite_, gz, 100000);
  EXPECT_EQ(reply["found"], true);
  EXPECT_EQ(reply["truncated"], true);
  EXPECT_EQ(reply["first_line"], 99500);
  std::string text = reply["text"];
  EXPECT_EQ(text.rfind("line 99500 ", 0), 0u);
  EXPECT_EQ(std::count(text.begin(), text.end(), '\n'), 100502 - 99500 + 1);

  std::filesystem::resize_file(gz, std::filesystem::file_size(gz) / 2);
  reply = loadDeclarationFrom(suite_, gz, 100000);
  EXPECT_EQ(reply["found"], false);
  EXPECT_EQ(reply["text"], "");
  std::filesystem::remove_all(dir);
}

// termRequest(): a terminal named by a script (headless --trace /
// --equipotential) turned into the ids a load_equipotential request takes.
TEST_F(ProviderProtocol, TermRequestResolvesTerminalsByName) {
  std::string error;
  auto anon = provider_->termRequest(json{{"id_path", {1, 0}}, {"terminal", "A"}}, error);
  ASSERT_TRUE(anon) << error;
  EXPECT_EQ((*anon)["path"], json({1, 0}));
  EXPECT_EQ((*anon)["term_id"], 0);
  EXPECT_FALSE(anon->contains("bit"));

  auto named = provider_->termRequest(json{{"path", {"a/b", "u_leaf"}}, {"terminal", "Y"}}, error);
  ASSERT_TRUE(named) << error;
  EXPECT_EQ((*named)["path"], json({2, 2}));
  EXPECT_EQ((*named)["term_id"], 1);

  auto port = provider_->termRequest(json{{"id_path", json::array()}, {"terminal", "x"}}, error);
  ASSERT_TRUE(port) << error;
  EXPECT_EQ((*port)["path"], json::array());
  EXPECT_EQ((*port)["term_id"], 0);
}

TEST_F(ProviderProtocol, TermRequestRejectsWhatDoesNotResolve) {
  std::string error;
  EXPECT_FALSE(provider_->termRequest(json{{"id_path", {3}}, {"terminal", "nope"}}, error));
  EXPECT_NE(error.find("nope"), std::string::npos);
  EXPECT_FALSE(provider_->termRequest(json{{"path", {""}}, {"terminal", "i"}}, error));  // anonymous by name
  EXPECT_FALSE(provider_->termRequest(json{{"id_path", {9}}, {"terminal", "i"}}, error));
  EXPECT_FALSE(provider_->termRequest(json{{"id_path", {3}}, {"terminal", "i"}, {"bit", 0}}, error));  // scalar
  EXPECT_FALSE(provider_->termRequest(json{{"id_path", {3}}}, error));  // no terminal
}

// A source map rewrites a prefix only at a path boundary, and a map that
// leads nowhere falls through to the next (protocol.py: test_source_maps).
TEST_F(SourceProtocol, SourceMapsMatchAtPathBoundaries) {
  const std::string sources = std::string(NAJA_SCHEMATIC_TEST_DATA) + "/sources";
  auto ask = [&](const std::vector<std::pair<std::string, std::string>>& maps) {
    LocalSNLProvider provider;
    provider.setDB(suite_->designs.at("top")->getDB());
    for (const auto& [from, to] : maps) provider.addSourceMap(from, to);
    json reply;
    provider.on_message([&](const std::string& msg) { reply = json::parse(msg); });
    provider.send(json{{"request", "load_source"}, {"kind", "instance"}, {"id_path", {0, 2}},
                       {"role", "origin"}, {"index", 0}}.dump());
    return reply["found"].get<bool>();
  };
  EXPECT_TRUE(ask({{"/synth/machine", sources}}));
  EXPECT_TRUE(ask({{"/synth/machine/", sources + "/"}}));
  EXPECT_FALSE(ask({{"/synth/mach", sources}}));                      // not a boundary
  EXPECT_TRUE(ask({{"/synth", "/nowhere"}, {"/synth/machine", sources}}));  // falls through
  EXPECT_FALSE(ask({}));
}

// ---------------------------------------------------------------------------
// Loading from files: the provider's own loaders, then what the viewer is
// told about the result.
// ---------------------------------------------------------------------------
namespace {

struct LoadedProvider {
  LocalSNLProvider provider;
  json             replies = json::array();

  LoadedProvider() {
    if (!NLUniverse::get()) NLUniverse::create();
    provider.on_message([this](const std::string& msg) { replies.push_back(json::parse(msg)); });
  }

  json ask(const json& request) {
    replies = json::array();
    provider.send(request.dump());
    return replies.empty() ? json() : replies[0];
  }

  // A tree level's children (`request`: load_instances/load_primitives),
  // each with its model's fields from the reply's table merged in.
  json children(const std::string& request, const json& designRef) {
    const json reply = ask({{"request", request}, {"design_ref", designRef}});
    json out = json::array();
    for (const auto& c : reply.at("children")) {
      json entry = reply.at("models").at(c.at("model").get<size_t>());
      entry.update(c);
      out.push_back(std::move(entry));
    }
    return out;
  }

  // name -> primitive_type of the primitives directly in `designRef`.
  std::map<std::string, std::string> primitiveTypes(const json& designRef) {
    std::map<std::string, std::string> types;
    for (const auto& c : children("load_primitives", designRef))
      types[c["model_name"].get<std::string>()] = c["primitive_type"].get<std::string>();
    return types;
  }
};

std::string testData(const std::string& rel) {
  return std::string(NAJA_SCHEMATIC_TEST_DATA) + "/" + rel;
}

} // namespace

TEST(ProviderLoading, LoadsVHDLInAnyFileOrder) {
  LoadedProvider p;
  p.provider.loadVHDL({testData("vhdl/top.vhd"), testData("vhdl/leaf.vhd")});
  ASSERT_TRUE(p.provider.hasDesign());
  json root = p.ask({{"request", "load_root"}})["root"];
  EXPECT_EQ(root["name"], "top");
  EXPECT_TRUE(root.value("has_sources", false));  // naja's VHDL frontend records declarations

  json instances = p.children("load_instances", root["design_ref"]);
  ASSERT_EQ(instances.size(), 1u);
  EXPECT_EQ(instances[0]["name"], "u_leaf");
  EXPECT_EQ(p.primitiveTypes(instances[0]["design_ref"])["naja_mux2__w1"], "mux");
}

// The root reply says what answers the viewer, for its About dialog: the
// app itself, and the naja it's built with (protocol.py sends the same keys).
TEST(ProviderLoading, RootReplyNamesTheServer) {
  LoadedProvider p;
  p.provider.loadVHDL({testData("vhdl/top.vhd"), testData("vhdl/leaf.vhd")});
  json server = p.ask({{"request", "load_root"}})["server"];
  EXPECT_EQ(server["name"], "naja-schematic (native)");
  EXPECT_EQ(server["version"], NAJA_SCHEMATIC_VERSION_STRING);
  EXPECT_EQ(server["naja"], naja::NAJA_VERSION);
  EXPECT_EQ(server["naja_git"], naja::NAJA_GIT_HASH);
}

TEST(ProviderLoading, VHDLTopEntityCanBeForced) {
  LoadedProvider p;
  p.provider.loadVHDL({testData("vhdl/top.vhd"), testData("vhdl/leaf.vhd")}, "leaf");
  ASSERT_TRUE(p.provider.hasDesign());
  EXPECT_EQ(p.ask({{"request", "load_root"}})["root"]["name"], "leaf");
}

TEST(ProviderLoading, VHDLTopGenericsAreSet) {
  const std::vector<std::string> files{testData("vhdl/generics.vhd")};
  LoadedProvider p;
  ASSERT_TRUE(p.provider.loadVHDL(files, "generics", {}, false,
                                  {"WIDTH=5", "inverted=true", "title=two words"}));
  json root = p.ask({{"request", "load_root"}})["root"];
  EXPECT_EQ(root["name"], "generics");
  json terms = p.ask({{"request", "load_terms"}, {"design_ref", root["design_ref"]}})["children"];
  ASSERT_EQ(terms.size(), 2u);
  EXPECT_EQ(terms[0]["msb"], 4);
  EXPECT_FALSE(p.primitiveTypes(root["design_ref"]).empty());  // inverted: the not

  // Refused, whether by us or by naja.
  for (const std::vector<std::string>& bad : std::vector<std::vector<std::string>>{
         {}, {"width"}, {"width=0"}, {"width=2", "width=3"}, {"width=2", "WIDTH=3"},
         {"width=2", "depth=1"}}) {
    LoadedProvider q;
    EXPECT_FALSE(q.provider.loadVHDL(files, "generics", {}, false, bad)) << json(bad);
  }
}

TEST(ProviderLoading, BadVHDLLeavesNoDesign) {
  LoadedProvider p;
  p.provider.loadVHDL({testData("vhdl/missing.vhd")});
  EXPECT_FALSE(p.provider.hasDesign());
}

// Liberty cells are loaded before an HDL design, whose instances of them are
// them: drawn from the cells' modeling. VHDL names them case-insensitively.
TEST(ProviderLoading, SystemVerilogInstancesBindToLibertyCells) {
  LoadedProvider p;
  ASSERT_TRUE(p.provider.loadSystemVerilog({testData("sv/liberty_cells.sv")}, "",
                                           {testData("liberty/cells.lib")}));
  json root = p.ask({{"request", "load_root"}})["root"];
  EXPECT_EQ(root["name"], "cells_top");
  auto types = p.primitiveTypes(root["design_ref"]);
  EXPECT_EQ(types["NAND2X1"], "nand");
  EXPECT_EQ(types["INVX1"], "inv");
  EXPECT_EQ(types["DFFX1"], "dff");
}

TEST(ProviderLoading, VHDLComponentsBindToLibertyCells) {
  LoadedProvider p;
  ASSERT_TRUE(p.provider.loadVHDL({testData("vhdl/liberty_cells.vhd")}, "",
                                  {testData("liberty/cells.lib")}));
  json root = p.ask({{"request", "load_root"}})["root"];
  EXPECT_EQ(root["name"], "cells_top");
  auto types = p.primitiveTypes(root["design_ref"]);
  EXPECT_EQ(types["NAND2X1"], "nand");
  EXPECT_EQ(types["INVX1"], "inv");
  EXPECT_EQ(types["DFFX1"], "dff");
}

// A component nothing defines only loads when asked to, as an unknown cell
// whose pins are the component's.
TEST(ProviderLoading, UnboundVHDLComponentsAreUnknownCellsWhenAllowed) {
  const std::vector<std::string> files{testData("vhdl/unknown_cells.vhd")};
  {
    LoadedProvider p;
    EXPECT_FALSE(p.provider.loadVHDL(files));
  }
  LoadedProvider p;
  ASSERT_TRUE(p.provider.loadVHDL(files, "", {}, /*allowUnknownDesigns=*/true));
  json reply = p.ask({{"request", "resolve_instance"}, {"id_path", {0}}});
  ASSERT_TRUE(reply.value("found", false)) << reply;
  EXPECT_EQ(reply["instance"].value("blackbox", ""), "unknown");
  const auto& terms = reply["instance"]["terms"];
  ASSERT_EQ(terms.size(), 3u);
  EXPECT_EQ(terms[0]["direction"], 0);
  EXPECT_EQ(terms[1]["direction"], 1);
  EXPECT_FALSE(terms[1].contains("direction_status"));  // declared, not inferred
}

// The word-level operators SystemVerilog lowers to are drawn as such, from
// NLDB0's own identification of the model (never its name).
// Even one-bit bitwise operators have named bus terminals in the netlist.
TEST(ProviderLoading, WordBitwiseTermsKeepTheirBusNames) {
  LoadedProvider p;
  p.provider.loadSystemVerilog({testData("sv/gates.sv")});
  ASSERT_TRUE(p.provider.hasDesign());
  json root = p.ask({{"request", "load_root"}})["root"];
  json prims = p.children("load_primitives", root["design_ref"]);
  bool sawGate = false;
  for (const auto& gate : prims) {
    if (gate["model_name"] != "naja_bitwise_and__n2_w1" &&
        gate["model_name"] != "naja_bitwise_or__n2_w1") continue;
    sawGate = true;
    json terms = p.ask({{"request", "load_terms"}, {"design_ref", gate["design_ref"]}})["children"];
    ASSERT_EQ(terms.size(), 3u);
    EXPECT_EQ(terms[0]["name"], "Y");
    EXPECT_EQ(terms[1]["name"], "A0");
    EXPECT_EQ(terms[2]["name"], "A1");
  }
  EXPECT_TRUE(sawGate);
}

TEST(ProviderLoading, WordLevelOperatorsGetTheirPrimitiveType) {
  LoadedProvider p;
  p.provider.loadSystemVerilog({testData("sv/operators.sv")});
  ASSERT_TRUE(p.provider.hasDesign());
  json root = p.ask({{"request", "load_root"}})["root"];
  auto types = p.primitiveTypes(root["design_ref"]);
  EXPECT_EQ(types["naja_add__w4"], "add");
  EXPECT_EQ(types["naja_sub__w4"], "sub");
  EXPECT_EQ(types["naja_mul__w4"], "mul");
  EXPECT_EQ(types["naja_shift__w4_c2_r0_a0"], "shl");
  EXPECT_EQ(types["naja_shift__w4_c2_r1_a0"], "shr");
  EXPECT_EQ(types["naja_shift__w4_c2_r1_a1"], "ashr");
  EXPECT_EQ(types["naja_divmod__u_w4"], "divmod");
  EXPECT_EQ(types["naja_mux2__w4"], "mux");  // a bus mux: one model, 4 outputs
  EXPECT_EQ(types["naja_mux2__w1"], "mux");
  EXPECT_EQ(types["naja_bitwise_and__n2_w4"], "and");
  EXPECT_EQ(types["naja_bitwise_nand__n2_w4"], "nand");
  EXPECT_EQ(types["naja_bitwise_or__n2_w4"], "or");
  EXPECT_EQ(types["naja_bitwise_nor__n2_w4"], "nor");
  EXPECT_EQ(types["naja_bitwise_xor__n2_w4"], "xor");
  EXPECT_EQ(types["naja_bitwise_xnor__n2_w4"], "xnor");
  EXPECT_EQ(types["naja_bitwise_not__n1_w4"], "inv");
  EXPECT_EQ(types["naja_bitwise_and__n2_w1"], "and");
  EXPECT_EQ(types.size(), 17u);  // no scalar gates in place of word operators
}

// A tree level sends each model's fields once, in "models", in order of
// first use, and per child only its own fields and its model's index: a
// gate-level module has a hundred thousand instances of a few dozen cells.
TEST(ProviderLoading, ATreeLevelSendsEachModelOnce) {
  LoadedProvider p;
  // 30 cells: INV, AND2, INV, AND2, ... then one BUF.
  auto* db = NLDB::create(NLUniverse::get());
  auto* prims = NLLibrary::create(db, NLLibrary::Type::Primitives, NLName("level_prims"));
  auto cell = [&](const char* name) {
    auto* d = SNLDesign::create(prims, SNLDesign::Type::Primitive, NLName(name));
    SNLScalarTerm::create(d, SNLTerm::Direction::Input, NLName("A"));
    SNLScalarTerm::create(d, SNLTerm::Direction::Output, NLName("Y"));
    return d;
  };
  auto* inv = cell("INV");
  auto* and2 = cell("AND2");
  auto* buf = cell("BUF");
  auto* top = SNLDesign::create(NLLibrary::create(db, NLName("level_work")), NLName("level"));
  for (int i = 0; i < 30; ++i)
    SNLInstance::create(top, i % 2 ? and2 : inv, NLName("g" + std::to_string(i)));
  SNLInstance::create(top, buf, NLName("last"));
  db->setTopDesign(top);
  p.provider.setDB(db);

  json root = p.ask({{"request", "load_root"}})["root"];
  const json reply = p.ask({{"request", "load_primitives"}, {"design_ref", root["design_ref"]},
                            {"gui_id", 3}});
  EXPECT_EQ(reply["response"], "primitives_response");
  EXPECT_EQ(reply["gui_id"], 3);
  const json& models = reply.at("models");
  const json& children = reply.at("children");
  ASSERT_EQ(models.size(), 3u);
  ASSERT_EQ(children.size(), 31u);
  EXPECT_EQ(models[0]["model_name"], "INV");
  EXPECT_EQ(models[1]["model_name"], "AND2");
  EXPECT_EQ(models[2]["model_name"], "BUF");
  EXPECT_EQ(children[4], json({{"name", "g4"}, {"child_id", 4}, {"model", 0}}));
  EXPECT_EQ(children[5]["model"], 1);
  EXPECT_EQ(children[30]["name"], "last");
  EXPECT_EQ(children[30]["model"], 2);

  std::set<std::string> refs;
  for (const auto& m : models) {
    EXPECT_TRUE(refs.insert(m.at("design_ref").dump()).second) << "model sent twice: " << m.dump();
    for (const char* key : {"model_name", "primitive_type", "has_terms", "has_primitives",
                            "has_instances", "has_nets"})
      EXPECT_TRUE(m.contains(key)) << key << " missing from " << m.dump();
  }
  size_t nextNew = 0;
  for (const auto& c : children) {
    for (auto it = c.begin(); it != c.end(); ++it)
      EXPECT_TRUE(it.key() == "name" || it.key() == "child_id" || it.key() == "model" ||
                  it.key() == "has_sources") << it.key() << " in a child: " << c.dump();
    const auto index = c.at("model").get<size_t>();
    ASSERT_LE(index, nextNew) << "models out of first-use order";
    if (index == nextNew) ++nextNew;
  }
  EXPECT_EQ(nextNew, models.size());  // every model is used
}

TEST(ProviderLoading, BusTargetsResolveInDeclaredOrder) {
  LoadedProvider p;
  auto* db = NLDB::create(NLUniverse::get());
  auto* lib = NLLibrary::create(db, NLName("bus_targets"));
  auto* top = SNLDesign::create(lib, NLName("top"));
  auto* child = SNLDesign::create(lib, NLName("child"));
  createTerms(top, {{"descending", "output", 3, 0}, {"scalar", "output"}});
  createTerms(child, {{"ascending", "input", -1, 2}});
  auto* inst = SNLInstance::create(top, child, NLName("u/inner:literal"));
  db->setTopDesign(top);
  p.provider.setDB(db);

  std::string error;
  auto whole = p.provider.termRequest("descending", error);
  ASSERT_TRUE(whole) << error;
  EXPECT_EQ(whole->at("bits"), json({3, 2, 1, 0}));
  auto range = p.provider.termRequest("u/inner:literal:ascending[1:-1]", error);
  ASSERT_TRUE(range) << error;
  EXPECT_EQ(range->at("path"), json({inst->getID()}));
  EXPECT_EQ(range->at("bits"), json({-1, 0, 1}));
  auto jsonRange = p.provider.termRequest({{"terminal", "descending"}, {"bits", {1, 2}}}, error);
  ASSERT_TRUE(jsonRange) << error;
  EXPECT_EQ(jsonRange->at("bits"), json({2, 1}));
  auto scalar = p.provider.termRequest("scalar", error);
  ASSERT_TRUE(scalar) << error;
  EXPECT_FALSE(scalar->contains("bit") || scalar->contains("bits"));
  EXPECT_FALSE(p.provider.termRequest("descending[4:1]", error));
  EXPECT_NE(error.find("[3:0]"), std::string::npos) << error;
}
