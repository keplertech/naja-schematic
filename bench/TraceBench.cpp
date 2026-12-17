// Benchmarks of an RTL trace: a driver trace's reply received by the
// viewer's own message handling (setupProvider()), then laid out and drawn
// headless with the module frames (Show Hierarchy), as a page's start trace
// is. The reply is synthetic, built here in the host's format: no naja, no
// host.
//
// Its cone has the shape of an RTL core's sleep output traced back: an
// inverter and a 4-input OR at the top, fed by a flop, two top-level inputs
// and an interrupt-pending signal coming out of a module two levels down,
// where it's the reduction OR of a word: `bits - 1` OR2 gates in a tree,
// reading the bits of a word-level AND of a top-level input bus (through
// two module ports) and a register's output (in a module one level further
// down). The operators SystemVerilog elaboration makes for one statement,
// what grouping RTL expressions would collapse.
#include <benchmark/benchmark.h>

#include <algorithm>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "EquipotentialView.h"
#include "ExpressionGroups.h"
#include "GUIData.h"
#include "HeadlessView.h"
#include "INetlistProvider.h"
#include "SchematicView.h"
#include "TraceStore.h"
#include "Types.h"
#include "ViewOptions.h"

namespace {

using nlohmann::json;

json sourceRangesReply(const json& request);

// Keeps the viewer's message handler, to hand it the reply; answers only
// get_source_ranges (grouping RTL expressions), at once, as a host in the
// page does; nothing else asked changes anything measured.
class TraceProvider : public INetlistProvider {
  public:
    void send(const std::string& msg) override {
        if (!deliver || msg.find("get_source_ranges") == std::string::npos) return;
        const json req = json::parse(msg);
        if (req.value("request", "") == "get_source_ranges") deliver(sourceRangesReply(req).dump());
    }
    void on_open(std::function<void()>) override {}
    void on_message(std::function<void(const std::string&)> cb) override { deliver = std::move(cb); }
    void on_close(std::function<void()>) override {}
    void on_error(std::function<void(const std::string&)>) override {}

