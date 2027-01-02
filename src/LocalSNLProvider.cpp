#include "LocalSNLProvider.h"
#include "Console.h"
#include "DirectionInference.h"
#include "NamePattern.h"
#include "Types.h"

#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <stdexcept>
#include <memory>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

// naja core
#include "NLUniverse.h"
#include "NLDB.h"
#include "NLDB0.h"
#include "NLLibrary.h"
// naja SNL
#include "SNLDesign.h"
#include "SNLScalarNet.h"
#include "SNLInstance.h"
#include "SNLInstTerm.h"
#include "SNLTerm.h"
#include "SNLBusTerm.h"
#include "SNLBusTermBit.h"
#include "SNLScalarTerm.h"
#include "SNLNetComponent.h"
#include "SNLBitNet.h"
#include "SNLBusNet.h"
#include "SNLBusNetBit.h"
#include "SNLDesignObject.h"
#include "SNLRTLInfos.h"
#include "SNLPath.h"
#include "SNLOccurrence.h"
#include "SNLEquipotential.h"
#include "SNLDesignModeling.h"
// naja formats
#include "SNLVRLConstructor.h"
#include "SNLSVConstructor.h"
#include "VHDLConstructor.h"
#include "SNLLibertyConstructor.h"
// naja serialization
// naja-if (Cap'n Proto) isn't part of naja's WebAssembly build.
#ifndef __EMSCRIPTEN__
#include "SNLCapnP.h"
#endif
#include "NajaVersion.h"
#include "NajaTextFile.h"

using json = nlohmann::json;
using namespace naja::NL;

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

// What a pin's direction is on the wire: naja's, or for a pin naja left
// Undefined (a cell a Verilog load made up for an unknown module) the one
// DirectionInference finds, "direction_status" "inferred" -- else Inout,
// "unknown". Mirrors wire_direction() in protocol.py.
struct WireDirection {
  int direction;       // 0 input, 1 output, 2 inout
  const char* status;  // nullptr: naja's own direction
};

// The inference is computed the first time an Undefined pin is sent, for
// the top handleRequest() set; dropped when the design changes or a viewer
// loads the root (resetDirectionInference()).
static const SNLDesign* g_directionTop = nullptr;
static const SNLDesign* g_inferredTop = nullptr;
static std::unique_ptr<DirectionInference> g_inference;

static void resetDirectionInference() {
  g_inference.reset();
  g_inferredTop = nullptr;
}

static WireDirection wireDirection(const SNLBitTerm* bt) {
  using E = SNLNetComponent::Direction::DirectionEnum;
  switch (static_cast<E>(bt->getDirection())) {
    case E::Input:  return {0, nullptr};
    case E::Output: return {1, nullptr};
    case E::InOut:  return {2, nullptr};
    default:        break;
  }
  if (!g_inference || g_inferredTop != g_directionTop) {
    g_inference = std::make_unique<DirectionInference>(g_directionTop);
    g_inferredTop = g_directionTop;
  }
  switch (g_inference->direction(bt)) {
    case DirectionInference::Inferred::Input:  return {0, "inferred"};
    case DirectionInference::Inferred::Output: return {1, "inferred"};
    default:                                   return {2, "unknown"};
  }
}

// A bus: its bits' direction when they all agree, else unknown.
static WireDirection wireDirection(const SNLBusTerm* bus) {
  std::optional<WireDirection> common;
  for (auto* bit : bus->getBits()) {
    const WireDirection w = wireDirection(bit);
    if (!common) { common = w; continue; }
    if (common->direction != w.direction || (common->status == nullptr) != (w.status == nullptr))
      return {2, "unknown"};
  }
  return common.value_or(WireDirection{2, "unknown"});
}

static WireDirection wireDirection(const SNLTerm* term) {
  if (auto* bus = dynamic_cast<const SNLBusTerm*>(term)) return wireDirection(bus);
  return wireDirection(static_cast<const SNLBitTerm*>(term));
}

static void setDirection(json& t, const WireDirection& w) {
  t["direction"] = w.direction;
  if (w.status) t["direction_status"] = w.status;
}

// The Properties tab's "Direction" (direction_label() in protocol.py).
static std::string directionLabel(const WireDirection& w) {
  if (!w.status) return toString(Direction(w.direction));
  if (std::string(w.status) == "unknown") return "Unknown";
  return std::string(toString(Direction(w.direction))) + " (inferred)";
}

// Sparse "blackbox" on an instance entry: "user" for a module the design
// declares with no contents, "unknown" for a cell no loaded library or
// source defines (blackbox_kind() in protocol.py).
static json& withBlackbox(json& entry, const SNLDesign* model) {
  if (model && model->isAutoBlackBox()) entry["blackbox"] = "unknown";
  else if (model && model->isUserBlackBox()) entry["blackbox"] = "user";
  return entry;
}

// The Properties tab's "Type" of an instance (instance_type_label() in protocol.py).
static const char* instanceTypeLabel(const SNLDesign* model) {
  if (!model) return "Hierarchical";
  if (model->isPrimitive()) return "Primitive";
  if (model->isAutoBlackBox()) return "Unknown cell";
  if (model->isUserBlackBox()) return "Black box";
  return "Hierarchical";
}

static std::string designName(const SNLDesign* d) {
  return d->getString();
}

// The instance's own name, "" for an anonymous one -- what protocol.py
// sends too (najaeda's getName()). Not getString(): that makes up a
// "<inst:id>"-style placeholder, which no request could name the instance
// by. The viewer shows anonymous instances by id (displayName() in Types.h)
// and addresses them by id_path.
static std::string instanceName(const SNLInstance* i) {
  return i->isUnnamed() ? std::string() : i->getName().getString();
}

// The instance a request names, root excluded: by "id_path" (instance ids,
// preferred: the only way to name an anonymous instance) or else by "path"
// (instance names). `chain` lists the instances from the top down;
// `design` is the design owning any terminal/net lookup there (the top
// design for an empty path, else the last instance's model). Mirrors
// protocol.py's resolve_request_path().
struct ResolvedInstancePath {
  bool                      ok = false;
  SNLDesign*                design = nullptr;
  std::vector<SNLInstance*> chain;
  SNLInstance* instance() const { return chain.empty() ? nullptr : chain.back(); }
};

static bool isInstanceIdJson(const json& v) {
  return v.is_number_integer() && v.get<long long>() >= 0;
}

static ResolvedInstancePath resolveRequestPath(SNLDesign* top, const json& req) {
  ResolvedInstancePath r;
  r.design = top;
  if (req.contains("id_path") && req["id_path"].is_array()) {
    for (const auto& seg : req["id_path"]) {
      if (!isInstanceIdJson(seg)) return {};
      auto* inst = r.design ? r.design->getInstance(static_cast<NLID::DesignObjectID>(seg.get<long long>()))
                            : nullptr;
      if (!inst) return {};
      r.chain.push_back(inst);
      r.design = inst->getModel();
    }
  } else if (req.contains("path") && req["path"].is_array()) {
    for (const auto& seg : req["path"]) {
      // "" never names an instance: anonymous ones need id_path.
      if (!seg.is_string() || seg.get<std::string>().empty()) return {};
      auto* inst = r.design ? r.design->getInstance(NLName(seg.get<std::string>())) : nullptr;
      if (!inst) return {};
      r.chain.push_back(inst);
      r.design = inst->getModel();
    }
  }
  r.ok = true;
  return r;
}

// "u1/<#3>/u2": the path for a human to read (the properties heading), same
// as displayPath() in Types.h and display_path() in protocol.py.
static std::string displayChain(const std::vector<SNLInstance*>& chain) {
  std::string out;
  for (size_t i = 0; i < chain.size(); ++i) {
    if (i) out += '/';
    auto name = instanceName(chain[i]);
    out += name.empty() ? "<#" + std::to_string(chain[i]->getID()) + ">" : name;
  }
  return out;
}

// Gate/cell function classification, from naja's own modeling of the cell
// (the truth table a Liberty `function` or an NLDB0 gate defines, and its
// sequential model) -- never from its name. A cell naja has no model for
// (e.g. gate-level Verilog loaded without Liberty) is Unknown and draws as
// the generic box. protocol.py's get_primitive_type() mirrors this, same as
// the rest of the wire protocol (see CLAUDE.md).
// The gate checks are only asked of a cell with exactly one output bit: a
// multi-output cell is never drawn as a gate, but a half or full adder is
// recognized. Canonical word-level bitwise gates, muxes and other NLDB0
// operators are recognized at any width.
static size_t countOutputBits(const SNLDesign* model) {
  size_t count = 0;
  for (auto* term : model->getBitTerms()) {
    if (term->getDirection() != SNLTerm::Direction::Input) ++count;
  }
  return count;
}

// A sequential cell with a scan input and a scan enable (naja's term roles,
// e.g. Liberty's nextstate_type): drawn as a mux feeding the flop.
static bool hasScanMux(const SNLDesign* model) {
  using Role = SNLDesignModeling::SNLTermRole;
  bool scanInput = false, scanEnable = false;
  for (auto* term : model->getBitTerms()) {
    const auto role = SNLDesignModeling::getTermRole(term);
    scanInput  = scanInput  || role == Role::ScanInput;
    scanEnable = scanEnable || role == Role::ScanEnable;
  }
  return scanInput && scanEnable;
}

// The half or full adder a cell is (both its truth tables together), if any.
static std::optional<SNLDesignModeling::AdderCell> adderCell(const SNLDesign* model) {
  if (!model || !model->isPrimitive()) return std::nullopt;
  return SNLDesignModeling::getAdderCell(model);
}

static PrimitiveType computePrimitiveType(const SNLDesign* model) {
  if (!model) return PrimitiveType::Unknown;
  if (NLDB0::isAssign(model)) return PrimitiveType::Assign;
  if (SNLDesignModeling::isSequential(model))
    return hasScanMux(model) ? PrimitiveType::ScanDff : PrimitiveType::Dff;
  if (NLDB0::isAddSub(model))
    return NLDB0::isSubtract(model) ? PrimitiveType::Sub : PrimitiveType::Add;
  if (NLDB0::isMultiply(model)) return PrimitiveType::Mul;
  if (NLDB0::isShift(model)) {
    const auto shift = NLDB0::getShiftSignature(model);
    if (!shift.right) return PrimitiveType::Shl;
    return shift.arithmetic ? PrimitiveType::Ashr : PrimitiveType::Shr;
  }
  if (NLDB0::isCompare(model))
    return NLDB0::isEquality(model) ? PrimitiveType::Eq : PrimitiveType::Lt;
  if (NLDB0::isDivMod(model)) return PrimitiveType::DivMod;
  if (SNLDesignModeling::isMux(model)) return PrimitiveType::Mux;
  if (auto adder = adderCell(model))
    return adder->kind == SNLDesignModeling::AdderCell::Kind::HalfAdder ? PrimitiveType::HalfAdder
                                                                       : PrimitiveType::FullAdder;
  if (NLDB0::isWordBitwiseGate(model)) {
    const auto kind = NLDB0::getWordBitwiseGateType(model).getString();
    return kind == "not" ? PrimitiveType::Inv : primitiveTypeFromString(kind);
  }
  if (countOutputBits(model) != 1) return PrimitiveType::Unknown;
  if (SNLDesignModeling::isConst0(model)) return PrimitiveType::Tie0;
  if (SNLDesignModeling::isConst1(model)) return PrimitiveType::Tie1;
  if (SNLDesignModeling::isInv(model))  return PrimitiveType::Inv;
  if (SNLDesignModeling::isBuf(model))  return PrimitiveType::Buf;
  // AND/NAND/OR/NOR with some inputs inverted (the bubbles: "inverted" on
  // those terms, see bitTermJson()), in the form the cell's Liberty
  // function was written in when naja recorded one (so !(!A*!B) stays a
  // NAND with two bubbles rather than an OR), else the truth table's
  // fewest-bubbles form. Asked before the strict checks, which would take
  // such a cell's plain equivalent. Two to six inputs; wider gates fall
  // through to the strict checks below.
  if (auto gate = SNLDesignModeling::getInvertedInputGate(model)) {
    using Gate = SNLTruthTable::GenericType;
    switch (gate->type) {
      case Gate::AND:  return PrimitiveType::And;
      case Gate::NAND: return PrimitiveType::Nand;
      case Gate::OR:   return PrimitiveType::Or;
      case Gate::NOR:  return PrimitiveType::Nor;
      default: break;
    }
  }
  if (SNLDesignModeling::isAnd(model))  return PrimitiveType::And;
  if (SNLDesignModeling::isNand(model)) return PrimitiveType::Nand;
  if (SNLDesignModeling::isOr(model))   return PrimitiveType::Or;
  if (SNLDesignModeling::isNor(model))  return PrimitiveType::Nor;
  if (SNLDesignModeling::isXor(model))  return PrimitiveType::Xor;
  if (SNLDesignModeling::isXnor(model)) return PrimitiveType::Xnor;
  return PrimitiveType::Unknown;
}

static bool hasVisiblePrimitiveInstances(const SNLDesign* d) {
  for (auto* inst : d->getPrimitiveInstances()) {
    auto* model = inst->getModel();
    if (!(model && NLDB0::isAssign(model))) {
      return true;
    }
  }
  return false;
}

// True if this design has any sub-instances (primitive or not) worth showing
// in a nested hierarchical schematic box — drives the client's expand glyph.
static bool computeHasAnySubInstances(const SNLDesign* d) {
  if (!d->getNonPrimitiveInstances().empty()) return true;
  return hasVisiblePrimitiveInstances(d);
}

// What a pin's or an occurrence's entry says that depends only on the model.
// Each takes a scan of all the model's pins (or instances), and a reply has
// an entry per pin: found again for each, a module with thousands of pins
// costs their number squared. So each is found once per request, and dropped
// with it (ModelFactsScope): the design may be edited between two requests.
// Mirrors _ModelFacts in protocol.py.
struct ModelFacts {
  PrimitiveType primitiveType = PrimitiveType::Unknown;
  bool          hasSubInstances = false;
  size_t        bitTermCount = 0;
  // The pins drawn with a bubble: inputs the gate inverts, an adder cell's
  // complemented sum or carry.
  std::unordered_set<const SNLBitTerm*> inverted;
  // A mux's inputs, as sent in "role": its select, or the data it passes
  // when the select is 0 or 1 -- from the cell's function, whatever the
  // order or names of its pins.
  std::unordered_map<const SNLBitTerm*, const char*> muxRoles;
};

static ModelFacts computeModelFacts(const SNLDesign* model) {
  ModelFacts facts;
  facts.primitiveType   = computePrimitiveType(model);
  facts.hasSubInstances = computeHasAnySubInstances(model);
  facts.bitTermCount    = model->getBitTerms().size();
  if (const auto gate = SNLDesignModeling::getInvertedInputGate(model))
    facts.inverted.insert(gate->invertedInputs.begin(), gate->invertedInputs.end());
  if (const auto adder = adderCell(model)) {
    if (adder->sumInverted)   facts.inverted.insert(adder->sum);
    if (adder->carryInverted) facts.inverted.insert(adder->carry);
  }
  if (model->isPrimitive() && !SNLDesignModeling::isSequential(model)) {
    if (const auto mux = SNLDesignModeling::getMuxInputs(model)) {
      facts.muxRoles.emplace(mux->select, "mux_select");
      for (auto* bit : mux->data0) facts.muxRoles.emplace(bit, "mux_data0");
      for (auto* bit : mux->data1) facts.muxRoles.emplace(bit, "mux_data1");
    }
  }
  return facts;
}

using ModelFactsCache = std::unordered_map<const SNLDesign*, ModelFacts>;
static ModelFactsCache* g_modelFacts = nullptr;  // the request's being answered

// Held while a request is answered. Requests nest: a reply's handler may
// send the next one.
class ModelFactsScope {
  public:
    ModelFactsScope() : outer_(g_modelFacts) { g_modelFacts = &cache_; }
    ~ModelFactsScope() { g_modelFacts = outer_; }
    ModelFactsScope(const ModelFactsScope&) = delete;
    ModelFactsScope& operator=(const ModelFactsScope&) = delete;

  private:
    ModelFactsCache  cache_;
    ModelFactsCache* outer_;
};

static const ModelFacts& modelFacts(const SNLDesign* model) {
  auto it = g_modelFacts->find(model);
  if (it == g_modelFacts->end()) it = g_modelFacts->emplace(model, computeModelFacts(model)).first;
  return it->second;
}

static PrimitiveType getPrimitiveType(const SNLDesign* model) {
  return model ? modelFacts(model).primitiveType : PrimitiveType::Unknown;
}

static bool hasAnySubInstances(const SNLDesign* d) {
  return d && modelFacts(d).hasSubInstances;
}

// Anonymous scalar constant nets (1'b0/1'b1 tie-offs, e.g. an unconnected
// input naja ties off implicitly) are structural noise, not user-authored
// signals -- filtered out of both has_nets and the Nets tree listing, same
// spirit as hasVisiblePrimitiveInstances() filtering isAssign() primitives.
// Named or bus constants are left alone: a name means someone authored it,
// and a bus is shown as a whole even if every bit happens to be tied.
static bool isAnonymousConstantNet(const SNLNet* n) {
  return n->isUnnamed() and (n->isConstant0() or n->isConstant1()) and
         not dynamic_cast<const SNLBusNet*>(n);
}

