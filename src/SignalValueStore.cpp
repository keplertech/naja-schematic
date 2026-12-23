#include "SignalValueStore.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <limits>
#include <map>
#include <stdexcept>

#include "DiagnosisStore.h"
#include "Theme.h"

namespace {
struct Value {
  StyleItem pin;
  std::string label;
  std::optional<std::string> value;
  std::optional<std::string> reference;
  bool hasReference = false;
  bool changed = false;
};
std::vector<Value> values;

// A net's captured value ("net" items), `text` from its msb to its lsb.
struct NetValue {
  std::optional<std::string> text;
  int  msb = 0, lsb = 0;
  bool scalar = true;  // no range: the net has no bit
};
std::map<std::vector<std::string>, std::map<std::string, NetValue>> netValues;
std::string selectedTime, timeUnit;

void require(bool condition, const char* message) {
  if (!condition) throw std::invalid_argument(message);
}
unsigned id(const nlohmann::json& value) {
  require(value.is_number_integer() && (!value.is_number_unsigned() ? value.get<long long>() >= 0 : true),
          "IDs must be non-negative integers");
  const auto number = value.get<unsigned long long>();
  require(number <= std::numeric_limits<unsigned>::max(), "ID is too large");
  return static_cast<unsigned>(number);
}
std::optional<std::string> bits(const nlohmann::json& value) {
  if (value.is_null()) return std::nullopt;
  require(value.is_string(), "values must be binary strings or null");
  auto text = value.get<std::string>();
  require(!text.empty(), "a captured value cannot be empty");
  for (char& c : text) {
    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    require(c == '0' || c == '1' || c == 'X' || c == 'Z', "values must contain only 0/1/X/Z");
  }
  return text;
}
bool binary(const std::optional<std::string>& value) {
  return value && value->find_first_not_of("01") == std::string::npos;
}
std::string baseName(const std::string& name) {
  const auto at = name.rfind('[');
  return at == std::string::npos ? name : name.substr(0, at);
}
bool matches(const StyleItem& pin, const InstancePath& path, const BitTerm& term) {
  if (pin.idPath ? *pin.idPath != pathIds(path) : pin.path != pathNames(path)) return false;
  if (pin.termId ? *pin.termId != term.child_id : pin.terminal != baseName(term.name)) return false;
  return !pin.bit || (term.bit && pin.bit == term.bit);
}
bool matches(const StyleItem& pin, const Equipotential& net) {
  for (const auto& term : net.terms) if (matches(pin, {}, term)) return true;
  for (const auto& occurrence : net.occurrences)
    if (matches(pin, occurrence.path, occurrence.term)) return true;
  return false;
}
// A "net" item into `into`: {"path": names, "net": name, "value": bits or
// null, "msb"/"lsb": the net's declared range, absent for a scalar}.
void parseNetItem(const nlohmann::json& raw,
                  std::map<std::vector<std::string>, std::map<std::string, NetValue>>& into) {
  require(raw["net"].is_string() && !raw["net"].get<std::string>().empty(), "net must be a name");
  require(raw.contains("path") && raw["path"].is_array(), "a net needs its design's path");
  std::vector<std::string> path;
  for (const auto& segment : raw["path"]) {
    require(segment.is_string(), "path must contain names");
    path.push_back(segment.get<std::string>());
  }
  require(raw.contains("value"), "value is required (null means unavailable)");
  NetValue item;
  item.text = bits(raw["value"]);
  require(raw.contains("msb") == raw.contains("lsb"), "msb and lsb go together");
  if (raw.contains("msb")) {
    require(raw["msb"].is_number_integer() && raw["lsb"].is_number_integer(), "msb and lsb must be integers");
    const auto msb = raw["msb"].get<long long>(), lsb = raw["lsb"].get<long long>();
    const long long most = std::numeric_limits<int>::max() / 2;
    require(std::llabs(msb) <= most && std::llabs(lsb) <= most, "msb or lsb is out of range");
    item.msb = int(msb);
    item.lsb = int(lsb);
    item.scalar = false;
  }
  require(!item.text || item.text->size() == size_t(std::abs(item.msb - item.lsb)) + 1,
          "a net's value must have one character per bit");
  into[std::move(path)][raw["net"].get<std::string>()] = std::move(item);
}

// The captured value of net `name` ("n", "n[3]") in the design at `path`.
std::optional<SignalValueStore::NetBit> lookUp(const std::vector<std::string>& path, const std::string& name,
                                               std::optional<int> bit) {
  const auto design = netValues.find(path);
  if (design == netValues.end() || name.empty()) return std::nullopt;
  std::string base = name;
  if (bit) {
    const std::string suffix = "[" + std::to_string(*bit) + "]";
    if (!base.ends_with(suffix)) return std::nullopt;
    base.resize(base.size() - suffix.size());
  }
  const auto found = design->second.find(base);
  if (found == design->second.end()) return std::nullopt;
  const NetValue& item = found->second;
  size_t at = 0;
  if (!item.scalar) {
    // A one-bit vector is a scalar to some readers.
    const int index = bit.value_or(item.lsb);
    if (!bit && item.msb != item.lsb) return std::nullopt;
    if (index < std::min(item.msb, item.lsb) || index > std::max(item.msb, item.lsb)) return std::nullopt;
    at = size_t(std::abs(item.msb - index));
  } else if (bit && *bit != 0) {
    return std::nullopt;
  }
  return SignalValueStore::NetBit{ item.text ? (*item.text)[at] : '?', { path, base } };
}

// "name[3]" -> 3: only to read the driver's net, whose label the view built
// from the net's name and bit.
std::optional<int> trailingBit(const std::string& name) {
  const auto open = name.rfind('[');
  if (open == std::string::npos || !name.ends_with(']') || open + 2 >= name.size()) return std::nullopt;
  const std::string digits = name.substr(open + 1, name.size() - open - 2);
  if (digits.size() > 9 || digits.find_first_not_of("0123456789") != std::string::npos) return std::nullopt;
  return std::stoi(digits);
}
} // namespace

