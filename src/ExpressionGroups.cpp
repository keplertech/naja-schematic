#include "ExpressionGroups.h"

#include <algorithm>
#include <numeric>
#include <tuple>

using nlohmann::json;

bool SourceRange::contains(const SourceRange& o) const {
    if (!known() || !o.known() || file != o.file) return false;
    return std::pair(line, column) <= std::pair(o.line, o.column) &&
           std::pair(o.endLine, o.endColumn) <= std::pair(endLine, endColumn);
}

void readSourceRanges(const json& reply, SourceRanges& out) {
    if (!reply.contains("instances") || !reply["instances"].is_array()) return;
    for (const auto& entry : reply["instances"]) {
        if (!entry.is_object() || !entry.contains("id_path") || !entry["id_path"].is_array()) continue;
        InstancePath path;
        bool ok = true;
        for (const auto& id : entry["id_path"]) {
            if (!id.is_number_unsigned()) { ok = false; break; }
            path.push_back(InstanceRef{ id.get<unsigned>(), "" });
        }
        if (!ok || path.empty()) continue;
        auto& ranges = out[path];
        ranges.clear();
        if (!entry.value("found", false) || !entry.contains("origins") || !entry["origins"].is_array()) continue;
        for (const auto& o : entry["origins"]) {
            if (!o.is_object()) continue;
            SourceRange r;
            r.file      = o.value("file", std::string());
            r.line      = o.value("line", 0);
            r.column    = o.value("column", 0);
            r.endLine   = o.value("end_line", 0);
            r.endColumn = o.value("end_column", 0);
            ranges.push_back(std::move(r));
        }
    }
}

bool isExpressionOperator(PrimitiveType type) {
    switch (type) {
        case PrimitiveType::And: case PrimitiveType::Nand: case PrimitiveType::Or:
        case PrimitiveType::Nor: case PrimitiveType::Xor:  case PrimitiveType::Xnor:
        case PrimitiveType::Inv: case PrimitiveType::Buf:  case PrimitiveType::Mux:
        case PrimitiveType::Add: case PrimitiveType::Sub:  case PrimitiveType::Mul:
        case PrimitiveType::Shl: case PrimitiveType::Shr:  case PrimitiveType::Ashr:
        case PrimitiveType::Eq:  case PrimitiveType::Lt:   case PrimitiveType::DivMod:
        case PrimitiveType::HalfAdder: case PrimitiveType::FullAdder:
            return true;
        default:
            return false;
    }
}

bool isExpressionPath(const InstancePath& path) {
    return !path.empty() && path.back().id >= kExpressionIdBase && path.back().id < kExpressionIdEnd;
}

namespace {

// A path segment the viewer made up (expression groups, constant sources,
// boundary pins, fanout summaries all use ids from kExpressionIdBase up).
bool madeUp(const InstancePath& path) {
    return std::any_of(path.begin(), path.end(), [](const InstanceRef& r) { return r.id >= kExpressionIdBase; });
}

bool isCandidate(const InstTermOccurrence& occ) {
    return !occ.path.empty() && isExpressionOperator(occ.primitiveType) && !occ.has_instances &&
           occ.has_sources && !madeUp(occ.path);
}

InstancePath parentOf(const InstancePath& path) { return InstancePath(path.begin(), path.end() - 1); }

bool anyContains(const std::vector<SourceRange>& outer, const std::vector<SourceRange>& inner) {
    for (const auto& o : outer)
        for (const auto& i : inner)
            if (o.contains(i)) return true;
    return false;
}

std::string baseName(const std::string& file) {
    const auto slash = file.find_last_of("/\\");
    return slash == std::string::npos ? file : file.substr(slash + 1);
}

struct UnionFind {
    std::vector<size_t> parent;
    explicit UnionFind(size_t n) : parent(n) { std::iota(parent.begin(), parent.end(), size_t(0)); }
    size_t find(size_t x) { while (parent[x] != x) x = parent[x] = parent[parent[x]]; return x; }
    void unite(size_t a, size_t b) { a = find(a); b = find(b); if (a != b) parent[std::max(a, b)] = std::min(a, b); }
};

bool drives(const InstTermOccurrence& occ) { return occ.term.direction == Direction::Output; }
bool reads(const InstTermOccurrence& occ)  { return occ.term.direction == Direction::Input; }

}  // namespace

std::vector<InstancePath> expressionCandidates(const std::vector<const Equipotential*>& nets) {
    std::vector<InstancePath> out;
    std::set<InstancePath> seen;
    for (const auto* eq : nets) {
        if (!eq) continue;
        for (const auto& occ : eq->occurrences)
            if (isCandidate(occ) && seen.insert(occ.path).second) out.push_back(occ.path);
    }
    return out;
}

