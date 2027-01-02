#pragma once

#include <compare>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <optional>
#include <vector>

#include <nlohmann/json.hpp>
using json = nlohmann::json;

//
// --- API / JSON types (kept first) ---
//

struct DesignRef {
  int db_id = 0;
  int library_id = 0;
  int design_id = 0;
  bool operator==(const DesignRef&) const = default;
};

// One source reference of a netlist object, an entry of a sources_response
// (see docs/source_information.md). `role` is "declaration" (where the object
// is written in the loaded input), "origin" (where it came from upstream,
// e.g. a Yosys src RTL line; `index` orders them), "model_declaration" (an
// instance's model definition) or "legacy" (naja's unclassified location).
// Lines and byte columns are 1-based and inclusive; 0 means unknown, and an
// unknown end is not made up. "" qualifiers mean unknown, never guessed.
struct SourceRef {
  std::string role;
  std::optional<unsigned> index;
  std::string file;
  std::uint32_t line = 0;
  std::uint32_t column = 0;
  std::uint32_t endLine = 0;
  std::uint32_t endColumn = 0;
  std::string provider;
  std::string language;
  std::string representation;
};

SourceRef parseSourceRef(const json& j);

// "rtl/alu.v:2:14": the reference's start, for a human to read.
std::string sourceRefLocation(const SourceRef& ref);

// Coarse gate/cell function classification for an instance, used to pick a
// standard schematic symbol instead of a generic box (see
// SchematicView::drawInstance()). It comes from naja's modeling of the cell
// -- SNLDesignModeling's truth-table checks (isAnd, isNor, isConst0, ...) and
// isSequential -- never from its name: both LocalSNLProvider
// (getPrimitiveType()) and python/naja_schematic/protocol.py
// (get_primitive_type()) compute it the same way. Unknown is the default for
// anything naja has no such model for -- hierarchical modules, blackboxes,
// cells loaded without Liberty -- and always falls back to the generic box.
// Gate arity (2..N inputs) is NOT part of this enum: the actual input port
// count already carried on InstanceShape::ports is used instead, so no
// separate arity field needs to travel over the wire.
enum class PrimitiveType {
  Unknown = 0,
  And,
  Nand,
  Or,
  Nor,
  Xor,
  Xnor,
  Inv,
  Buf,
  Dff,
  // A flop with a scan mux in front (naja's ScanInput/ScanEnable term
  // roles on a sequential cell): drawn as a mux feeding the flop.
  ScanDff,
  Assign,
  Tie0,    // constant-0 cell (Liberty function "0", e.g. TIEL)
  Tie1,    // constant-1 cell (Liberty function "1", e.g. TIEH)
  Mux,     // 2:1 multiplexer (NLDB0 mux2, or a cell whose truth table is a mux)
  // Word-level NLDB0 operators (SystemVerilog lowering), one box per word.
  Add,
  Sub,
  Mul,
  Shl,     // shift left
  Shr,     // logical shift right
  Ashr,    // arithmetic shift right
  Eq,
  Lt,
  DivMod,  // quotient and remainder
  // Adder cells, recognized from their sum and carry functions together.
  HalfAdder,
  FullAdder,
  // Viewer-side only, never on the wire: a net's structural constant
  // driver (an equipotential's "constant_sources"), drawn as a source tag
  // holding its value -- see SchematicLayout::addConstantSources().
  Constant,
};

inline const char* toString(PrimitiveType t) {
  switch (t) {
    case PrimitiveType::And:    return "and";
    case PrimitiveType::Nand:   return "nand";
    case PrimitiveType::Or:     return "or";
    case PrimitiveType::Nor:    return "nor";
    case PrimitiveType::Xor:    return "xor";
    case PrimitiveType::Xnor:   return "xnor";
    case PrimitiveType::Inv:    return "inv";
    case PrimitiveType::Buf:    return "buf";
    case PrimitiveType::Dff:    return "dff";
    case PrimitiveType::ScanDff: return "scan_dff";
    case PrimitiveType::Assign: return "assign";
    case PrimitiveType::Tie0:   return "tie0";
    case PrimitiveType::Tie1:   return "tie1";
    case PrimitiveType::Mux:    return "mux";
    case PrimitiveType::Add:    return "add";
    case PrimitiveType::Sub:    return "sub";
    case PrimitiveType::Mul:    return "mul";
    case PrimitiveType::Shl:    return "shl";
    case PrimitiveType::Shr:    return "shr";
    case PrimitiveType::Ashr:   return "ashr";
    case PrimitiveType::Eq:     return "eq";
    case PrimitiveType::Lt:     return "lt";
    case PrimitiveType::DivMod: return "divmod";
    case PrimitiveType::HalfAdder: return "half_adder";
    case PrimitiveType::FullAdder: return "full_adder";
    case PrimitiveType::Constant: return "constant";
    default:                    return "unknown";
  }
}