// A bit net's structural constant value: what an Assign0/Supply0 ("0"),
// Assign1/Supply1 ("1"), AssignX ("x") or AssignZ ("z") net drives; "" for
// an ordinary net (or none). naja's net type, never a name or a sampled
// value. Mirrors protocol.py's net_constant().
static const char* typeConstant(const SNLNet::Type& t) {
  if (t.isConst0()) return "0";
  if (t.isConst1()) return "1";
  if (t.isConstX()) return "x";
  if (t.isConstZ()) return "z";
  return "";
}

static const char* netConstant(const SNLBitNet* n) {
  return n ? typeConstant(n->getType()) : "";
}

// Test the net at the pin, before traversing assigns or hierarchy.
static void setInlineConstant(json& pin, const SNLInstTerm* it) {
  if (!it || pin.value("direction", 2) != 0) return;
  auto* net = dynamic_cast<const SNLScalarNet*>(it->getNet());
  if (net && net->isUnnamed() && net->isAssignConstant())
    pin["inline_constant"] = netConstant(net);
}

// naja's summary of an equipotential: the value its constant nets drive,
// "" when it has none or they disagree (protocol.py's
// equipotential_constant()).
static const char* equipotentialConstant(const SNLEquipotential& e) {
  if (e.isConst0()) return "0";
  if (e.isConst1()) return "1";
  if (e.isConstX()) return "x";
  if (e.isConstZ()) return "z";
  return "";
}

// A net every bit of which is on a term of its design: a port's net, which
// the selection panel lists as the port rather than again as a net. A bus
// with only some bits on ports isn't one (its other bits are internal).
// Mirrors protocol.py's is_port_net().
static bool isPortNet(const SNLNet* n) {
  if (auto* bus = dynamic_cast<const SNLBusNet*>(n)) {
    for (auto* bit : bus->getBits())
      if (bit->getBitTerms().empty()) return false;
    return true;
  }
  auto* bit = dynamic_cast<const SNLBitNet*>(n);
  return bit && !bit->getBitTerms().empty();
}

static bool hasVisibleNets(const SNLDesign* d) {
  for (auto* net : d->getNets()) {
    if (!isAnonymousConstantNet(net)) return true;
  }
  return false;
}

static std::string termName(const SNLTerm* t) {
  // getName() returns the plain base name with no "[bit]" suffix — the
  // client appends that itself from the separate "bit" field, so using
  // getString() here would double the brackets for bus bit terms.
  // An unnamed term (naja's gates for SystemVerilog operators) is sent as
  // "", like an anonymous instance and like protocol.py: the viewer shows
  // it by id (displayTermName() in Types.h).
  return t->getName().getString();
}

// naja's term role as sent in "role", or nullptr for a data pin
// (DataInput, DataOutput, or no role set: Other). Kept in step with
// _TERM_ROLE_NAMES in protocol.py.
static const char* termRoleName(SNLDesignModeling::SNLTermRole role) {
  using Role = SNLDesignModeling::SNLTermRole;
  switch (role) {
    case Role::Clock:              return "clock";
    case Role::DataInput:          return "data_input";
    case Role::AsyncReset:         return "async_reset";
    case Role::AsyncSet:           return "async_set";
    case Role::SyncReset:          return "sync_reset";
    case Role::SyncSet:            return "sync_set";
    case Role::Enable:             return "enable";
    case Role::MemoryReadAddress:  return "memory_read_address";
    case Role::MemoryReadData:     return "memory_read_data";
    case Role::MemoryWriteAddress: return "memory_write_address";
    case Role::MemoryWriteData:    return "memory_write_data";
    case Role::MemoryWriteEnable:  return "memory_write_enable";
    case Role::ScanInput:          return "scan_input";
    case Role::ScanEnable:         return "scan_enable";
    case Role::AsyncLoad:          return "async_load";
    case Role::AsyncLoadData:      return "async_load_data";
    default:                       return nullptr;
  }
}

// A mux's input pin as sent in "role" (ModelFacts::muxRoles); nullptr for
// any other pin. mux_pin_role() in protocol.py.
static const char* muxPinRole(const SNLBitTerm* term) {
  if (term->getDirection() != SNLTerm::Direction::Input) return nullptr;
  const auto& roles = modelFacts(term->getDesign()).muxRoles;
  const auto it = roles.find(term);
  return it == roles.end() ? nullptr : it->second;
}
static const char* muxPinRole(const SNLInstTerm* term) { return muxPinRole(term->getBitTerm()); }

// Only sent when set, like "clock": a pin naja gives a role other than
// DataOutput (fanout summaries grouped by role; "data_input" puts a scan
// flop's data pin on its mux, see scanPinGroup()), else a mux's input.
template <typename Term>
static void setTermRole(json& t, const Term* term) {
  const char* role = termRoleName(SNLDesignModeling::getTermRole(term));
  if (!role) role = muxPinRole(term);
  if (role) t["role"] = role;
  else t.erase("role");
}

// Whether a pin is drawn with a bubble (ModelFacts::inverted).
// is_inverted_pin() in protocol.py.
static bool isInvertedPin(const SNLBitTerm* term) {
  return modelFacts(term->getDesign()).inverted.count(term) != 0;
}

// Build a bit-term JSON node (shared by terms and occurrence entries).
static json bitTermJson(const SNLBitTerm* bt) {
  json t = {
    {"name",      termName(bt)},
    {"child_id",  static_cast<unsigned>(bt->getID())}
  };
  setDirection(t, wireDirection(bt));
  if (auto* btb = dynamic_cast<const SNLBusTermBit*>(bt))
    t["bit"] = static_cast<int>(btb->getBit());
  // Only sent when set: marks a flip-flop's clock pin (see drawDffInstance).
  if (SNLDesignModeling::isClock(bt)) t["clock"] = true;
  // Only sent when set: a pin drawn with a bubble (getPrimitiveType()).
  if (isInvertedPin(bt)) t["inverted"] = true;
  setTermRole(t, bt);
  return t;
}

// Whether a pin is the only thing on its net (no net counts too). A
// constant net drives it: it's not alone.
static bool aloneOnNet(const SNLNetComponent* c) {
  auto* net = c ? c->getNet() : nullptr;
  if (!net) return true;
  if (*netConstant(dynamic_cast<const SNLBitNet*>(net))) return false;
  size_t n = 0;
  for (auto* comp : net->getComponents()) {
    (void)comp;
    if (++n > 1) return false;
  }
  return true;
}

// A pin whose equipotential would hold only itself: alone on its net
// outside the instance (`inst`; none for a top-level port) and inside it
// (a primitive has no net inside). Conservative: a pin whose net goes up
// through a port is counted connected, even if nothing is there either,
// so a pin is never marked unconnected wrongly.
static bool isUnconnectedPin(const SNLInstance* inst, const SNLBitTerm* bt) {
  if (inst && !aloneOnNet(inst->getInstTerm(bt))) return false;
  return aloneOnNet(bt);
}

// Every pin of a design, bus terms expanded bit by bit ("data[3]", with
// "bit" set) so each gets its own schematic pin. With `connectivity`,
// pins of `inst` (or, for none, the design's own ports) that nothing else
// is connected to carry "unconnected": true (isUnconnectedPin()), so the
// viewer draws their no-connect cross at once. Same as protocol.py's
// bit_terms_json().
static json allBitTermsJson(const SNLDesign* design, bool connectivity = false,
                            const SNLInstance* inst = nullptr) {
  json terms = json::array();
  auto mark = [&](json& t, const SNLBitTerm* bt) {
    if (connectivity && isUnconnectedPin(inst, bt)) t["unconnected"] = true;
    if (connectivity && inst) setInlineConstant(t, inst->getInstTerm(bt));
  };
  for (auto* term : design->getTerms()) {
    if (auto* bus = dynamic_cast<SNLBusTerm*>(term)) {
      int lo = std::min(static_cast<int>(bus->getLSB()),
                        static_cast<int>(bus->getMSB()));
      int hi = std::max(static_cast<int>(bus->getLSB()),
                        static_cast<int>(bus->getMSB()));
      for (int b = lo; b <= hi; ++b) {
        if (auto* bit = bus->getBit(b)) {
          json t = bitTermJson(bit);
          // Append the bit index to the name for display ("data[3]"),
          // but keep the "bit" field so the client can build requests.
          if (t.contains("bit")) {
            t["name"] = t["name"].get<std::string>() +
                        "[" + std::to_string(t["bit"].get<int>()) + "]";
          }
          mark(t, bit);
          terms.push_back(std::move(t));
        }
      }
    } else if (auto* st = dynamic_cast<SNLBitTerm*>(term)) {
      json t = bitTermJson(st);
      mark(t, st);
      terms.push_back(std::move(t));
    }
  }
  return terms;
}

// ---------------------------------------------------------------------------
// Source references (see docs/source_information.md)
// ---------------------------------------------------------------------------
// naja keeps, per object, an optional *declaration* (where the object is
// written in the loaded input: a gate's line in the netlist, an instance's
// instantiation, a design's definition) and ordered *origins* (where it came
// from upstream, e.g. Yosys `src` RTL lines), each qualified by provider,
// language and representation ("" = unknown, never guessed). Older frontends
// only fill the unclassified legacy slot (getSourceLoc()), sent as role
// "legacy" when the object has no typed reference. Mirrors protocol.py's
// object_sources().

static json sourceRangeJson(const SNLSourceLoc& loc) {
  return json{
    {"file",       loc.file.getString()},
    {"line",       loc.line},
    {"column",     loc.column},
    {"end_line",   loc.endLine},
    {"end_column", loc.endColumn}
  };
}

static json sourceReferenceJson(const std::string& role, const SNLSourceReference& ref,
                                std::optional<size_t> index = std::nullopt) {
  json entry = sourceRangeJson(ref.range);
  entry["role"]           = role;
  entry["provider"]       = ref.provider.getString();
  entry["language"]       = ref.language.getString();
  entry["representation"] = ref.representation.getString();
  if (index) entry["index"] = *index;
  return entry;
}

// The source entries of one design object or design: its declaration, its
// origins in order, or else its legacy location.
template <class T>
static json objectSources(const T* obj) {
  json entries = json::array();
  auto* infos = obj ? obj->getRTLInfos() : nullptr;
  if (!infos) return entries;
  if (const auto& declaration = infos->getSourceDeclaration())
    entries.push_back(sourceReferenceJson("declaration", *declaration));
  const auto& origins = infos->getSourceOrigins();
  for (size_t i = 0; i < origins.size(); ++i)
    entries.push_back(sourceReferenceJson("origin", origins[i], i));
  if (entries.empty() && infos->hasSourceLoc()) {
    json entry = sourceRangeJson(*infos->getSourceLoc());
    entry["role"] = "legacy";
    entry["provider"] = entry["language"] = entry["representation"] = "";
    entries.push_back(std::move(entry));
  }
  return entries;
}

template <class T>
static bool hasSources(const T* obj) {
  auto* infos = obj ? obj->getRTLInfos() : nullptr;
  return infos && (infos->hasSourceReferences() || infos->hasSourceLoc());
}

// An instance's has_sources flag: its own references, or its model's
// definition (listed after them as "model_declaration").
static bool instanceHasSources(const SNLInstance* inst) {
  auto* model = inst->getModel();
  auto* modelInfos = model ? model->getRTLInfos() : nullptr;
  return hasSources(inst) || (modelInfos && modelInfos->getSourceDeclaration());
}

// A bus row offers its sources if the bus or any of its bits has some (a bit
// row inherits the flag; a bit with none of its own shows the bus's).
template <class Bus>
static bool busHasSources(const Bus* bus) {
  if (hasSources(bus)) return true;
  for (auto* bit : bus->getBits())
    if (hasSources(bit)) return true;
  return false;
}

// Only sent when set, like "clock".
static json& withSources(json& entry, bool flag) {
  if (flag) entry["has_sources"] = true;
  return entry;
}

// Find a design matching {dbId, libId, designId}.
static SNLDesign* findDesign(unsigned dbId, unsigned libId, unsigned designId) {
  return NLUniverse::get()->getSNLDesign(NLID::DesignReference(
      static_cast<NLID::DBID>(dbId), static_cast<NLID::LibraryID>(libId),
      static_cast<NLID::DesignID>(designId)));
}

