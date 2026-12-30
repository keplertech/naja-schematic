// Browser / VSCode webview / notebook entry point.
// Compiled with Emscripten. Talks to the netlist backend through
// JsBridgeProvider when the host page supplies Module.najaSend (embedded
// mode, e.g. the naja_schematic Jupyter widget), otherwise through
// WebSocketProvider, at Module.najaWsUrl if set (the naja-schematic server's
// own page sets it) or ws://localhost:8081/ws.
//
// Built with NAJA_SCHEMATIC_WASM_NAJA, naja is linked in instead and there's
// no host at all: LocalSNLProvider answers in the page, on the design the
// page names in Module.najaDesign (see loadPageDesign()).
#ifdef __EMSCRIPTEN__

#include <cstdlib>
#include <emscripten.h>
#include <emscripten/html5.h>
#include <SDL.h>
#include <SDL_opengl.h>
#include <imgui.h>
#include <backends/imgui_impl_sdl2.h>
#include <backends/imgui_impl_opengl3.h>

#include "AppLogic.h"
#include "Theme.h"
#include "UiScale.h"
#include "GUIData.h"
#include "GenerationProvider.h"
#include "JsBridgeProvider.h"
#include "SourceStore.h"
#include "WebSocketProvider.h"
#include "Console.h"
#include "ViewOptions.h"
#ifdef NAJA_SCHEMATIC_WASM_NAJA
#include <nlohmann/json.hpp>
#include "LocalSNLProvider.h"
#include "TraceStore.h"
#endif

static AppState g_state;

EM_JS_DEPS(naja_main, "$specialHTMLTargets,$stringToNewUTF8");

// SDL2 addresses its canvas by the "#canvas" selector. Map that selector to
// this module's own Module.canvas rather than whatever document.querySelector
// finds first, so several viewers can live on one page (one per notebook
// cell) -- specialHTMLTargets is per module instance.
EM_JS(void, naja_bind_canvas, (), {
  if (Module['canvas']) specialHTMLTargets['#canvas'] = Module['canvas'];
});

EM_JS(int, naja_is_embedded, (), {
  return Module['najaEmbedded'] ? 1 : 0;
});

// Caller frees; nullptr when the host didn't set Module.najaWsUrl.
EM_JS(char*, naja_ws_url, (), {
  const url = Module['najaWsUrl'];
  return url ? stringToNewUTF8(url) : 0;
});

#ifdef NAJA_SCHEMATIC_WASM_NAJA
// Caller frees; nullptr when the page set no Module.najaDesign.
EM_JS(char*, naja_page_design, (), {
  const design = Module['najaDesign'];
  return design ? stringToNewUTF8(JSON.stringify(design)) : 0;
});

// The viewer's notifications (instance_selected, net_selected,
// value_format_selected), to
// Module.najaOnNotification(json) when the page sets it.
EM_JS(void, naja_on_notification, (const char* msg), {
  if (typeof Module['najaOnNotification'] === 'function')
    Module['najaOnNotification'](UTF8ToString(msg));
});

static std::vector<std::string> stringList(const nlohmann::json& j, const char* key) {
  std::vector<std::string> out;
  if (j.contains(key)) {
    const auto& v = j[key];
    if (v.is_string()) out.push_back(v.get<std::string>());
    else for (const auto& e : v) out.push_back(e.get<std::string>());
  }
  return out;
}

// The design the page names, its files already in the module's file system
// (see wasm_files_pre.js): {"verilog": path, "systemverilog": [paths],
// "vhdl": [paths], "liberty": [paths], "top": name, "generics":
// ["NAME=VALUE"] (VHDL), "allow_unknown_designs": bool}, one design kind, as the native command line takes them, plus what
// to draw first (see showPageStart()). Loaded before the first frame: a page
// has nothing to show until it's there, and the browser has no thread to
// load it on. Returns the page's object (null if none or unreadable).
static nlohmann::json loadPageDesign(LocalSNLProvider& provider) {
  char* text = naja_page_design();
  if (!text) {
    Console::Log("No design: the page sets none (Module.najaDesign)");
    return nullptr;
  }
  nlohmann::json design;
  try {
    design = nlohmann::json::parse(text);
  } catch (const std::exception& e) {
    Console::Error(std::string("Module.najaDesign: ") + e.what());
  }
  free(text);
  if (!design.is_object()) return nullptr;
  try {
    const auto liberty = stringList(design, "liberty");
    const std::string top = design.value("top", "");
    const bool allowUnknown = design.value("allow_unknown_designs", false);
    const auto verilog = stringList(design, "verilog");
    const auto sv = stringList(design, "systemverilog");
    const auto vhdl = stringList(design, "vhdl");
    if (!verilog.empty())
      provider.loadVerilog(verilog, liberty, design.value("yosys_src", false), allowUnknown);
    else if (!sv.empty())
      provider.loadSystemVerilog(sv, top, liberty, allowUnknown);
    else if (!vhdl.empty())
      provider.loadVHDL(vhdl, top, liberty, allowUnknown, stringList(design, "generics"));
    else
      Console::Error("Module.najaDesign names no verilog, systemverilog or vhdl files");
  } catch (const std::exception& e) {
    Console::Error(std::string("Module.najaDesign: ") + e.what());
  }
  return design;
}