inline PrimitiveType primitiveTypeFromString(const std::string& s) {
  if (s == "and")    return PrimitiveType::And;
  if (s == "nand")   return PrimitiveType::Nand;
  if (s == "or")     return PrimitiveType::Or;
  if (s == "nor")    return PrimitiveType::Nor;
  if (s == "xor")    return PrimitiveType::Xor;
  if (s == "xnor")   return PrimitiveType::Xnor;
  if (s == "inv")    return PrimitiveType::Inv;
  if (s == "buf")    return PrimitiveType::Buf;
  if (s == "dff")    return PrimitiveType::Dff;
  if (s == "scan_dff") return PrimitiveType::ScanDff;
  if (s == "assign") return PrimitiveType::Assign;
  if (s == "tie0")   return PrimitiveType::Tie0;
  if (s == "tie1")   return PrimitiveType::Tie1;
  if (s == "mux")    return PrimitiveType::Mux;
  if (s == "add")    return PrimitiveType::Add;
  if (s == "sub")    return PrimitiveType::Sub;
  if (s == "mul")    return PrimitiveType::Mul;
  if (s == "shl")    return PrimitiveType::Shl;
  if (s == "shr")    return PrimitiveType::Shr;
  if (s == "ashr")   return PrimitiveType::Ashr;
  if (s == "eq")     return PrimitiveType::Eq;
  if (s == "lt")     return PrimitiveType::Lt;
  if (s == "divmod") return PrimitiveType::DivMod;
  if (s == "half_adder") return PrimitiveType::HalfAdder;
  if (s == "full_adder") return PrimitiveType::FullAdder;
  return PrimitiveType::Unknown;
}

// Whether a pin's direction is naja's own, or naja left it Undefined (a
// pin of an unknown cell) and the host inferred one from the netlist or
// found none ("direction_status": "inferred" | "unknown"; the direction
// sent is then the inferred one, or Inout). See DirectionInference.h.
enum class DirectionStatus { Declared, Inferred, Unknown };

inline DirectionStatus directionStatusFromString(const std::string& s) {
  if (s == "inferred") return DirectionStatus::Inferred;
  if (s == "unknown")  return DirectionStatus::Unknown;
  return DirectionStatus::Declared;
}

// An instance's model when it's a black box ("blackbox": "user" |
// "unknown"): a module the design declares with no contents, or a cell no
// loaded library or source defines (an unknown cell).
enum class BlackBoxKind { None, User, Unknown };

inline BlackBoxKind blackBoxKindFromString(const std::string& s) {
  if (s == "user")    return BlackBoxKind::User;
  if (s == "unknown") return BlackBoxKind::Unknown;
  return BlackBoxKind::None;
}

struct InstanceResponseJson {
  std::string name;
  unsigned child_id;
  std::string model_name;
  PrimitiveType primitive_type = PrimitiveType::Unknown;
  DesignRef design_ref;
  bool has_primitives;
  bool has_instances;
  bool has_terms;
  bool has_nets;
  bool has_sources = false;  // see get_sources (CLAUDE.md, "Source references")
  BlackBoxKind blackbox = BlackBoxKind::None;
};

struct InstancesResponseJson {
  bool found;
  int gui_id;
  std::vector<InstanceResponseJson> children;
};

enum class Direction {
  Input,
  Output,
  Inout
};

inline const char* toString(Direction dir) {
  switch (dir) {
    case Direction::Input:  return "Input";
    case Direction::Output: return "Output";
    case Direction::Inout:  return "Inout";
    default:                return "Unknown";
  }
}

// A term's name for a human to read: its name, or "<pin #id>" for an
// unnamed one -- naja's gates for SystemVerilog operators (and_N, or_N,
// ...) have unnamed terms. Not "<#id>", which is an anonymous instance's
// (displayName()), so a pin never reads like an instance. Display only:
// never sent back or parsed; the host addresses terms by id.
inline std::string displayTermName(const std::string& name, unsigned id) {
  return name.empty() ? "<pin #" + std::to_string(id) + ">" : name;
}
// The same for a pin label that already ends in "[bit]" (an
// expanded_instance_terms/instance_resolved term entry): "[3]" of an
// unnamed bus is shown "<pin #id>[3]".
inline std::string displayPinLabel(const std::string& label, unsigned id) {
  return label.empty() || label.front() == '[' ? displayTermName("", id) + label : label;
}
// A net's name for a human to read: its name, or "<net #id>".
inline std::string displayNetName(const std::string& name, unsigned id) {
  return name.empty() ? "<net #" + std::to_string(id) + ">" : name;
}
// The same for a net label that may end in "[bit]" (an equipotential pin's
// "net"): "[3]" of an unnamed bus net is shown "<net #id>[3]".
inline std::string displayNetLabel(const std::string& label, unsigned id) {
  return label.empty() || label.front() == '[' ? displayNetName("", id) + label : label;
}