const ExpressionGroup* ExpressionPlan::collapsedGroupOf(const InstancePath& member) const {
    auto it = groupOf.find(member);
    if (it == groupOf.end() || groups[it->second].expanded) return nullptr;
    return &groups[it->second];
}

ExpressionPlan planExpressionGroups(const std::vector<const Equipotential*>& nets,
                                    const SourceRanges& ranges,
                                    const std::set<InstancePath>& expanded,
                                    const std::function<unsigned(const InstancePath&)>& idOf) {
    // The operators with known ranges, numbered; one occurrence of each
    // (for its parent's models).
    std::map<InstancePath, size_t> index;
    std::vector<const InstTermOccurrence*> occs;
    std::vector<const std::vector<SourceRange>*> rangesOf;
    for (const auto* eq : nets) {
        if (!eq) continue;
        for (const auto& occ : eq->occurrences) {
            if (!isCandidate(occ) || index.count(occ.path)) continue;
            auto r = ranges.find(occ.path);
            if (r == ranges.end() || r->second.empty()) continue;
            index.emplace(occ.path, occs.size());
            occs.push_back(&occ);
            rangesOf.push_back(&r->second);
        }
    }
    UnionFind uf(occs.size());
    std::vector<bool> paired(occs.size(), false);
    // Driver -> reader edges within a group: a member that drives another
    // isn't a root.
    std::vector<bool> drivesMember(occs.size(), false);
    for (const auto* eq : nets) {
        if (!eq) continue;
        for (const auto& d : eq->occurrences) {
            if (!drives(d)) continue;
            auto di = index.find(d.path);
            if (di == index.end()) continue;
            for (const auto& r : eq->occurrences) {
                if (!reads(r) || r.path == d.path) continue;
                auto ri = index.find(r.path);
                if (ri == index.end()) continue;
                if (r.path.size() != d.path.size() || parentOf(r.path) != parentOf(d.path)) continue;
                if (!anyContains(*rangesOf[ri->second], *rangesOf[di->second])) continue;
                uf.unite(di->second, ri->second);
                paired[di->second] = paired[ri->second] = true;
                drivesMember[di->second] = true;
            }
        }
    }
    // Components of two or more, in the order of their first operator.
    std::map<size_t, std::vector<size_t>> components;
    for (size_t i = 0; i < occs.size(); ++i)
        if (paired[i]) components[uf.find(i)].push_back(i);
    ExpressionPlan plan;
    for (const auto& [root, members] : components) {
        if (members.size() < 2) continue;
        // The root: a member driving no other member, with the widest origin.
        size_t best = members.front();
        const SourceRange* span = nullptr;
        for (size_t m : members) {
            if (drivesMember[m]) continue;
            for (const auto& r : *rangesOf[m])
                if (r.known() && (!span || r.extent() > span->extent())) { span = &r; best = m; }
        }
        ExpressionGroup g;
        g.key = occs[best]->path;
        for (size_t m : members) g.members.push_back(occs[m]->path);
        std::sort(g.members.begin(), g.members.end());
        if (span) g.span = *span;
        g.label = baseName(g.span.file) + ":" + std::to_string(g.span.line);
        if (g.span.endLine > g.span.line) g.label += "-" + std::to_string(g.span.endLine);
        g.expanded = expanded.count(g.key) > 0;
        g.path = parentOf(g.key);
        g.path.push_back(InstanceRef{ idOf(g.key), g.label });
        const auto& models = occs[best]->pathModels;
        g.pathModels.assign(models.begin(), models.begin() + std::min(models.size(), g.path.size() - 1));
        g.pathModels.resize(g.path.size() - 1);
        g.pathModels.push_back("expression");
        const size_t gi = plan.groups.size();
        for (const auto& m : g.members) plan.groupOf[m] = gi;
        if (!g.expanded) plan.byPath[g.path] = gi;
        plan.groups.push_back(std::move(g));
    }
    return plan;
}