    std::function<void(const std::string&)> deliver;
};

// One level of an instance path, as the host writes it: [name, id, model].
json level(const std::string& name, unsigned id, const char* model) { return json::array({ name, id, model }); }

// Instance paths, root excluded.
const json kTop = json::array();
json core() { return json::array({ level("u_core", 1, "core") }); }
json regs() { return json::array({ level("u_core", 1, "core"), level("u_regs", 2, "regs") }); }
json csr() {
    return json::array({ level("u_core", 1, "core"), level("u_regs", 2, "regs"), level("u_mie_csr", 3, "csr") });
}
json in(json path, json leaf) {
    path.push_back(std::move(leaf));
    return path;
}

enum Dir { kIn = 0, kOut = 1 };

// Whether the reply's leaves say they have source references (for the
// grouped benchmarks; the others' reply is left as it was measured).
bool g_withSources = false;

// A leaf pin: an occurrence of an equipotential body.
json occ(json path, const char* name, unsigned childId, Dir dir, const char* type, size_t bitTerms,
         const std::string& net, unsigned netId, std::optional<int> bit = std::nullopt) {
    json o = { { "path", std::move(path) }, { "name", name }, { "child_id", childId }, { "direction", dir },
               { "primitive_type", type }, { "bit_term_count", bitTerms }, { "net", net }, { "net_id", netId } };
    if (bit) o["bit"] = *bit;
    if (g_withSources) o["has_sources"] = true;
    return o;
}

// The origins of the cone's operators, as the host answers them: the
// reduction's OR gates in u_regs (core 1 / regs 2, ids 100 up) at the
// reduction's range, the root (the highest id asked) also at the whole
// assignment's; the AND (50) a statement of its own; anything else none.
json sourceRangesReply(const json& request) {
    auto range = [](int line, int col, int endCol) {
        return json{ { "file", "/rtl/regs.sv" }, { "line", line }, { "column", col },
                     { "end_line", line }, { "end_column", endCol } };
    };
    unsigned root = 0;
    for (const auto& ids : request["instances"])
        if (ids.size() == 3 && ids[2].get<unsigned>() >= 100) root = std::max(root, ids[2].get<unsigned>());
    json entries = json::array();
    for (const auto& ids : request["instances"]) {
        json origins = json::array();
        const unsigned leaf = ids.empty() ? 0 : ids.back().get<unsigned>();
        if (ids.size() == 3 && leaf >= 100) {
            origins.push_back(range(40, 26, 32));
            if (leaf == root) origins.push_back(range(40, 10, 32));
        } else if (ids.size() == 3 && leaf == 50) {
            origins.push_back(range(39, 10, 30));
        }
        entries.push_back({ { "id_path", ids }, { "found", true }, { "origins", std::move(origins) } });
    }
    return { { "response", "source_ranges_response" }, { "instances", std::move(entries) } };
}

// A top-level port pin: a term of an equipotential body.
json term(const char* name, unsigned childId, Dir dir, std::optional<int> bit = std::nullopt) {
    json t = { { "name", name }, { "child_id", childId }, { "direction", dir }, { "net", name },
               { "net_id", childId } };
    if (bit) t["bit"] = *bit;
    return t;
}

json node(json path, const std::string& net, unsigned netId, json occurrences, json terms = json::array(),
          std::optional<int> bit = std::nullopt) {
    json n = { { "path", std::move(path) }, { "net", net }, { "net_id", netId },
               { "occurrences", std::move(occurrences) }, { "terms", std::move(terms) } };
    if (bit) n["bit"] = *bit;
    return n;
}

json portEdge(size_t from, size_t to, json pinPath, const char* name, unsigned childId, Dir dir,
              std::optional<int> bit = std::nullopt) {
    json pin = { { "path", std::move(pinPath) }, { "name", name }, { "child_id", childId }, { "direction", dir } };
    if (bit) pin["bit"] = *bit;
    return { { "kind", "port" }, { "from", from }, { "to", to }, { "pin", std::move(pin) } };
}

// A net whose pins are all in one design: one graph node holding them.
json localNet(json path, const std::string& net, unsigned netId, json occurrences, json terms = json::array()) {
    json occIdx = json::array(), termIdx = json::array();
    for (size_t i = 0; i < occurrences.size(); ++i) occIdx.push_back(i);
    for (size_t i = 0; i < terms.size(); ++i) termIdx.push_back(i);
    json graph = { { "nodes", json::array({ node(std::move(path), net, netId, occIdx, termIdx) }) },
                   { "edges", json::array() } };
    return { { "terms", std::move(terms) }, { "occurrences", std::move(occurrences) }, { "graph", std::move(graph) } };
}

// The trace_driver_response of the cone described above, for a reduction
// of a `bits`-bit word, tagged with `traceId`.
std::string traceReply(unsigned bits, int traceId) {
    const unsigned ors = bits - 1;
    // The reduction tree, built as elaboration does: pairs taken in order.
    // A source is an AND bit (k) or an OR2's output (bits + i).
    struct Input { unsigned gate; unsigned childId; };  // a pin reading a source
    std::vector<std::pair<unsigned, unsigned>> orInputs(ors);
    std::vector<Input> readerOf(bits + ors);
    std::deque<unsigned> queue;
    for (unsigned k = 0; k < bits; ++k) queue.push_back(k);
    for (unsigned i = 0; i < ors; ++i) {
        const unsigned a = queue.front();
        queue.pop_front();
        const unsigned b = queue.front();
        queue.pop_front();
        orInputs[i] = { a, b };
        readerOf[a] = { i, 1 };
        readerOf[b] = { i, 2 };
        queue.push_back(bits + i);
    }
    const unsigned root = ors - 1;
    auto orLevel = [](unsigned i) { return level("or_" + std::to_string(i), 100 + i, "naja_bitwise_or__n2_w1"); };
    const json uNot  = level("u_not", 10, "naja_bitwise_not__n1_w1");
    const json uOr4  = level("u_or4", 11, "naja_bitwise_or__n4_w1");
    const json uBusy = level("u_busy", 12, "naja_dffrn");
    const json uAnd  = level("u_and", 50, "naja_bitwise_and__n2_w");
    const json uQ    = level("u_q", 20, "naja_dffrn__w");
    const size_t andTerms = 3 * bits;

    json nets = json::array();
    // The traced output and the top-level logic.
    nets.push_back(localNet(kTop, "sleep_o", 0,
                            json::array({ occ(in(kTop, uNot), "", 0, kOut, "inv", 2, "sleep_o", 0) }),
                            json::array({ term("sleep_o", 0, kOut) })));
    nets.push_back(localNet(kTop, "en", 10,
                            json::array({ occ(in(kTop, uOr4), "", 0, kOut, "or", 5, "en", 10),
                                          occ(in(kTop, uNot), "", 1, kIn, "inv", 2, "en", 10) })));
    nets.push_back(localNet(kTop, "busy_q", 11,
                            json::array({ occ(in(kTop, uBusy), "Q", 1, kOut, "dff", 4, "busy_q", 11),
                                          occ(in(kTop, uOr4), "", 1, kIn, "or", 5, "busy_q", 11, 0) })));
    nets.push_back(localNet(kTop, "dbg_i", 1, json::array({ occ(in(kTop, uOr4), "", 1, kIn, "or", 5, "dbg_i", 1, 1) }),
                            json::array({ term("dbg_i", 1, kIn) })));
    // The interrupt-pending signal: the reduction's root, two levels down.
    {
        json occurrences = json::array({ occ(in(regs(), orLevel(root)), "", 0, kOut, "or", 3, "irq_pending_o", 1),
                                         occ(in(kTop, uOr4), "", 1, kIn, "or", 5, "irq_pending", 12, 2) });
        json graph = {
            { "nodes", json::array({ node(kTop, "irq_pending", 12, json::array({ 1 })),
                                     node(core(), "irq_pending", 5, json::array()),
                                     node(regs(), "irq_pending_o", 1, json::array({ 0 })) }) },
            { "edges", json::array({ portEdge(0, 1, core(), "irq_pending_o", 1, kOut),
                                     portEdge(1, 2, regs(), "irq_pending_o", 1, kOut) }) } };
        nets.push_back({ { "terms", json::array() }, { "occurrences", occurrences }, { "graph", graph } });
    }
    nets.push_back(localNet(kTop, "nmi_i", 2, json::array({ occ(in(kTop, uOr4), "", 1, kIn, "or", 5, "nmi_i", 2, 3) }),
                            json::array({ term("nmi_i", 2, kIn) })));
    // The reduction tree, from its root down (breadth-first, as a trace
    // goes), then the AND's bits.
    for (unsigned i = ors; i-- > 0;) {
        for (unsigned s : { orInputs[i].first, orInputs[i].second }) {
            if (s < bits) continue;
            const unsigned g = s - bits;
            const std::string net = "or_" + std::to_string(g) + "_y";
            nets.push_back(localNet(
                regs(), net, 1000 + g,
                json::array({ occ(in(regs(), orLevel(g)), "", 0, kOut, "or", 3, net, 1000 + g),
                              occ(in(regs(), orLevel(readerOf[s].gate)), "", readerOf[s].childId, kIn, "or", 3,
                                  net, 1000 + g) })));
        }
    }
    for (unsigned k = 0; k < bits; ++k) {
        nets.push_back(localNet(
            regs(), "irqs[" + std::to_string(k) + "]", 2,
            json::array({ occ(in(regs(), uAnd), "", 0, kOut, "and", andTerms, "irqs", 2, int(k)),
                          occ(in(regs(), orLevel(readerOf[k].gate)), "", readerOf[k].childId, kIn, "or", 3, "irqs", 2) })));
    }
    // The AND's inputs: a top-level input bus through two module ports, and
    // a register's output one level further down.
    for (unsigned k = 0; k < bits; ++k) {
        const int b = int(k);
        json occurrences = json::array({ occ(in(regs(), uAnd), "", 1, kIn, "and", andTerms, "irq_i", 0, b) });
        json terms       = json::array({ term("irq_i", 3, kIn, b) });
        json graph       = {
            { "nodes", json::array({ node(kTop, "irq_i", 3, json::array(), json::array({ 0 }), b),
                                     node(core(), "irq_i", 0, json::array(), json::array(), b),
                                     node(regs(), "irq_i", 0, json::array({ 0 }), json::array(), b) }) },
            { "edges", json::array({ portEdge(0, 1, core(), "irq_i", 0, kIn, b),
                                     portEdge(1, 2, regs(), "irq_i", 0, kIn, b) }) } };
        nets.push_back({ { "terms", terms }, { "occurrences", occurrences }, { "graph", graph } });
    }
    for (unsigned k = 0; k < bits; ++k) {
        const int b = int(k);
        json occurrences =
            json::array({ occ(in(csr(), uQ), "Q", 1, kOut, "dff", 3 * bits + 2, "rd_data_o", 4, b),
                          occ(in(regs(), uAnd), "", 2, kIn, "and", andTerms, "mie_q", 3, b) });
        json graph = {
            { "nodes", json::array({ node(regs(), "mie_q", 3, json::array({ 1 }), json::array(), b),
                                     node(csr(), "rd_data_o", 4, json::array({ 0 }), json::array(), b) }) },
            { "edges", json::array({ portEdge(0, 1, csr(), "rd_data_o", 1, kOut, b) }) } };
        nets.push_back({ { "terms", json::array() }, { "occurrences", occurrences }, { "graph", graph } });
    }
    return json{ { "response", "trace_driver_response" },
                 { "trace_id", traceId },
                 { "truncated", false },
                 { "start", { { "path", json::array() }, { "term_id", 0 }, { "bit", nullptr } } },
                 { "equipotentials", std::move(nets) } }
        .dump();
}

// The leaf instances the cone holds: the inverter, the OR4, the flop, the
// OR2 gates, the AND and the register.
unsigned leafCount(unsigned bits) { return 3 + (bits - 1) + 2; }

struct TraceFixture {
    TraceProvider provider;
    HeadlessView view{ &provider };
    bool grouped = false;

