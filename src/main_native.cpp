// Standalone desktop entry point.
// Compiled natively (no Emscripten); uses LocalSNLProvider to load netlists directly.
#ifndef __EMSCRIPTEN__

#include <SDL.h>
#include "DemoRecorder.h"
#include <SDL_opengl.h>
#include <imgui.h>
#include <backends/imgui_impl_sdl2.h>
#include <backends/imgui_impl_opengl3.h>
#include <algorithm>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <string>

#include "NajaLog.h"

#include "AppLogic.h"
#include "Theme.h"
#include "UiScale.h"
#include "HeadlessExport.h"
#include "GUIData.h"
#include "LocalSNLProvider.h"
#include "Console.h"
#include "ViewOptions.h"

int main(int argc, char* argv[]) {
  // CLI usage: naja-schematic-standalone [<design>...] [--liberty <path>]... [--diagnosis <path>]
  //                                     [--style <path>] [--ui-scale S] [--theme classic|light|dark]
  //                                     [--source-root <dir>]... [--source-map FROM=TO]...
  //                                     [--yosys-src] [--allow-unknown-designs] [--top <name>]
  //                                     [--instance-label name|model|both]
  //                                     [--sink-rows N] [--max-sinks N]
  //                                     [--group-by model|hierarchy|role|pin] [--no-convergence-outline] [--group-expressions]
  //                                     [--title TEXT] [--caption TEXT] [--legend] [--hide-ui-glyphs]
  //                                     [--export <out.svg>] [--png <out.png> [--scale S]]
  //                                     [--focus <json>] [--trace PIN]... [--equipotential PIN]... [--trace-per-bit]
  // <design> is loaded by extension (.sv/.v/.vhd/.vhdl/otherwise-assumed-SNL-directory);
  // only VHDL takes several, all .vhd/.vhdl, in any order;
  // --top (.sv and VHDL) forces the top module/entity instead of inferring it;
  // --liberty defines the primitive cell library (repeatable, once per file),
  // loaded before the design so its instances of those cells bind to them;
  // --diagnosis pre-loads a diagnosis_response-shaped JSON so an external
  // caller (a script, or naja-agent's skill, after an edit-check cycle) can
  // open a fully annotated view in one command instead of requiring a human
  // to click through File > Open .../Load Diagnosis JSON... by hand.
  // --ui-scale multiplies the size of the app's text and spacing, for large
  // displays (default $NAJA_SCHEMATIC_UI_SCALE, else 1; also View > Text
  // Size; not the schematic's labels, nor exports);
  // --theme picks the app's colors, panels and schematic together
  // (default $NAJA_SCHEMATIC_THEME, else classic; also View > Theme;
  // exports always draw on paper);
  // --style pre-loads a style_response-shaped JSON (colors, widths, labels
  // on nets, instances and pins; see StyleStore.h), kept in --export too;
  // --yosys-src (.v only) decodes Yosys (* src *) attributes into source
  // origins, so Show Sources leads from a gate back to its RTL;
  // --allow-unknown-designs (.v and .sv) loads an instance of a cell no file
  // defines as an unknown cell (pin directions inferred from the netlist,
  // see DirectionInference.h) instead of failing the load;
  // --source-map FROM=TO (repeatable) rewrites source paths recorded on
  // another machine (e.g. a synthesis server's) to start with TO instead;
  // --source-root adds a directory relative source file references (Show
  // Sources) are looked up in (repeatable, tried in order, then the current
  // directory);
  // --instance-label, --sink-rows, --max-sinks (default 32, applied when
  // not given; 0 turns summaries off), --group-by,
  // --no-convergence-outline and --group-expressions set how the schematic
  // is drawn (ViewOptions.h; also in the View menu);
  // --title, --caption, --legend and --hide-ui-glyphs decorate exports only
  // (File > Export too): a text band above / below the drawing, a swatch
  // per labeled trace or styled net, no open-pin stubs or "more pins" dots;
  // --export draws the schematic to an SVG file and exits, with no window,
  // --png to a PNG file, --scale pixels per SVG pixel (default 1); both
  // can be given (see HeadlessExport.h for what --focus/--trace/
  // --equipotential take).
  auto* provider = new LocalSNLProvider();

  std::vector<std::string> designPaths;
  std::string top;
  std::string diagnosisPath;
  std::string stylePath;
  float uiScaleArg = 0.0f;  // --ui-scale; 0: not given
  std::optional<ThemeId> themeArg;  // --theme
  std::vector<std::string> libertyPaths;
  bool yosysSrc = false;
  bool allowUnknown = false;  // --allow-unknown-designs
  HeadlessExportOptions exportOptions;
  bool exporting = false;
  std::string recordScript;  // --record: a scripted video (DemoRecorder)
  for (int i = 1; i < argc; ++i) {
    std::string arg(argv[i]);
    std::string error;
    if (arg == "--help" || arg == "-h") {
      std::cout << "Usage: naja-schematic-standalone [design] [options]\n"
                   "Headless drawing: --export FILE.svg and/or --png FILE.png [--scale S]\n"
                   "  --focus PATH        Draw an instance by JSON path or id_path\n"
                   "  --trace PIN         Draw the pin's fan-in cone (repeatable)\n"
                   "  --net PIN           Draw the pin's nets (also --equipotential; repeatable)\n"
                   "  --trace-per-bit     Use a separate color for each traced bit\n"
                   "  PIN: TERM or INST:TERM, optionally with [BIT] or [FIRST:LAST].\n"
                   "       JSON: {\"path\":[\"u1\"],\"terminal\":\"D\",\"bits\":[3,1]}\n"
                   "       Use bit for one index or omit both selectors for a whole bus.\n";
      return 0;
    } else if (arg == "--export" && i + 1 < argc) {
      exportOptions.outPath = argv[++i];
      exporting = true;
    } else if (arg == "--png" && i + 1 < argc) {
      exportOptions.pngPath = argv[++i];
      exporting = true;
    } else if (arg == "--scale" && i + 1 < argc) {
      const std::string text = argv[++i];
      char* end = nullptr;
      const double scale = std::strtod(text.c_str(), &end);
      if (end == text.c_str() || *end || !(scale > 0.0) || scale > 64.0) {
        std::cerr << "--scale expects a number in (0, 64], got " << text << "\n";
        return 1;
      }
      exportOptions.pngScale = float(scale);
    } else if ((arg == "--instance-label" || arg == "--sink-rows" || arg == "--max-sinks" ||
                arg == "--group-by") && i + 1 < argc) {
      // ViewOptions keys are the flags' names with '_' for '-'.
      std::string key = arg.substr(2);
      std::replace(key.begin(), key.end(), '-', '_');
      const std::string text = argv[++i];
      nlohmann::json value = text;
      if (key == "sink_rows" || key == "max_sinks") {
        char* end = nullptr;
        const long n = std::strtol(text.c_str(), &end, 10);
        value = (end != text.c_str() && !*end) ? nlohmann::json(n) : nlohmann::json(text);
      }
      if (!ViewOptions::current().apply({ { key, value } }, error)) {
        std::cerr << arg << ": " << error << "\n";
        return 1;
      }
    } else if ((arg == "--title" || arg == "--caption") && i + 1 < argc) {
      ViewOptions::current().apply({ { arg.substr(2), std::string(argv[++i]) } }, error);
    } else if (arg == "--legend") {
      ViewOptions::current().legend = true;
    } else if (arg == "--no-convergence-outline") {
      ViewOptions::current().convergenceOutline = false;
    } else if (arg == "--group-expressions") {
      ViewOptions::current().groupExpressions = true;
    } else if (arg == "--hide-ui-glyphs") {
      ViewOptions::current().hideUiGlyphs = true;
    } else if (arg == "--focus" && i + 1 < argc) {
      exportOptions.focus = parseFocusArg(argv[++i], error);
      if (!exportOptions.focus) { std::cerr << error << "\n"; return 1; }
    } else if (arg == "--trace-per-bit") {
      exportOptions.tracePerBit = true;
    } else if ((arg == "--trace" || arg == "--equipotential" || arg == "--net") && i + 1 < argc) {
      auto spec = parseTermArg(argv[++i], error);
      if (!spec) { std::cerr << arg << ": " << error << "\n"; return 1; }
      (arg == "--trace" ? exportOptions.traces : exportOptions.equipotentials).push_back(*spec);
    } else if (arg == "--record" && i + 1 < argc) {
      recordScript = argv[++i];
    } else if (arg == "--diagnosis" && i + 1 < argc) {
      diagnosisPath = argv[++i];
    } else if (arg == "--theme" && i + 1 < argc) {
      const std::string text = argv[++i];
      themeArg = parseTheme(text);
      if (!themeArg) {
        std::cerr << "--theme expects classic, light or dark, got " << text << "\n";
        return 1;
      }
    } else if (arg == "--ui-scale" && i + 1 < argc) {
      const std::string text = argv[++i];
      char* end = nullptr;
      uiScaleArg = std::strtof(text.c_str(), &end);
      if (end == text.c_str() || *end || !(uiScaleArg > 0.0f)) {
        std::cerr << "--ui-scale expects a positive number, got " << text << "\n";
        return 1;
      }
    } else if (arg == "--style" && i + 1 < argc) {
      stylePath = argv[++i];
    } else if (arg == "--liberty" && i + 1 < argc) {
      libertyPaths.push_back(argv[++i]);
    } else if (arg == "--top" && i + 1 < argc) {
      top = argv[++i];
    } else if (arg == "--yosys-src") {
      yosysSrc = true;
    } else if (arg == "--allow-unknown-designs" || arg == "--allow_unknown_designs") {
      allowUnknown = true;
    } else if (arg == "--source-map" && i + 1 < argc) {
      const std::string map = argv[++i];
      const auto eq = map.find('=');
      if (eq == std::string::npos || eq == 0) {
        std::cerr << "--source-map expects FROM=TO, got " << map << "\n";
        return 1;
      }
      provider->addSourceMap(map.substr(0, eq), map.substr(eq + 1));
    } else if (arg == "--source-root" && i + 1 < argc) {
      provider->addSourceRoot(argv[++i]);
    } else {
      designPaths.push_back(arg);
    }
  }

  auto extension = [](const std::string& path) {
    const auto dot = path.rfind('.');
    return dot == std::string::npos ? std::string() : path.substr(dot + 1);
  };
  auto isVHDL = [&](const std::string& path) {
    const std::string ext = extension(path);
    return ext == "vhd" || ext == "vhdl";
  };
  const std::string designPath = designPaths.empty() ? "" : designPaths.front();
  if (designPaths.size() > 1 && !std::all_of(designPaths.begin(), designPaths.end(), isVHDL)) {
    std::cerr << "only VHDL designs take several files (all .vhd/.vhdl)\n";
    return 1;
  }
  if (!top.empty() && (designPath.empty() || (extension(designPath) != "sv" && !isVHDL(designPath)))) {
    std::cerr << "--top only applies to .sv and VHDL designs\n";
    return 1;
  }

  // The design to load, run below: right away for an export, on a worker
  // thread behind the "Loading design" dialog in the window.
  std::function<bool(LocalSNLProvider&)> loadDesign;
  std::string loadTitle;
  if (!designPath.empty()) {
    std::string ext = extension(designPath);
    if (ext != "v" && ext != "sv" && allowUnknown) {
      std::cerr << "--allow-unknown-designs is only supported for .v and .sv designs\n";
      return 1;
    }
    if (ext == "sv") {
      if (yosysSrc) {
        std::cerr << "--yosys-src is only supported for .v designs\n";
        return 1;
      }
      loadTitle = "Loading SystemVerilog";
      loadDesign = [designPath, top, libertyPaths, allowUnknown](LocalSNLProvider& p) {
        return p.loadSystemVerilog({designPath}, top, libertyPaths, allowUnknown);
      };
    } else if (isVHDL(designPath)) {
      if (yosysSrc) {
        std::cerr << "--yosys-src is only supported for .v designs, not VHDL\n";
        return 1;
      }
      loadTitle = "Loading VHDL";
      loadDesign = [designPaths, top, libertyPaths](LocalSNLProvider& p) {
        return p.loadVHDL(designPaths, top, libertyPaths);
      };
    } else if (ext == "v") {
      loadTitle = "Loading Verilog";
      loadDesign = [designPath, libertyPaths, yosysSrc, allowUnknown](LocalSNLProvider& p) {
        return p.loadVerilog({designPath}, libertyPaths, yosysSrc, allowUnknown);
      };
    } else {
      loadTitle = "Loading naja-if";  // assume an SNL directory
      loadDesign = [designPath](LocalSNLProvider& p) { return p.loadSNL(designPath); };
    }
  }

  const bool drawRequested = exportOptions.focus || !exportOptions.traces.empty() ||
                             !exportOptions.equipotentials.empty();
  if (drawRequested && !exporting) {
    std::cerr << "--focus/--trace/--equipotential only apply with --export or --png\n";
    return 1;
  }
  if (exporting) {
    if (designPath.empty()) {
      std::cerr << "--export/--png needs a design to load\n";
      return 1;
    }
    loadDesign(*provider);
    exportOptions.diagnosisPath = diagnosisPath;
    exportOptions.stylePath     = stylePath;
    return runHeadlessExport(provider, exportOptions);
  }

  SDL_Init(SDL_INIT_VIDEO);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);

  const bool recording = !recordScript.empty();
  if (recording && !DemoRecorder::load(recordScript)) return 1;
  AppState state;
  state.window = SDL_CreateWindow(
    "naja-schematic",
    SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
    recording ? DemoRecorder::width() : 1280, recording ? DemoRecorder::height() : 720,
    recording ? SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN : SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE);
  if (!state.window) {
    std::cerr << "SDL_CreateWindow failed: " << SDL_GetError() << "\n";
    return 1;
  }

  state.glContext = SDL_GL_CreateContext(state.window);
  SDL_GL_MakeCurrent(state.window, state.glContext);
  SDL_GL_SetSwapInterval(recording ? 0 : 1); // vsync

  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
  setupFonts();
  setTheme(themeArg.value_or(initialTheme()));
  setUiScale(uiScaleArg > 0.0f ? uiScaleArg : initialUiScale());  // applies the theme's colors
  ImGui_ImplSDL2_InitForOpenGL(state.window, state.glContext);
  ImGui_ImplOpenGL3_Init("#version 330 core");

  state.guiData  = new GUIData();
  if (recording) DemoRecorder::install(state);

  state.provider = provider;
  state.showTopOnLoad = true;
  setupProvider(state);

  // naja's own messages (load warnings, SystemVerilog diagnostics) in the
  // Log tab too; its logger still prints them.
  naja::log::addCallbackSink([](spdlog::level::level_enum level, std::string_view msg) {
    const LogLevel l = level >= spdlog::level::err ? LogLevel::Error
                     : level == spdlog::level::warn ? LogLevel::Warning
                                                    : LogLevel::Info;
    Console::record(l, "naja", msg);
  });

  // Load any requested diagnosis only after the design's root load
  // (reloadNetlist() once it's loaded), which clears any previously-set
  // diagnosis -- otherwise the diagnosis we just loaded would be wiped
  // immediately.
  auto loadAnnotations = [diagnosisPath, stylePath] {
    if (!diagnosisPath.empty()) {
      loadDiagnosisFile(diagnosisPath);
    }
    // Same for styles, cleared by a root load too.
    if (!stylePath.empty()) {
      loadStyleFile(stylePath);
    }
  };
  if (loadDesign) startDesignLoad(state, loadTitle, loadDesign, loadAnnotations);
  else            loadAnnotations();

  while (appFrame(state)) {
    // loop until the window is closed
    if (recording && DemoRecorder::done()) break;
  }

  ImGui_ImplOpenGL3_Shutdown();
  ImGui_ImplSDL2_Shutdown();
  ImGui::DestroyContext();
  SDL_GL_DeleteContext(state.glContext);
  SDL_DestroyWindow(state.window);
  SDL_Quit();
  return recording ? DemoRecorder::status() : 0;
}

#endif // __EMSCRIPTEN__