struct BitTerm {
  std::string name;
  unsigned child_id = 0;
  Direction direction = Direction::Inout;
  std::optional<int> bit;
  bool clock = false;  // a sequential cell's clock pin (naja's isClock)
  // A gate input with a bubble (naja's isInvertedInput: the cell is an
  // AND/NAND/OR/NOR with this input inverted).
  bool inverted = false;
  // naja's term role ("clock", "data_input", "async_reset", ...;
  // SNLTermRole), "" for DataOutput or none set.
  std::string role;
  // Equipotential pins only: the net the pin is on at its own level ("net",
  // "name[bit]" for a bus bit; displayNetLabel()) and its id, when the host
  // sent them (older hosts don't; an unconnected pin has none).
  std::optional<std::string> net;
  unsigned netId = 0;
  std::optional<int> netBit;  // "net_bit": the bit, when the net is a bus-net bit
  char inlineConstant = 0;    // value of a literal on the instance pin itself
  // naja's direction, or inferred, or none (an unknown cell's pin).
  DirectionStatus directionStatus = DirectionStatus::Declared;

  bool operator==(const BitTerm&) const = default;

  // The pin's label: displayTermName() plus "[bit]" for a bus bit.
  std::string getString() const {
    return displayTermName(name, child_id) +
           (bit.has_value() ? ("[" + std::to_string(bit.value()) + "]") : "");
  }

  std::string getDebugString() const {
    return name + " (child_id: " + std::to_string(child_id) +
           ", direction: " + toString(direction) +
           (bit.has_value() ? ", bit: " + std::to_string(bit.value()) : "") + ")";
  }
};

//
// --- Instance paths ---
// An instance is identified by the instances from the top design (excluded)
// down to it: {} is the top design itself. Each segment carries naja's
// instance ID (SNLInstance::getID(), unique among the instances of the
// parent design) and the instance name. The ID is the identity -- segments
// compare by it alone -- because a name doesn't always identify: anonymous
// instances all have the empty name, so sibling anonymous instances would
// collide. The name is kept for display and to match inputs that only name
// instances (legacy name paths, hand-written diagnosis files).
//
// A path stays a list everywhere -- on the wire, as map/set keys, in stores
// -- and is never joined into a string that gets parsed back: escaped
// Verilog names can contain '/' (or any other separator). Composite keys
// are std::tuples. On the wire it travels as two parallel lists, the names
// ("path") and the IDs ("id_path"); see writePath()/readPath().
//

struct InstanceRef {
  unsigned    id = 0;
  std::string name;   // "" for an anonymous instance

  friend bool operator==(const InstanceRef& a, const InstanceRef& b) { return a.id == b.id; }
  friend auto operator<=>(const InstanceRef& a, const InstanceRef& b) { return a.id <=> b.id; }
};

using InstancePath = std::vector<InstanceRef>;

inline std::vector<std::string> pathNames(const InstancePath& path) {
  std::vector<std::string> names;
  names.reserve(path.size());
  for (const auto& seg : path) names.push_back(seg.name);
  return names;
}

inline std::vector<unsigned> pathIds(const InstancePath& path) {
  std::vector<unsigned> ids;
  ids.reserve(path.size());
  for (const auto& seg : path) ids.push_back(seg.id);
  return ids;
}

// An instance's name for a human to read: its name, or "<#id>" for an
// anonymous instance. Display only -- never a key, never parsed back.
inline std::string displayName(const InstanceRef& ref) {
  return ref.name.empty() ? "<#" + std::to_string(ref.id) + ">" : ref.name;
}

// "u1/u2" for a human to read (labels, tooltips, log lines). Never parse it
// or use it as a key.
inline std::string displayPath(const InstancePath& path) {
  std::string out;
  for (size_t i = 0; i < path.size(); ++i) {
    if (i) out += '/';
    out += displayName(path[i]);
  }
  return out;
}

// Writes `path` into a request/message as its name list (`namesKey`) and
// its ID list (`idsKey`) -- "path"/"id_path" in most messages,
// "instance_path"/"instance_id_path" for the echoed tags.
void writePath(json& j, const InstancePath& path,
               const char* namesKey = "path", const char* idsKey = "id_path");
// Reads back what writePath() wrote. nullopt when the ID list is missing or
// malformed, or the two lists differ in length (names may be absent: they
// are only for display).
std::optional<InstancePath> readPath(const json& j,
                                     const char* namesKey = "path", const char* idsKey = "id_path");

