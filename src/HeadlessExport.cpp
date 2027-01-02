#ifndef __EMSCRIPTEN__

#include "HeadlessExport.h"

#include <fstream>
#include <iostream>

#include "AppLogic.h"
#include "EquipotentialView.h"
#include "GUIData.h"
#include "HeadlessView.h"
#include "LocalSNLProvider.h"
#include "SchematicView.h"
#include "SelectionStore.h"
#include "TraceStore.h"
#include "TimingStore.h"

using json = nlohmann::json;

namespace {

bool endsWith(const std::string& s, const std::string& suffix) {
  return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool allOf(const json& list, bool (json::*is)() const noexcept) {
  for (const auto& v : list) if (!(v.*is)()) return false;
  return true;
}

} // namespace

std::optional<json> parseFocusArg(const std::string& arg, std::string& error) {
  json j = json::parse(arg, nullptr, /*allow_exceptions=*/false);
  if (j.is_array() && allOf(j, &json::is_number_unsigned)) return json{{"id_path", j}};
  if (j.is_array() && allOf(j, &json::is_string))          return json{{"path", j}};
  if (j.is_object() && (j.contains("id_path") || j.contains("path"))) return j;
  error = "--focus takes a JSON list of instance ids ([3,7]) or names ([\"u1\",\"u2\"]), got: " + arg;
  return std::nullopt;
}

std::optional<json> parseTermArg(const std::string& arg, std::string& error) {
  const auto start = arg.find_first_not_of(" \t\n\r");
  if (start != std::string::npos && arg[start] != '{' && arg[start] != '[') return json(arg);
  json j = json::parse(arg, nullptr, /*allow_exceptions=*/false);
  // A pin by "terminal" (its name) or "term_id" (an unnamed one's only name).
  if (j.is_object() && ((j.contains("terminal") && j["terminal"].is_string()) ||
                        (j.contains("term_id") && j["term_id"].is_number_integer()))) {
    if (!j.contains("id_path") && !j.contains("path")) j["id_path"] = json::array();
    return j;
  }
  error = "expected a JSON object like {\"id_path\":[3,7],\"terminal\":\"A\",\"bit\":0} "
          "(or \"term_id\": 2 for the terminal), got: " + arg;
  return std::nullopt;
}

int runHeadlessExport(LocalSNLProvider* provider, const HeadlessExportOptions& options) {
  if (!options.outPath.empty() && !endsWith(options.outPath, ".svg")) {
    std::cerr << "--export writes SVG: give a .svg path (convert to PDF with e.g. "
                 "`rsvg-convert -f pdf out.svg -o out.pdf`; --png writes PNG)\n";
    return 1;
  }
  if (!options.pngPath.empty() && !endsWith(options.pngPath, ".png")) {
    std::cerr << "--png writes PNG: give a .png path\n";
    return 1;
  }
  if (!provider->hasDesign()) {
    std::cerr << "--export: the design did not load (see the messages above)\n";
    return 1;
  }
  if (!options.focus && options.traces.empty() && options.equipotentials.empty() && options.timingPath.empty()) {
    std::cerr << "--export needs something to draw: --focus, --trace, --equipotential or --timing\n";
    return 1;
  }

  // The provider answers each request synchronously, through the same
  // response handling as the GUI (AppLogic.cpp).
  HeadlessView view(provider);

  int status = 0;
  if (!options.diagnosisPath.empty() && !loadDiagnosisFile(options.diagnosisPath)) status = 1;
  if (!options.stylePath.empty() && !loadStyleFile(options.stylePath)) status = 1;

  const auto isTop = [](const json& focus) {
    const json& p = focus.contains("id_path") ? focus["id_path"] : focus.value("path", json::array());
    return p.is_array() && p.empty();
  };
  if (options.focus && isTop(*options.focus)) {
    // The top design as a sheet, as the GUI draws it on load: its contents
    // when small enough, else only its ports.
    EquipotentialView::requestTopView(true, false);
    if (view.state().guiData->equipotentials_.empty())
      std::cerr << "--focus []: the top's contents aren't drawn (more than "
                << EquipotentialView::kMaxTopViewInstances
                << " instances, or no nets): only its ports\n";
  } else if (options.focus) {
    json req = *options.focus;
    req["request"] = "resolve_instance";
    provider->send(req.dump());
    if (!SelectionStore::hasSelection()) {
      std::cerr << "--focus: no instance " << options.focus->dump() << " in the design\n";
      status = 1;
    }
  }
  // Drawn in place of the view: before the nets, which are added to it.
  if (!options.timingPath.empty()) {
    if (options.focus) {
      std::cerr << "--timing draws its path in place of the view: not with --focus\n";
      status = 1;
    } else if (!loadTimingFile(view.state(), options.timingPath, options.timingIndex)) {
      std::cerr << "--timing: see the messages above\n";
      status = 1;
    } else {
      // A pin that isn't in the design fails the export, as a --trace's does.
      for (const auto& p : TimingStore::paths()[options.timingIndex].points)
        if (!p.resolved) { std::cerr << "--timing: " << p.label << ": " << p.problem << "\n"; status = 1; }
    }
  }
  auto sendTerm = [&](const json& spec, const char* request, bool trace) {
    std::string error;
    auto req = provider->termRequest(spec, error);
    if (!req) {
      std::cerr << "--" << (trace ? "trace" : "equipotential") << " " << LocalSNLProvider::termLabel(spec) << ": " << error << "\n";
      status = 1;
      return;
    }
    const auto label = LocalSNLProvider::termLabel(spec);
    if (trace && options.tracePerBit && req->contains("bits")) {
      const auto bits = (*req)["bits"];
      req->erase("bits");
      (*req)["request"] = request;
      const auto range = label.rfind('[');
      const auto base = label.ends_with(']') ? label.substr(0, range) : label;
      for (const auto& bit : bits) {
        (*req)["bit"] = bit;
        (*req)["trace_id"] = TraceStore::begin(base + "[" + bit.dump() + "]");
        provider->send(req->dump());
      }
    } else {
      (*req)["request"] = req->contains("bits") ? "trace_driver" : request;
      if (!trace && req->contains("bits")) (*req)["fan_in"] = false;
      (*req)["trace_id"] = TraceStore::begin(label + (trace ? "" : " (net)"));
      provider->send(req->dump());
    }
  };
  for (const auto& spec : options.equipotentials) sendTerm(spec, "load_equipotential", false);
  for (const auto& spec : options.traces)         sendTerm(spec, "trace_driver", true);

  view.settle();

  // Nothing is written when part of the request failed: a script must not
  // take a partial drawing for the one it asked for. Nor when one of the
  // two files can't be made.
  std::string svg, png;
  if (status == 0 && !options.outPath.empty()) {
    svg = view.exportSvg();
    if (svg.empty()) { std::cerr << "--export: nothing to draw\n"; status = 1; }
  }
  if (status == 0 && !options.pngPath.empty()) {
    png = view.exportPng(options.pngScale);
    if (png.empty()) {
      std::cerr << "--png: nothing to draw, or the image would exceed "
                << SchematicView::kMaxPngPixels / 1e6 << " Mpixels (lower --scale)\n";
      status = 1;
    }
  }
  for (const auto& [path, bytes] : { std::pair{ options.outPath, &svg }, std::pair{ options.pngPath, &png } }) {
    if (status != 0 || path.empty()) continue;
    std::ofstream out(path, std::ios::binary);
    out << *bytes;
    if (out) {
      std::cerr << "Schematic exported to " << path << "\n";
    } else {
      std::cerr << "could not write " << path << "\n";
      status = 1;
    }
  }

  return status;
}

#endif // __EMSCRIPTEN__
