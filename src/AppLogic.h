#pragma once

#include <functional>
#include <optional>
#include <string>

#include <nlohmann/json.hpp>

class INetlistProvider;
class GUIData;

// SDL's types, declared here so that the headless renderer (no SDL) can
// use AppState and the message handling (AppMessages.cpp).
struct SDL_Window;

// Shared application state used by both native and WASM entry points.
struct AppState {
  SDL_Window*       window    {nullptr};   // null when headless
  void*             glContext {nullptr};   // an SDL_GLContext
  GUIData*          guiData   {nullptr};
  INetlistProvider* provider  {nullptr};
  bool              connected {false};
  // One-shot flags: set by the message handler when a source_response /
  // diagnosis_response / properties_response arrives, consumed (and
  // cleared) by appFrame() to auto-select the matching bottom-panel tab for
  // that one frame.
  bool              focusSourceTab     {false};
  // Set by a sources_response: give the bottom panel room for the code
  // once (see kSourcePanelShare in AppLogic.cpp).
  bool              growSourcePanel    {false};
  bool              focusDiagnosisTab  {false};
  bool              focusPropertiesTab {false};
  // Set when timing paths arrive: the Timing tab lists them.
  bool              focusTimingTab     {false};
  // Set when a design load fails: the Log tab says why.
  bool              focusLogTab        {false};
  // The Review tab is the one shown: selecting a thread selects its
  // instance, whose properties_response then doesn't take the panel away
  // from the thread being read.
  bool              reviewTabShown     {false};
  // The properties_response still due for instances selected in the
  // Equipotential tab, which stays shown (a double-click there needs it).
  int               quietProperties    {0};
  // How many of the most recently added equipotentials the bottom
  // "Equipotential" tab lists: 1 after a single load_equipotential, every
  // net of the cone after a trace_driver_response.
  size_t            tableEquipotentialCount {1};
  // Set by a host's export_svg push (notebook Schematic.export_svg()):
  // appFrame() answers with an svg_exported message once the schematic
  // shows something, so a request sent while the view is still loading
  // waits for its first drawing.
  bool              svgExportRequested {false};
  // Same for an export_png push: answered by a png_exported notification
  // (base64 PNG bytes), drawn `pngScale` pixels per SVG pixel.
  bool              pngExportRequested {false};
  float             pngScale {1.0f};
  // Draw the top design as soon as it's loaded (load_top_view, automatic):
  // its contents when small enough, else its ports. Set by the interactive
  // entry points; off in the headless renderers, whose drawings hold only
  // what they're asked for.
  bool              showTopOnLoad {false};
  // That sheet was left out for a host net still on its way (show_net):
  // asked for again if no such net could be drawn.
  bool              topSkippedForHostNet {false};
  // The root_response's "server": what answers the viewer (name, version,
  // naja, naja_git), shown in Help > About.
  nlohmann::json    serverInfo;
  // Scripted recording (DemoRecorder): called around each frame when set.
  // beforeNewFrame runs after the platform backend's NewFrame and before
  // ImGui::NewFrame (to set the display size, time step, mouse); afterNewFrame
  // at the start of the UI; beforeRender after the UI, before ImGui::Render
  // (overlays); afterDraw once the frame is drawn, before the buffer swap
  // (capture).
  struct FrameHooks {
    std::function<void()> beforeNewFrame, afterNewFrame, beforeRender, afterDraw;
  } hooks;
  // The panels' first sizes: the left column's width, and the schematic's
  // share of the right column's height.
  float             initialLeftWidth       {300.0f};
  float             initialSchematicShare  {0.65f};
  // Set to resize the schematic to this share of the right column's height
  // at the next frame (then reset to a negative value).
  float             requestedSchematicShare {-1.0f};
  // The hierarchy column (tree and selection panel) is drawn.
  bool              showLeftColumn         {true};
};

// Wire all provider callbacks (on_open, on_message, on_close, on_error)
// and call provider->start().  Must be called once after SDL/GL/ImGui init.
void setupProvider(AppState& state);

// Throw the loaded design away and ask the provider for the root again:
// after File > Open (native) and on a host's design_changed push. The
// root_response clears diagnoses, properties and the selection.
void reloadNetlist(AppState& state);

// Load the app's UI font (embedded DroidSans, larger and crisper than
// ImGui's default bitmap font). Must be called once after ImGui::CreateContext()
// and before the backend Init() calls (ImGui_ImplOpenGL3_Init() builds the
// font atlas texture from whatever is registered at that point).
void setupFonts();

// One frame: poll events, build ImGui, render.
// Returns false when the application should quit.
bool appFrame(AppState& state);

// The viewer links naja and loads designs itself: natively, and in the
// browser built with NAJA_SCHEMATIC_WASM_NAJA.
#if !defined(__EMSCRIPTEN__) || defined(NAJA_SCHEMATIC_WASM_NAJA)
#define NAJA_SCHEMATIC_HAS_NAJA 1
#endif

// Draws one of TimingStore's paths in place of the view; false if there's
// no such path.
bool showTimingPath(AppState& state, size_t index);

#ifdef NAJA_SCHEMATIC_HAS_NAJA
class LocalSNLProvider;
// Load a design on a worker thread (in the browser, on the main thread once
// the dialog is drawn: see DesignLoader) (`load` calls one of the
// provider's loaders and returns its result) while the window shows a
// "Loading design" dialog with naja's progress and (natively) a Cancel
// button. Once
// it loaded, the tree and schematic are reloaded and `then` runs (on the
// UI thread); a failed or cancelled load keeps the design shown and brings
// the Log tab forward. Ignored while another load runs.
void startDesignLoad(AppState& state, std::string title,
                     std::function<bool(LocalSNLProvider&)> load,
                     std::function<void()> then = {});
// A load started by startDesignLoad() is running.
bool designLoading();

// Native only: load a diagnosis_response-shaped JSON file (a top-level
// {"items": [...]} object, or a bare array) from disk and install it into
// DiagnosisStore, replacing whatever diagnosis set is currently loaded.
// Shared by the "File > Load Diagnosis JSON..." menu action and by main()'s
// optional --diagnosis command-line flag, so an external caller (a script,
// or naja-agent's skill) can open a fully annotated view in one shot instead
// of requiring a human to click through the file picker.
// Must be called after setupProvider() has returned, since a fresh
// root_response/root_loaded clears any diagnosis set already installed.
// Returns true on success (logs the reason to Console and returns false on
// a missing/unreadable/malformed file).
bool loadDiagnosisFile(const std::string& path);
// main()'s --style flag: a style_response-shaped JSON ({"items": [...]} or
// a bare array; see StyleStore), same calling contract as
// loadDiagnosisFile(). False also when an item was skipped as malformed.
bool loadStyleFile(const std::string& path);
// main()'s --timing flag and File > Load Timing Paths JSON...: a
// timing_paths_response-shaped JSON ({"paths": [...]} or a bare array; see
// docs/timing_paths.md), same calling contract. Draws path `show` (0 the
// first), else the file's own "show". False when a path was malformed or
// isn't there.
bool loadTimingFile(AppState& state, const std::string& path, std::optional<size_t> show = std::nullopt);
#endif