bool SignalValueStore::setResponse(const nlohmann::json& response, std::string* error) {
  try {
    require(response.is_object(), "signal values response must be an object");
    require(response.contains("time") && response["time"].is_string(), "time must be a decimal string");
    auto nextTime = response["time"].get<std::string>();
    require(!nextTime.empty() && nextTime.find_first_not_of("0123456789") == std::string::npos,
            "time must be a non-negative decimal string");
    require(response.contains("unit") && response["unit"].is_string(), "unit is required");
    auto nextUnit = response["unit"].get<std::string>();
    require(nextUnit == "fs" || nextUnit == "ps" || nextUnit == "ns" || nextUnit == "us" ||
            nextUnit == "ms" || nextUnit == "s" || nextUnit == "tick", "unknown time unit");
    require(response.contains("items") && response["items"].is_array(), "items must be an array");
    std::vector<Value> next;
    std::map<std::vector<std::string>, std::map<std::string, NetValue>> nextNets;
    for (const auto& raw : response["items"]) {
      require(raw.is_object(), "signal value item must be an object");
      if (raw.contains("net")) {
        parseNetItem(raw, nextNets);
        continue;
      }
      Value item;
      item.pin.kind = StyleKind::Net;
      require(!raw.contains("target"), "targets must be resolved to pin addresses by the host");
      require(raw.contains("id_path") || raw.contains("path"), "an explicit instance path is required");
      if (raw.contains("id_path")) {
        require(raw["id_path"].is_array(), "id_path must be an array");
        std::vector<unsigned> ids;
        for (const auto& segment : raw["id_path"]) ids.push_back(id(segment));
        item.pin.idPath = std::move(ids);
      }
      if (raw.contains("path")) {
        require(raw["path"].is_array(), "path must be an array");
        for (const auto& segment : raw["path"]) {
          require(segment.is_string(), "path must contain names");
          auto name = segment.get<std::string>();
          require(item.pin.idPath || !name.empty(), "anonymous instances need id_path");
          item.pin.path.push_back(std::move(name));
        }
      }
      if (raw.contains("term_id")) item.pin.termId = id(raw["term_id"]);
      if (raw.contains("terminal")) {
        require(raw["terminal"].is_string(), "terminal must be a name");
        item.pin.terminal = baseName(raw["terminal"].get<std::string>());
      }
      require(item.pin.termId || !item.pin.terminal.empty(), "a terminal or term_id is required");
      if (raw.contains("bit")) {
        require(raw["bit"].is_number_integer(), "bit must be an integer");
        require(!raw["bit"].is_number_unsigned() ||
                raw["bit"].get<unsigned long long>() <= static_cast<unsigned long long>(std::numeric_limits<int>::max()),
                "bit is out of range");
        const auto bit = raw["bit"].get<long long>();
        require(bit >= std::numeric_limits<int>::min() && bit <= std::numeric_limits<int>::max(), "bit is out of range");
        item.pin.bit = static_cast<int>(bit);
      }
      require(raw.contains("value"), "value is required (null means unavailable)");
      item.value = bits(raw["value"]);
      item.hasReference = raw.contains("reference");
      if (item.hasReference) item.reference = bits(raw["reference"]);
      require(!item.value || !item.reference || item.value->size() == item.reference->size(),
              "reference width must match value width");
      if (raw.contains("changed")) {
        require(raw["changed"].is_boolean(), "changed must be boolean");
        item.changed = raw["changed"].get<bool>();
      }
      if (raw.contains("label")) {
        require(raw["label"].is_string(), "label must be text");
        item.label = raw["label"].get<std::string>();
      }
      next.push_back(std::move(item));
    }
    values = std::move(next);
    netValues = std::move(nextNets);
    selectedTime = std::move(nextTime);
    timeUnit = std::move(nextUnit);
    return true;
  } catch (const std::exception& e) {
    if (error) *error = e.what();
    return false;
  }
}