static void dumpDB() {
  std::function<void(NLLibrary*, int)> dumpLib = [&](NLLibrary* lib, int indent) {
    std::string pad(indent * 2, ' ');
    Console::Log(pad + "lib id=" + std::to_string(lib->getID()) +
                 " name=" + lib->getString());
    for (auto* d : lib->getSNLDesigns())
      Console::Log(pad + "  design id=" + std::to_string(d->getID()) +
                   " name=" + d->getString() +
                   " terms=" + std::to_string(d->getTerms().size()));
    for (auto* sub : lib->getLibraries()) dumpLib(sub, indent + 1);
  };
  for (auto* db : NLUniverse::get()->getDBs()) {
    Console::Log("DB id=" + std::to_string(db->getID()));
    for (auto* lib : db->getLibraries()) dumpLib(lib, 1);
  }
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

LocalSNLProvider::LocalSNLProvider() {
  if (!NLUniverse::get()) NLUniverse::create();
}

LocalSNLProvider::~LocalSNLProvider() {
  // SNL does not expose a public API to remove individual DBs;
  // the universe and its DBs are released when the process exits.
}

void LocalSNLProvider::on_open(std::function<void()> cb)                    { openCb_  = std::move(cb); }
void LocalSNLProvider::on_message(std::function<void(const std::string&)> cb){ msgCb_   = std::move(cb); }
void LocalSNLProvider::on_close(std::function<void()> cb)                   { closeCb_ = std::move(cb); }
void LocalSNLProvider::on_error(std::function<void(const std::string&)> cb)  { errCb_   = std::move(cb); }

void LocalSNLProvider::start() {
  Console::Log("LocalSNLProvider: starting in standalone mode");
  if (openCb_) openCb_();
}

void LocalSNLProvider::send(const std::string& msg) { handleRequest(msg); }

void LocalSNLProvider::setDB(NLDB* db) {
  db_ = db;
  loadedAt_ = std::filesystem::file_time_type::clock::now();
  resetDirectionInference();
}

// ---------------------------------------------------------------------------
// DB management
// ---------------------------------------------------------------------------

NLDB* LocalSNLProvider::freshDB() {
  db_ = nullptr; // old DB remains in universe; SNL has no public single-DB removal API
  loadedAt_ = std::filesystem::file_time_type::clock::now();  // a design is being loaded
  return NLDB::create(NLUniverse::get());
}

void LocalSNLProvider::findAndSetTop() {
  // Collect designs referenced by non-primitive instances
  std::set<SNLDesign*> instantiated;
  for (auto* lib : db_->getLibraries()) {
    for (auto* design : lib->getSNLDesigns()) {
      if (design->isPrimitive()) continue;
      for (auto* inst : design->getNonPrimitiveInstances())
        instantiated.insert(inst->getModel());
    }
  }

  // First non-primitive design not instantiated by anything else is the top
  for (auto* lib : db_->getLibraries()) {
    if (lib->isPrimitives()) continue;
    for (auto* design : lib->getSNLDesigns()) {
      if (design->isPrimitive()) continue;
      if (!instantiated.count(design)) {
        db_->setTopDesign(design);
        Console::Log("Top design: " + designName(design));
        return;
      }
    }
  }
  Console::Error("LocalSNLProvider: could not determine top design");
}

bool LocalSNLProvider::setTopByName(const std::string& name) {
  for (auto* lib : db_->getLibraries()) {
    if (lib->isPrimitives()) continue;
    for (auto* design : lib->getSNLDesigns()) {
      if (design->isPrimitive()) continue;
      if (designName(design) == name) {
        db_->setTopDesign(design);
        Console::Log("Top design (explicit): " + name);
        return true;
      }
    }
  }
  Console::Error("LocalSNLProvider: requested top module not found: " + name);
  return false;
}

// ---------------------------------------------------------------------------
// Loading
// ---------------------------------------------------------------------------

bool LocalSNLProvider::runLoad(const std::string& what, const std::function<void()>& body) {
  NLDB* previous = db_;
  const auto previousLoadedAt = loadedAt_;
  try {
    body();
    return true;
  } catch (const naja::NajaCancelled&) {
    Console::Warn(what + " cancelled" + (previous ? ": the design loaded before is kept" : ""));
  } catch (const std::exception& e) {
    Console::Error(what + " failed: " + e.what());
  }
  // The half-built DB stays in the universe (no public single-DB removal),
  // unused; the one before is whole.
  db_ = previous;
  loadedAt_ = previousLoadedAt;
  return false;
}

bool LocalSNLProvider::loadSNL(const std::string& path) {
  Console::Log("LocalSNLProvider: loading SNL from " + path);
#ifdef __EMSCRIPTEN__
  Console::Error("Loading naja-if: not available in the browser");
  return false;
#else
  return runLoad("Loading naja-if", [&] {
    SNLCapnP::LoadingConfiguration config;
    config.progress = progress_;
    db_ = nullptr; // old DB remains in universe (no public removal API)
    db_ = SNLCapnP::load(std::filesystem::path(path), config);
    loadedAt_ = std::filesystem::file_time_type::clock::now();
    if (!db_->getTopDesign())
      findAndSetTop();
    Console::Log("LocalSNLProvider: SNL loaded");
  });
#endif
}

void LocalSNLProvider::loadLiberty(const std::vector<std::string>& libertyFiles) {
  if (libertyFiles.empty()) return;
  auto* primLib = NLLibrary::create(db_, NLLibrary::Type::Primitives, NLName("primitives"));
  SNLLibertyConstructor libCtor(primLib);
  libCtor.setProgressCallback(progress_);
  std::vector<std::filesystem::path> paths(libertyFiles.begin(), libertyFiles.end());
  libCtor.construct(paths);
}

// After a failed Verilog/SystemVerilog/VHDL load without unknown designs allowed:
// the likeliest cause is a cell nothing defines, so say how to load anyway.
static bool hintUnknownDesigns(bool loaded, bool allowUnknownDesigns) {
  if (!loaded && !allowUnknownDesigns)
    Console::Log("If the design uses cells no loaded file defines, pass --allow-unknown-designs "
                 "(File > Open: Allow unknown cells) to load them as unknown cells");
  return loaded;
}

bool LocalSNLProvider::loadVerilog(
    const std::vector<std::string>& verilogFiles,
    const std::vector<std::string>& libertyFiles,
    bool yosysSourceAttributes,
    bool allowUnknownDesigns)
{
  Console::Log("LocalSNLProvider: loading Verilog (" +
               std::to_string(verilogFiles.size()) + " files, " +
               std::to_string(libertyFiles.size()) + " liberty)");
  return hintUnknownDesigns(runLoad("Loading Verilog", [&] {
    db_ = freshDB();
    loadLiberty(libertyFiles);

    auto* userLib = NLLibrary::create(db_, NLName("work"));
    SNLVRLConstructor::Config cfg;
    cfg.blackboxUnknownModules_ = allowUnknownDesigns;
    cfg.yosysSourceAttributes_  = yosysSourceAttributes;
    SNLVRLConstructor vrlCtor(userLib);
    vrlCtor.config_ = cfg;
    vrlCtor.setProgressCallback(progress_);
    std::vector<std::filesystem::path> paths(verilogFiles.begin(), verilogFiles.end());
    vrlCtor.construct(paths);

    findAndSetTop();
    Console::Log("LocalSNLProvider: Verilog loaded");
  }), allowUnknownDesigns);
}

// Heuristic: does this path look like a manifest/command file (as opposed to
// an .sv/.v source) rather than a real SystemVerilog source file? Beyond the
// standard "-f"/"-flist" extensions, EDA flows commonly name these files
// after the "-F" convention with no fixed extension (e.g. "Flist.cva6",
// "sources.flist", "filelist.txt"), so we also match on the "flist" substring
// appearing anywhere in the filename.
static bool looksLikeFlist(const std::filesystem::path& p) {
  auto ext = p.extension().string();
  if (ext == ".f" || ext == ".flist") return true;
  std::string name = p.filename().string();
  std::transform(name.begin(), name.end(), name.begin(),
                  [](unsigned char c) { return std::tolower(c); });
  return name.find("flist") != std::string::npos;
}

bool LocalSNLProvider::loadSystemVerilog(const std::vector<std::string>& sources,
                                         const std::string& topModule,
                                         const std::vector<std::string>& libertyFiles,
                                         bool allowUnknownDesigns,
                                         const std::string& flist,
                                         const std::vector<std::string>& defines) {
  Console::Log("LocalSNLProvider: loading SystemVerilog (" +
               std::to_string(sources.size()) + " source entries, " +
               std::to_string(libertyFiles.size()) + " liberty)");
  return hintUnknownDesigns(runLoad("Loading SystemVerilog", [&] {
    db_ = freshDB();
    loadLiberty(libertyFiles);

    // Pass .sv/.v files through directly; hand manifest/command files
    // ("-f"/"-flist"/"Flist.*"-style paths) to slang's own "-f" command-file
    // reader, which natively supports nested "-F" includes, "+incdir+",
    // comments, and "${VAR}" environment variable expansion -- all of which
    // real-world manifests (e.g. CVA6's Flist.cva6) rely on.
    std::vector<std::filesystem::path> paths;
    // "--top" is forwarded to slang's own driver just like "-f" above (both
    // are raw argv tokens to slang, not filesystem paths); this forces the
    // requested module as elaboration root instead of leaving slang -- and
    // findAndSetTop()'s post-hoc heuristic -- to guess it from whatever ends
    // up uninstantiated, which picks the wrong design on multi-root flists.
    if (!topModule.empty()) {
      Console::Log("Forcing SystemVerilog top module: " + topModule);
      paths.emplace_back("--top");
      paths.emplace_back(topModule);
    }
    for (const auto& s : sources) {
      std::filesystem::path p(s);
      if (looksLikeFlist(p)) {
        Console::Log("Loading as flist (-f): " + p.string());
        paths.emplace_back("-f");
      }
      paths.push_back(p);
    }
    if (!flist.empty()) {
      paths.emplace_back("-f");
      paths.emplace_back(flist);
    }

    auto* userLib = NLLibrary::create(db_, NLName("work"));
    SNLSVConstructor svCtor(userLib);
    svCtor.setProgressCallback(progress_);
    // No report file in the current directory: the diagnostics are logged,
    // so they reach the Log tab.
    SNLSVConstructor::ConstructOptions options;
    options.diagnosticsReportPath.reset();
    options.blackboxUnknownModules = allowUnknownDesigns;
    options.preprocessorDefines = defines;
    svCtor.construct(paths, options);

    if (topModule.empty() || !setTopByName(topModule)) {
      findAndSetTop();
    }
    Console::Log("LocalSNLProvider: SystemVerilog loaded (" +
                 std::to_string(paths.size()) + " files)");
  }), allowUnknownDesigns);
}

// NAME=VALUE each, as VHDLConstructor takes them. naja itself refuses two
// names differing only in case.
static std::map<std::string, std::string> parseGenerics(const std::vector<std::string>& generics) {
  std::map<std::string, std::string> parsed;
  for (const auto& generic : generics) {
    const auto eq = generic.find('=');
    if (eq == std::string::npos || eq == 0)
      throw std::runtime_error("a generic is NAME=VALUE, got " + generic);
    if (!parsed.emplace(generic.substr(0, eq), generic.substr(eq + 1)).second)
      throw std::runtime_error("generic given twice: " + generic.substr(0, eq));
  }
  return parsed;
}

bool LocalSNLProvider::loadVHDL(const std::vector<std::string>& files,
                                const std::string& topEntity,
                                const std::vector<std::string>& libertyFiles,
                                bool allowUnknownDesigns,
                                const std::vector<std::string>& generics) {
  Console::Log("LocalSNLProvider: loading VHDL (" + std::to_string(files.size()) + " files, " +
               std::to_string(libertyFiles.size()) + " liberty)");
  return hintUnknownDesigns(runLoad("Loading VHDL", [&] {
    db_ = freshDB();
    loadLiberty(libertyFiles);
    std::vector<std::filesystem::path> paths(files.begin(), files.end());
    auto* userLib = NLLibrary::create(db_, NLName("work"));
    // No report file in the current directory, as for SystemVerilog: the
    // diagnostics are logged, so they reach the Log tab.
    VHDLConstructor::ConstructOptions options;
    options.diagnosticsReportPath.reset();
    options.blackboxUnknownComponents = allowUnknownDesigns;
    options.generics = parseGenerics(generics);
    VHDLConstructor vhdlCtor(userLib, options);
    vhdlCtor.setProgressCallback(progress_);
    if (auto* top = vhdlCtor.constructFiles(paths, topEntity)) {
      db_->setTopDesign(top);
      Console::Log("Top design: " + designName(top));
    } else {
      findAndSetTop();
    }
    Console::Log("LocalSNLProvider: VHDL loaded (" + std::to_string(paths.size()) + " files)");
  }), allowUnknownDesigns);
}

// ---------------------------------------------------------------------------
// Request dispatch
// ---------------------------------------------------------------------------

void LocalSNLProvider::handleRequest(const std::string& jsonRequest) {
  if (!msgCb_) return;
  // A load on another thread is replacing the DB (setLoading()).
  if (loading_) { ++dropped_; return; }

  json req;
  try { req = json::parse(jsonRequest); }
  catch (...) {
    Console::Error("LocalSNLProvider: bad JSON: " + jsonRequest);
    return;
  }

  std::string request = req.value("request", "");
  const ModelFactsScope modelFactsScope;
  g_directionTop = db_ ? db_->getTopDesign() : nullptr;

  if (request == "load_root") {
    // A viewer starting over: infer again, in case the design was edited.
    resetDirectionInference();
    msgCb_(buildRootResponse());
  } else if (request == "load_instances" || request == "load_primitives") {
    unsigned guiId = req.value("gui_id", 0u);
    unsigned dbId = 0, libId = 0, designId = 0;
    if (req.contains("design_ref")) {
      dbId     = req["design_ref"].value("db_id",      0u);
      libId    = req["design_ref"].value("library_id", 0u);
      designId = req["design_ref"].value("design_id",  0u);
    }
    msgCb_(buildInstancesResponse(guiId, dbId, libId, designId,
                                  request == "load_primitives"));
  } else if (request == "load_terms") {
    unsigned guiId = req.value("gui_id", 0u);
    unsigned dbId = 0, libId = 0, designId = 0;
    if (req.contains("design_ref")) {
      dbId     = req["design_ref"].value("db_id",      0u);
      libId    = req["design_ref"].value("library_id", 0u);
      designId = req["design_ref"].value("design_id",  0u);
    }
    msgCb_(buildTermsResponse(guiId, dbId, libId, designId));
  } else if (request == "load_nets") {
    unsigned guiId = req.value("gui_id", 0u);
    unsigned dbId = 0, libId = 0, designId = 0;
    if (req.contains("design_ref")) {
      dbId     = req["design_ref"].value("db_id",      0u);
      libId    = req["design_ref"].value("library_id", 0u);
      designId = req["design_ref"].value("design_id",  0u);
    }
    msgCb_(buildNetsResponse(guiId, dbId, libId, designId));
  } else if (request == "load_equipotential") {
    msgCb_(buildEquipotentialResponse(req));
  } else if (request == "trace_driver") {
    msgCb_(buildTraceDriverResponse(req));
  } else if (request == "trace_path") {
    msgCb_(buildTracePathResponse(req));
  } else if (request == "expand_instance_terms") {
    msgCb_(buildExpandInstanceTermsResponse(req));
  } else if (request == "load_instance_view") {
    msgCb_(buildInstanceViewResponse(req));
  } else if (request == "get_sources") {
    msgCb_(buildSourcesResponse(req));
  } else if (request == "get_source_ranges") {
    msgCb_(buildSourceRangesResponse(req));
  } else if (request == "find_source") {
    msgCb_(buildFindSourceResponse(req));
  } else if (request == "load_source") {
    msgCb_(buildSourceResponse(req));
  } else if (request == "get_properties") {
    msgCb_(buildPropertiesResponse(req));
  } else if (request == "resolve_instance") {
    msgCb_(buildResolveInstanceResponse(req));
  } else if (request == "search_instances") {
    msgCb_(buildSearchInstancesResponse(req));
  } else if (request == "load_top_view") {
    msgCb_(buildTopViewResponse(req));
  } else if (request == "instance_selected" || request == "net_selected" ||
             request == "value_format_selected") {
    // A notification (the user's selection, or a value's format), for hosts that script the
    // viewer -- nothing to answer in the standalone app. In a browser the
    // page is told (Module.najaOnNotification).
    if (notificationCb_) notificationCb_(jsonRequest);
  } else {
    Console::Error("LocalSNLProvider: unknown request: " + request);
  }
}

// ---------------------------------------------------------------------------
// Response builders
// ---------------------------------------------------------------------------

std::string LocalSNLProvider::buildRootResponse() const {
  json root;
  auto* top = db_ ? db_->getTopDesign() : nullptr;
  if (!top) {
    root = {
      {"name", db_ ? "(failed to find top design)" : "(no netlist — use File > Open)"},
      {"design_ref", {{"db_id", 0}, {"library_id", 0}, {"design_id", 0}}},
      {"has_terms", false}, {"has_primitives", false}, {"has_instances", false},
      {"has_nets", false}
    };
  } else {
    root = {
      {"name", designName(top)},
      {"design_ref", {
        {"db_id",      static_cast<unsigned>(db_->getID())},
        {"library_id", static_cast<unsigned>(top->getLibrary()->getID())},
        {"design_id",  static_cast<unsigned>(top->getID())}
      }},
      {"has_terms",      !top->getTerms().empty()},
      {"has_primitives", hasVisiblePrimitiveInstances(top)},
      {"has_instances",  !top->getNonPrimitiveInstances().empty()},
      {"has_nets",       hasVisibleNets(top)}
    };
    withSources(root, hasSources(top));
  }
  // What answers the viewer, for its About dialog (protocol.py
  // server_info() sends the same keys): here, the app itself.
  const json server = {
    {"name", "naja-schematic (native)"},
    {"version", NAJA_SCHEMATIC_VERSION_STRING},
    {"naja", naja::NAJA_VERSION},
    {"naja_git", naja::NAJA_GIT_HASH}
  };
  return json{{"response", "root_response"}, {"root", root}, {"server", server}}.dump();
}

std::string LocalSNLProvider::buildInstancesResponse(
    unsigned guiId, unsigned dbId, unsigned libId, unsigned designId, bool primitives) const
{
  json children = json::array();
  json models = json::array();

  auto* design = findDesign(dbId, libId, designId);
  if (!design) {
    Console::Error("buildInstancesResponse: design not found db=" + std::to_string(dbId) +
                   " lib=" + std::to_string(libId) + " design=" + std::to_string(designId));
    dumpDB();
  }

  if (design) {
    auto instances = primitives
      ? design->getPrimitiveInstances()
      : design->getNonPrimitiveInstances();

    // The fields that depend on the model only, sent once per model in the
    // reply's "models" table, each child naming its entry by index: a
    // gate-level module has a hundred thousand instances of a few dozen
    // cells, so repeating them per child was most of the reply, and
    // classifying the cell (getPrimitiveType()) most of the cost of an entry.
    std::unordered_map<SNLDesign*, unsigned> modelIndex;
    auto indexOf = [&](SNLDesign* model) -> unsigned {
      auto it = modelIndex.find(model);
      if (it != modelIndex.end()) return it->second;
      json fields = {
        {"model_name",     model ? designName(model) : ""},
        {"primitive_type", toString(getPrimitiveType(model))},
        {"design_ref", {
          {"db_id",      model ? static_cast<unsigned>(model->getDB()->getID()) : 0u},
          {"library_id", model ? static_cast<unsigned>(model->getLibrary()->getID()) : 0u},
          {"design_id",  model ? static_cast<unsigned>(model->getID()) : 0u}
        }},
        {"has_terms",      model && !model->getTerms().empty()},
        {"has_primitives", model && hasVisiblePrimitiveInstances(model)},
        {"has_instances",  model && !model->getNonPrimitiveInstances().empty()},
        {"has_nets",       model && hasVisibleNets(model)}
      };
      withBlackbox(fields, model);
      const auto index = static_cast<unsigned>(models.size());
      models.push_back(std::move(fields));
      modelIndex.emplace(model, index);
      return index;
    };

    for (auto* inst : instances) {
      auto* model = inst->getModel();
      if (model && NLDB0::isAssign(model)) {
        continue;
      }
      json child = {
        {"name",     instanceName(inst)},
        {"child_id", static_cast<unsigned>(inst->getID())},
        {"model",    indexOf(model)}
      };
      withSources(child, instanceHasSources(inst));
      children.push_back(std::move(child));
    }
  }

  return json{
    {"response", primitives ? "primitives_response" : "instances_response"},
    {"gui_id",   guiId},
    {"models",   models},
    {"children", children}
  }.dump();
}

std::string LocalSNLProvider::buildTermsResponse(
    unsigned guiId, unsigned dbId, unsigned libId, unsigned designId) const
{
  json children = json::array();

  auto* design = findDesign(dbId, libId, designId);
  if (!design) {
    Console::Error("buildTermsResponse: design not found db=" + std::to_string(dbId) +
                   " lib=" + std::to_string(libId) + " design=" + std::to_string(designId));
    dumpDB();
  }

  if (design) {
    for (auto* term : design->getTerms()) {
      if (auto* bt = dynamic_cast<SNLBusTerm*>(term)) {
        // Bus term: emit as a single entry with msb/lsb. Use the plain
        // base name (no "[msb:lsb]" suffix) -- the client appends the
        // range itself from msb/lsb, so getString() here would double it.
        json t = {
          {"name",      bt->getName().getString()},
          {"child_id",  static_cast<unsigned>(bt->getID())},
          {"msb",       static_cast<int>(bt->getMSB())},
          {"lsb",       static_cast<int>(bt->getLSB())}
        };
        setDirection(t, wireDirection(bt));
        children.push_back(std::move(withSources(t, busHasSources(bt))));
      } else if (auto* st = dynamic_cast<SNLBitTerm*>(term)) {
        json t = bitTermJson(st);
        children.push_back(std::move(withSources(t, hasSources(st))));
      }
    }
  }

  return json{
    {"response", "terms_response"},
    {"gui_id",   guiId},
    {"children", children}
  }.dump();
}

std::string LocalSNLProvider::buildNetsResponse(
    unsigned guiId, unsigned dbId, unsigned libId, unsigned designId) const
{
  json children = json::array();

  auto* design = findDesign(dbId, libId, designId);
  if (!design) {
    Console::Error("buildNetsResponse: design not found db=" + std::to_string(dbId) +
                   " lib=" + std::to_string(libId) + " design=" + std::to_string(designId));
    dumpDB();
  }

  if (design) {
    for (auto* net : design->getNets()) {
      if (isAnonymousConstantNet(net)) continue;
      if (auto* bn = dynamic_cast<SNLBusNet*>(net)) {
        // Bus net: emit as a single entry with msb/lsb, same convention as
        // buildTermsResponse's bus terms -- the client appends "[msb:lsb]"
        // itself and expands individual bits lazily.
        json n = {
          {"name", bn->getName().getString()},
          {"net_id", bn->getID()},
          {"msb",  static_cast<int>(bn->getMSB())},
          {"lsb",  static_cast<int>(bn->getLSB())}
        };
        if (isPortNet(bn)) n["port"] = true;
        children.push_back(std::move(withSources(n, busHasSources(bn))));
      } else if (auto* bit = dynamic_cast<SNLBitNet*>(net)) {
        json n = {{"name", bit->getName().getString()}, {"net_id", bit->getID()}};
        if (isPortNet(bit)) n["port"] = true;
        children.push_back(std::move(withSources(n, hasSources(bit))));
      }
    }
  }

  return json{
    {"response", "nets_response"},
    {"gui_id",   guiId},
    {"children", children}
  }.dump();
}

// Wire-format body of an equipotential (no "response" key): its top-level
// terms plus every leaf inst-term occurrence on the net.
// With `sinks` set, only the net's drivers and those listed receivers (top
// terms as SNLOccurrence(term), inst terms as (path, instTerm)) are emitted
// -- a driver trace shows the path it followed, not every reader on the net.
// The net a pin is on, at the pin's own level (an instance's parent design,
// or the top for a port): "net" is its name, "name[bit]" for a bus-net bit
// ("" or "[bit]" when unnamed), "net_id" the net's id (a bit's bus id).
// The schematic names a wire tree by its driver's net. Absent when the pin
// is unconnected. Same as protocol.py's net_fields().
static void setNet(json& entry, const SNLBitNet* net) {
  if (!net) return;
  if (auto* bit = dynamic_cast<const SNLBusNetBit*>(net)) {
    entry["net"]    = bit->getBus()->getName().getString() + "[" + std::to_string(bit->getBit()) + "]";
    entry["net_id"] = static_cast<unsigned>(bit->getBus()->getID());
    entry["net_bit"] = bit->getBit();
  } else {
    entry["net"]    = net->getName().getString();
    entry["net_id"] = static_cast<unsigned>(net->getID());
  }
}

// One instance pin of a net, as an equipotential "occurrences" entry:
// `pathArr` holds the levels above the pin's instance ([name, child_id,
// model_name] each), the instance itself is appended.
static json instTermOccurrenceJson(json pathArr, const SNLInstTerm* it) {
  auto* bt = it->getBitTerm();
  // Each path entry is [name, child_id, model_name]: the model name lets
  // the schematic label the hierarchical module boxes it draws around a
  // driver trace (see EquipotentialView's hierarchy grouping).
  auto* theInst = it->getInstance();
  pathArr.push_back(json::array({instanceName(theInst),
                                 static_cast<unsigned>(theInst->getID()),
                                 designName(theInst->getModel())}));
  auto entry = bitTermJson(bt);
  setNet(entry, it->getNet());
  setInlineConstant(entry, it);
  // The instance's own role: a parameterized primitive can take it from
  // the instance's parameters.
  setTermRole(entry, it);
  entry["path"] = std::move(pathArr);
  if (auto* model = theInst->getModel()) {
    entry["design_ref"] = {
      {"db_id",      static_cast<unsigned>(model->getDB()->getID())},
      {"library_id", static_cast<unsigned>(model->getLibrary()->getID())},
      {"design_id",  static_cast<unsigned>(model->getID())}
    };
  }
  entry["primitive_type"] = toString(getPrimitiveType(theInst->getModel()));
  entry["has_instances"] = hasAnySubInstances(theInst->getModel());
  // Lets the view tell whether every pin of this instance is already on
  // screen (solid box) or only a subset (dashed, double-click to expand).
  if (auto* model = theInst->getModel())
    entry["bit_term_count"] = modelFacts(model).bitTermCount;
  withSources(entry, instanceHasSources(theInst));
  withBlackbox(entry, theInst->getModel());
  return entry;
}

// A top-level port as an equipotential "terms" entry.
static json bitTermWithNetJson(const SNLBitTerm* bt) {
  json t = bitTermJson(bt);
  setNet(t, bt->getNet());
  return t;
}

// An equipotential computed with the graph the "graph" field needs.
static SNLEquipotential equipotentialWithGraph(const SNLOccurrence& start) {
  return SNLEquipotential(start, SNLEquipotential::Options{
    SNLEquipotential::Mode::TraverseAssigns, /*keepGraph=*/true});
}

// [name, child_id, model] for each instance of a path, as occurrence paths
// carry them.
static json pathLevelsJson(const SNLPath& path) {
  json levels = json::array();
  for (auto* inst : path.getInstances())
    levels.push_back(json::array({instanceName(inst),
                                  static_cast<unsigned>(inst->getID()),
                                  designName(inst->getModel())}));
  return levels;
}

// One "constant_sources" entry: a constant net segment driving the
// equipotential, at `levels` ([name, child_id, model] each, [] = the top),
// named as pins name their nets (setNet()). Mirrors protocol.py's
// constant_source_json().
static json constantSourceJson(const json& levels, const SNLBitNet* net, const char* value) {
  json source = {{"value", value}, {"path", levels}};
  setNet(source, net);
  return source;
}

// The net's structure across the hierarchy, from naja's equipotential
// graph: one node per net segment (a net occurrence: the net in one
// design, at one path), the leaves and top terms on it as indices into the
// body's "occurrences"/"terms", and the edges joining segments -- "port"
// through the pin of a non-leaf instance (outer -> inner, the pin as an
// occurrence entry whose path ends with that instance), "assign" through
// an assign (input -> output). Every branch holding none of the listed pins
// is pruned: a module the net enters but reaches nothing in, or, in a
// trace's partial net, the way to a reader it doesn't list. Nodes keep
// naja's discovery order. A segment whose net is a constant (its
// "constant", netConstant()) drives the net, so it's kept like a listed
// one, and added to `constantSources` (constantSourceJson()). Mirrors
// protocol.py's graph_json().
static json graphJson(const SNLEquipotential& equi,
                      const std::map<SNLOccurrence, size_t>& occIndex,
                      const std::map<const SNLBitTerm*, size_t>& termIndex,
                      json* constantSources = nullptr) {
  json out = {{"nodes", json::array()}, {"edges", json::array()}};
  const auto* graph = equi.getGraph();
  if (!graph) return out;
  const size_t n = graph->nodes.size();
  std::vector<bool> listed(n, false), alive(n, true);
  std::vector<size_t> degree(n, 0);
  std::vector<std::vector<size_t>> incident(n);
  for (size_t i = 0; i < n; ++i) {
    const auto& node = graph->nodes[i];
    if (*netConstant(dynamic_cast<const SNLBitNet*>(node.net.getObject()))) listed[i] = true;
    for (const auto& leaf : node.leaves)
      if (occIndex.count(leaf)) { listed[i] = true; break; }
    for (auto* term : node.terms)
      if (termIndex.count(term)) { listed[i] = true; break; }
  }
  const auto& edges = graph->edges;
  for (size_t e = 0; e < edges.size(); ++e) {
    if (edges[e].from == edges[e].to) continue;
    for (size_t end : {edges[e].from, edges[e].to}) {
      ++degree[end];
      incident[end].push_back(e);
    }
  }
  std::vector<size_t> dangling;
  for (size_t i = 0; i < n; ++i)
    if (!listed[i] && degree[i] <= 1) dangling.push_back(i);
  while (!dangling.empty()) {
    size_t i = dangling.back();
    dangling.pop_back();
    if (!alive[i]) continue;
    alive[i] = false;
    for (size_t e : incident[i]) {
      size_t other = edges[e].from == i ? edges[e].to : edges[e].from;
      if (alive[other] && --degree[other] <= 1 && !listed[other]) dangling.push_back(other);
    }
  }

  std::vector<size_t> newIndex(n, 0);
  for (size_t i = 0; i < n; ++i) {
    if (!alive[i]) continue;
    newIndex[i] = out["nodes"].size();
    const auto& node = graph->nodes[i];
    json entry = {{"path", pathLevelsJson(node.net.getPath())}};
    auto* net = dynamic_cast<const SNLBitNet*>(node.net.getObject());
    setNet(entry, net);
    if (auto* bit = dynamic_cast<const SNLBusNetBit*>(net))
      entry["bit"] = static_cast<int>(bit->getBit());
    json occs = json::array(), terms = json::array();
    for (const auto& leaf : node.leaves)
      if (auto it = occIndex.find(leaf); it != occIndex.end()) occs.push_back(it->second);
    for (auto* term : node.terms)
      if (auto it = termIndex.find(term); it != termIndex.end()) terms.push_back(it->second);
    entry["occurrences"] = std::move(occs);
    entry["terms"]       = std::move(terms);
    if (const char* value = netConstant(net); *value) {
      entry["constant"] = value;
      if (constantSources) constantSources->push_back(constantSourceJson(entry["path"], net, value));
    }
    out["nodes"].push_back(std::move(entry));
  }
  for (const auto& edge : edges) {
    if (edge.from == edge.to || !alive[edge.from] || !alive[edge.to]) continue;
    const bool port = edge.kind == SNLEquipotential::Graph::EdgeKind::Port;
    json entry = {{"kind", port ? "port" : "assign"},
                  {"from", newIndex[edge.from]},
                  {"to",   newIndex[edge.to]}};
    if (port) {
      auto* it = edge.crossing.getInstTerm();
      json pin = bitTermJson(it->getBitTerm());
      setInlineConstant(pin, it);
      json levels = pathLevelsJson(edge.crossing.getPath());
      auto* inst = it->getInstance();
      levels.push_back(json::array({instanceName(inst),
                                    static_cast<unsigned>(inst->getID()),
                                    designName(inst->getModel())}));
      pin["path"] = std::move(levels);
      entry["pin"] = std::move(pin);
    }
    out["edges"].push_back(std::move(entry));
  }
  return out;
}

static json equipotentialJson(const SNLEquipotential& equi,
                              const std::set<SNLOccurrence>* sinks = nullptr) {
  std::map<const SNLBitTerm*, size_t> termIndex;
  std::map<SNLOccurrence, size_t> occIndex;
  json terms = json::array();
  for (auto* bt : equi.getTermsSet()) {
    // A top-level output is a receiver of the net; an input/inout drives it.
    if (sinks && bt->getDirection() == SNLTerm::Direction::Output &&
        !sinks->count(SNLOccurrence(bt))) continue;
    termIndex.emplace(bt, terms.size());
    terms.push_back(bitTermWithNetJson(bt));
  }

  json occs = json::array();
  for (const auto& occ : equi.getInstTermOccurrencesSet()) {
    auto* it = occ.getInstTerm();
    if (sinks && wireDirection(it->getBitTerm()).direction == 0 &&
        !sinks->count(occ)) continue;
    occIndex.emplace(occ, occs.size());
    // The occurrence path is to the parent design.
    json pathArr = json::array();
    for (auto* inst : occ.getPath().getInstances())
      pathArr.push_back(json::array({instanceName(inst),
                                     static_cast<unsigned>(inst->getID()),
                                     designName(inst->getModel())}));
    occs.push_back(instTermOccurrenceJson(std::move(pathArr), it));
  }
  json sources = json::array();
  json body{{"terms", std::move(terms)}, {"occurrences", std::move(occs)},
            {"graph", graphJson(equi, occIndex, termIndex, &sources)}};
  // Constant drivers: naja's summary ("constant"), and each constant net
  // segment the graph kept ("constant_sources"), so the viewer can draw a
  // source where the constant is. Sparse: absent on an ordinary net.
  if (const char* value = equipotentialConstant(equi); *value) body["constant"] = value;
  if (!sources.empty()) body["constant_sources"] = std::move(sources);
  return body;
}

// Resolves a load_equipotential-style request (path of instance child IDs,
// term_id, optional bit) to the net-component occurrence an equipotential is
// computed from. Returns an invalid occurrence when it can't be resolved.
// `bitOverride`, when set, takes precedence over req["bit"] (lets a bus
// request fan out over several bits of the same term).
static SNLOccurrence resolveStartOccurrence(SNLDesign* topDesign,
                                            const json& req,
                                            std::optional<int> bitOverride) {
  SNLPath::PathIDDescriptor pathIDs;
  if (req.contains("path") && req["path"].is_array())
    for (auto& pid : req["path"])
      pathIDs.push_back(static_cast<NLID::DesignObjectID>(pid.get<unsigned>()));

  unsigned termId = req.value("term_id", 0u);
  std::optional<int> bit = bitOverride;
  if (!bit && req.contains("bit") && !req["bit"].is_null()) bit = req["bit"].get<int>();

  auto resolveBitTerm = [&](SNLDesign* design) -> SNLBitTerm* {
    auto* term = design->getTerm(static_cast<NLID::DesignObjectID>(termId));
    if (!term) return nullptr;
    if (!bit) return dynamic_cast<SNLBitTerm*>(term);
    auto* bus = dynamic_cast<SNLBusTerm*>(term);
    return bus ? bus->getBit(static_cast<NLID::Bit>(*bit)) : nullptr;
  };

  if (pathIDs.empty()) {
    // Top-level term
    auto* bitTerm = resolveBitTerm(topDesign);
    return bitTerm ? SNLOccurrence(bitTerm) : SNLOccurrence();
  }
  // Instance term — occurrence of the tail instance's inst term
  SNLPath snlPath(topDesign, pathIDs);
  auto* model = snlPath.getModel();
  if (!model) return SNLOccurrence();
  auto* bitTerm = resolveBitTerm(model);
  if (!bitTerm) return SNLOccurrence();
  auto* instTerm = snlPath.getTailInstance()->getInstTerm(bitTerm);
  return instTerm ? SNLOccurrence(snlPath.getHeadPath(), instTerm) : SNLOccurrence();
}

bool LocalSNLProvider::hasDesign() const { return db_ && db_->getTopDesign(); }

std::string LocalSNLProvider::termLabel(const json& spec) {
  if (spec.is_string()) return spec.get<std::string>();
  std::string out;
  const json& path = spec.contains("id_path") ? spec["id_path"] : spec.value("path", json::array());
  for (const auto& seg : path)
    out += (seg.is_string() ? seg.get<std::string>() : "<#" + seg.dump() + ">") + "/";
  if (!out.empty()) out.back() = '.';
  const std::string terminal = spec.value("terminal", "");
  if (spec.contains("term_id") && spec["term_id"].is_number_integer() && terminal.empty())
    out += displayTermName("", spec["term_id"].get<unsigned>());
  else
    out += terminal;
  if (spec.contains("bit")) out += "[" + spec["bit"].dump() + "]";
  const auto bits = spec.value("bits", json());
  if (bits.is_array() && bits.size() == 2)
    out += "[" + bits[0].dump() + ":" + bits[1].dump() + "]";
  return out;
}

std::optional<json> LocalSNLProvider::termRequest(const json& spec, std::string& error) const {
  auto* topDesign = db_ ? db_->getTopDesign() : nullptr;
  if (!topDesign) { error = "no design loaded"; return std::nullopt; }
  if (!spec.is_object() && !spec.is_string()) { error = "expected a pin address"; return std::nullopt; }
  if (spec.is_string()) {
    // Match separators against the design so escaped names can contain them.
    const std::string text = spec.get<std::string>();
    std::vector<json> matches;
    std::string bestError;
    auto tryTerm = [&](const json& ids, const std::string& name, const json& selector) {
      auto attempt = [&](json candidate) {
        candidate["id_path"] = ids;
        candidate.update(selector);
        std::string reason;
        if (auto match = termRequest(candidate, reason)) {
          if (std::find(matches.begin(), matches.end(), *match) == matches.end())
            matches.push_back(std::move(*match));
        } else if (bestError.empty() || !reason.starts_with("no ")) {
          bestError = std::move(reason);
        }
      };
      attempt({{"terminal", name}});
      unsigned id;
      if (name.starts_with('#')) {
        const auto end = name.data() + name.size();
        const auto parsed = std::from_chars(name.data() + 1, end, id);
        if (parsed.ec == std::errc{} && parsed.ptr == end) attempt({{"term_id", id}});
      }
    };
    auto matchTerm = [&](const json& ids, size_t offset) {
      const auto terminal = text.substr(offset);
      tryTerm(ids, terminal, json::object());
      static const std::regex indexed(R"((.+)\[(-?[0-9]+)(?::(-?[0-9]+))?\])");
      if (std::smatch m; std::regex_match(terminal, m, indexed)) {
        const auto first = json::parse(m[2].str(), nullptr, false);
        if (m[3].matched)
          tryTerm(ids, m[1].str(), {{"bits", {first, json::parse(m[3].str(), nullptr, false)}}});
        else
          tryTerm(ids, m[1].str(), {{"bit", first}});
      }
    };
    auto walk = [&](auto&& self, SNLDesign* design, size_t offset, const json& ids) -> void {
      for (size_t end = text.find_first_of("/:", offset); end != std::string::npos;
           end = text.find_first_of("/:", end + 1)) {
        if (auto* inst = design->getInstance(NLName(text.substr(offset, end - offset)))) {
          auto path = ids;
          path.push_back(inst->getID());
          if (text[end] == '/') self(self, inst->getModel(), end + 1, path);
          else matchTerm(path, end + 1);
        }
      }
    };
    matchTerm(json::array(), 0);
    if (text.starts_with(':')) matchTerm(json::array(), 1);
    walk(walk, topDesign, 0, json::array());
    if (matches.size() == 1) return std::move(matches.front());
    error = matches.empty() ? std::move(bestError) : "ambiguous pin; give its JSON address";
    return std::nullopt;
  }
  // The term by "term_id" (an unnamed one has no other name) or "terminal".
  std::string terminal = spec.value("terminal", "");
  const bool byId = spec.contains("term_id");
  if (byId && (!spec["term_id"].is_number_integer() || spec["term_id"].get<long long>() < 0)) {
    error = "\"term_id\" is a term's id, a non-negative integer";
    return std::nullopt;
  }
  if (!byId && terminal.empty()) { error = "no \"terminal\" or \"term_id\" given"; return std::nullopt; }
  auto resolved = resolveRequestPath(topDesign, spec);
  if (!resolved.ok || !resolved.design) { error = "no such instance"; return std::nullopt; }
  SNLTerm* term = nullptr;
  if (byId) {
    const unsigned id = spec["term_id"].get<unsigned>();
    term = resolved.design->getTerm(static_cast<NLID::DesignObjectID>(id));
    if (!term) { error = "no term with id " + std::to_string(id); return std::nullopt; }
    terminal = displayTermName(termName(term), id);
  } else {
    term = resolved.design->getTerm(NLName(terminal));
    if (!term) { error = "no terminal '" + terminal + "'"; return std::nullopt; }
  }
  json req;
  req["path"] = json::array();
  for (auto* inst : resolved.chain) req["path"].push_back(inst->getID());
  req["term_id"] = term->getID();
  const auto bit = spec.value("bit", json());
  const auto bits = spec.value("bits", json());
  if (!bits.is_null() && (!bit.is_null() || !bits.is_array() || bits.size() != 2)) {
    error = "use either bit (an integer) or bits (two range endpoints)";
    return std::nullopt;
  }
  if (auto* bus = dynamic_cast<SNLBusTerm*>(term)) {
    const auto msb = bus->getMSB(), lsb = bus->getLSB();
    const auto lo = std::min(msb, lsb), hi = std::max(msb, lsb);
    auto inBounds = [lo, hi](const json& value) {
      if (!value.is_number_integer()) return false;
      if (value.is_number_unsigned()) return hi >= 0 &&
          value.get<uint64_t>() <= uint64_t(hi) && (lo < 0 || value.get<uint64_t>() >= uint64_t(lo));
      return value.get<int64_t>() >= lo && value.get<int64_t>() <= hi;
    };
    const json first = !bit.is_null() ? bit : bits.is_null() ? json(msb) : bits[0];
    const json last = bits.is_null() ? (!bit.is_null() ? bit : json(lsb)) : bits[1];
    if (!inBounds(first) || !inBounds(last)) {
      error = "bit selection is outside " + terminal + "[" +
              std::to_string(msb) + ":" + std::to_string(lsb) + "]";
      return std::nullopt;
    }
    const int firstBit = first.get<int>(), lastBit = last.get<int>();
    const auto [low, high] = std::minmax(firstBit, lastBit);
    if (low == high) {
      req["bit"] = low;
    } else {
      auto& indices = req["bits"] = json::array();
      const int step = msb > lsb ? -1 : 1;
      const int stop = msb > lsb ? low : high;
      for (int i = msb > lsb ? high : low;; i += step) {
        indices.push_back(i);
        if (i == stop) break;
      }
    }
  } else if (!bit.is_null() || !bits.is_null()) {
    error = terminal + " is not a bus";
    return std::nullopt;
  }
  return req;
}

std::string LocalSNLProvider::buildEquipotentialResponse(const json& req) const {
  // The viewer's trace_id (a tree "Show Equipotential") is echoed back, so
  // it knows which trace the net is for (see TraceStore).
  // Also echoed: the pin asked about ("start") and whether it exists
  // ("found"). An empty net for a found pin means it's not connected (the
  // viewer marks it), unlike one that didn't resolve (protocol.py: same).
  auto reply = [&req](json response, bool found) {
    response["response"] = "equipotential_response";
    if (req.contains("trace_id")) response["trace_id"] = req["trace_id"];
    response["start"] = {{"path", req.value("path", json::array())},
                         {"term_id", req.value("term_id", json())},
                         {"bit", req.value("bit", json())}};
    response["found"] = found;
    return response.dump();
  };
  const json empty = {{"terms", json::array()}, {"occurrences", json::array()}};

  auto* topDesign = db_ ? db_->getTopDesign() : nullptr;
  if (!topDesign) return reply(empty, false);

  try {
    auto start = resolveStartOccurrence(topDesign, req, std::nullopt);
    if (!start.isValid()) return reply(empty, false);
    return reply(equipotentialJson(equipotentialWithGraph(start)), true);
  } catch (const std::exception& e) {
    Console::Error("buildEquipotentialResponse: " + std::string(e.what()));
    return reply(empty, false);
  }
}

// Upper bound on nets returned by one trace_driver request: every net is a
// schematic wire plus its instance boxes, so an unbounded cone through a big
// design would bury the view (and the frame time) rather than help.
static constexpr size_t kMaxTraceNets = 500;

std::string LocalSNLProvider::buildTraceDriverResponse(const json& req) const {
  // The viewer's trace_id is echoed back, so it knows which trace the nets
  // are for (see TraceStore). So is the pin traced from ("start"), as for
  // load_equipotential: a box's pin isn't a leaf, so its net lists it
  // nowhere, and the viewer adds it to the first net (protocol.py: same).
  auto reply = [&req](json equis, bool truncated) {
    json r = {{"response", "trace_driver_response"},
              {"equipotentials", std::move(equis)},
              {"truncated", truncated}};
    if (req.contains("trace_id")) r["trace_id"] = req["trace_id"];
    if (!req.value("fan_in", true)) r["fan_in"] = false;
    r["start"] = {{"path", req.value("path", json::array())},
                  {"term_id", req.value("term_id", json())},
                  {"bit", req.value("bit", json())}};
    return r.dump();
  };
  const std::string empty = reply(json::array(), false);

  auto* topDesign = db_ ? db_->getTopDesign() : nullptr;
  if (!topDesign) return empty;

  try {
    // One start per requested bus bit, or the single term/bit otherwise.
    std::vector<SNLOccurrence> starts;
    std::map<SNLOccurrence, int> seedBits;
    const bool grouped = req.contains("bits") && req["bits"].is_array();
    if (grouped) {
      for (const auto& b : req["bits"]) {
        auto start = resolveStartOccurrence(topDesign, req, b.get<int>());
        if (!start.isValid()) continue;
        seedBits.emplace(start, b.get<int>());
        starts.push_back(std::move(start));
      }
    } else {
      starts.push_back(resolveStartOccurrence(topDesign, req, std::nullopt));
    }

    // Breadth-first from the start nets toward the drivers, so each net in the
    // result shares an instance with an earlier one (the layout relies on
    // that to chain nets left-to-right).
    // `sinks` = the receiver pins the trace entered this net through (the
    // start pin, or the input pin of the cell being crossed); a net reached
    // through several of them accumulates all of them.
    struct ConeNet {
      SNLEquipotential          equi;
      std::set<SNLOccurrence>   sinks;
    };
    std::vector<ConeNet> cone;
    std::map<SNLEquipotential, size_t> indexOf;
    auto enqueue = [&](const SNLOccurrence& sink) {
      SNLEquipotential equi = equipotentialWithGraph(sink);
      auto [it, inserted] = indexOf.emplace(equi, cone.size());
      if (inserted) cone.push_back({std::move(equi), {sink}});
      else          cone[it->second].sinks.insert(sink);
    };
    for (const auto& start : starts)
      if (start.isValid()) enqueue(start);

    bool truncated = false;
    const bool fanIn = req.value("fan_in", true);
    for (size_t i = 0; fanIn && i < cone.size(); ++i) {
      // Copy: enqueue() below may reallocate `cone`.
      const auto instTermOccs = cone[i].equi.getInstTermOccurrencesSet();
      for (const auto& occ : instTermOccs) {
        auto* driverTerm = occ.getInstTerm();
        if (driverTerm->getDirection() != SNLTerm::Direction::Output) continue;
        // The cone ends at sequential cells and at cells with no timing
        // model (blackboxes): no combinational arc to cross.
        auto* model = driverTerm->getInstance()->getModel();
        if (SNLDesignModeling::isSequential(model) ||
            !SNLDesignModeling::hasModeling(model)) continue;
        for (auto* input : SNLDesignModeling::getCombinatorialInputs(driverTerm)) {
          SNLOccurrence sink(occ.getPath(), input);
          // Already-known nets don't grow the cone, so only cap new ones.
          if (cone.size() >= kMaxTraceNets &&
              !indexOf.count(SNLEquipotential(sink, SNLEquipotential::Mode::TraverseAssigns))) {
            truncated = true; break;
          }
          enqueue(sink);
        }
        if (truncated) break;
      }
      if (truncated) break;
    }
    if (truncated)
      Console::Log("trace_driver: cone truncated at " +
                    std::to_string(kMaxTraceNets) + " nets");

    json equis = json::array();
    for (const auto& net : cone) {
      auto entry = equipotentialJson(net.equi, fanIn ? &net.sinks : nullptr);
      if (grouped) {
        auto& bits = entry["start_bits"] = json::array();
        for (const auto& sink : net.sinks)
          if (auto bit = seedBits.find(sink); bit != seedBits.end()) bits.push_back(bit->second);
      }
      equis.push_back(std::move(entry));
    }
    return reply(std::move(equis), truncated);
  } catch (const std::exception& e) {
    Console::Error("buildTraceDriverResponse: " + std::string(e.what()));
    return empty;
  }
}

// ---------------------------------------------------------------------------
// Timing paths (trace_path; see docs/timing_paths.md)
// ---------------------------------------------------------------------------

namespace {

struct PathPin {
  std::vector<SNLInstance*> chain;
  SNLTerm*                  term = nullptr;
  std::optional<int>        bit;

  auto key() const {
    std::vector<unsigned> ids;
    for (auto* inst : chain) ids.push_back(inst->getID());
    return std::tuple{ids, static_cast<unsigned>(term->getID()), bit};
  }
};

// A flat name as it's written, and with its escaping backslashes removed
// ("a\/b" -> "a/b"), which is tried first.
std::vector<std::string> flatNameSpellings(const std::string& text) {
  std::string plain;
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\\' && i + 1 < text.size()) ++i;
    plain += text[i];
  }
  if (plain == text) return {text};
  return {plain, text};
}

// The pin a timing engine's flat name spells: instance names and the
// terminal joined with `separator` (":" before the terminal is read too).
// Matched against the design, never split blindly: a separator ends a name
// only where such an instance exists. Throws when nothing, or more than one
// pin, matches. Same as protocol.py's resolve_flat_pin().
PathPin resolveFlatPin(SNLDesign* top, const std::string& text, const std::string& separator) {
  if (text.empty()) throw std::runtime_error("a pin's name is a non-empty string");
  std::map<decltype(PathPin{}.key()), PathPin> found;
  auto add = [&](PathPin pin) { found.emplace(pin.key(), pin); };
  auto terminal = [&](SNLDesign* design, const std::vector<SNLInstance*>& chain, const std::string& rest) {
    static const std::regex indexed(R"((.+)\[(-?[0-9]{1,9})\])");
    for (const auto& name : flatNameSpellings(rest)) {
      if (name.empty()) continue;
      if (auto* term = design->getTerm(NLName(name))) add({chain, term, std::nullopt});
      std::smatch m;
      if (!std::regex_match(name, m, indexed)) continue;
      const int bit = std::stoi(m[2].str());
      auto* bus = dynamic_cast<SNLBusTerm*>(design->getTerm(NLName(m[1].str())));
      if (bus && bus->getBit(static_cast<NLID::Bit>(bit))) add({chain, bus, bit});
    }
  };
  auto walk = [&](auto&& self, SNLDesign* design, const std::vector<SNLInstance*>& chain,
                  const std::string& rest) -> void {
    terminal(design, chain, rest);
    for (size_t at = 1; at < rest.size(); ++at) {
      const bool last = rest[at] == ':';
      if (!last && rest.compare(at, separator.size(), separator) != 0) continue;
      const std::string below = rest.substr(at + (last ? 1 : separator.size()));
      for (const auto& name : flatNameSpellings(rest.substr(0, at))) {
        auto* inst = design->getInstance(NLName(name));
        if (!inst) continue;
        auto deeper = chain;
        deeper.push_back(inst);
        if (last) terminal(inst->getModel(), deeper, below);
        else      self(self, inst->getModel(), deeper, below);
        break;
      }
    }
  };
  walk(walk, top, {}, text);
  if (found.empty()) throw std::runtime_error("no pin " + text + " in the design");
  if (found.size() > 1)
    throw std::runtime_error(text + " names several pins: give its id_path and term_id");
  return found.begin()->second;
}

// One point of a timing path: by "pin", a flat name, or as get_properties
// names a pin ("id_path"/"path", "term_id"/"terminal", and "bit" on a bus).
// Throws when it doesn't resolve. Same as protocol.py's resolve_path_pin().
PathPin resolvePathPin(SNLDesign* top, const json& address, const std::string& separator) {
  PathPin pin;
  if (address.contains("pin") && address["pin"].is_string()) {
    pin = resolveFlatPin(top, address["pin"].get<std::string>(), separator);
  } else {
    auto resolved = resolveRequestPath(top, address);
    if (!resolved.ok || !resolved.design) throw std::runtime_error("no such instance");
    pin.chain = resolved.chain;
    std::string label;
    if (address.contains("term_id") && isInstanceIdJson(address["term_id"])) {
      const unsigned id = address["term_id"].get<unsigned>();
      label    = displayTermName("", id);
      pin.term = resolved.design->getTerm(static_cast<NLID::DesignObjectID>(id));
    } else if (address.contains("terminal") && address["terminal"].is_string()) {
      label = address["terminal"].get<std::string>();
      if (!label.empty()) pin.term = resolved.design->getTerm(NLName(label));
    }
    if (!pin.term) throw std::runtime_error(label.empty() ? "no pin named" : "no terminal " + label);
    if (const json bit = address.value("bit", json()); !bit.is_null()) {
      auto* bus = dynamic_cast<SNLBusTerm*>(pin.term);
      if (!bus || !bit.is_number_integer() || !bus->getBit(static_cast<NLID::Bit>(bit.get<int>())))
        throw std::runtime_error(label + " has no bit " + bit.dump());
      pin.bit = bit.get<int>();
    }
  }
  if (!pin.bit && dynamic_cast<SNLBusTerm*>(pin.term))
    throw std::runtime_error(displayTermName(termName(pin.term), pin.term->getID()) +
                             " is a bus: name one bit");
  return pin;
}

struct PathNets {
  std::vector<std::pair<SNLEquipotential, std::set<SNLOccurrence>>> nets;  // and the receivers taken
  std::vector<bool>   drives;  // per point
  std::vector<size_t> gaps;    // points nothing in the design leads on from
};

// The nets a timing path runs through, from its pins in signal order, each
// listed once with the receivers the path enters cells by. An engine may
// leave pins out (a cell's input, or its output) or list a module's own
// pins: what links one net to the next is a cell with a receiver on the
// first and a driver on the second. Same as protocol.py's path_nets().
PathNets pathNets(const std::vector<SNLOccurrence>& points) {
  using Ids = std::vector<unsigned>;
  struct LeafPin { Ids instance; bool receives; };
  struct Run {
    SNLEquipotential                  net;
    std::map<SNLOccurrence, LeafPin>  pins;
    std::set<SNLOccurrence>           sinks;
    std::set<Ids>                     into, from;  // the cells of the path's own pins
    bool                              driven = false;
    size_t                            last = 0;
  };
  PathNets out;
  std::vector<Run> runs;
  for (size_t index = 0; index < points.size(); ++index) {
    const auto& point = points[index];
    SNLEquipotential net = equipotentialWithGraph(point);
    if (runs.empty() || runs.back().net < net || net < runs.back().net) {
      std::map<SNLOccurrence, LeafPin> pins;
      for (const auto& occ : net.getInstTermOccurrencesSet()) {
        LeafPin pin;
        for (auto* inst : occ.getPath().getInstances()) pin.instance.push_back(inst->getID());
        pin.instance.push_back(occ.getInstTerm()->getInstance()->getID());
        pin.receives = wireDirection(occ.getInstTerm()->getBitTerm()).direction == 0;
        pins.emplace(occ, std::move(pin));
      }
      runs.push_back({std::move(net), std::move(pins)});
    }
    Run& run = runs.back();
    run.last = index;
    bool drive = false;
    if (point.getInstTerm()) {
      if (auto pin = run.pins.find(point); pin != run.pins.end()) {
        drive = !pin->second.receives;
        (drive ? run.from : run.into).insert(pin->second.instance);
        if (!drive) run.sinks.insert(point);
      }
    } else {
      drive = static_cast<SNLBitTerm*>(point.getObject())->getDirection() != SNLTerm::Direction::Output;
      if (!drive) run.sinks.insert(point);
    }
    run.driven = run.driven || drive;
    out.drives.push_back(drive);
  }

  for (size_t i = 0; i + 1 < runs.size(); ++i) {
    Run& run = runs[i];
    const Run& after = runs[i + 1];
    std::set<Ids> drivers = after.from;
    if (drivers.empty())
      for (const auto& [occ, pin] : after.pins)
        if (!pin.receives) drivers.insert(pin.instance);
    if (std::any_of(drivers.begin(), drivers.end(),
                    [&](const Ids& ids) { return run.into.count(ids) > 0; })) continue;
    bool linked = false;
    for (const auto& [occ, pin] : run.pins)
      if (pin.receives && drivers.count(pin.instance)) { run.sinks.insert(occ); linked = true; }
    if (!linked) out.gaps.push_back(run.last);
  }

  std::map<SNLEquipotential, size_t> indexOf;
  for (size_t i = 0; i < runs.size(); ++i) {
    Run& run = runs[i];
    // The net the first pin is on, when it's a cell's input (a register's
    // clock), only leads to the path.
    if (run.sinks.empty() || (i == 0 && runs.size() > 1 && !run.driven)) continue;
    auto [it, inserted] = indexOf.emplace(run.net, out.nets.size());
    if (inserted) out.nets.emplace_back(run.net, run.sinks);
    else          out.nets[it->second].second.insert(run.sinks.begin(), run.sinks.end());
  }
  return out;
}

} // namespace