struct InstTermOccurrence {
  InstancePath path;               // instance ids + names, leaf last
  std::vector<unsigned> pathIds;   // pathIds(path) (used to send load_equipotential)
  std::vector<std::string> pathModels; // model name per path entry ("" when the provider omits it)
  BitTerm term;
  DesignRef designRef;             // model of the tail instance — used to fetch its full interface
  PrimitiveType primitiveType = PrimitiveType::Unknown;  // tail instance's model, see PrimitiveType
  // True when the tail instance's own model has sub-instances worth showing
  // in a nested schematic — drives the hierarchy expand/collapse glyph.
  bool has_instances = false;
  // Total bit-term count of the tail instance's model (bus terms counted per
  // bit), if the provider sent it -- used to tell a fully-shown interface
  // from a partial one.
  std::optional<size_t> bit_term_count;
  // Whether the tail instance has source references (get_sources).
  bool has_sources = false;
  BlackBoxKind blackbox = BlackBoxKind::None;  // the tail instance's model
  // A constant source the viewer made up (primitiveType Constant): its
  // value, '0', '1', 'x' or 'z'; 0 for a real pin.
  char constantValue = 0;
  bool operator==(const InstTermOccurrence&) const = default;
};

// A net's structural constant value on the wire ("0", "1", "x", "z"; X/Z
// in either case) as '0', '1', 'x', 'z'; 0 for anything else.
char constantValueFromString(const std::string& s);
char readInlineConstant(const json& pin);

// A constant net driving an equipotential ("constant_sources" entry): its
// value, and the net it is, at `path` ({} = the top).
struct ConstantSource {
  char                     value = 0;
  InstancePath             path;
  std::vector<std::string> pathModels;
  std::string              net;        // "" for an anonymous constant net
  std::optional<unsigned>  netId;
  std::optional<int>       netBit;
  bool operator==(const ConstantSource&) const = default;
};

struct TermResponseJson {
  std::string name;
  unsigned child_id;
  Direction direction;
  std::optional<int> msb;
  std::optional<int> lsb;
  bool has_sources = false;  // the term, or any bit of a bus term
  DirectionStatus directionStatus = DirectionStatus::Declared;
};

struct TermsResponseJson {
  bool found;
  int gui_id;
  std::vector<TermResponseJson> children;
};

// A net has no direction (unlike a term) -- it's just a signal, identified
// by name/bit rather than by the provider-specific numeric child_id a term
// carries for building load_equipotential requests (see NetlistTree's
// NetlistTreeNetNode -- nets don't offer a "Show Equipotential" action).
struct NetResponseJson {
  std::string name;
  std::optional<unsigned> net_id;  // SNLNet id in its design; absent from older hosts
  std::optional<int> msb;
  std::optional<int> lsb;
  bool has_sources = false;  // the net, or any bit of a bus net
  bool port = false;  // every bit on a term of its design (a port's net)
};

struct NetsResponseJson {
  bool found;
  int gui_id;
  std::vector<NetResponseJson> children;
};

// A net's structure across the hierarchy (an equipotential's "graph"): one
// node per net segment -- the net in one design, at one path -- holding the
// equipotential's pins on it (indices into its `occurrences`/`terms`), and
// the edges joining segments: through the pin of a hierarchical instance
// (outer -> inner) or through an assign (input -> output).
struct NetGraphNode {
  InstancePath        path;   // the instance whose design holds the net ({} = top)
  std::string         net;    // "name", "name[bit]"
  std::vector<size_t> occurrences;
  std::vector<size_t> terms;
  std::optional<unsigned> netId;  // "net_id": a bus bit's is its bus's
  std::optional<int>      bit;    // a bus-net bit's
  std::vector<std::string> pathModels;  // the model of each level of `path`
  char                    constant = 0;  // a constant net's value ('0', '1', 'x', 'z')
  bool operator==(const NetGraphNode&) const = default;
};
struct NetGraphEdge {
  bool   port = true;          // false: an assign
  size_t from = 0, to = 0;     // node indices
  // A port edge's pin: the hierarchical instance (last in `path`) and its term.
  InstancePath             path;
  std::vector<std::string> pathModels;
  BitTerm                  pin;
  bool operator==(const NetGraphEdge&) const = default;
};
struct NetGraph {
  std::vector<NetGraphNode> nodes;
  std::vector<NetGraphEdge> edges;
  bool operator==(const NetGraph&) const = default;
};

struct Equipotential {
  bool found;
  std::vector<BitTerm> terms;
  std::vector<InstTermOccurrence> occurrences;
  // The host's "graph" for this net, when it sent one.
  std::optional<NetGraph> graph;
  // Its structural constant drivers: naja's summary ("constant": the value
  // they drive, 0 when none or when they disagree) and each constant net
  // ("constant_sources"). Absent from older hosts: nothing is drawn for them.
  char constant = 0;
  std::vector<ConstantSource> constantSources;
  // Viewer-side, not part of the wire format: who put this net in the view
  // (see GUIData::addEquipotential). `traceIds` lists the driver traces
  // (TraceStore ids) that reached it; `direct` is set when it was also shown
  // on its own (Show Equipotential, a pin click). A net stays in the view
  // while it has at least one of them.
  std::vector<int> traceIds;
  bool direct = false;
  // Per trace in `traceIds`, the instances its own reply listed on this net.
  // A trace's partial net (drivers + the receivers it entered through) folded
  // into a fuller net already shown doesn't reach that net's other readers,
  // so a gate counts as reached by a trace only through these.
  std::map<int, std::set<InstancePath>> traceInstances;
  // Tells this net from any other the viewer ever received (an address may be
  // reused): what EquipotentialTreeView keeps its trees by.
  std::uint64_t serial = nextSerial();
  static std::uint64_t nextSerial() {
    static std::uint64_t last = 0;
    return ++last;
  }
  bool operator==(const Equipotential&) const = default;
};

