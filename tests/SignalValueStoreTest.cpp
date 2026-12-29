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
  void SetUp() override { SignalValueStore::clear(); SignalValueStore::clearFormats(); }
  void TearDown() override { SetUp(); }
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

TEST_F(SignalValueStoreTest, NetItemsNameAWholeNetByDesignPathAndName) {
  set(json::array({{{"path", {"u1"}}, {"net", "q"}, {"msb", 3}, {"lsb", 0}, {"value", "1x0Z"}},
                   {{"path", {"u1"}}, {"net", "up"}, {"msb", 0}, {"lsb", 1}, {"value", "10"}},
                   {{"path", json::array()}, {"net", "en"}, {"value", "1"}},
                   {{"path", json::array()}, {"net", "late"}, {"value", nullptr}}}));
  ASSERT_TRUE(SignalValueStore::hasNetValues());
  const Equipotential none{true, {}, {}};
  const InstancePath u1{{4, "u1"}};
  auto value = [&](const InstancePath& path, const std::string& net) {
    const auto bit = SignalValueStore::netBit(none, path, net);
    return bit ? bit->value : ' ';
  };
  EXPECT_EQ(value(u1, "q[3]"), '1');
  EXPECT_EQ(value(u1, "q[2]"), 'X');
  EXPECT_EQ(value(u1, "q[0]"), 'Z');
  EXPECT_EQ(value(u1, "up[0]"), '1') << "ascending ranges read from their msb too";
  EXPECT_EQ(value({}, "en"), '1');
  EXPECT_EQ(value({}, "late"), '?');
  EXPECT_EQ(value({}, "q[3]"), ' ') << "another design's net of that name";
  EXPECT_EQ(value(u1, "q[4]"), ' ');
  EXPECT_EQ(value(u1, "q"), ' ') << "a bus is no single bit";
  // A net under another of its names: the pin inside is on "q" there.
  Equipotential net{true, {}, {}};
  net.terms.push_back(BitTerm{"out", 1, Direction::Output});
  net.terms.back().net = "en";
  const auto other = SignalValueStore::netBit(net, u1, "unnamed");
  ASSERT_TRUE(other);
  EXPECT_EQ(other->signal, (SignalValueStore::Signal{{}, "en"}));
  std::string error;
  EXPECT_FALSE(SignalValueStore::setResponse(snapshot(json::array(
      {{{"path", json::array()}, {"net", "q"}, {"msb", 3}, {"lsb", 0}, {"value", "10"}}})), &error));
  EXPECT_TRUE(SignalValueStore::hasNetValues()) << "a bad snapshot changes nothing";
}

TEST_F(SignalValueStoreTest, TextOfSeveralBitsIsHex) {
  EXPECT_EQ(SignalValueStore::text("X"), "X");
  EXPECT_EQ(SignalValueStore::text("10"), "0x2");
  EXPECT_EQ(SignalValueStore::text("1000011111"), "0x21f");
  EXPECT_EQ(SignalValueStore::text("1X0100001"), "0x1x1");
  EXPECT_EQ(SignalValueStore::text("ZZZZ??11"), "0xz?");
}

TEST_F(SignalValueStoreTest, TextInOtherFormats) {
  using F = ValueFormat;
  auto text = [](const std::string& bits, F format) { return SignalValueStore::text(bits, format); };
  EXPECT_EQ(text("1010", F::Binary), "0b1010");
  EXPECT_EQ(text("1XZ?", F::Binary), "0b1xz?");
  EXPECT_EQ(text("11111010", F::Unsigned), "250");
  EXPECT_EQ(text("11111010", F::Signed), "-6");
  EXPECT_EQ(text("01111010", F::Signed), "122");
  EXPECT_EQ(text("10000000", F::Signed), "-128");
  EXPECT_EQ(text("0000", F::Unsigned), "0");
  EXPECT_EQ(text("0000", F::Signed), "0");
  EXPECT_EQ(text(std::string(128, '1'), F::Unsigned), "340282366920938463463374607431768211455");
  EXPECT_EQ(text("1" + std::string(127, '0'), F::Signed), "-170141183460469231731687303715884105728");
  EXPECT_EQ(text("01001000" "01101001" "00000000" "11111111", F::Ascii), "\"Hi..\"");
  EXPECT_EQ(text("1001000", F::Ascii), "\"H\"") << "a partial byte is zero-extended";
  EXPECT_EQ(text("1001001000", F::Ascii), "\".H\"");
  for (F format : kValueFormats) EXPECT_EQ(text("1", format), "1");
  for (F format : {F::Unsigned, F::Signed, F::Ascii})
    EXPECT_EQ(text("0100100X", format), "0x4x") << "which bits are unknown only shows in hex";
}

TEST_F(SignalValueStoreTest, NoValueNeedsMoreThanItsRoom) {
  for (ValueFormat format : kValueFormats)
    for (size_t width = 1; width <= 200; ++width)
      for (const std::string& bits : {std::string(width, '1'), std::string(width, 'X'), std::string(width, '0'),
                                      "1" + std::string(width - 1, '0')})
        EXPECT_LE(SignalValueStore::text(bits, format).size(), SignalValueStore::textRoom(width, format))
            << SignalValueStore::name(format) << " " << bits;
}

TEST_F(SignalValueStoreTest, AFormatIsTheUsersThenTheHosts) {
  json q{{"path", {"u1"}}, {"net", "q"}, {"msb", 3}, {"lsb", 0}, {"value", "1010"}, {"format", "signed"}};
  set(json::array({q, {{"path", json::array()}, {"net", "out"}, {"msb", 3}, {"lsb", 0}, {"value", "1010"}}}));
  // A net inside u1, going out: captured under both names.
  Equipotential net{true, {}, {}};
  net.terms.push_back(BitTerm{"o[3]", 1, Direction::Output, 3});
  net.terms.back().net = "out[3]";
  net.terms.back().netBit = 3;
  const auto names = SignalValueStore::names(net, {{4, "u1"}}, "q[3]");
  ASSERT_EQ(names, (std::vector<SignalValueStore::Signal>{{{"u1"}, "q"}, {{}, "out"}}));
  EXPECT_EQ(SignalValueStore::format(names), ValueFormat::Signed);
  EXPECT_EQ(SignalValueStore::format({names[1]}), ValueFormat::Hex);

  SignalValueStore::chooseFormat({names[1]}, ValueFormat::Ascii);
  EXPECT_EQ(SignalValueStore::format(names), ValueFormat::Ascii) << "chosen under its other name";
  SignalValueStore::clear();
  set(json::array({q}));
  EXPECT_EQ(SignalValueStore::format(names), ValueFormat::Ascii) << "a reload keeps it";
  SignalValueStore::chooseFormat(names, ValueFormat::Hex);
  EXPECT_EQ(SignalValueStore::format(names), ValueFormat::Hex) << "over the host's";

  std::string error;
  q["format"] = "octal";
  EXPECT_FALSE(SignalValueStore::setResponse(snapshot(json::array({q})), &error));
}