std::optional<Equipotential> groupExpressionNet(const Equipotential& eq, const ExpressionPlan& plan) {
    if (plan.byPath.empty()) return std::nullopt;
    std::vector<const ExpressionGroup*> groupOfOcc(eq.occurrences.size(), nullptr);
    bool any = false;
    for (size_t i = 0; i < eq.occurrences.size(); ++i)
        if ((groupOfOcc[i] = plan.collapsedGroupOf(eq.occurrences[i].path))) any = true;
    if (!any) return std::nullopt;

    Equipotential out = eq;
    // Entirely inside one group: nothing to draw.
    const bool internal = eq.terms.empty() && eq.constantSources.empty() &&
        std::all_of(groupOfOcc.begin(), groupOfOcc.end(),
                    [&](const ExpressionGroup* g) { return g && g == groupOfOcc.front(); });
    if (internal) {
        out.occurrences.clear();
        out.graph.reset();
        return out;
    }
    // The groups driving this net: their members reading it are inside.
    std::set<const ExpressionGroup*> driving;
    for (size_t i = 0; i < eq.occurrences.size(); ++i)
        if (groupOfOcc[i] && drives(eq.occurrences[i])) driving.insert(groupOfOcc[i]);

    // One box pin per (group, net bit, direction); old index -> new (or none).
    using PinKey = std::tuple<const ExpressionGroup*, unsigned, int, std::string, bool>;
    std::map<PinKey, size_t> pinIndex;
    std::vector<std::optional<size_t>> remap(eq.occurrences.size());
    out.occurrences.clear();
    for (size_t i = 0; i < eq.occurrences.size(); ++i) {
        const InstTermOccurrence& occ = eq.occurrences[i];
        const ExpressionGroup* g = groupOfOcc[i];
        if (!g) { remap[i] = out.occurrences.size(); out.occurrences.push_back(occ); continue; }
        const bool output = drives(occ);
        if (!output && driving.count(g)) continue;  // read inside the group that drives it
        // The pin's name: its net's ("<net #id>" when unnamed), a bus bit
        // as its bus's bit (so a bus's bits merge into one pin).
        std::string name = occ.term.getString();
        std::optional<int> bit = occ.term.bit;
        std::string netKey;
        if (occ.term.net) {
            const std::string& n = *occ.term.net;
            const auto bracket = n.find('[');
            name = bracket == std::string::npos ? n : n.substr(0, bracket);
            if (name.empty()) name = displayNetLabel("", occ.term.netId);
            bit = occ.term.netBit;
            netKey = name;
        } else {
            netKey = "#" + std::to_string(occ.term.child_id) + "@" + name;  // older host: per pin
        }
        const PinKey key{ g, occ.term.net ? occ.term.netId : 0u, bit.value_or(-1), netKey, output };
        if (auto it = pinIndex.find(key); it != pinIndex.end()) { remap[i] = it->second; continue; }
        InstTermOccurrence pin = occ;
        pin.path           = g->path;
        pin.pathModels     = g->pathModels;
        pin.primitiveType  = PrimitiveType::Unknown;
        pin.has_instances  = false;
        pin.has_sources    = false;
        pin.blackbox       = BlackBoxKind::None;
        pin.designRef      = DesignRef{};
        pin.bit_term_count.reset();
        pin.term.name      = name;
        pin.term.bit       = bit;
        pin.term.clock     = false;
        pin.term.inverted  = false;
        pin.term.role.clear();
        pin.term.directionStatus = DirectionStatus::Declared;
        remap[i] = out.occurrences.size();
        pinIndex.emplace(key, out.occurrences.size());
        out.occurrences.push_back(std::move(pin));
    }
    if (out.graph) {
        for (auto& node : out.graph->nodes) {
            std::vector<size_t> kept;
            for (size_t oi : node.occurrences)
                if (oi < remap.size() && remap[oi] &&
                    std::find(kept.begin(), kept.end(), *remap[oi]) == kept.end())
                    kept.push_back(*remap[oi]);
            node.occurrences = std::move(kept);
        }
    }
    for (auto& [traceId, instances] : out.traceInstances) {
        std::set<InstancePath> renamed;
        for (const auto& p : instances) {
            const ExpressionGroup* g = plan.collapsedGroupOf(p);
            renamed.insert(g ? g->path : p);
        }
        instances = std::move(renamed);
    }
    return out;
}

void countExpressionPins(std::vector<Equipotential>& nets, const ExpressionPlan& plan) {
    if (plan.byPath.empty()) return;
    std::map<InstancePath, std::set<std::pair<std::string, Direction>>> pins;
    for (const auto& eq : nets)
        for (const auto& occ : eq.occurrences)
            if (plan.byPath.count(occ.path)) pins[occ.path].insert({ occ.term.getString(), occ.term.direction });
    for (auto& eq : nets)
        for (auto& occ : eq.occurrences)
            if (auto it = pins.find(occ.path); it != pins.end()) occ.bit_term_count = it->second.size();
}