// True when every endpoint (top-level term or instance pin) of `candidate` is
// already one of `shown`'s -- adding it to the view would only redraw wires
// already there. Covers exact duplicates (clicking a pin whose net is shown)
// and the partial nets of a driver trace (which list only the receivers the
// trace entered through) whose full net is already displayed.
bool equipotentialCovers(const Equipotential& shown, const Equipotential& candidate);

//
// --- Diagnosis overlay types ---
// A diagnosis_response annotates an already-loaded netlist with findings from
// an external AI/formal-verification loop (e.g. kepler-formal, naja-scope).
// See DiagnosisStore for how these are indexed and queried during rendering.
//

enum class DiagnosisKind {
  Instance,
  Net
};

// Ordered so "worse" severities compare greater (used to pick the worst
// severity among multiple diagnostics on the same instance/net).
enum class DiagnosisSeverity {
  Info    = 0,
  Warning = 1,
  Error   = 2
};

inline const char* toString(DiagnosisSeverity s) {
  switch (s) {
    case DiagnosisSeverity::Info:    return "Info";
    case DiagnosisSeverity::Warning: return "Warning";
    case DiagnosisSeverity::Error:   return "Error";
    default:                         return "Unknown";
  }
}

struct DiagnosisItem {
  DiagnosisKind             kind     = DiagnosisKind::Instance;
  // The flagged instance (Kind::Instance) or the instance containing the
  // flagged terminal (Kind::Net), root excluded; empty = top level. Given
  // by IDs (`idPath`, preferred: the only way to name an anonymous
  // instance) and/or by names (`path`, used when `idPath` is absent).
  std::vector<std::string>             path;
  std::optional<std::vector<unsigned>> idPath;
  std::string               terminal;          // pin/port base name (no bus-bit suffix); Kind::Net only
  // Kind::Net: the pin's term by id in the containing instance's model
  // (preferred: the only way to name an unnamed term, as naja's operator
  // gates have), and optionally one bit of a bus term (absent: every bit).
  std::optional<unsigned>   termId;
  std::optional<int>        bit;
  DiagnosisSeverity          severity = DiagnosisSeverity::Info;
  std::string               message;
  std::string               source;            // e.g. "kepler-formal", "naja-scope"

};

//
// --- Properties overlay types ---
// A general name/value inspector for whatever object is currently selected
// (an instance or a term/pin). Unlike diagnosis_response, this is a
// request/response pair (get_properties -> properties_response), answered by
// both LocalSNLProvider (native) and najaeda_server.py (WASM/browser) the
// same way load_terms etc. are. The object is identified the same way
// DiagnosisItem identifies things: a list of instance names (root
// excluded), not provider-specific numeric ids, so both backends resolve it
// by walking instance names from the top design.
//

struct PropertyItem {
  std::string name;
  std::string value;
};

struct PropertiesResponseJson {
  std::vector<PropertyItem> properties;
};


//
// --- Renderer / UI types (kept separate from the JSON / API types above) ---
//

#include <imgui.h>
#include "Theme.h"

