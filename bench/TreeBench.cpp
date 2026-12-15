// Benchmarks of the netlist tree on a large flat level, as a gate-level
// netlist has: a module holding a hundred thousand cells and as many nets.
// The viewer's own message handling (setupProvider()) receives the host's
// replies, and the tree and selection panel are drawn headless
// (HeadlessView::frame()): no naja, no host.
#include <benchmark/benchmark.h>

#include <functional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "AppLogic.h"
#include "GUIData.h"
#include "HeadlessView.h"
#include "INetlistProvider.h"
#include "NetlistTree.h"
#include "SelectionStore.h"
#include "Types.h"

namespace {

using nlohmann::json;

// Keeps the viewer's requests and its message handler, to answer them.
class ReplyProvider : public INetlistProvider {
  public:
    void send(const std::string& msg) override { sent.push_back(msg); }
    void on_open(std::function<void()>) override {}
    void on_message(std::function<void(const std::string&)> cb) override { deliver = std::move(cb); }
    void on_close(std::function<void()>) override {}
    void on_error(std::function<void(const std::string&)>) override {}

    // The gui_id of the last request of `type` sent, 0 if none.
    unsigned guiIdOf(const std::string& type) const {
        for (auto it = sent.rbegin(); it != sent.rend(); ++it) {
            const json j = json::parse(*it);
            if (j.value("request", "") == type) return j.value("gui_id", 0u);
        }
        return 0;
    }

    std::vector<std::string> sent;
    std::function<void(const std::string&)> deliver;
};

json designRef(unsigned id) { return { { "db_id", 1 }, { "library_id", 1 }, { "design_id", id } }; }

std::string rootResponse() {
    return json{ { "response", "root_response" },
                 { "root",
                   { { "name", "top" },
                     { "child_id", 0 },
                     { "model_name", "top" },
                     { "design_ref", designRef(0) },
                     { "has_terms", true },
                     { "has_primitives", true },
                     { "has_instances", false },
                     { "has_nets", true } } } }
        .dump();
}

// A primitives_response of `cells` standard cells, as a host sends it: a
// handful of cell models in its table, each child with its own name and id.
std::string primitivesResponse(unsigned guiId, unsigned cells) {
    const char* names[] = { "AND2_X1", "NAND2_X1", "INV_X1", "DFF_X1", "MUX2_X1", "OR2_X1", "XOR2_X1",
                            "BUF_X2" };
    const char* types[] = { "and", "nand", "inv", "dff", "mux", "or", "xor", "buf" };
    json models = json::array();
    for (unsigned m = 0; m < 8; ++m) {
        models.push_back({ { "model_name", names[m] },
                           { "primitive_type", types[m] },
                           { "design_ref", designRef(100 + m) },
                           { "has_terms", true },
                           { "has_primitives", false },
                           { "has_instances", false },
                           { "has_nets", false } });
    }
    json children = json::array();
    for (unsigned i = 0; i < cells; ++i) {
        children.push_back(
            { { "name", "g" + std::to_string(i) }, { "child_id", i }, { "model", i % 8 }, { "has_sources", true } });
    }
    return json{ { "response", "primitives_response" },
                 { "gui_id", guiId },
                 { "models", models },
                 { "children", children } }
        .dump();
}

std::string emptyResponse(const char* type, unsigned guiId) {
    return json{ { "response", type }, { "gui_id", guiId }, { "models", json::array() }, { "children", json::array() } }
        .dump();
}

// A nets_response of `nets` scalar nets, the first few on ports.
std::string netsResponse(unsigned guiId, unsigned nets) {
    json children = json::array();
    for (unsigned i = 0; i < nets; ++i) {
        json n = { { "name", "n" + std::to_string(i) }, { "net_id", i }, { "has_sources", true } };
        if (i < 4) n["port"] = true;
        children.push_back(std::move(n));
    }
    return json{ { "response", "nets_response" }, { "gui_id", guiId }, { "children", children } }.dump();
}

std::string termsResponse(unsigned guiId) {
    json children = json::array();
    for (unsigned i = 0; i < 4; ++i)
        children.push_back({ { "name", "p" + std::to_string(i) }, { "child_id", i }, { "direction", i % 2 } });
    return json{ { "response", "terms_response" }, { "gui_id", guiId }, { "children", children } }.dump();
}

// The viewer holding the top design, its primitives level loaded with
// `cells` cells and opened in the tree.
struct TreeFixture {
    ReplyProvider provider;
    HeadlessView view{ &provider };

    NetlistTree& tree() { return *view.state().guiData->netlist_; }

    // A fresh tree, as on a reload, with the top's primitives level loaded
    // from `reply` (a primitivesResponse() for the gui id `guiId`).
    bool loadLevel(const std::string& reply, unsigned guiId) {
        reloadNetlist(view.state());
        provider.sent.clear();
        provider.deliver(rootResponse());
        tree().reveal(InstancePath{ { 0, "g0" } });
        tree().advanceReveal();
        if (provider.guiIdOf("load_primitives") != guiId) return false;
        provider.deliver(emptyResponse("instances_response", provider.guiIdOf("load_instances")));
        provider.deliver(reply);
        tree().advanceReveal();
        return !tree().isRevealPending();
    }