std::string LocalSNLProvider::buildTracePathResponse(const json& req) const {
  json reply = {{"response", "trace_path_response"},
                {"equipotentials", json::array()},
                {"points", json::array()},
                {"gaps", json::array()}};
  if (req.contains("trace_id")) reply["trace_id"] = req["trace_id"];
  auto* top = db_ ? db_->getTopDesign() : nullptr;
  std::string separator = "/";
  if (req.contains("separator") && req["separator"].is_string() &&
      !req["separator"].get_ref<const std::string&>().empty())
    separator = req["separator"].get<std::string>();

  std::vector<SNLOccurrence> starts;
  std::vector<size_t> indexOf;  // each start's, in reply["points"]
  for (const auto& address : req.value("points", json::array())) {
    try {
      if (!top) throw std::runtime_error("no design is loaded");
      if (!address.is_object()) throw std::runtime_error("not a pin address");
      const PathPin pin = resolvePathPin(top, address, separator);
      json entry = {{"id_path", json::array()}, {"path", json::array()},
                    {"term_id", static_cast<unsigned>(pin.term->getID())},
                    {"terminal", termName(pin.term)}};
      for (auto* inst : pin.chain) {
        entry["id_path"].push_back(static_cast<unsigned>(inst->getID()));
        entry["path"].push_back(instanceName(inst));
      }
      if (pin.bit) entry["bit"] = *pin.bit;
      const auto start = resolveStartOccurrence(
          top, {{"path", entry["id_path"]}, {"term_id", entry["term_id"]}}, pin.bit);
      if (!start.isValid()) throw std::runtime_error("no such pin");
      entry["found"] = true;
      if (!pin.chain.empty()) entry["model"] = designName(pin.chain.back()->getModel());
      indexOf.push_back(reply["points"].size());
      starts.push_back(start);
      reply["points"].push_back(std::move(entry));
    } catch (const std::exception& e) {
      reply["points"].push_back({{"found", false}, {"message", e.what()}});
    }
  }
  try {
    const PathNets path = pathNets(starts);
    for (size_t i = 0; i < starts.size(); ++i)
      if (path.drives[i]) reply["points"][indexOf[i]]["driver"] = true;
    for (size_t gap : path.gaps) reply["gaps"].push_back(indexOf[gap]);
    // Endpoint first, as a driver trace: the layout's order.
    for (auto net = path.nets.rbegin(); net != path.nets.rend(); ++net)
      reply["equipotentials"].push_back(equipotentialJson(net->first, &net->second));
  } catch (const std::exception& e) {
    Console::Error("buildTracePathResponse: " + std::string(e.what()));
  }
  return reply.dump();
}