void SignalValueStore::clear() { values.clear(); netValues.clear(); selectedTime.clear(); timeUnit.clear(); }
const std::string& SignalValueStore::time() { return selectedTime; }
const std::string& SignalValueStore::unit() { return timeUnit; }

StyleAttrs SignalValueStore::netStyle(const Equipotential& net, const StyleAttrs& base) {
  StyleAttrs result = base;
  const Value* found = nullptr;
  for (const auto& item : values) {
    if (!matches(item.pin, net)) continue;
    if (found && (found->value != item.value || found->reference != item.reference)) {
      result.label = "conflicting value bindings";
      result.color = kPaperWireColor;
      return result;
    }
    found = &item;
  }
  if (!found) return result;
  const auto& item = *found;
  const std::string name = !base.label.empty() ? base.label : item.label;
  result.label = (name.empty() ? "" : name + " = ") + item.value.value_or("unavailable");
  if (item.hasReference) result.label += " (ref " + item.reference.value_or("unavailable") + ")";
  if (item.changed) result.label += " [changed]";
  if (binary(item.value) && binary(item.reference) && item.value != item.reference)
    result.color = DiagnosisStore::colorForSeverity(DiagnosisSeverity::Error);
  else if (!binary(item.value)) result.color = kPaperWireColor;
  return result;
}

bool SignalValueStore::hasNetValues() { return !netValues.empty(); }

std::optional<SignalValueStore::NetBit> SignalValueStore::netBit(
    const Equipotential& net, const InstancePath& driverPath, const std::string& driverNet) {
  if (netValues.empty()) return std::nullopt;
  if (auto found = lookUp(pathNames(driverPath), driverNet, trailingBit(driverNet))) return found;
  if (net.graph)
    for (const auto& node : net.graph->nodes)
      if (auto found = lookUp(pathNames(node.path), node.net, node.bit)) return found;
  for (const auto& term : net.terms)
    if (term.net)
      if (auto found = lookUp({}, *term.net, term.netBit)) return found;
  for (const auto& occurrence : net.occurrences) {
    if (!occurrence.term.net || occurrence.path.empty()) continue;
    auto design = pathNames(occurrence.path);
    design.pop_back();  // the pin's net is in the instance's parent
    if (auto found = lookUp(design, *occurrence.term.net, occurrence.term.netBit)) return found;
  }
  return std::nullopt;
}

std::string SignalValueStore::text(const std::string& bits) {
  if (bits.size() <= 1) return bits;
  std::string digits;
  for (size_t end = bits.size(); end > 0;) {
    const size_t begin = end >= 4 ? end - 4 : 0;
    int digit = 0;
    char odd = 0;  // the digit's X, Z or missing bit, X first
    for (size_t i = begin; i < end; ++i) {
      const char c = bits[i];
      if (c == '0' || c == '1') digit = digit * 2 + (c - '0');
      else if (c == 'X') odd = 'x';
      else if (odd != 'x') odd = c == 'Z' ? 'z' : '?';
    }
    digits += odd ? odd : "0123456789abcdef"[digit];
    end = begin;
  }
  return "0x" + std::string(digits.rbegin(), digits.rend());
}