    // The gui id the next fresh tree gives the top's primitives group.
    unsigned primitivesGuiId() {
        reloadNetlist(view.state());
        provider.sent.clear();
        provider.deliver(rootResponse());
        tree().reveal(InstancePath{ { 0, "g0" } });
        tree().advanceReveal();
        return provider.guiIdOf("load_primitives");
    }
};

// A level of `cells` cells arriving from the host: the reply parsed and
// its rows made, as when a large module is opened in the tree.
void BM_ReceiveTreeLevel(benchmark::State& state) {
    const unsigned cells = unsigned(state.range(0));
    TreeFixture f;
    const unsigned guiId = f.primitivesGuiId();
    const std::string reply = primitivesResponse(guiId, cells);
    for (auto _ : state) {
        if (!f.loadLevel(reply, guiId)) {
            state.SkipWithError("the level didn't load");
            return;
        }
    }
    state.SetItemsProcessed(int64_t(state.iterations()) * cells);
    state.SetBytesProcessed(int64_t(state.iterations()) * int64_t(reply.size()));
}

// A frame of the tree with a level of `cells` cells open, scrolled to its
// top: what every frame costs while such a level is shown.
void BM_DrawTreeLevel(benchmark::State& state) {
    const unsigned cells = unsigned(state.range(0));
    TreeFixture f;
    const unsigned guiId = f.primitivesGuiId();
    if (!f.loadLevel(primitivesResponse(guiId, cells), guiId)) {
        state.SkipWithError("the level didn't load");
        return;
    }
    for (int i = 0; i < 3; ++i) f.view.frame([&] { f.tree().render(); });
    if (f.tree().rowsDrawnForTesting() == 0) {
        state.SkipWithError("the tree drew nothing");
        return;
    }
    for (auto _ : state) f.view.frame([&] { f.tree().render(); });
    state.SetItemsProcessed(int64_t(state.iterations()) * cells);
}

// A frame of the selection panel listing an instance with `nets` nets:
// what every frame costs while it's selected.
void BM_DrawSelectionPanel(benchmark::State& state) {
    const unsigned nets = unsigned(state.range(0));
    TreeFixture f;
    SelectionStore::clear();
    f.provider.deliver(rootResponse());
    f.view.frame([&] { f.tree().renderSelectionPanel(); });  // asks for the top's terms and nets
    const unsigned termsId = f.provider.guiIdOf("load_terms"), netsId = f.provider.guiIdOf("load_nets");
    if (termsId == 0 || netsId == 0) {
        state.SkipWithError("the panel asked for no signals");
        return;
    }
    f.provider.deliver(termsResponse(termsId));
    f.provider.deliver(netsResponse(netsId, nets));
    for (int i = 0; i < 3; ++i) f.view.frame([&] { f.tree().renderSelectionPanel(); });
    if (f.tree().rowsDrawnForTesting() == 0) {
        state.SkipWithError("the panel drew nothing");
        return;
    }
    for (auto _ : state) f.view.frame([&] { f.tree().renderSelectionPanel(); });
    state.SetItemsProcessed(int64_t(state.iterations()) * nets);
}

// A frame of the selection panel showing one cell of a level of `cells`
// cells (the last): what every frame costs once a cell is clicked there.
void BM_DrawSelectedCell(benchmark::State& state) {
    const unsigned cells = unsigned(state.range(0));
    TreeFixture f;
    const unsigned guiId = f.primitivesGuiId();
    if (!f.loadLevel(primitivesResponse(guiId, cells), guiId)) {
        state.SkipWithError("the level didn't load");
        return;
    }
    SelectionStore::select(InstancePath{ { cells - 1, "g" + std::to_string(cells - 1) } },
                           SelectionStore::Origin::Tree);
    f.provider.sent.clear();
    f.view.frame([&] { f.tree().renderSelectionPanel(); });  // asks for the cell's terms
    const unsigned termsId = f.provider.guiIdOf("load_terms");
    if (termsId == 0) {
        state.SkipWithError("the panel asked for no pins");
        return;
    }
    f.provider.deliver(termsResponse(termsId));
    for (int i = 0; i < 3; ++i) f.view.frame([&] { f.tree().renderSelectionPanel(); });
    if (f.tree().rowsDrawnForTesting() == 0) {
        state.SkipWithError("the panel drew nothing");
        return;
    }
    for (auto _ : state) f.view.frame([&] { f.tree().renderSelectionPanel(); });
    SelectionStore::clear();
}

}  // namespace

// 10k cells: a mid-sized module; 100k: a large core flattened at gate
// level (a 64-bit application core is over 200k cells).
BENCHMARK(BM_ReceiveTreeLevel)->Arg(10000)->Unit(benchmark::kMillisecond);
BENCHMARK(BM_DrawTreeLevel)->Arg(10000)->Arg(100000)->Unit(benchmark::kMillisecond);
BENCHMARK(BM_DrawSelectionPanel)->Arg(10000)->Arg(100000)->Unit(benchmark::kMillisecond);
BENCHMARK(BM_DrawSelectedCell)->Arg(100000)->Unit(benchmark::kMillisecond);
