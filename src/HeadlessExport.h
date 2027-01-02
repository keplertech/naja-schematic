#pragma once
#ifndef __EMSCRIPTEN__

#include <optional>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>

class LocalSNLProvider;

// What `naja-schematic-standalone ... --export out.svg` draws, with no
// window: the schematic built by the same requests and response handling
// as the GUI, then SchematicView::exportSvg().
struct HeadlessExportOptions {
  std::string outPath;        // --export: SVG ("" = none)
  std::string pngPath;        // --png: PNG ("" = none)
  float       pngScale = 1.0f;  // --scale: PNG pixels per SVG pixel
  std::string diagnosisPath;
  std::string timingPath;     // --timing: timing paths (TimingStore), one of them drawn
  size_t      timingIndex = 0;  // --timing-path, from 0
  std::string stylePath;  // --style: host styling (StyleStore), drawn in the export
  // One instance drawn alone with every pin open (resolve_instance): a JSON
  // list of ids ([3, 7], an id_path) or of names (["u1", "u2"], a path), or
  // an object with "id_path"/"path". [] is the top design.
  std::optional<nlohmann::json> focus;
  // Pin addresses in the forms accepted by LocalSNLProvider::termRequest().
  bool tracePerBit = false;
  std::vector<nlohmann::json> traces;          // trace_driver: fan-in cone
  std::vector<nlohmann::json> equipotentials;  // load_equipotential: one net
};

// Parse JSON for --focus and text or JSON for --trace/--net/--equipotential.
// Returns nullopt and sets error for malformed arguments.
std::optional<nlohmann::json> parseFocusArg(const std::string& arg, std::string& error);
std::optional<nlohmann::json> parseTermArg(const std::string& arg, std::string& error);

// Runs the export on an already-loaded provider. Needs no SDL window or GL
// context; creates and destroys its own ImGui context. Returns the process
// exit code (0 on success, errors on stderr).
int runHeadlessExport(LocalSNLProvider* provider, const HeadlessExportOptions& options);

#endif // __EMSCRIPTEN__
