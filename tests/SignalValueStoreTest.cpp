#include "SignalValueStore.h"
#include "DiagnosisStore.h"
#include "Theme.h"

#include <gtest/gtest.h>
#include <limits>

using nlohmann::json;

namespace {
json snapshot(json items) {
  return {{"time", "1152921504606846976"}, {"unit", "ps"}, {"items", std::move(items)}};
}
json item(const json& value = "1", const json& reference = "0") {
  return {{"id_path", json::array()}, {"terminal", "d"}, {"bit", 3},
          {"value", value}, {"reference", reference}, {"label", "state"}};
}
Equipotential net(int bit = 3) {
  Equipotential e{true, {}, {}};
  e.terms.push_back(BitTerm{"d[" + std::to_string(bit) + "]", 5, Direction::Input, bit});
  return e;
}
class SignalValueStoreTest : public ::testing::Test {
 protected:
  void SetUp() override { SignalValueStore::clear(); }
  void TearDown() override { SignalValueStore::clear(); }
  void set(const json& items) {
    std::string error;
    ASSERT_TRUE(SignalValueStore::setResponse(snapshot(items), &error)) << error;
  }
};
} // namespace

TEST_F(SignalValueStoreTest, DistinguishesBinaryMismatchUnknownAndUnavailable) {
  set(json::array({item()}));
  auto style = SignalValueStore::netStyle(net());
  EXPECT_EQ(style.label, "state = 1 (ref 0)");
  EXPECT_EQ(style.color, DiagnosisStore::colorForSeverity(DiagnosisSeverity::Error));
  EXPECT_TRUE(SignalValueStore::netStyle(net(2)).empty());
  EXPECT_EQ(SignalValueStore::time(), "1152921504606846976");
  EXPECT_EQ(SignalValueStore::unit(), "ps");
  set(json::array({item("x", "0")}));
  EXPECT_EQ(SignalValueStore::netStyle(net()).label, "state = X (ref 0)");
  EXPECT_EQ(SignalValueStore::netStyle(net()).color, kPaperWireColor);
  set(json::array({item(nullptr, nullptr)}));
  EXPECT_EQ(SignalValueStore::netStyle(net()).label, "state = unavailable (ref unavailable)");
  set(json::array({item("1", "Z")}));
  EXPECT_EQ(SignalValueStore::netStyle(net()).color, 0u);
}

TEST_F(SignalValueStoreTest, PreservesHostStylesAndDoesNotMutateThem) {
  auto value = item("1", "1");
  value["changed"] = true;
  set(json::array({value}));
  StyleAttrs base;
  base.label = "custom";
  base.color = IM_COL32(0, 0, 255, 255);
  base.width = 4;
  const auto actual = SignalValueStore::netStyle(net(), base);
  EXPECT_EQ(actual.label, "custom = 1 (ref 1) [changed]");
  EXPECT_EQ(actual.color, base.color);
  EXPECT_EQ(actual.width, 4.f);
  EXPECT_EQ(base.label, "custom");
  SignalValueStore::clear();
  EXPECT_EQ(SignalValueStore::netStyle(net(), base).label, "custom");
  EXPECT_TRUE(SignalValueStore::time().empty());
}

TEST_F(SignalValueStoreTest, InvalidSnapshotLeavesLastGoodSnapshotIntact) {
  set(json::array({item()}));
  std::vector<json> invalid;
  auto bad = item(); bad["id_path"] = {0, -1}; invalid.push_back(snapshot(json::array({bad})));
  bad = item(); bad["term_id"] = 1.5; invalid.push_back(snapshot(json::array({bad})));
  bad = item(); bad["path"] = {false}; invalid.push_back(snapshot(json::array({bad})));
  bad = item(); bad["value"] = "12"; invalid.push_back(snapshot(json::array({bad})));
  bad = item(); bad["reference"] = "00"; invalid.push_back(snapshot(json::array({bad})));
  bad = item(); bad["bit"] = "3"; invalid.push_back(snapshot(json::array({bad})));
  bad = item(); bad["bit"] = std::numeric_limits<unsigned long long>::max();
  invalid.push_back(snapshot(json::array({bad})));
  bad = item(); bad["changed"] = 1; invalid.push_back(snapshot(json::array({bad})));
  bad = item(); bad["label"] = false; invalid.push_back(snapshot(json::array({bad})));
  bad = item(); bad["value"] = ""; invalid.push_back(snapshot(json::array({bad})));
  bad = item(); bad.erase("id_path"); invalid.push_back(snapshot(json::array({bad})));
  bad = snapshot(json::array({item()})); bad["time"] = 1; invalid.push_back(bad);
  bad = snapshot(json::array({item()})); bad["unit"] = "minutes"; invalid.push_back(bad);
  for (const auto& response : invalid) {
    std::string error;
    EXPECT_FALSE(SignalValueStore::setResponse(response, &error)) << response;
    EXPECT_FALSE(error.empty());
    EXPECT_EQ(SignalValueStore::netStyle(net()).label, "state = 1 (ref 0)");
  }
}

TEST_F(SignalValueStoreTest, InstanceAndTermIdsWinAndAnonymousNamesAreSupportedByIds) {
  auto value = item();
  value["id_path"] = {7}; value["path"] = {""}; value["term_id"] = 9;
  value.erase("bit");
  set(json::array({value}));
  Equipotential e{true, {}, {}};
  InstTermOccurrence pin;
  pin.path = {{7, ""}};
  pin.term = BitTerm{"", 9, Direction::Output};
  e.occurrences.push_back(pin);
  EXPECT_EQ(SignalValueStore::netStyle(e).label, "state = 1 (ref 0)");
  e.occurrences[0].path = {{8, ""}};
  EXPECT_TRUE(SignalValueStore::netStyle(e).empty());
}

TEST_F(SignalValueStoreTest, ConflictingBindingsAreVisibleInsteadOfPickingOne) {
  auto second = item("0", "0");
  second["term_id"] = 5;
  set(json::array({item(), second}));
  EXPECT_EQ(SignalValueStore::netStyle(net()).label, "conflicting value bindings");
}