struct Port {
    int id = 0;
    std::string name;
    float lx = 0.0f;    // normalized local x (-0.5..0.5)
    float ly = 0.0f;    // normalized local y (-0.5..0.5)
    Direction direction = Direction::Inout; // logical direction for geometry
    // A pin naja left Undefined (an unknown cell's): its side is the
    // inferred direction's, or the right for an unknown one, which is
    // marked "?" (SchematicView) -- see DirectionStatus.
    DirectionStatus directionStatus = DirectionStatus::Declared;
    bool isInput = false; // used by renderer to pick red/green
    ImU32 color = 0;      // optional explicit color override (0 == no override)
    // True when this pin represents multiple merged bus bits rather than a
    // single bit/scalar terminal — drives a distinct draw style and expands
    // the bus (instead of load_equipotential) on click.
    bool isBus = false;
    // A bit of a bus shown expanded on a box: the bus's index among the
    // box's expanded buses. Its bits are adjacent pins on one side, drawn
    // inside a bracket that ties them together (SchematicView). -1: none.
    int busBracket = -1;
    // True when this pin's net isn't in the view yet (only revealed by
    // expanding the instance's full interface): clicking it adds that net.
    // Drawn with an open-circle stub so it reads as "more to see here".
    bool open = false;
    // An open pin whose net has been requested but hasn't arrived yet.
    bool pending = false;
    // A sequential cell's clock pin, as naja models it (never guessed from
    // the pin name) -- drawDffInstance() marks it with the clock notch.
    bool clock = false;
    // naja's term role ("scan_input", "scan_enable", "clock", ...; "" for a
    // data pin), or a mux's input ("mux_select", "mux_data0", "mux_data1"):
    // places the pins of a scan flop or a mux (scanPinGroup()).
    std::string role;
    // A gate input naja models as inverted, or an adder cell's complemented
    // output: drawn with a bubble between its tick and the body
    // (SchematicView's drawInputLeads(), drawOutputBubbles()).
    bool inverted = false;
    // The host found nothing else on this pin's net (EquipotentialView::
    // markUnconnected()): drawn with a no-connect cross, never "open".
    bool unconnected = false;
    char inlineConstant = 0;
    std::vector<std::pair<int, char>> inlineConstantBits;  // collapsed bus
    std::string inlineConstantLabel;
    // Every bit of the collapsed bus is tied: nothing else is routed to
    // the pin, so its tag sits level with it, on the tick's end.
    bool inlineConstantAll = false;
    // Open review threads on this pin's term (ReviewStore::pinThreads):
    // a numbered disc by the pin, in `reviewColor`, like a box's badge.
    int   reviewOpen = 0;
    ImU32 reviewColor = 0;
    // Host styling (StyleStore::termStyle): the tick's color, below the
    // diagnosis `color`; its width (world units, 0 = default); a label
    // drawn instead of `name` (display only: `name` stays the identity).
    ImU32       styleColor = 0;
    float       styleWidth = 0.0f;
    std::string label;
    // A host style's label on the net this pin drives (StyleStore), drawn
    // above the wire just past the pin, and its world width: part of the
    // shape's footprint (SchematicLayout::netLabelPlaces()). Right-side pins
    // only; empty for an unlabeled net.
    std::string netLabel;
    float       netLabelW = 0.0f;
    // A module frame's pin (SchematicLayout::splitNet): where a net crosses
    // the frame's edge, drawn as a marker on the edge and its name inside.
    // It has two faces at the same point, one per side of the edge: this
    // port is the outer one (its wire leaves the frame), or with `innerFace`
    // the inner one (its wire goes into the frame), which isn't drawn.
    bool framePin  = false;
    bool innerFace = false;
    // The captured value (SignalValueStore) of the net at a pin on a frame's
    // edge -- a frame pin's outer face, or an opened instance's pin -- drawn
    // next to its name, and the world width kept for it, whatever the value.
    std::string edgeValue;
    float       edgeValueW = 0.0f;
};

// A mux's body in its symbol. For a mux (PrimitiveType::Mux) whose select pin
// is known: the trapezoid, `flopX` unused. For a scan flop (ScanDff), as SchematicLayout::
// symbolGeometry() lays it out: offsets from the symbol's top-left, world
// units. The mux's body runs from the left edge to `right`, `top` to
// `bottom`; a select pin's lead runs along its row to `selectX` and rises
// into the mux's bottom, its name right of the riser; the flop's box runs
// from `flopX` to the symbol's right edge, the other inputs' leads reaching
// it past the mux.
struct ScanMuxGeometry {
    float right = 0.0f, top = 0.0f, bottom = 0.0f, selectX = 0.0f, flopX = 0.0f;
};