std::string LocalSNLProvider::buildExpandInstanceTermsResponse(const json& req) const {
  // The requesting box's instance path (names and ids), echoed back as is.
  json instancePath   = req.value("instance_path", json::array());
  json instanceIdPath = req.value("instance_id_path", json::array());
  unsigned dbId = 0, libId = 0, designId = 0;
  if (req.contains("design_ref")) {
    dbId     = req["design_ref"].value("db_id",      0u);
    libId    = req["design_ref"].value("library_id", 0u);
    designId = req["design_ref"].value("design_id",  0u);
  }

  auto* design = findDesign(dbId, libId, designId);
  // The instance itself, for its pins' connectivity (when it resolves to
  // one of this model).
  const SNLInstance* inst = nullptr;
  if (auto* top = db_ ? db_->getTopDesign() : nullptr; top && design) {
    auto resolved = resolveRequestPath(top, json{{"id_path", instanceIdPath}});
    if (resolved.ok && resolved.instance() && resolved.design == design) inst = resolved.instance();
  }
  return json{
    {"response", "expanded_instance_terms"},
    {"instance_path", instancePath},
    {"instance_id_path", instanceIdPath},
    {"terms",    design ? allBitTermsJson(design, inst != nullptr, inst) : json::array()}
  }.dump();
}

