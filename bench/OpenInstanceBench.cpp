// Benchmarks of a hierarchical instance opened in the schematic (its box's
// "+"), when it holds few instances but wide buses: what each bit costs,
// where the sheets of SchematicBench.cpp measure what each gate does. The
// host's load_instance_view reply is synthetic, built here in its format:
// no naja, no host.
//
// The module is a pipeline of kStages boxes, each passing a `bits`-bit bus
// to the next, the first also driving a second bus that every later one
// reads (a configuration bus). Its input is the module's own port, its clock
// comes from the top, and a constant ties the last stage's enable. So
// 1 + kStages buses' worth of nets, and boxes with 2 to 3 pins per bit.
#include <benchmark/benchmark.h>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>

#include <nlohmann/json.hpp>

#include "EquipotentialView.h"
#include "GUIData.h"
#include "HeadlessView.h"
#include "INetlistProvider.h"
#include "SchematicView.h"
#include "TraceStore.h"
#include "Types.h"

namespace {

using nlohmann::json;

constexpr unsigned kStages = 5;
constexpr unsigned kModId  = 1;  // the opened instance's id

enum Dir { kIn = 0, kOut = 1 };
// A stage's terms, and the module's nets, by id.
enum Term { kClk = 0, kD = 1, kQ = 2, kCfgIn = 3, kCfgOut = 4, kEn = 5 };
enum Net { kClkNet = 0, kCfgNet = 1, kTieNet = 2, kInNet = 3 };  // stage i's output: kInNet + 1 + i

json modPath() { return json::array({ json::array({ "u_mod", kModId, "mod" }) }); }

json pin(json entry, const char* name, unsigned childId, Dir dir, std::optional<unsigned> bit) {
    entry["name"]      = name;
    entry["child_id"]  = childId;
    entry["direction"] = dir;
    if (bit) entry["bit"] = *bit;
    return entry;
}

// The net fields a pin carries.
json on(const std::string& net, unsigned netId, std::optional<unsigned> bit) {
    json e = { { "net", bit ? net + "[" + std::to_string(*bit) + "]" : net }, { "net_id", netId } };
    if (bit) e["net_bit"] = *bit;
    return e;
}

json stagePin(unsigned stage, unsigned bits, const char* name, Term term, Dir dir, const json& net,
              std::optional<unsigned> bit = std::nullopt) {
    json path = modPath();
    path.push_back(json::array({ "u_stage" + std::to_string(stage), 10 + stage, "stage" }));
    json e = pin(net, name, term, dir, bit);
    e["path"]           = std::move(path);
    e["primitive_type"] = "unknown";
    e["has_instances"]  = true;
    e["bit_term_count"] = 2 + 4 * bits;
    return e;
}

json body(json occurrences, json terms = json::array()) {
    return { { "occurrences", std::move(occurrences) }, { "terms", std::move(terms) } };
}

std::string instanceViewReply(unsigned bits) {
    json nets = json::array();
    {
        const json clk = on("clk", kClkNet, std::nullopt);
        json occurrences = json::array();
        for (unsigned s = 0; s < kStages; ++s) occurrences.push_back(stagePin(s, bits, "clk", kClk, kIn, clk));
        nets.push_back(body(std::move(occurrences), json::array({ pin(clk, "clk", 0, kIn, std::nullopt) })));
    }
    {
        const json tie = on("tie", kTieNet, std::nullopt);
        json net = body(json::array({ stagePin(kStages - 1, bits, "en", kEn, kIn, tie) }));
        net["constant"] = "1";
        net["constant_sources"] = json::array({ { { "value", "1" }, { "path", modPath() }, { "net", "tie" },
                                                  { "net_id", kTieNet } } });
        nets.push_back(std::move(net));
    }
    for (unsigned b = 0; b < bits; ++b) {
        const json in = on("d_i", kInNet, b);
        nets.push_back(body(json::array({ stagePin(0, bits, "d", kD, kIn, in, b) }),
                            json::array({ pin(in, "d_i", 1, kIn, b) })));
    }
    for (unsigned s = 0; s + 1 < kStages; ++s)
        for (unsigned b = 0; b < bits; ++b) {
            const json q = on("q" + std::to_string(s), kInNet + 1 + s, b);
            nets.push_back(body(json::array({ stagePin(s, bits, "q", kQ, kOut, q, b),
                                              stagePin(s + 1, bits, "d", kD, kIn, q, b) })));
        }
    for (unsigned b = 0; b < bits; ++b) {
        const json cfg = on("cfg", kCfgNet, b);
        json occurrences = json::array({ stagePin(0, bits, "cfg_o", kCfgOut, kOut, cfg, b) });
        for (unsigned s = 1; s < kStages; ++s) occurrences.push_back(stagePin(s, bits, "cfg_i", kCfgIn, kIn, cfg, b));
        nets.push_back(body(std::move(occurrences)));
    }
    return json{ { "response", "instance_view_response" }, { "found", true }, { "path", { "u_mod" } },
                 { "id_path", { kModId } }, { "model", "mod" }, { "instance_count", kStages },
                 { "contents", true }, { "nets", std::move(nets) } }
        .dump();
}

// The top's clock port driving the instance, drawn as a box until opened.
std::string topNetReply() {
    const json clk = on("clk", 0, std::nullopt);
    json box = pin(clk, "clk", 0, kIn, std::nullopt);
    box["path"]           = modPath();
    box["primitive_type"] = "unknown";
    box["has_instances"]  = true;
    json reply = body(json::array({ std::move(box) }), json::array({ pin(clk, "clk", 0, kIn, std::nullopt) }));
    reply["response"] = "equipotential_response";
    return reply.dump();
}

// Answers load_instance_view at once, as a host in the page does.
class OpenProvider : public INetlistProvider {
  public:
    void send(const std::string& msg) override {
        if (deliver && msg.find("load_instance_view") != std::string::npos) deliver(instanceView);
    }
    void on_open(std::function<void()>) override {}
    void on_message(std::function<void(const std::string&)> cb) override { deliver = std::move(cb); }
    void on_close(std::function<void()>) override {}
    void on_error(std::function<void(const std::string&)>) override {}

