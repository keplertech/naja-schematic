// Benchmarks of the schematic: laying a sheet out, drawing it again
// unchanged (what panning, zooming and hovering cost every frame) and
// exporting it as SVG. They run the viewer's own headless path
// (HeadlessView: the app's font, the schematic panel alone, no window), on
// a synthetic sheet held in memory: no naja, no host.
#include <benchmark/benchmark.h>

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "EquipotentialView.h"
#include "GUIData.h"
#include "HeadlessView.h"
#include "INetlistProvider.h"
#include "SchematicView.h"
#include "Types.h"

namespace {

// Answers nothing: the sheet is complete, and what the view asks for
// (a partial gate's other pins) changes nothing measured.
class NullProvider : public INetlistProvider {
  public:
    void send(const std::string&) override {}
    void on_open(std::function<void()>) override {}
    void on_message(std::function<void(const std::string&)>) override {}
    void on_close(std::function<void()>) override {}
    void on_error(std::function<void(const std::string&)>) override {}
};

// The same numbers on every platform and standard library (unlike
// std::uniform_int_distribution).
struct Lcg {
    uint64_t s;
    unsigned below(unsigned n) {
        s = s * 6364136223846793005ULL + 1442695040888963407ULL;
        return unsigned((s >> 33) % n);
    }
};

// A flat sheet of `gates` 2-input gates: 16 input ports, each gate reading
// two of the 40 signals made last (so the sheet is many levels deep, with
// fanout), the last 8 gates driving output ports. What a top-level view of
// a small gate-level netlist is.
std::vector<Equipotential> makeSheet(unsigned gates) {
    constexpr unsigned kInputs = 16, kOutputs = 8, kWindow = 40;
    const PrimitiveType kinds[] = { PrimitiveType::And, PrimitiveType::Or, PrimitiveType::Nand,
                                    PrimitiveType::Nor };
    const char* models[] = { "AND2", "OR2", "NAND2", "NOR2" };
    std::vector<unsigned> kindOf(gates);

    // One net per signal: the inputs, then each gate's output.
    std::vector<Equipotential> nets(kInputs + gates);
    for (auto& n : nets) n.found = true;
    for (unsigned k = 0; k < kInputs; ++k)
        nets[k].terms.push_back(BitTerm{ "i", k, Direction::Input, int(k) });

    auto pin = [&](unsigned g, const char* name, unsigned childId, Direction dir) {
        InstTermOccurrence o;
        o.path           = { { g + 1, "g" + std::to_string(g) } };
        o.pathIds        = { g + 1 };
        o.pathModels     = { models[kindOf[g]] };
        o.term           = BitTerm{ name, childId, dir, std::nullopt };
        o.primitiveType  = kinds[kindOf[g]];
        o.bit_term_count = 3;
        return o;
    };
    Lcg rng{ 1 };
    for (unsigned g = 0; g < gates; ++g) {
        kindOf[g] = rng.below(4);
        const unsigned made = kInputs + g, window = made < kWindow ? made : kWindow;
        const unsigned a = made - 1 - rng.below(window);
        unsigned b = made - 1 - rng.below(window);
        if (b == a) b = a == made - 1 ? a - 1 : a + 1;
        nets[a].occurrences.push_back(pin(g, "A1", 0, Direction::Input));
        nets[b].occurrences.push_back(pin(g, "A2", 1, Direction::Input));
        nets[made].occurrences.push_back(pin(g, "ZN", 2, Direction::Output));
    }
    for (unsigned k = 0; k < kOutputs && k < gates; ++k)
        nets[kInputs + gates - 1 - k].terms.push_back(BitTerm{ "o", kInputs + k, Direction::Output, int(k) });

    // As the host sends them: nets with under two pins left out.
    std::vector<Equipotential> out;
    for (auto& n : nets)
        if (n.terms.size() + n.occurrences.size() >= 2) out.push_back(std::move(n));
    return out;
}

// The view showing a fresh sheet of `gates` gates.
struct Fixture {
    NullProvider provider;
    HeadlessView view{ &provider };

