#include "SignalValueStore.h"

#include <algorithm>
#include <cctype>
#include <limits>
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
    for (const auto& raw : response["items"]) {
      require(raw.is_object(), "signal value item must be an object");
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
    selectedTime = std::move(nextTime);
    timeUnit = std::move(nextUnit);
    return true;
  } catch (const std::exception& e) {
    if (error) *error = e.what();
    return false;
  }
}

void SignalValueStore::clear() { values.clear(); selectedTime.clear(); timeUnit.clear(); }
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