    std::function<void(const std::string&)> deliver;
    std::string                             instanceView;
};

struct OpenFixture {
    OpenProvider provider;
    HeadlessView view{ &provider };
    unsigned     bits;

    explicit OpenFixture(unsigned bits) : bits(bits) { provider.instanceView = instanceViewReply(bits); }
    ~OpenFixture() { reset(); }

    void reset() {
        view.state().guiData->clearEquipotentials();
        TraceStore::clear();
        EquipotentialView::resetLayout();
    }

    // A fresh view of the closed box, then its "+".
    void open() {
        reset();
        provider.deliver(topNetReply());
        EquipotentialView::openInstance({ InstanceRef{ kModId, "u_mod" } });
    }

    // Every stage drawn inside the instance's frame, each bus whole.
    bool complete() const {
        const SchematicView& sv = EquipotentialView::schematicForTesting();
        size_t stages = 0, frames = 0, buses = 0;
        for (const auto& s : sv.instances) {
            if (s.isHierGroup) ++frames;
            else if (s.label.rfind("u_stage", 0) == 0) ++stages;
        }
        for (const auto& r : sv.routes) buses += r.nets.size() == bits;
        return frames == 1 && stages == kStages && buses == kStages + 1;
    }
};

// The instance opened: its contents parsed, joined to what's shown, and
// laid out from nothing.
void BM_OpenInstance(benchmark::State& state) {
    OpenFixture f(unsigned(state.range(0)));
    f.open();
    f.view.settle(1);
    if (!f.complete()) { state.SkipWithError("the opened instance isn't all drawn"); return; }
    for (auto _ : state) {
        f.open();
        f.view.settle(1);
    }
    state.SetItemsProcessed(int64_t(state.iterations()) * (kStages + 1) * f.bits);
}

// A frame of it already open, nothing changed: what every frame costs while
// it's panned, zoomed or hovered.
void BM_RedrawOpenedInstance(benchmark::State& state) {
    OpenFixture f(unsigned(state.range(0)));
    f.open();
    f.view.settle(4);
    if (!f.complete()) { state.SkipWithError("the opened instance isn't all drawn"); return; }
    for (auto _ : state) f.view.settle(1);
    state.SetItemsProcessed(int64_t(state.iterations()) * (kStages + 1) * f.bits);
}

}  // namespace

// 128 and 1024 bits: 770 and 6146 nets. A cost that grows with the square
// of a bus's width shows as more than 8 times between the two.
BENCHMARK(BM_OpenInstance)->Arg(128)->Arg(1024)->Unit(benchmark::kMillisecond);
BENCHMARK(BM_RedrawOpenedInstance)->Arg(128)->Arg(1024)->Unit(benchmark::kMillisecond);
