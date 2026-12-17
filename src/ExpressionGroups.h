#pragma once

#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "Types.h"

// ---------------------------------------------------------------------------
// RTL expression groups (View > Group RTL Expressions). An RTL statement
// lowered to many operators (`|irqs_o` becomes a tree of OR gates) is drawn
// as one box, from the source ranges the frontend recorded on each operator
// (their origins, fetched in bulk with get_source_ranges) and the
// connectivity of the nets in view. No new metadata: what today's ranges
// support, and no more.
//
// Two operators are in one group when, in the nets shown:
//  - both are combinational operators (isExpressionOperator(): gates,
//    muxes, word operators; never a flop, whose origin is its whole always
//    block and so contains the logic in it; never an unknown cell),
//    leaves with source references;
//  - they are in the same hierarchical instance;
//  - one drives the other (an output pin and an input pin on one net);
//  - one of the reader's origins contains one of the driver's (same file,
//    a known end). The root of a statement carries the statement's range,
//    a sub-expression its own: containment groups an expression's
//    operators whatever their sub-ranges. Equal ranges count; a shared line
//    alone never does. An origin with no end (a line only) is unknown.
// and groups are what these pairs connect (each of at least two operators).
//
// A collapsed group is a box at a made-up path in the operators' instance
// (an id from kExpressionIdBase up, never sent to the host), with one pin
// per net crossing the group: an input pin per outside net read inside it,
// an output pin per member output a net carries outside. A pin is named
// after its net (a bus net's bits merge into one bus pin, as on any box);
// its pathIds/term stay those of the operator pin it stands for, so pin
// actions (trace, sources) act on the real pin. Nets entirely inside a
// collapsed group aren't drawn.
// ---------------------------------------------------------------------------
inline constexpr unsigned kExpressionIdBase = 0xC0000000u;
inline constexpr unsigned kExpressionIdEnd  = 0xD0000000u;  // kConstantIdBase: the next made-up range

struct SourceRange {
    std::string file;
    int line = 0, column = 0, endLine = 0, endColumn = 0;

    // A range with a file and both ends.
    bool known() const { return !file.empty() && line > 0 && endLine > 0; }
    // `other` inside this range (equal included), both known, same file.
    bool contains(const SourceRange& other) const;
    // Lines then columns spanned, to compare sizes.
    std::pair<int, int> extent() const { return { endLine - line, endColumn - column }; }
    bool operator==(const SourceRange&) const = default;
};
// The origins of the instances asked about (get_source_ranges), by path.
using SourceRanges = std::map<InstancePath, std::vector<SourceRange>>;

// A source_ranges_response's entries, into `out` (keyed by id_path, names
// empty: InstancePath compares by id). An instance not found is recorded
// with no ranges, so it isn't asked about again.
void readSourceRanges(const nlohmann::json& reply, SourceRanges& out);

// Whether an instance of this type can be part of an expression group.
bool isExpressionOperator(PrimitiveType type);
// Whether `path` is an expression group's (its last segment made up).
bool isExpressionPath(const InstancePath& path);

// The operators of `nets` a grouping would need the ranges of (operator
// leaves with source references, not made up), each once, in first-seen
// order.
std::vector<InstancePath> expressionCandidates(const std::vector<const Equipotential*>& nets);

struct ExpressionGroup {
    InstancePath              key;      // its root operator: the group's identity
    InstancePath              path;     // the box's made-up path
    std::vector<std::string>  pathModels;
    std::vector<InstancePath> members;  // sorted
    SourceRange               span;     // the root's widest origin
    std::string               label;    // "file.sv:12" or "file.sv:12-14"
    bool                      expanded = false;  // drawn as its operators
};

struct ExpressionPlan {
    std::vector<ExpressionGroup>   groups;
    std::map<InstancePath, size_t> groupOf;  // every member -> its group
    std::map<InstancePath, size_t> byPath;   // a collapsed group's box path -> its group

    // The group a member is collapsed into, if any.
    const ExpressionGroup* collapsedGroupOf(const InstancePath& member) const;
};

// The groups of `nets` given the ranges known (operators with none aren't
// grouped). Groups whose key is in `expanded` are planned but stay
// expanded. `idOf(key)` gives a group's made-up id (stable per key across
// frames).
ExpressionPlan planExpressionGroups(const std::vector<const Equipotential*>& nets,
                                    const SourceRanges& ranges,
                                    const std::set<InstancePath>& expanded,
                                    const std::function<unsigned(const InstancePath&)>& idOf);

// `eq` with each collapsed group's operators replaced by the group's box:
// nullopt when no collapsed group's operator is on it (drawn as it is); an
// equipotential with no occurrences and no terms when it is entirely inside
// one group (nothing to draw). The graph's occurrence indices follow, and
// the traces' instances name the box.
std::optional<Equipotential> groupExpressionNet(const Equipotential& eq, const ExpressionPlan& plan);

// Sets bit_term_count on every group box occurrence of `nets` to the
// number of distinct pins the box has across them, so it reads as a whole
// interface (no dashed border, nothing to expand from the host).
void countExpressionPins(std::vector<Equipotential>& nets, const ExpressionPlan& plan);