// An instance (the last of `chain`, the instances down to it) as the viewer
// draws it alone: its path, its model's fields and every pin. Mirrors
// protocol.py's instance_box_json().
template <class Chain>
static json instanceBoxJson(const Chain& chain) {
  auto* instance = chain.back();
  auto* design   = instance->getModel();
  json levels = json::array();
  for (auto* inst : chain)
    levels.push_back(json::array({instanceName(inst),
                                  static_cast<unsigned>(inst->getID()),
                                  designName(inst->getModel())}));
  json box = {
    {"path",       std::move(levels)},
    {"design_ref", {
      {"db_id",      static_cast<unsigned>(design->getDB()->getID())},
      {"library_id", static_cast<unsigned>(design->getLibrary()->getID())},
      {"design_id",  static_cast<unsigned>(design->getID())}
    }},
    {"primitive_type", toString(getPrimitiveType(design))},
    {"has_instances", hasAnySubInstances(design)},
    {"terms",         allBitTermsJson(design, true, instance)}
  };
  withSources(box, instanceHasSources(instance));
  withBlackbox(box, design);
  return box;
}

// Everything the viewer needs to show one instance given only its path --
// "id_path" (preferred) or "path" (names), see resolveRequestPath(): each
// path level's [name, child_id, model_name], and the instance's model and
// full pin list, to reveal it in the tree and draw it alone in the
// schematic. The reply's "path"/"id_path" are the resolved instance's
// (names and ids) when found, the request's as given otherwise. Mirrors
// protocol.py's _handle_resolve_instance.
std::string LocalSNLProvider::buildResolveInstanceResponse(const json& req) const {
  json reply = {{"response", "instance_resolved"},
                {"path", req.contains("path") && req["path"].is_array() ? req["path"] : json::array()},
                {"found", false}};
  if (req.contains("id_path") && req["id_path"].is_array()) reply["id_path"] = req["id_path"];
  auto* topDesign = db_ ? db_->getTopDesign() : nullptr;
  if (!topDesign) return reply.dump();

  auto resolved = resolveRequestPath(topDesign, req);
  if (!resolved.ok) {
    Console::Error("resolve_instance: could not resolve instance path");
    return reply.dump();
  }
  json names = json::array(), ids = json::array();
  for (auto* inst : resolved.chain) {
    names.push_back(instanceName(inst));
    ids.push_back(static_cast<unsigned>(inst->getID()));
  }
  reply["path"]    = std::move(names);
  reply["id_path"] = std::move(ids);
  reply["found"]   = true;
  // (No "instance" for the top design itself.)
  if (resolved.instance()) reply["instance"] = instanceBoxJson(resolved.chain);
  return reply.dump();
}

// ---------------------------------------------------------------------------
// search_instances: the instances, anywhere below the top, whose name (or
// model's name) matches a pattern. Every design is scanned once, however
// many times it's instantiated, and knows how many matches there are in it
// and below it: the total is exact without visiting each occurrence, and
// the walk that lists the first `limit` only goes down where there is one.
// Mirrors protocol.py's _handle_search_instances().
// ---------------------------------------------------------------------------
static constexpr size_t kMaxSearchResults = 1000;

namespace {
class InstanceSearch {
  public:
    InstanceSearch(const json& req, size_t limit):
        pattern_(req.value("pattern", std::string()), req.value("case_sensitive", false)),
        byModel_(req.value("match", std::string("name")) == "model"),
        primitives_(req.value("primitives", true)), limit_(limit) {}

    // The names equal to the pattern first, then the other matches: each in
    // tree order, a design's own instances before what's inside them.
    json run(const SNLDesign* top, std::uint64_t& total) {
      json results = json::array();
      const Matches& matches = matchesIn(top);
      total = 0;
      for (const auto& rank : matches) total += rank.count;
      for (size_t rank = 0; rank < matches.size(); ++rank) list(top, rank, results);
      return results;
    }

  private:
    // Of one design: its own matching instances and the instances with
    // matches below them (both up to the limit, no more can be listed), and
    // how many matches there are in all, itself and below.
    struct Rank {
      std::vector<SNLInstance*> own, inside;
      std::uint64_t             count = 0;
    };
    using Matches = std::array<Rank, 2>;  // exact matches, other matches

    NamePattern pattern_;
    bool        byModel_, primitives_;
    size_t      limit_;
    std::unordered_map<const SNLDesign*, Matches> designs_;
    std::vector<SNLInstance*> chain_;

    void match(Matches& matches, SNLInstance* inst) const {
      const std::string name = byModel_ ? designName(inst->getModel()) : instanceName(inst);
      if (!pattern_.matches(name)) return;
      Rank& rank = matches[pattern_.isExactly(name) ? 0 : 1];
      ++rank.count;
      if (rank.own.size() < limit_) rank.own.push_back(inst);
    }

    const Matches& matchesIn(const SNLDesign* design) {
      if (auto it = designs_.find(design); it != designs_.end()) return it->second;
      Matches matches;
      for (auto* inst : design->getNonPrimitiveInstances()) {
        match(matches, inst);
        const Matches& below = matchesIn(inst->getModel());
        for (size_t r = 0; r < matches.size(); ++r) {
          if (below[r].count == 0) continue;
          matches[r].count += below[r].count;
          if (matches[r].inside.size() < limit_) matches[r].inside.push_back(inst);
        }
      }
      if (primitives_)
        for (auto* inst : design->getPrimitiveInstances())
          if (!NLDB0::isAssign(inst->getModel())) match(matches, inst);
      return designs_.emplace(design, std::move(matches)).first->second;
    }

    void list(const SNLDesign* design, size_t r, json& results) {
      const Rank& rank = designs_.at(design)[r];
      for (auto* inst : rank.own) {
        if (results.size() >= limit_) return;
        json names = json::array(), ids = json::array();
        chain_.push_back(inst);
        for (auto* level : chain_) {
          names.push_back(instanceName(level));
          ids.push_back(static_cast<unsigned>(level->getID()));
        }
        chain_.pop_back();
        results.push_back({{"path", std::move(names)}, {"id_path", std::move(ids)},
                           {"model_name", designName(inst->getModel())}});
      }
      for (auto* inst : rank.inside) {
        if (results.size() >= limit_) return;
        chain_.push_back(inst);
        list(inst->getModel(), r, results);
        chain_.pop_back();
      }
    }
};
}  // namespace

std::string LocalSNLProvider::buildSearchInstancesResponse(const json& req) const {
  json reply = {{"response", "search_response"}, {"results", json::array()}, {"total", 0}};
  if (req.contains("search_id")) reply["search_id"] = req["search_id"];
  const SNLDesign* top = db_ ? db_->getTopDesign() : nullptr;
  if (!top || req.value("pattern", std::string()).empty()) return reply.dump();
  std::uint64_t total = 0;
  InstanceSearch search(req, req.value("limit", kMaxSearchResults));
  reply["results"] = search.run(top, total);
  reply["total"]   = total;
  return reply.dump();
}

// ---------------------------------------------------------------------------
// load_top_view: the top design as a sheet -- its ports, and, when it's
// small enough to read, its contents: every top-level net as an
// equipotential-shaped body (top-level ports in "terms", the pins of the
// top's own instances, one level deep, in "occurrences"), so the viewer
// lays it out like any other set of nets, with no frame around it. Nets
// joined by an assign are one body (the viewer hides assigns, as the
// tree does); a body holding a constant net (a tie-off included) carries
// it as "constant"/"constant_sources", as an equipotential does, and is
// kept with a single pin: the constant drives it. Mirrors protocol.py's
// _handle_load_top_view().
// ---------------------------------------------------------------------------
static constexpr size_t kMaxTopViewInstances = 250;

static bool isAssignInstance(const SNLInstance* inst) {
  return inst->getModel() && NLDB0::isAssign(inst->getModel());
}

// `pathArr`: the levels down to `top` ([name, child_id, model_name] each),
// empty for the top design itself -- prefixed to every occurrence's path.
static json topViewNets(const SNLDesign* top, const json& pathArr = json::array(),
                        const SNLInstance* outer = nullptr) {
  std::vector<SNLBitNet*> bitNets;
  std::map<const SNLBitNet*, size_t> indexOf;
  auto add = [&](SNLBitNet* bn) {
    indexOf.emplace(bn, bitNets.size());
    bitNets.push_back(bn);
  };
  for (auto* net : top->getNets()) {
    if (auto* bus = dynamic_cast<SNLBusNet*>(net)) {
      const int lo = std::min(static_cast<int>(bus->getLSB()), static_cast<int>(bus->getMSB()));
      const int hi = std::max(static_cast<int>(bus->getLSB()), static_cast<int>(bus->getMSB()));
      for (int b = lo; b <= hi; ++b)
        if (auto* bit = bus->getBit(b)) add(bit);
    } else if (auto* bn = dynamic_cast<SNLBitNet*>(net)) {
      add(bn);
    }
  }
  // Union-find over the nets an assign joins.
  std::vector<size_t> parent(bitNets.size());
  for (size_t i = 0; i < parent.size(); ++i) parent[i] = i;
  auto find = [&](size_t i) {
    while (parent[i] != i) i = parent[i] = parent[parent[i]];
    return i;
  };
  for (auto* inst : top->getInstances()) {
    if (!isAssignInstance(inst)) continue;
    std::optional<size_t> first;
    for (auto* it : inst->getInstTerms()) {
      auto found = it->getNet() ? indexOf.find(it->getNet()) : indexOf.end();
      if (found == indexOf.end()) continue;
      if (!first) first = find(found->second);
      else        parent[find(found->second)] = *first;
    }
  }
  // Groups in the order of their first net.
  std::vector<size_t> order;
  std::map<size_t, std::vector<size_t>> groups;
  for (size_t i = 0; i < bitNets.size(); ++i) {
    auto& g = groups[find(i)];
    if (g.empty()) order.push_back(find(i));
    g.push_back(i);
  }
  json bodies = json::array();
  for (size_t root : order) {
    const auto& members = groups[root];
    json terms = json::array(), occs = json::array(), sources = json::array();
    std::set<std::string> values;
    for (size_t i : members) {
      if (const char* value = netConstant(bitNets[i]); *value) {
        sources.push_back(constantSourceJson(pathArr, bitNets[i], value));
        values.insert(value);
      }
      for (auto* comp : bitNets[i]->getComponents()) {
        if (auto* it = dynamic_cast<SNLInstTerm*>(comp)) {
          if (!isAssignInstance(it->getInstance()))
            occs.push_back(instTermOccurrenceJson(pathArr, it));
        } else if (auto* bt = dynamic_cast<SNLBitTerm*>(comp)) {
          auto term = bitTermWithNetJson(bt);
          if (outer) setInlineConstant(term, outer->getInstTerm(bt));
          terms.push_back(std::move(term));
        }
      }
    }
    // Nothing to wire: under two pins, or a constant driving none.
    if (terms.size() + occs.size() < (sources.empty() ? 2u : 1u)) continue;
    json body = {{"terms", std::move(terms)}, {"occurrences", std::move(occs)}};
    // As naja's equipotential: no "constant" when they disagree.
    if (values.size() == 1) body["constant"] = *values.begin();
    if (!sources.empty()) body["constant_sources"] = std::move(sources);
    bodies.push_back(std::move(body));
  }
  return bodies;
}