// Whether the page names a first view: "trace" (fan-in cones) and/or
// "equipotential" (nets), each a list of pins as the native --trace and
// --equipotential take them ({"path": names or "id_path": ids, "terminal",
// "bit"}). Drawn instead of the top sheet.
static bool hasPageStart(const nlohmann::json& design) {
  return design.is_object() && (design.contains("trace") || design.contains("equipotential"));
}

// Draws the page's first view, as the tree's Show Equipotential and Trace to
// Driver do: one colored trace per pin. Once the root is loaded.
static void showPageStart(LocalSNLProvider& provider, const nlohmann::json& design) {
  const auto send = [&](const char* key, const char* request, bool trace) {
    if (!design.contains(key)) return;
    for (const auto& spec : design[key]) {
      std::string error;
      auto req = provider.termRequest(spec, error);
      const std::string label = LocalSNLProvider::termLabel(spec);
      if (!req) {
        Console::Error(std::string("Module.najaDesign.") + key + " " + label + ": " + error);
        continue;
      }
      (*req)["request"] = req->contains("bits") ? "trace_driver" : request;
      if (!trace && req->contains("bits")) (*req)["fan_in"] = false;
      (*req)["trace_id"] = TraceStore::begin(label + (trace ? "" : " (net)"));
      provider.send(req->dump());
    }
  };
  try {
    send("equipotential", "load_equipotential", false);
    send("trace", "trace_driver", true);
  } catch (const std::exception& e) {
    Console::Error(std::string("Module.najaDesign: ") + e.what());
  }
}
#endif

// The page's panel layout, Module.najaLayout: {"schematic_share": the
// schematic's share of the right column's height, "left_width": the
// hierarchy column's width in pixels}, as a demo recording takes them. Keys
// absent keep the defaults.
EM_JS(double, naja_layout_value, (const char* key), {
  const layout = Module['najaLayout'];
  const value = layout ? layout[UTF8ToString(key)] : undefined;
  return typeof value === 'number' ? value : -1;
});

static void applyPageLayout(AppState& state) {
  const double share = naja_layout_value("schematic_share");
  if (share > 0.0 && share < 1.0) state.initialSchematicShare = static_cast<float>(share);
  const double left = naja_layout_value("left_width");
  if (left >= 0.0) {
    state.initialLeftWidth = static_cast<float>(left);
    state.showLeftColumn = left > 0.0;
  }
}

// The page's view options, Module.najaViewOptions: a view_options object
// ("group_expressions", "instance_label", ...; ViewOptions::apply()),
// applied before the first frame. A malformed one changes nothing and is
// logged.
EM_JS(char*, naja_view_options, (), {
  const options = Module['najaViewOptions'];
  return options ? stringToNewUTF8(JSON.stringify(options)) : 0;
});

static void applyPageViewOptions() {
  char* text = naja_view_options();
  if (!text) return;
  const nlohmann::json options = nlohmann::json::parse(text, nullptr, false);
  free(text);
  std::string error;
  if (!options.is_object() || !ViewOptions::current().apply(options, error))
    Console::Error("Module.najaViewOptions: " + (error.empty() ? std::string("expected an object") : error));
}

// Module.najaHostEditor: the host opens sources in its own editor
// (SourceStore::setHostEditor()).
EM_JS(int, naja_host_editor, (), {
  return Module['najaHostEditor'] ? 1 : 0;
});

static std::string webSocketUrl() {
  std::string url = "ws://localhost:8081/ws";
  if (char* hostUrl = naja_ws_url()) {
    url = hostUrl;
    free(hostUrl);
  }
  return url;
}