    explicit Fixture(unsigned gates) {
        EquipotentialView::resetLayout();
        for (auto& n : makeSheet(gates)) view.state().guiData->addEquipotential(new Equipotential(std::move(n)));
    }
    ~Fixture() {
        EquipotentialView::setCameraRect(std::nullopt);
        EquipotentialView::resetLayout();
    }

    // Every gate drawn: the work the benchmark is meant to measure is there.
    bool complete(unsigned gates) const {
        size_t shapes = 0;
        for (const auto& s : EquipotentialView::schematicForTesting().instances)
            if (!s.isHierGroup && s.modelName != "port") ++shapes;
        return shapes == gates;
    }
};

// A sheet laid out from nothing: placement, routing and drawing, as when
// it's first shown.
void BM_LayOutSheet(benchmark::State& state) {
    const unsigned gates = unsigned(state.range(0));
    Fixture f(gates);
    f.view.settle(1);
    if (!f.complete(gates)) { state.SkipWithError("the sheet isn't all drawn"); return; }
    for (auto _ : state) {
        EquipotentialView::resetLayout();
        f.view.settle(1);
    }
    state.SetItemsProcessed(int64_t(state.iterations()) * gates);
}

// A frame of a sheet already shown, nothing changed: what every frame
// costs while the view is panned, zoomed or hovered.
void BM_RedrawSheet(benchmark::State& state) {
    const unsigned gates = unsigned(state.range(0));
    Fixture f(gates);
    f.view.settle(4);
    if (!f.complete(gates)) { state.SkipWithError("the sheet isn't all drawn"); return; }
    for (auto _ : state) f.view.settle(1);
    state.SetItemsProcessed(int64_t(state.iterations()) * gates);
}

// A frame of the same sheet zoomed in on a sixth of its width and height
// at its center: what a frame costs while reading part of a large sheet.
void BM_RedrawZoomedIn(benchmark::State& state) {
    const unsigned gates = unsigned(state.range(0));
    Fixture f(gates);
    f.view.settle(4);
    ImVec2 lo, hi;
    if (!f.complete(gates) || !EquipotentialView::schematicForTesting().computeWorldBounds(lo, hi)) {
        state.SkipWithError("the sheet isn't all drawn");
        return;
    }
    const ImVec2 c((lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f);
    const ImVec2 half((hi.x - lo.x) / 12.0f, (hi.y - lo.y) / 12.0f);
    EquipotentialView::setCameraRect(std::make_pair(ImVec2(c.x - half.x, c.y - half.y),
                                                    ImVec2(c.x + half.x, c.y + half.y)));
    f.view.settle(2);
    for (auto _ : state) f.view.settle(1);
    state.SetItemsProcessed(int64_t(state.iterations()) * gates);
}

// File > Export Schematic as SVG on a sheet already shown.
void BM_ExportSvg(benchmark::State& state) {
    const unsigned gates = unsigned(state.range(0));
    Fixture f(gates);
    f.view.settle(4);
    if (!f.complete(gates)) { state.SkipWithError("the sheet isn't all drawn"); return; }
    size_t bytes = 0;
    for (auto _ : state) {
        const std::string svg = f.view.exportSvg();
        bytes += svg.size();
        benchmark::DoNotOptimize(svg.data());
    }
    state.SetBytesProcessed(int64_t(bytes));
}

}  // namespace

// 250 gates: the most a top view or an opened instance shows
// (kMaxTopViewInstances); 1000: past it, where it should go next.
BENCHMARK(BM_LayOutSheet)->Arg(250)->Arg(1000)->Unit(benchmark::kMillisecond);
BENCHMARK(BM_RedrawSheet)->Arg(250)->Arg(1000)->Unit(benchmark::kMillisecond);
BENCHMARK(BM_RedrawZoomedIn)->Arg(250)->Arg(1000)->Unit(benchmark::kMillisecond);
BENCHMARK(BM_ExportSvg)->Arg(250)->Arg(1000)->Unit(benchmark::kMillisecond);

BENCHMARK_MAIN();