struct InstanceShape {
    int id = 0;
    // The instance this box stands for (a module frame's module); {} for a
    // top-level port stub. The identity key -- `name` is only displayed.
    InstancePath path;
    std::string name;       // display label (displayPath(path) for an instance box)
    // Optional display label overriding `name` on the box (e.g. just the
    // leaf name when a hierarchy frame around the box already shows the
    // rest of the path).
    std::string label;
    // Gate/cell function classification — drives the standard-shape dispatch
    // in SchematicView::drawInstance(); PrimitiveType::Unknown draws the
    // generic box. Actual input-pin count (2..N) comes from `ports` below,
    // not from this enum.
    PrimitiveType primitiveType = PrimitiveType::Unknown;
    // A cell no loaded library or source defines (BlackBoxKind::Unknown):
    // drawn as an unknown cell (SchematicView), its pins' sides inferred.
    BlackBoxKind blackbox = BlackBoxKind::None;
    std::string modelName;  // "port" for a top-level port stub, else empty
    // A "port" standing for an opened instance's pin (SchematicLayout::
    // BoundaryPin), on its frame's edge: drawn as a frame pin (a marker on
    // the edge, its name inside) rather than a flag, open outside the frame.
    bool onFrameEdge = false;
    // A "port" standing for an opened instance's pin, framed or not: a
    // hierarchical pin, never drawn as a top-level port's flag (its path is
    // the owner's plus a made-up segment).
    bool hierPin = false;
    // The instance's cell model (the last of its path's model names; "" if
    // unknown), drawn under the symbol when `showModel` is set -- see
    // ViewOptions' instance_label. `hideName` leaves the name out (the
    // "model" choice). Both are part of the symbol's footprint
    // (SchematicLayout::footprintWidth()/footprintHeight()).
    std::string model;
    bool        showModel = false;
    bool        hideName  = false;
    // A fanout summary: the `summaryCount` sinks of one net gathered into one
    // box (ViewOptions' max_sinks/group_by), labeled by `name`. Drawn as a
    // stack of boxes; clicking it expands it into its sinks. Its `path` is a
    // made-up one (EquipotentialView), never sent to the host.
    bool        isSummary    = false;
    int         summaryCount = 0;
    // What its sinks have in common (the group_by key): the model, the
    // module's path, the role or pin name. Named in the SVG export.
    std::string summaryGroup;
    float x = 0.0f;
    float y = 0.0f;  // world coords (top-left)
    float w = 100.0f;
    float h = 50.0f;  // size in world units
    // When true, only a subset of ports is shown (e.g. only those on the
    // current net).  The renderer draws a dashed border so the user knows
    // the instance can be expanded to reveal its full interface (solid when
    // zoomed out until names disappear).
    bool partialInterface = false;
    // Set on a ScanDff box (where its mux and flop are drawn) and on a Mux
    // whose pins' roles are known (its body, above the select's row).
    std::optional<ScanMuxGeometry> scanMux;
    // Severity color from DiagnosisStore::instanceColor(), else the trace
    // convergence color when two visible traces go through it, 0 if neither.
    // Drawn as an extra outline so it doesn't fight partialInterface's dash.
    ImU32 diagOutline = 0;
    // Width of that outline, world units (StyleStore width); 0 = default.
    float outlineWidth = 0.0f;
    // Host styling's body fill (StyleStore): replaces the default fill, or
    // tints it when not opaque. 0 = default.
    ImU32 fill = 0;
    std::vector<Port> ports;
    // A constant source (PrimitiveType::Constant): its value, drawn in it.
    char constantValue = 0;

    // --- Hierarchy embedding (nested boxes) ---
    // True when this instance's model has sub-instances — draws the small
    // expand/collapse glyph (see hierToggleGlyphRect() below).
    bool hasChildren = false;
    // True when currently showing its internals nested inside this box
    // (drives "+" vs "-" on the glyph); its children are other entries in
    // the same flat SchematicView::instances vector with parentShapeId
    // pointing back at this shape's id.
    bool hierExpanded = false;
    // Its host refused to open it (more instances than can be drawn at
    // once): the "+" is drawn greyed.
    bool openRefused = false;
    // -1 = top-level box; otherwise the id of the InstanceShape this box is
    // nested inside of.
    int parentShapeId = -1;

    // --- Hierarchy grouping (driver traces) ---
    // True for a frame standing for a hierarchical module that encloses some
    // of the traced leaf instances (see EquipotentialView's hierarchy
    // grouping). Drawn as a translucent labeled frame *under* the nets rather
    // than an opaque box, has no ports, and is never a parentShapeId target:
    // the leaves it surrounds stay top-level shapes so the existing wiring/
    // hit-test code is unaffected.
    bool isHierGroup = false;
    // Nesting depth of a hierarchy group frame (1 = directly under the top
    // design), used to shade nested frames progressively.
    int  hierDepth = 0;
    // The instance (or module frame) selected in the viewer -- see
    // SelectionStore. Drawn with a selection outline.
    bool selected = false;
    // Open review threads on this instance (ReviewStore), drawn as a
    // numbered badge on the box's top-right corner in `reviewColor` (the
    // worst open severity's color). 0 = no badge.
    int   reviewOpen = 0;
    ImU32 reviewColor = 0;
};

// A net in the schematic (one routed wire tree), named by the pin its wires
// start from -- the driver when it has one: an instance pin, or a top-level
// port (`port` set, `path` {}). `pin` is the pin as drawn (a collapsed bus's
// base name). Rebuilt from the shapes each frame, so it stays the same when
// the layout moves; it names what's drawn, not a netlist object.
struct SchematicNetRef {
    InstancePath path;
    std::string  pin;
    bool         port = false;

    friend bool operator==(const SchematicNetRef&, const SchematicNetRef&) = default;
    friend auto operator<=>(const SchematicNetRef&, const SchematicNetRef&) = default;
};

// A net as get_sources/get_properties address it (kind "net"): the
// instance whose design holds it ({} = the top), its id (a bus bit's: its
// bus's) and, for one bit of a bus, the bit.
struct NetAddress {
    InstancePath       path;
    unsigned           netId = 0;
    std::optional<int> bit;

    friend bool operator==(const NetAddress&, const NetAddress&) = default;
    friend auto operator<=>(const NetAddress&, const NetAddress&) = default;
};