    // grouped: View > Group RTL Expressions on, the reply's leaves with
    // source references.
    explicit TraceFixture(bool grouped = false) : grouped(grouped) {
        ViewOptions::current().groupExpressions = grouped;
        g_withSources = grouped;
        reset();
    }
    ~TraceFixture() {
        reset();
        EquipotentialView::setCameraRect(std::nullopt);
        ViewOptions::current().groupExpressions = false;
        g_withSources = false;
    }

    void reset() {
        view.state().guiData->clearEquipotentials();
        TraceStore::clear();
        EquipotentialView::resetLayout();
    }

    // The reply received, as a page's start trace is: a fresh view, the
    // trace registered as when its request was sent.
    size_t receive(unsigned bits) {
        reset();
        provider.deliver(traceReply(bits, TraceStore::begin("sleep_o")));
        return view.state().guiData->equipotentials_.size();
    }

    // Every leaf drawn, in its module frames; grouped, the reduction's OR
    // gates as one expression box.
    bool complete(unsigned bits) const {
        size_t leaves = 0, frames = 0, boxes = 0;
        for (const auto& s : EquipotentialView::schematicForTesting().instances) {
            if (s.isHierGroup) ++frames;
            else if (isExpressionPath(s.path)) ++boxes;
            else if (s.modelName != "port") ++leaves;
        }
        if (grouped) return boxes == 1 && leaves == leafCount(bits) - (bits - 1) && frames >= 3;
        return boxes == 0 && leaves == leafCount(bits) && frames >= 3;
    }
};

// The nets in the reply: six at the top, the reduction's bits - 2 inner
// nets, and the AND's bits, its first and its second input, per bit.
size_t netCount(unsigned bits) { return 6 + (bits - 2) + 3 * size_t(bits); }

// The trace's reply arriving: parsed and its nets added to the view.
void BM_ReceiveTrace(benchmark::State& state) {
    const unsigned bits = unsigned(state.range(0));
    TraceFixture f;
    const std::string reply = traceReply(bits, 1);
    if (f.receive(bits) != netCount(bits)) {
        state.SkipWithError("the trace's nets weren't all added");
        return;
    }
    for (auto _ : state) {
        f.reset();
        f.provider.deliver(reply);
    }
    state.SetBytesProcessed(int64_t(state.iterations()) * int64_t(reply.size()));
}

// The trace laid out from nothing, with its module frames: placement,
// routing and drawing, as when it's first shown.
void BM_LayOutTrace(benchmark::State& state) {
    const unsigned bits = unsigned(state.range(0));
    TraceFixture f;
    f.receive(bits);
    f.view.settle(1);
    if (!f.complete(bits)) { state.SkipWithError("the trace isn't all drawn"); return; }
    for (auto _ : state) {
        EquipotentialView::resetLayout();
        f.view.settle(1);
    }
    state.SetItemsProcessed(int64_t(state.iterations()) * leafCount(bits));
}

// A frame of the trace already shown, nothing changed: what every frame
// costs while it's panned, zoomed or hovered.
void BM_RedrawTrace(benchmark::State& state) {
    const unsigned bits = unsigned(state.range(0));
    TraceFixture f;
    f.receive(bits);
    f.view.settle(4);
    if (!f.complete(bits)) { state.SkipWithError("the trace isn't all drawn"); return; }
    for (auto _ : state) f.view.settle(1);
    state.SetItemsProcessed(int64_t(state.iterations()) * leafCount(bits));
}

// The same with View > Group RTL Expressions on: the operators' ranges
// asked for (one get_source_ranges, answered at once, as a host in the page
// does, so the first frame is grouped), the reduction grouped, laid out
// from nothing.
void BM_LayOutTraceGrouped(benchmark::State& state) {
    const unsigned bits = unsigned(state.range(0));
    TraceFixture f(true);
    f.receive(bits);
    f.view.settle(1);  // the ranges asked and answered within the frame, then grouped
    if (!f.complete(bits)) { state.SkipWithError("the trace isn't drawn grouped"); return; }
    for (auto _ : state) {
        EquipotentialView::resetLayout();
        f.view.settle(1);
    }
    state.SetItemsProcessed(int64_t(state.iterations()) * leafCount(bits));
}

// A frame of the grouped trace, nothing changed: the grouping is redone
// with the layout every frame.
void BM_RedrawTraceGrouped(benchmark::State& state) {
    const unsigned bits = unsigned(state.range(0));
    TraceFixture f(true);
    f.receive(bits);
    f.view.settle(4);
    if (!f.complete(bits)) { state.SkipWithError("the trace isn't drawn grouped"); return; }
    for (auto _ : state) f.view.settle(1);
    state.SetItemsProcessed(int64_t(state.iterations()) * leafCount(bits));
}

// The reduction's box expanded into its operators in place, then
// collapsed back: two frames, each laid out again.
void BM_ExpandExpression(benchmark::State& state) {
    const unsigned bits = unsigned(state.range(0));
    TraceFixture f(true);
    f.receive(bits);
    f.view.settle(4);
    if (!f.complete(bits)) { state.SkipWithError("the trace isn't drawn grouped"); return; }
    const auto keys = EquipotentialView::expressionKeysForTesting();
    if (keys.size() != 1) { state.SkipWithError("not one expression"); return; }
    for (auto _ : state) {
        EquipotentialView::setExpressionExpanded(keys.front(), true);
        f.view.settle(1);
        EquipotentialView::setExpressionExpanded(keys.front(), false);
        f.view.settle(1);
    }
    state.SetItemsProcessed(int64_t(state.iterations()) * leafCount(bits));
}

}  // namespace

// 18 bits: an RTL core's interrupt-pending reduction (76 nets, as the live
// demo's start trace); 64 bits: a word-wide one (260 nets, under the
// host's 500-net trace cap).
BENCHMARK(BM_ReceiveTrace)->Arg(18)->Arg(64)->Unit(benchmark::kMillisecond);
BENCHMARK(BM_LayOutTrace)->Arg(18)->Arg(64)->Unit(benchmark::kMillisecond);
BENCHMARK(BM_RedrawTrace)->Arg(18)->Arg(64)->Unit(benchmark::kMillisecond);
BENCHMARK(BM_LayOutTraceGrouped)->Arg(18)->Arg(64)->Unit(benchmark::kMillisecond);
BENCHMARK(BM_RedrawTraceGrouped)->Arg(18)->Arg(64)->Unit(benchmark::kMillisecond);
BENCHMARK(BM_ExpandExpression)->Arg(18)->Arg(64)->Unit(benchmark::kMillisecond);