std::string LocalSNLProvider::buildTopViewResponse(const json& req) const {
  json reply = {{"response", "top_view_response"}, {"found", false}};
  // Echoed: the viewer's automatic request on load only draws into an
  // empty view.
  if (req.contains("auto")) reply["auto"] = req["auto"];
  auto* top = db_ ? db_->getTopDesign() : nullptr;
  if (!top) return reply.dump();
  size_t count = 0;
  for (auto* inst : top->getInstances())
    if (!isAssignInstance(inst)) ++count;
  size_t maxInstances = kMaxTopViewInstances;
  if (req.contains("max_instances") && req["max_instances"].is_number_integer())
    maxInstances = static_cast<size_t>(std::max<long long>(0, req["max_instances"].get<long long>()));
  const bool contents = req.value("contents", false) && count <= maxInstances;
  reply["found"]          = true;
  reply["name"]           = designName(top);
  reply["ports"]          = allBitTermsJson(top, true);
  reply["instance_count"] = count;
  reply["contents"]       = contents;
  reply["nets"]           = contents ? topViewNets(top) : json::array();
  return reply.dump();
}

// load_instance_view: one hierarchical instance opened in the schematic --
// its contents as nets, the same way load_top_view gives the top's: every
// net of the instance's model as an equipotential-shaped body, the pins of
// its own instances (one level down) in "occurrences", under the instance's
// full path, and the model's ports the net reaches in "terms" (the
// instance's pins, seen from inside). The viewer joins those to the nets
// already drawn at the instance's pins. Contents only up to
// "max_instances", like the top view. Mirrors protocol.py's
// _handle_load_instance_view().
std::string LocalSNLProvider::buildInstanceViewResponse(const json& req) const {
  json reply = {{"response", "instance_view_response"}, {"found", false}};
  reply["path"] = req.value("path", json::array());
  if (req.contains("id_path")) reply["id_path"] = req["id_path"];
  auto* top = db_ ? db_->getTopDesign() : nullptr;
  if (!top) return reply.dump();
  auto resolved = resolveRequestPath(top, req);
  if (!resolved.ok || !resolved.instance() || !resolved.design) return reply.dump();
  json names = json::array(), ids = json::array(), levels = json::array();
  for (auto* inst : resolved.chain) {
    names.push_back(instanceName(inst));
    ids.push_back(static_cast<unsigned>(inst->getID()));
    levels.push_back(json::array({instanceName(inst),
                                  static_cast<unsigned>(inst->getID()),
                                  designName(inst->getModel())}));
  }
  const SNLDesign* model = resolved.design;
  size_t count = 0;
  for (auto* inst : model->getInstances())
    if (!isAssignInstance(inst)) ++count;
  size_t maxInstances = kMaxTopViewInstances;
  if (req.contains("max_instances") && req["max_instances"].is_number_integer())
    maxInstances = static_cast<size_t>(std::max<long long>(0, req["max_instances"].get<long long>()));
  const bool contents = count <= maxInstances;
  reply["path"]           = std::move(names);
  reply["id_path"]        = std::move(ids);
  reply["found"]          = true;
  reply["model"]          = designName(model);
  reply["instance_count"] = count;
  reply["contents"]       = contents;
  reply["nets"]           = contents ? topViewNets(model, levels, resolved.instance()) : json::array();
  return reply.dump();
}

// The term or net a get_properties/get_sources/load_source request names in
// `design` (the containing instance's model): by "term_id"/"net_id" when
// given -- the only way to reach an unnamed one (naja's gates for
// SystemVerilog/VHDL operators have unnamed terms) -- else by "terminal"/
// "net", its name. `label` is what to call it in the reply's subject (its
// display name, "<pin #id>"/"<net #id>" when unnamed), set even when it
// doesn't resolve. Mirrors protocol.py's request_term_or_net().
static SNLDesignObject* requestTermOrNet(SNLDesign* design, const json& req,
                                         const std::string& kind, std::string& label) {
  const bool isTerm = kind == "term";
  const char* idKey = isTerm ? "term_id" : "net_id";
  label.clear();
  if (req.contains(idKey) && !req[idKey].is_null()) {
    const json& raw = req[idKey];
    if (!raw.is_number_integer() || raw.get<long long>() < 0) return nullptr;
    const unsigned id = raw.get<unsigned>();
    label = isTerm ? displayTermName("", id) : displayNetName("", id);
    if (!design) return nullptr;
    const auto oid = static_cast<NLID::DesignObjectID>(id);
    if (isTerm) {
      auto* term = design->getTerm(oid);
      if (term) label = displayTermName(termName(term), id);
      return term;
    }
    auto* net = design->getNet(oid);
    if (net) label = displayNetName(net->getName().getString(), id);
    return net;
  }
  const json name = req.value(isTerm ? "terminal" : "net", json(""));
  if (!name.is_string()) return nullptr;
  label = name.get<std::string>();
  if (label.empty() || !design) return nullptr;
  if (isTerm) return design->getTerm(NLName(label));
  return design->getNet(NLName(label));
}

// The source entries of the object a get_sources/load_source request names
// -- same addressing as get_properties: "kind" (instance, term or net), the
// (containing) instance by "id_path"/"path", the term or net by
// "term_id"/"net_id" or "terminal"/"net" (requestTermOrNet()) and an
// optional "bit". `entries` is empty when the object doesn't resolve or has
// no source information.
//
// An instance lists its own references (its instantiation, its origins) and
// then its model's definition ("model_declaration"); the top design ([]) its
// definition. A bus bit with no reference of its own lists its bus's.
// Mirrors protocol.py's request_sources().
static void requestSources(SNLDesign* top, const json& req,
                           std::string& subject, json& entries) {
  subject.clear();
  entries = json::array();
  if (!top) return;
  auto resolved = resolveRequestPath(top, req);
  if (!resolved.ok) return;
  SNLDesign* design = resolved.design;
  const std::string at = displayChain(resolved.chain);
  const std::string kind = req.value("kind", std::string("instance"));
  if (kind == "term" || kind == "net") {
    std::string n;
    auto* object = requestTermOrNet(design, req, kind, n);
    subject = at.empty() ? n : at + "/" + n;
    if (!object) return;
    const bool hasBit = req.contains("bit") && !req["bit"].is_null();
    if (hasBit && (!req["bit"].is_number_integer())) return;
    if (kind == "term") {
      auto* term = static_cast<SNLTerm*>(object);
      if (!hasBit) { entries = objectSources(term); return; }
      auto* bus = dynamic_cast<SNLBusTerm*>(term);
      auto* bit = bus ? bus->getBit(static_cast<NLID::Bit>(req["bit"].get<int>())) : nullptr;
      if (!bit) return;
      subject += "[" + std::to_string(bit->getBit()) + "]";
      entries = objectSources(bit);
      if (entries.empty()) entries = objectSources(bus);
    } else {
      auto* net = static_cast<SNLNet*>(object);
      if (!hasBit) { entries = objectSources(net); return; }
      auto* bus = dynamic_cast<SNLBusNet*>(net);
      auto* bit = bus ? bus->getBit(static_cast<NLID::Bit>(req["bit"].get<int>())) : nullptr;
      if (!bit) return;
      subject += "[" + std::to_string(bit->getBit()) + "]";
      entries = objectSources(bit);
      if (entries.empty()) entries = objectSources(bus);
    }
    return;
  }
  auto* instance = resolved.instance();
  if (!instance) {
    subject = designName(top);
    entries = objectSources(top);
    return;
  }
  subject = at;
  entries = objectSources(instance);
  auto* modelInfos = design ? design->getRTLInfos() : nullptr;
  if (modelInfos && modelInfos->getSourceDeclaration())
    entries.push_back(sourceReferenceJson("model_declaration", *modelInfos->getSourceDeclaration()));
}

// At most this many instances per get_source_ranges request; past it the
// rest are answered "found": false. Same as protocol.py's
// MAX_SOURCE_RANGE_INSTANCES.
static constexpr size_t kMaxSourceRangeInstances = 5000;

// The origin ranges of many instances in one reply, for the viewer's
// expression grouping: get_source_ranges {"instances": [id_path, ...]}
// answers source_ranges_response {"instances": [{"id_path", "found",
// "origins": [range, ...]}, ...]}, in request order. Origins only, as
// ranges; an id_path that doesn't resolve, or names the top, is "found":
// false. Mirrors protocol.py's _handle_get_source_ranges().
std::string LocalSNLProvider::buildSourceRangesResponse(const json& req) const {
  json entries = json::array();
  SNLDesign* top = db_ ? db_->getTopDesign() : nullptr;
  const json requested = req.contains("instances") && req["instances"].is_array() ? req["instances"]
                                                                                  : json::array();
  for (size_t i = 0; i < requested.size(); ++i) {
    json entry = {{"id_path", requested[i]}, {"found", false}};
    if (top && i < kMaxSourceRangeInstances && requested[i].is_array()) {
      auto resolved = resolveRequestPath(top, json{{"id_path", requested[i]}});
      if (auto* instance = resolved.ok ? resolved.instance() : nullptr) {
        json origins = json::array();
        if (auto* infos = instance->getRTLInfos())
          for (const auto& origin : infos->getSourceOrigins()) origins.push_back(sourceRangeJson(origin.range));
        entry["found"]   = true;
        entry["origins"] = std::move(origins);
      }
    }
    entries.push_back(std::move(entry));
  }
  return json{{"response", "source_ranges_response"}, {"instances", std::move(entries)}}.dump();
}

// Addressing keys of a get_sources/load_source request, echoed in replies so
// the viewer can name the same object again (load_source from the list).
static const char* const kSourceAddressKeys[] = {"kind", "id_path", "path", "terminal", "net",
                                                 "term_id", "net_id", "bit"};

std::string LocalSNLProvider::buildSourcesResponse(const json& req) const {
  std::string subject;
  json entries;
  requestSources(db_ ? db_->getTopDesign() : nullptr, req, subject, entries);
  json reply = {
    {"response", "sources_response"},
    {"subject",  subject},
    {"sources",  entries}
  };
  for (const char* key : kSourceAddressKeys)
    if (req.contains(key)) reply[key] = req[key];
  return reply.dump();
}

// A source file is sent whole up to this size; past it (a large gate-level
// netlist, typically) only the lines around the reference are, so a click
// doesn't copy hundreds of megabytes into the viewer. Same values as
// protocol.py's MAX_SOURCE_BYTES/SOURCE_CONTEXT_LINES.
static constexpr std::uintmax_t kMaxSourceBytes = 4 * 1024 * 1024;
static constexpr std::uint64_t   kSourceContextLines = 500;

// A source file's text as the Source tab gets it: the whole file up to
// kMaxSourceBytes, else the lines within kSourceContextLines of
// [line, endLine] (`truncated`, from `firstLine`). Read as naja reads its
// inputs, so a gzip-compressed file (a netlist loaded as .v.gz) is its text,
// recognized by its content, not its name. False if it can't be opened;
// throws if a gzip file is corrupt. Mirrors protocol.py's
// read_source_window().
static bool readSourceText(const std::string& path, std::uint64_t line, std::uint64_t endLine,
                           std::string& text, std::uint64_t& firstLine, bool& truncated) {
  auto in = naja::openTextFile(path);
  if (!in) return false;
  const std::uint64_t windowFirst = line > kSourceContextLines ? line - kSourceContextLines : 1;
  const std::uint64_t windowLast  = std::max(line, endLine) + kSourceContextLines;
  // Both are kept until the file proves too large for the whole of it: a
  // gzip file's size on disk doesn't tell.
  std::string whole, window;
  bool tooLarge = false;
  std::string lineText;
  for (std::uint64_t number = 1; std::getline(*in, lineText); ++number) {
    if (!in->eof()) lineText += '\n';
    if (!tooLarge) {
      whole += lineText;
      if (whole.size() > kMaxSourceBytes) {
        tooLarge = true;
        whole.clear();
      }
    }
    if (number >= windowFirst && number <= windowLast) window += lineText;
    if (tooLarge && number >= windowLast) break;
  }
  naja::checkTextFile(*in, path);
  truncated = tooLarge;
  firstLine = tooLarge ? windowFirst : 1;
  text = tooLarge ? std::move(window) : std::move(whole);
  return true;
}

void LocalSNLProvider::addSourceRoot(const std::string& dir) {
  sourceRoots_.push_back(dir);
}

void LocalSNLProvider::addSourceMap(const std::string& from, const std::string& to) {
  sourceMaps_.emplace_back(from, to);
}

// `file` with a leading `prefix` replaced, at a path boundary only (/a/syn
// maps /a/syn/x.v, not /a/synth/x.v); nullopt if it doesn't start so.
static std::optional<std::string> mapPrefix(const std::string& file, const std::string& prefix,
                                            const std::string& replacement) {
  if (prefix.empty() || file.compare(0, prefix.size(), prefix) != 0) return std::nullopt;
  const std::string rest = file.substr(prefix.size());
  const bool boundary = rest.empty() || prefix.back() == '/' || prefix.back() == '\\' ||
                        rest.front() == '/' || rest.front() == '\\';
  if (!boundary) return std::nullopt;
  return replacement + rest;
}

// Where to read a referenced source file. First the path through each source
// map whose prefix it starts with, in order, if a file is there; then an
// absolute path as is; a relative one under the first source root holding
// it, else relative to the current directory. "" if no file is there. Paths
// are opaque producer strings (naja's contract): nothing is canonicalized,
// prefixes compare as written. Mirrors protocol.py's resolve_source_file().
std::string LocalSNLProvider::resolveSourceFile(const std::string& file) const {
  namespace fs = std::filesystem;
  std::error_code ec;
  if (file.empty()) return "";
  for (const auto& [prefix, replacement] : sourceMaps_) {
    auto mapped = mapPrefix(file, prefix, replacement);
    if (mapped && fs::is_regular_file(*mapped, ec)) return *mapped;
  }
  fs::path p(file);
  if (p.is_absolute()) return fs::is_regular_file(p, ec) ? file : "";
  for (const auto& root : sourceRoots_) {
    fs::path candidate = fs::path(root) / p;
    if (fs::is_regular_file(candidate, ec)) return candidate.string();
  }
  return fs::is_regular_file(p, ec) ? file : "";
}

// The file of one source entry of a design object: the request names the
// object as get_sources does, plus the entry's "role" (and "index" for an
// origin). Only files the design references can be read this way -- the
// viewer never names a path itself. The file goes through the provider (not
// read by the viewer directly) because the WASM build has no filesystem.
std::string LocalSNLProvider::buildSourceResponse(const json& req) const {
  std::string subject;
  json entries;
  requestSources(db_ ? db_->getTopDesign() : nullptr, req, subject, entries);
  const json role  = req.value("role", json());
  const json index = req.value("index", json());
  json reply = {
    {"response",   "source_response"},
    {"found",      false},
    {"text",       ""},
    {"first_line", 1},
    {"truncated",  false}
  };
  const json* entry = nullptr;
  for (const auto& e : entries) {
    if (e["role"] == role && (role != "origin" || e.value("index", json()) == index)) {
      entry = &e;
      break;
    }
  }
  if (!entry) {
    Console::Error("load_source: no such source reference");
    return reply.dump();
  }
  for (auto it = entry->begin(); it != entry->end(); ++it) reply[it.key()] = it.value();

  const std::string file = (*entry)["file"].get<std::string>();
  const std::string path = resolveSourceFile(file);
  if (path.empty()) {
    Console::Error("Source file not found: " + file);
    return reply.dump();
  }
  std::string text;
  std::uint64_t firstLine = 1;
  bool truncated = false;
  try {
    const std::uint64_t line    = (*entry)["line"].get<std::uint64_t>();
    const std::uint64_t endLine = (*entry)["end_line"].get<std::uint64_t>();
    if (!readSourceText(path, line, endLine, text, firstLine, truncated)) {
      Console::Error("Source file not found: " + file);
      return reply.dump();
    }
  } catch (const std::exception& e) {
    Console::Error("Can't read source file " + file + ": " + e.what());
    return reply.dump();
  }
  std::error_code ec;
  reply["found"]      = true;
  // Where the host read it, for a viewer on the same machine to open it in
  // an editor. "stale": the file changed after the design was loaded, so the
  // reference's lines may not match it any more.
  reply["path"]       = std::filesystem::absolute(path).string();
  const auto modified = std::filesystem::last_write_time(path, ec);
  reply["stale"]      = !ec && modified > loadedAt_;
  reply["text"]       = std::move(text);
  reply["first_line"] = firstLine;
  reply["truncated"]  = truncated;
  // Undecodable bytes are replaced (as protocol.py does), not thrown on.
  return reply.dump(-1, ' ', false, json::error_handler_t::replace);
}