struct NetWire {
    int id = 0;
    int srcInstance = 0;
    int srcPortId = 0;
    int dstInstance = 0;
    int dstPortId = 0;
    // Default: near-monochrome. Color is reserved for
    // highlighting (diagnosis severity, selection, driver traces) via an explicit override
    // further down the pipeline -- see EquipotentialView.cpp's srcPort/
    // dstPort->color checks -- rather than being a per-net decoration.
    ImU32 color = kPaperWireColor;  // a view draws it in its palette (Theme.h)
    // Host styling of its net (StyleStore::netStyle): a color used over
    // trace colors but under a diagnosis `color` (0 = none), a wire width
    // (world units, 0 = default) and a label drawn on the wire.
    ImU32       styleColor = 0;
    float       width = 0.0f;
    std::string label;
    bool        labelIsAnnotation = false;  // StyleAttrs::annotation
    // The visible driver traces (TraceStore ids) this wire is on, and whether
    // it's only in the view for traces that are hidden (drawn faint so the
    // layout doesn't move). Turned into `color` once wires are merged --
    // see EquipotentialView's traceWireColor(); a diagnosis color wins.
    std::vector<int> traceIds;
    bool faint = false;
    // True when this wire represents multiple merged bus-bit nets between
    // the same two (merged) pins — drawn thicker, with a diagonal bus slash.
    bool isBus = false;
    // -1 = a top-level net (drawn under all instances, as before). Otherwise
    // the id of the InstanceShape whose internals this net belongs to — drawn
    // right after that instance's own box so its opaque fill doesn't hide
    // wiring nested inside it, but before that instance's children so the
    // children still render on top.
    int containerShapeId = -1;
    // Drawn as part of its driver pin's routed tree (SchematicView::routes)
    // rather than on its own.
    bool routed = false;

    // Best-effort display name for the underlying net (driver pin/port name,
    // or the InternalNet name for hierarchy-embedded nets), shown next to
    // the bus slash mark on a merged bus wire -- see SchematicView::drawNet.
    std::string netName;
    // The net this wire draws, when the host said (older hosts don't): what
    // a right-click on it asks Show Sources/Show Properties about. A bus
    // wire's has no bit.
    std::optional<NetAddress> net;
    // Every bit's net this wire carries, as each bit's wire named it (one
    // unless merged): a bus wire's, or a bus tree's, name is made from
    // them (EquipotentialView's busWireName()).
    std::vector<std::pair<std::string, std::optional<NetAddress>>> bitNets;
    // The shown equipotentials it's part of, as indices in this frame's
    // list: what ties together a net's wires on both sides of a frame.
    std::vector<int> equis;
};

// World-space point where a pin meets its box (and where its wire attaches):
// lx/ly are normalized -0.5..0.5 across the box, 0 at its center.
inline ImVec2 portAnchor(const InstanceShape& inst, const Port& port) {
    return ImVec2(inst.x + inst.w * (0.5f + port.lx),
                  inst.y + inst.h * (0.5f + port.ly));
}

// World-space rect of an instance's hierarchy expand/collapse glyph
// (a small square straddling the box's top border, near its right corner,
// clear of the instance name drawn above the left corner). Shared by
// SchematicView's draw code and EquipotentialView's click hit-test so the
// two never drift apart.
inline void hierToggleGlyphRect(const InstanceShape& inst,
                                float& x0, float& y0, float& x1, float& y1) {
    x0 = inst.x + inst.w - 20.0f;
    x1 = x0 + 16.0f;
    y0 = inst.y - 2.0f;
    y1 = y0 + 16.0f;
}

// True when a box is large enough to host the hierarchy toggle glyph
// (excludes zero-size term stubs and other tiny/degenerate shapes).
inline bool canShowHierToggle(const InstanceShape& inst) {
    return inst.hasChildren && inst.w >= 40.0f && inst.h >= 30.0f;
}

// Renderer-side term/occurrence types (used only by the UI renderer)
struct Term {
    Direction direction = Direction::Inout;
    std::string name;
    std::string getString() const { return name; }
};

struct Occurrence {
    std::vector<std::string> path; // instance path, last element is instance name
    Term term;
};

// Renderer-side equipotential (keeps renderer expectations separate from API types)
struct RenderEquipotential {
    std::vector<Term> terms;
    std::vector<Occurrence> occurrences;
};

/* JSON deserializers (declarations kept for project) */
void from_json(const json& j, DesignRef& d);
void from_json(const json& j, InstanceResponseJson& r);
void from_json(const json& j, InstancesResponseJson& r);
void from_json(const json& j, TermsResponseJson& r);
void from_json(const json& j, NetsResponseJson& r);
void from_json(const json& j, Equipotential& e);
void from_json(const json& j, DiagnosisItem& d);
void from_json(const json& j, PropertyItem& p);
void from_json(const json& j, PropertiesResponseJson& r);