// Lets an embedding host stop the viewer when its view is torn down (e.g.
// the notebook output is cleared), as Module._naja_shutdown().
extern "C" EMSCRIPTEN_KEEPALIVE void naja_shutdown() {
  emscripten_cancel_main_loop();
}

// The <canvas> is sized by CSS (it fills the browser window / fullscreen, see
// shell_minimal.html). SDL follows window resizes on its own, but not every
// canvas size change (e.g. entering element fullscreen), so also track the CSS
// size here to keep SDL's window -- and thus ImGui's DisplaySize and glViewport
// -- in step with what is actually on screen.
static void syncWindowToCanvas() {
  double cssW = 0, cssH = 0;
  if (emscripten_get_element_css_size("#canvas", &cssW, &cssH) != EMSCRIPTEN_RESULT_SUCCESS ||
      cssW < 1 || cssH < 1)
    return;
  const int cw = (int)(cssW + 0.5), ch = (int)(cssH + 0.5);
  int ww = 0, wh = 0;
  SDL_GetWindowSize(g_state.window, &ww, &wh);
  if (ww != cw || wh != ch)
    SDL_SetWindowSize(g_state.window, cw, ch);
}

static void mainLoop() {
  syncWindowToCanvas();
  try {
    appFrame(g_state);
  } catch (const std::exception& e) {
    Console::Error("Exception in main loop: " + std::string(e.what()));
  }
}

int main() {
  naja_bind_canvas();
  if (naja_is_embedded()) {
    // Only take keystrokes while the canvas has focus: by default SDL listens
    // on the whole window, which would swallow typing in notebook cells.
    SDL_SetHint(SDL_HINT_EMSCRIPTEN_KEYBOARD_ELEMENT, "#canvas");
  }
  SDL_Init(SDL_INIT_VIDEO);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);

  g_state.window = SDL_CreateWindow(
    "naja-schematic",
    SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
    1280, 720,
    SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE);
  g_state.glContext = SDL_GL_CreateContext(g_state.window);
  SDL_GL_MakeCurrent(g_state.window, g_state.glContext);

  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
  setupFonts();
  setTheme(initialTheme());
  setUiScale(initialUiScale());  // applies the theme's colors
  ImGui_ImplSDL2_InitForOpenGL(g_state.window, g_state.glContext);
  ImGui_ImplOpenGL3_Init("#version 300 es");

  g_state.guiData  = new GUIData();
  applyPageLayout(g_state);
  applyPageViewOptions();
  SourceStore::setHostEditor(naja_host_editor() != 0);
#ifdef NAJA_SCHEMATIC_WASM_NAJA
  auto* local = new LocalSNLProvider();
  const nlohmann::json pageDesign = loadPageDesign(*local);
  g_state.provider = local;
  JsBridgeProvider::setPushTarget([local](const std::string& msg) { local->push(msg); });
  local->on_notification([](const std::string& msg) { naja_on_notification(msg.c_str()); });
#else
  // Wrapped so replies for a design the host has since replaced are dropped
  // and requests carry the design generation they were made for.
  if (JsBridgeProvider::available())
    g_state.provider = new GenerationProvider(new JsBridgeProvider());
  else
    g_state.provider = new GenerationProvider(new WebSocketProvider(webSocketUrl()));
#endif

  g_state.showTopOnLoad = true;
#ifdef NAJA_SCHEMATIC_WASM_NAJA
  if (hasPageStart(pageDesign)) g_state.showTopOnLoad = false;
#endif
  try {
    setupProvider(g_state);
  } catch (const std::exception& e) {
    Console::Error("Error setting up provider: " + std::string(e.what()));
  }
#ifdef NAJA_SCHEMATIC_WASM_NAJA
  // The local provider answers in place: the root is loaded by now.
  if (hasPageStart(pageDesign)) showPageStart(*local, pageDesign);
#endif

  emscripten_set_main_loop(mainLoop, 0, true);

  // Cleanup (unreachable under Emscripten, kept for completeness).
  ImGui_ImplOpenGL3_Shutdown();
  ImGui_ImplSDL2_Shutdown();
  ImGui::DestroyContext();
  SDL_GL_DeleteContext(g_state.glContext);
  SDL_DestroyWindow(g_state.window);
  SDL_Quit();
  return 0;
}

#endif // __EMSCRIPTEN__