// ---------------------------------------------------------------------------
// find_source: what lines of a source file became in the design, ready to
// draw -- the reverse of get_sources. See protocol.py's
// _handle_find_source(), which this mirrors, for the rules.
// ---------------------------------------------------------------------------
// At most this many instances (or declared nets) in a reply, and this many
// wires. Same as protocol.py's MAX_FOUND_OBJECTS and MAX_FOUND_NETS.
static constexpr size_t kMaxFoundObjects = 100;
static constexpr size_t kMaxFoundNets    = 500;

namespace {
// Lines of a source file: which references are to them. `file` is a path on
// this machine, or as the design references it. The file itself is never read.
class SourceLines {
  public:
    using Resolve = std::function<std::string(const std::string&)>;

    SourceLines(std::string file, std::uint64_t line, std::uint64_t endLine, Resolve resolve):
        file_(std::move(file)), line_(line), endLine_(endLine), resolve_(std::move(resolve)),
        path_(resolve_(file_)) {}

    // Where the file is, "" if it isn't there.
    const std::string& path() const { return path_; }

    // Whether any reference asked about is to the file, at any line.
    bool referenced() const {
      return std::any_of(isFile_.begin(), isFile_.end(), [](const auto& f) { return f.second; });
    }

    // How closely an object comes from these lines: 0 for a range within
    // them, the number of lines of the narrowest one reaching past them (a
    // flop's always block), nullopt if it has none there.
    template <class T>
    std::optional<std::uint64_t> span(const T* obj) {
      std::optional<std::uint64_t> best;
      forEachRange(obj, [&](const SNLSourceLoc& loc) {
        const std::uint64_t first = loc.line;
        if (first == 0 || !matches(loc)) return;
        const std::uint64_t last = std::max<std::uint64_t>(first, loc.endLine);  // unknown: 0
        if (first > endLine_ || last < line_) return;
        const bool inside = first >= line_ && last <= endLine_;
        const std::uint64_t span = inside ? 0 : last - first + 1;
        best = best ? std::min(*best, span) : span;
      });
      return best;
    }

    // Whether a range of the object starts on these lines.
    template <class T>
    bool starts(const T* obj) {
      bool found = false;
      forEachRange(obj, [&](const SNLSourceLoc& loc) {
        found = found || (loc.line >= line_ && loc.line <= endLine_ && matches(loc));
      });
      return found;
    }

  private:
    std::string   file_;
    std::uint64_t line_, endLine_;
    Resolve       resolve_;
    std::string   path_;
    std::map<NLName, bool> isFile_;  // by referenced path

    bool matches(const SNLSourceLoc& loc) {
      auto [it, inserted] = isFile_.emplace(loc.file, false);
      if (inserted) {
        const std::string file = loc.file.getString();
        if (file == file_) {
          it->second = true;
        } else if (!path_.empty()) {
          std::error_code ec;
          const std::string path = resolve_(file);
          it->second = !path.empty() && std::filesystem::equivalent(path, path_, ec) && !ec;
        }
      }
      return it->second;
    }

    // As objectSources(): the declaration and the origins, else legacy.
    template <class T, class F>
    static void forEachRange(const T* obj, F&& f) {
      const auto* infos = obj->getRTLInfos();
      if (!infos) return;
      if (infos->hasSourceReferences()) {
        if (const auto& declaration = infos->getSourceDeclaration()) f(declaration->range);
        for (const auto& origin : infos->getSourceOrigins()) f(origin.range);
      } else if (infos->hasSourceLoc()) {
        f(*infos->getSourceLoc());
      }
    }
};

using InstanceChain = std::vector<SNLInstance*>;

// Every design below the top once, a design before those it instantiates.
std::vector<SNLDesign*> reachableDesigns(SNLDesign* top) {
  std::vector<SNLDesign*> designs{top};
  std::set<const SNLDesign*> seen{top};
  for (size_t i = 0; i < designs.size(); ++i)
    for (auto* inst : designs[i]->getNonPrimitiveInstances())
      if (seen.insert(inst->getModel()).second) designs.push_back(inst->getModel());
  return designs;
}

// Objects given per design, and their occurrences below the top: a design's
// own before those inside its instances. The total costs no walk of them.
template <class T>
class FoundObjects {
  public:
    struct Occurrence {
      InstanceChain chain;  // the instances down to the object's design
      T*            object;
    };

    void add(const SNLDesign* design, T* object) { own_[design].push_back(object); }
    void clear() { own_.clear(); }
    bool empty() const { return own_.empty(); }

    std::uint64_t total(const SNLDesign* top) { return count(top); }
    std::vector<Occurrence> first(const SNLDesign* top, size_t limit) {
      std::vector<Occurrence> found;
      InstanceChain chain;
      walk(top, chain, limit, found);
      return found;
    }

    // Of objects(design, f), those that come the most closely from the
    // lines (SourceLines::span()).
    template <class Objects>
    void narrowest(SourceLines& lines, const std::vector<SNLDesign*>& designs, Objects&& objects) {
      std::optional<std::uint64_t> best;
      for (auto* design : designs)
        objects(design, [&](T* object) {
          const auto span = lines.span(object);
          if (!span || (best && *span > *best)) return;
          if (!best || *span < *best) {
            best = span;
            clear();
          }
          add(design, object);
        });
    }

  private:
    std::unordered_map<const SNLDesign*, std::vector<T*>> own_;
    std::unordered_map<const SNLDesign*, std::uint64_t>   counts_;

    std::uint64_t count(const SNLDesign* design) {
      if (auto it = counts_.find(design); it != counts_.end()) return it->second;
      std::uint64_t n = 0;
      if (auto it = own_.find(design); it != own_.end()) n = it->second.size();
      for (auto* inst : design->getNonPrimitiveInstances()) n += count(inst->getModel());
      return counts_[design] = n;
    }

    void walk(const SNLDesign* design, InstanceChain& chain, size_t limit,
              std::vector<Occurrence>& found) {
      if (auto it = own_.find(design); it != own_.end())
        for (auto* object : it->second) {
          if (found.size() >= limit) return;
          found.push_back({chain, object});
        }
      for (auto* inst : design->getNonPrimitiveInstances()) {
        if (found.size() >= limit) return;
        if (count(inst->getModel()) == 0) continue;
        chain.push_back(inst);
        walk(inst->getModel(), chain, limit, found);
        chain.pop_back();
      }
    }
};

SNLPath chainPath(SNLDesign* top, const InstanceChain& chain) {
  if (chain.empty()) return SNLPath();
  SNLPath::PathIDDescriptor ids;
  for (auto* inst : chain) ids.push_back(inst->getID());
  return SNLPath(top, ids);
}

// The wires from the outputs of the instances (each the last of its chain)
// to each other's inputs, as a trace's nets: drivers, and only the receivers
// among them.
json wiresBetween(SNLDesign* top, const std::vector<InstanceChain>& chains) {
  auto idsOf = [](const auto& instances, const SNLInstance* last = nullptr) {
    std::vector<unsigned> ids;
    for (auto* inst : instances) ids.push_back(static_cast<unsigned>(inst->getID()));
    if (last) ids.push_back(static_cast<unsigned>(last->getID()));
    return ids;
  };
  std::set<std::vector<unsigned>> found;
  for (const auto& chain : chains) found.insert(idsOf(chain));
  std::set<SNLOccurrence> done;
  json nets = json::array();
  for (const auto& chain : chains) {
    const SNLPath parent = chainPath(top, InstanceChain(chain.begin(), chain.end() - 1));
    for (auto* instTerm : chain.back()->getInstTerms()) {
      if (wireDirection(instTerm->getBitTerm()).direction == 0 || !instTerm->getNet()) continue;
      const SNLOccurrence start(parent, instTerm);
      if (done.count(start)) continue;
      const auto equipotential = equipotentialWithGraph(start);
      std::set<SNLOccurrence> sinks;
      for (const auto& occ : equipotential.getInstTermOccurrencesSet()) {
        auto* pin = occ.getInstTerm();
        if (!found.count(idsOf(occ.getPath().getInstances(), pin->getInstance()))) continue;
        (wireDirection(pin->getBitTerm()).direction == 0 ? sinks : done).insert(occ);
      }
      if (sinks.empty()) continue;
      nets.push_back(equipotentialJson(equipotential, &sinks));
      if (nets.size() == kMaxFoundNets) return nets;
    }
  }
  return nets;
}

// The equipotentials of nets: each once, whole.
json declaredNets(SNLDesign* top, const std::vector<FoundObjects<SNLNet>::Occurrence>& found) {
  std::set<SNLEquipotential> seen;
  json bodies = json::array();
  for (const auto& [chain, net] : found) {
    const SNLPath path = chainPath(top, chain);
    for (auto* bit : net->getBits()) {
      auto components = bit->getComponents();
      if (components.empty()) continue;
      SNLOccurrence start;
      SNLNetComponent* component = *components.begin();
      if (auto* instTerm = dynamic_cast<SNLInstTerm*>(component))
        start = SNLOccurrence(path, instTerm);
      else if (auto* term = dynamic_cast<SNLBitTerm*>(component))  // a port: its instance's pin
        start = chain.empty() ? SNLOccurrence(term)
                              : SNLOccurrence(path.getHeadPath(), chain.back()->getInstTerm(term));
      if (!start.isValid()) continue;
      const auto equipotential = equipotentialWithGraph(start);
      if (!seen.insert(equipotential).second) continue;
      bodies.push_back(equipotentialJson(equipotential));
      if (bodies.size() == kMaxFoundNets) return bodies;
    }
  }
  return bodies;
}
}  // namespace

std::string LocalSNLProvider::buildFindSourceResponse(const json& req) const {
  json reply = {{"response", "find_source_response"}, {"total", 0},
                {"instances", json::array()}, {"nets", json::array()},
                {"referenced", false}, {"stale", false}};
  for (const char* key : {"file", "line", "end_line", "add"})
    if (req.contains(key)) reply[key] = req[key];
  auto isLine = [](const json& v) { return v.is_number_integer() && v.get<std::int64_t>() >= 1; };
  SNLDesign* top = db_ ? db_->getTopDesign() : nullptr;
  const json file = req.value("file", json()), line = req.value("line", json());
  const json endLine = req.value("end_line", line);
  if (!top || !file.is_string() || file.get<std::string>().empty() || !isLine(line) || !isLine(endLine))
    return reply.dump();
  const auto first = line.get<std::uint64_t>();
  SourceLines lines(file.get<std::string>(), first, std::max(first, endLine.get<std::uint64_t>()),
                    [this](const std::string& f) { return resolveSourceFile(f); });
  if (!lines.path().empty()) {
    std::error_code ec;
    const auto modified = std::filesystem::last_write_time(lines.path(), ec);
    reply["stale"] = !ec && modified > loadedAt_;
  }
  try {
    const auto designs = reachableDesigns(top);
    FoundObjects<SNLInstance> instances;
    instances.narrowest(lines, designs, [](SNLDesign* design, auto&& f) {
      for (auto* inst : design->getInstances())
        if (!isAssignInstance(inst)) f(inst);
    });
    if (instances.empty()) {
      // The instances of a module whose definition starts there.
      std::set<const SNLDesign*> defined;
      for (auto* design : designs)
        if (lines.starts(design)) defined.insert(design);
      if (!defined.empty())
        for (auto* design : designs)
          for (auto* inst : design->getNonPrimitiveInstances())
            if (defined.count(inst->getModel())) instances.add(design, inst);
    }
    if (!instances.empty()) {
      reply["kind"]  = "instance";
      reply["total"] = instances.total(top);
      std::vector<InstanceChain> chains;
      for (auto& [chain, inst] : instances.first(top, kMaxFoundObjects)) {
        chain.push_back(inst);
        reply["instances"].push_back(instanceBoxJson(chain));
        chains.push_back(std::move(chain));
      }
      reply["nets"] = wiresBetween(top, chains);
    } else {
      FoundObjects<SNLNet> nets;
      nets.narrowest(lines, designs, [](SNLDesign* design, auto&& f) {
        for (auto* net : design->getNets())
          if (!net->isUnnamed()) f(net);
      });
      if (!nets.empty()) {
        reply["kind"]  = "net";
        reply["total"] = nets.total(top);
        reply["nets"]  = declaredNets(top, nets.first(top, kMaxFoundObjects));
      }
    }
  } catch (const std::exception& e) {
    Console::Error("find_source: " + std::string(e.what()));
  }
  reply["referenced"] = lines.referenced();
  return reply.dump(-1, ' ', false, json::error_handler_t::replace);
}

// General name/value property inspector for whatever object the UI asks
// about (an instance, a term/pin or a net). The instance (or the one
// containing the term/net) is named the same way DiagnosisItem names
// things -- "id_path" (instance ids, preferred) or "path" (instance names),
// root excluded -- see resolveRequestPath() and CLAUDE.md's "Path matching
// convention"; the term or net by id or name (requestTermOrNet()).
// Unknown/unresolvable objects yield an empty properties list rather than an
// error, matching "no properties" semantics.
std::string LocalSNLProvider::buildPropertiesResponse(const json& req) const {
  json properties = json::array();
  std::string subject;

  auto emit = [&](const std::string& name, const std::string& value) {
    properties.push_back({{"name", name}, {"value", value}});
  };

  auto* topDesign = db_ ? db_->getTopDesign() : nullptr;
  if (topDesign) {
    std::string kind = req.value("kind", std::string("instance"));
    auto resolved = resolveRequestPath(topDesign, req);
    SNLDesign*   design   = resolved.design;
    SNLInstance* instance = resolved.instance();
    const std::string at  = displayChain(resolved.chain);

    if (!resolved.ok) {
      Console::Error("get_properties: could not resolve instance path");
    } else if (kind == "term") {
      std::string terminal;
      auto* term = static_cast<SNLTerm*>(requestTermOrNet(design, req, kind, terminal));
      subject = at.empty() ? terminal : at + "/" + terminal;
      if (term) {
        if (req.contains("bit") && !req["bit"].is_null()) {
          auto* bus = dynamic_cast<SNLBusTerm*>(term);
          auto* bit = bus ? bus->getBit(static_cast<NLID::Bit>(req["bit"].get<int>())) : nullptr;
          if (bit) {
            emit("Name",      termName(bit));
            emit("Direction", directionLabel(wireDirection(bit)));
            emit("Bit",       std::to_string(bit->getBit()));
          }
        } else {
          emit("Name",      termName(term));
          emit("Direction", directionLabel(wireDirection(term)));
          if (auto* bus = dynamic_cast<SNLBusTerm*>(term)) {
            emit("MSB", std::to_string(bus->getMSB()));
            emit("LSB", std::to_string(bus->getLSB()));
          }
        }
      }
    } else if (kind == "net") {
      std::string netName;
      auto* net = static_cast<SNLNet*>(requestTermOrNet(design, req, kind, netName));
      subject = at.empty() ? netName : at + "/" + netName;
      if (net) {
        if (req.contains("bit") && !req["bit"].is_null()) {
          auto* bus = dynamic_cast<SNLBusNet*>(net);
          auto* bit = bus ? bus->getBit(static_cast<NLID::Bit>(req["bit"].get<int>())) : nullptr;
          if (bit) {
            emit("Name", bit->getName().getString());
            emit("Bit",  std::to_string(bit->getBit()));
          }
        } else {
          emit("Name", net->getName().getString());
          if (auto* bus = dynamic_cast<SNLBusNet*>(net)) {
            emit("MSB", std::to_string(bus->getMSB()));
            emit("LSB", std::to_string(bus->getLSB()));
          }
        }
      }
    } else { // "instance"
      if (!instance) {
        subject = designName(topDesign);
        emit("Name", subject);
        emit("Type", "Top Design");
      } else {
        subject = displayChain({instance});
        auto* model = instance->getModel();
        emit("Name",  instanceName(instance));  // "" when anonymous
        emit("ID",    std::to_string(instance->getID()));
        emit("Model", model ? designName(model) : "");
        emit("Type",  instanceTypeLabel(model));
      }
    }
  }

  return json{
    {"response",   "properties_response"},
    {"subject",    subject},
    {"properties", properties}
  }.dump();
}
