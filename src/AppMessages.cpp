// The viewer's message handling, shared by every entry point: provider
// setup and the dispatch of every reply/push (setupProvider()), the design
// reload, the fonts. No SDL, GL or ImGui backend: the headless renderer
// (naja-schematic-render, HeadlessView) links this without them; the
// windowed frame loop is in AppLogic.cpp.
#include "AppLogic.h"

#include <algorithm>
#include <iostream>
#include <sstream>

#include <imgui.h>

#include <nlohmann/json.hpp>
using json = nlohmann::json;

#include "INetlistProvider.h"
#include "NetlistTree.h"
#include "GUIData.h"
#include "Types.h"
#include "Console.h"
#include "EquipotentialView.h"
#include "DiagnosisStore.h"
#include "StyleStore.h"
#include "SignalValueStore.h"
#include "SourceStore.h"
#include "SourceView.h"
#include "PropertiesStore.h"
#include "SelectionStore.h"
#include "SearchStore.h"
#include "TraceStore.h"
#include "ShowNetStore.h"
#include "TimingStore.h"
#include "ReviewStore.h"
#include "ViewOptions.h"
#include "CousineFont.h"
#include "AppFont.h"

#ifndef __EMSCRIPTEN__
#include <fstream>
#else
#include <emscripten.h>

// Every message the viewer gets, whole, to Module.najaOnMessage(json) when
// the page sets it: the log only keeps the start of each (see
// Console::abbreviate()), and a page or a test driving it (the demo
// checker, demo/check_site.py) may need the replies themselves.
EM_JS_DEPS(naja_messages, "$UTF8ToString");
EM_JS(void, naja_on_message, (const char* msg, size_t size), {
  if (typeof Module['najaOnMessage'] === 'function')
    Module['najaOnMessage'](UTF8ToString(msg, size));
});
#endif

void setupFonts() {
  ImGuiIO& io = ImGui::GetIO();
  addAppFont(io.Fonts);
  // Monospace, for code in the Source tab; DroidSans above stays the default.
  SourceView::setFont(io.Fonts->AddFontFromMemoryCompressedTTF(
      Cousine_compressed_data, Cousine_compressed_size, kBaseFontSizePx - 1.0f));
}

// ---------------------------------------------------------------------------
// Provider setup — identical message dispatch for both WASM and native modes.
// ---------------------------------------------------------------------------

// Wire the equipotential-reset callback onto whichever NetlistTree is current.
// Called both at startup and after every design reload.
// A find_source_response: what lines of a source file became, drawn in place
// of the view, or added to it ("add").
static void showFoundSource(AppState& state, const json& j) {
  const std::string file = j.value("file", std::string());
  const json line = j.value("line", json());
  const std::string where = file.substr(file.find_last_of("/\\") + 1) + ":" +
                            (line.is_number() ? line.dump() : "?");
  const json instances = j.value("instances", json::array()), nets = j.value("nets", json::array());
  if (instances.empty() && nets.empty()) {
    const std::string notice = j.value("referenced", false)
      ? "Nothing in the design comes from " + where + "."
      : "Nothing in the design comes from " + file + ".";
    EquipotentialView::showNotice(notice);
    Console::Log(notice);
    return;
  }
  const bool add = j.value("add", false);
  if (!add) {
    ShowNetStore::forget();
    state.guiData->clearEquipotentials();
    EquipotentialView::resetLayout();
  }
  std::vector<InstancePath> found;
  for (const auto& instance : instances)
    if (auto start = EquipotentialView::startInstanceFromResolved({{"found", true}, {"instance", instance}})) {
      EquipotentialView::showInstance(*start);
      found.push_back(start->path);
    }
  // Nets declared there are drawn as "Show Equipotential" draws one.
  const bool declared = j.value("kind", std::string()) == "net";
  const int traceId = declared ? TraceStore::begin(where + " (net)") : 0;
  size_t added = 0;
  for (const auto& net : nets)
    if (state.guiData->addEquipotential(new Equipotential(net.get<Equipotential>()), traceId)) ++added;
  state.tableEquipotentialCount = std::max<size_t>(added, 1);
  // One instance is selected, so the tree opens down to it.
  if (found.size() == 1) SelectionStore::select(found[0], SelectionStore::Origin::Host);
  else                   SelectionStore::clear();
  // All of a new view was found: only among other things does it stand out.
  if (add) EquipotentialView::showFound(found);

  const size_t total = j.value("total", size_t(0));
  std::string notice;
  if (!declared && total > found.size())
    notice = "Showing the first " + std::to_string(found.size()) + " of " + std::to_string(total) +
             " instances from " + where + ".";
  if (j.value("stale", false))
    notice += (notice.empty() ? "" : "\n") + file.substr(file.find_last_of("/\\") + 1) +
              " changed after the design was loaded: the lines may be off.";
  if (!notice.empty()) EquipotentialView::showNotice(notice);
  Console::Log(where + " became " + std::to_string(total) + (declared ? " net(s)" : " instance(s)"));
}

// Nothing is drawn. An unresolved pin's reply leaves a net with no pin at all.
static bool viewIsEmpty(const AppState& state) {
  const auto& nets = state.guiData->equipotentials_;
  return !EquipotentialView::hasStartShapes() &&
         std::all_of(nets.begin(), nets.end(), [](const Equipotential* eq) {
           return eq->terms.empty() && eq->occurrences.empty() && eq->constantSources.empty();
         });
}

// A host net's reply was handled. When the sheet drawn on load was left out
// for host nets and none of them drew anything, it's asked for again, rather
// than leaving the view empty.
static void hostNetSettled(AppState& state) {
  if (!state.topSkippedForHostNet || ShowNetStore::pending() || TimingStore::pending()) return;
  state.topSkippedForHostNet = false;
  if (viewIsEmpty(state)) EquipotentialView::requestTopView(true, true);
}

bool showTimingPath(AppState& state, size_t index) {
  if (index >= TimingStore::paths().size() || TimingStore::paths()[index].points.empty()) return false;
  ShowNetStore::forget();
  state.guiData->clearEquipotentials();
  EquipotentialView::resetLayout();
  state.provider->send(TimingStore::request(index)->dump());
  return true;
}

static void attachTreeCallbacks(AppState& state) {
  state.guiData->netlist_->setOnEquipotentialRequest([&state]() {
    ShowNetStore::forget();
    state.guiData->clearEquipotentials();
    EquipotentialView::resetLayout();
  });
}


void reloadNetlist(AppState& state) {
  // Cleared now, not with clearNets()' next-frame clear: a focus_instance
  // re-pushed after the new root can be drawn before that frame, and the
  // deferred clear would wipe it.
  ShowNetStore::forget();
  state.guiData->clearEquipotentials();
  EquipotentialView::resetLayout();
  delete state.guiData->netlist_;
  state.guiData->netlist_ = new NetlistTree(state.provider);
  attachTreeCallbacks(state);
  state.provider->send(R"({"request":"load_root"})");
}

void setupProvider(AppState& state) {
  state.guiData->netlist_ = new NetlistTree(state.provider);
  EquipotentialView::setProvider(state.provider);
  attachTreeCallbacks(state);

  // Every selection change (tree click, schematic click, host focus) shows
  // the instance's properties and is reported to the host, which scripts
  // on it (the notebook widget's Schematic.selected).
  SelectionStore::setListener([&state](const InstancePath& path) {
    json note;
    note["request"] = "instance_selected";
    writePath(note, path);
    state.provider->send(note.dump());
    json props;
    props["request"] = "get_properties";
    props["kind"]    = "instance";
    writePath(props, path);
    // Before sending: natively the reply comes at once.
    if (SelectionStore::origin() == SelectionStore::Origin::Equipotential) ++state.quietProperties;
    state.provider->send(props.dump());
  });

  state.provider->on_open([&state]() {
    state.connected = true;
    Console::Log("Connected to netlist provider");
    state.provider->send(R"({"request":"load_root"})");
  });

  state.provider->on_message([&state](const std::string& msg) {
    Console::Log("Message received: " + Console::abbreviate(msg));
#ifdef __EMSCRIPTEN__
    naja_on_message(msg.c_str(), msg.size());
#endif
    std::string clean = msg;
    auto nullPos = clean.find('\0');
    if (nullPos != std::string::npos) clean.resize(nullPos);
    while (!clean.empty() &&
           (clean.back() == '\n' || clean.back() == '\r' ||
            clean.back() == ' '  || clean.back() == '\t')) {
      clean.pop_back();
    }

    json j;
    try {
      j = json::parse(clean);
    } catch (const std::exception& e) {
      Console::Error("Failed to parse JSON: " + std::string(e.what()));
      return;
    }

    std::string resp = j.value("response", "");
    if (resp.empty()) {
      Console::Error("Missing response field.");
      return;
    }

    if (resp == "design_changed") {
      // Host push: the design behind the provider was replaced (or edited
      // in place), so every node and id the viewer holds may be stale.
      // GenerationProvider has already switched to the new generation, so
      // replies for the old one no longer get here, and the load_root
      // below goes out stamped with the new one.
      Console::Log("Design changed by the host: reloading");
      reloadNetlist(state);
      return;
    }

    if (resp == "root_response" || resp == "root_loaded") {
      if (state.guiData->netlist_->getRoot()) {
        // A design_changed that overtook the very first load_root: both
        // that load_root and the reload's are answered for the new design.
        Console::Log("Ignoring a second root for the same design");
        return;
      }
      Console::Log("Root node data received");
      DiagnosisStore::clear();  // stale diagnoses reference the old design
      TimingStore::clear();
      StyleStore::clear();
      SignalValueStore::clear(); // captured values also name the old design
      PropertiesStore::clear(); // stale properties reference the old design
      state.quietProperties = 0;
      SourceStore::clear();     // so do source references
      SelectionStore::clear();  // so does a stale selection
      SearchStore::clear();     // so do search results
      ReviewStore::clear();     // the host pushes the review again for this design
      state.serverInfo = j.value("server", json::object());
      const auto& root = j["root"];
      if (root.contains("has_terms") || root.contains("has_primitives") || root.contains("has_instances")) {
        InstanceResponseJson data = root.get<InstanceResponseJson>();
        state.guiData->netlist_->createRootNode(
          data.name, data.design_ref,
          data.has_terms, data.has_primitives, data.has_instances, data.has_nets,
          data.has_sources);
      } else {
        DesignRef designRef{};
        if (root.contains("design_ref")) {
          designRef = root["design_ref"].get<DesignRef>();
        }
        state.guiData->netlist_->createRootNode(
          root.value("name", std::string("<unnamed root>")),
          designRef, false, false, root.value("has_children", false), false);
      }
      // The top as a sheet: its contents if it's small enough to read,
      // else its ports (see top_view_response below).
      state.topSkippedForHostNet = false;
      if (state.showTopOnLoad) EquipotentialView::requestTopView(true, true);
    } else if (resp == "instances_response" || resp == "primitives_response" || resp == "children_loaded") {
      unsigned gui_id = 0;
      std::vector<InstanceResponseJson> children;
      if (resp == "children_loaded") {
        gui_id = j.value("node_gui_id", 0);
        const auto& rawChildren = j["children"];
        if (rawChildren.is_array()) {
          for (const auto& child : rawChildren) {
            InstanceResponseJson item;
            item.name       = child.value("name", "");
            item.model_name = child.value("model_name", "");
            item.child_id   = child.value("instance_id", 0);
            if (child.contains("design_ref"))
              item.design_ref = child["design_ref"].get<DesignRef>();
            bool hasChildren   = child.value("has_children", false);
            item.has_terms     = false;
            item.has_primitives = false;
            item.has_instances  = hasChildren;
            item.has_nets       = false;
            children.push_back(std::move(item));
          }
        }
      } else {
        InstancesResponseJson data = j.get<InstancesResponseJson>();
        gui_id   = data.gui_id;
        children = std::move(data.children);
      }
      auto parent = state.guiData->netlist_->getNode(gui_id);
      if (!parent) {
        Console::Error("Cannot find node: " + std::to_string(gui_id));
        return;
      }
      if (parent->hasChildren()) {
        Console::Error("internal error: node already has children");
        return;
      }
      parent->createChildren();
      for (auto& instance : children) {
        parent->createInstanceNode(
          instance.name, instance.model_name, instance.child_id, instance.design_ref,
          instance.has_terms, instance.has_primitives, instance.has_instances, instance.has_nets,
          instance.has_sources, instance.blackbox);
      }
    } else if (resp == "terms_response") {
      TermsResponseJson data = j.get<TermsResponseJson>();
      auto parent = state.guiData->netlist_->getNode(data.gui_id);
      if (!parent) {
        Console::Error("Cannot find node: " + std::to_string(data.gui_id));
        return;
      }
      if (parent->hasChildren()) {
        Console::Error("internal error: node already has children");
        return;
      }
      parent->createChildren();
      for (auto& term : data.children) {
        parent->createTermNode(term.name, term.child_id,
                               Direction(term.direction), term.msb, term.lsb, term.has_sources);
      }
    } else if (resp == "nets_response") {
      NetsResponseJson data = j.get<NetsResponseJson>();
      auto parent = state.guiData->netlist_->getNode(data.gui_id);
      if (!parent) {
        Console::Error("Cannot find node: " + std::to_string(data.gui_id));
        return;
      }
      if (parent->hasChildren()) {
        Console::Error("internal error: node already has children");
        return;
      }
      parent->createChildren();
      for (auto& net : data.children) {
        parent->createNetNode(net.name, net.msb, net.lsb, net.has_sources, net.net_id, net.port);
      }
    } else if (resp == "equipotential_response") {
      // A trace_id (echoed from a tree "Show Equipotential" or a host's
      // show_net) makes the net a one-net trace; none (a schematic pin
      // click) adds it uncolored.
      int traceId = ShowNetStore::takeReply(j.value("trace_id", 0));
      if (traceId < 0) return;  // a host net the view was cleared of meanwhile
      if (traceId != 0 && !TraceStore::find(traceId)) traceId = 0;  // removed meanwhile
      if (traceId != 0 && j.contains("found") && j["found"].is_boolean() && !j["found"]) {
        // Named a pin the design doesn't have (e.g. a stale host push).
        const std::string& label = TraceStore::find(traceId)->label;
        Console::Error(label.substr(0, label.rfind(" (net)")) + ": no such pin in the design");
      }
      auto* eq = new Equipotential(j.get<Equipotential>());
      if (EquipotentialView::noteUnconnectedReply(j, *eq)) {
        // Nothing else on the pin's net: it's drawn with a no-connect cross.
        const Trace* t = traceId ? TraceStore::find(traceId) : nullptr;
        Console::Log((t ? t->label.substr(0, t->label.rfind(" (net)")) : std::string("Pin")) +
                     ": not connected");
      } else {
        // A box pin whose net reaches nothing inside the box isn't listed.
        EquipotentialView::addStartPin(j, *eq);
      }
      if (traceId != 0 && eq->terms.empty() && eq->occurrences.empty()) {
        // Nothing to show (unresolved term): no empty row in the Traces tab.
        TraceStore::remove(traceId);
        traceId = 0;
      }
      if (state.guiData->addEquipotential(eq, traceId)) {
        Console::Log("Equipotential data received");
        state.tableEquipotentialCount = 1;
      } else {
        Console::Log("Equipotential already shown");
      }
      hostNetSettled(state);
    } else if (resp == "trace_driver_response") {
      // Nets arrive breadth-first from the traced net toward the drivers, so
      // adding them in order lets the layout chain each one off an instance
      // that's already placed.
      // Nets already on screen (e.g. the one the trace started from, when
      // it's launched from a schematic pin) are skipped rather than drawn
      // twice, but still recorded as on this trace.
      // A provider that doesn't echo trace_id still gets a trace of its own.
      // A host's show_net with "trace": true is handled like its one-net
      // traces (see ShowNetStore::takeReply()).
      int traceId = ShowNetStore::takeReply(j.value("trace_id", 0));
      if (traceId < 0) return;  // a host trace the view was cleared of meanwhile
      if (!TraceStore::find(traceId)) traceId = TraceStore::begin("Trace");
      size_t n = 0, added = 0;
      if (j.contains("equipotentials") && j["equipotentials"].is_array()) {
        // The first net is the traced pin's. A trace lists leaf pins only,
        // so a box's pin is on it nowhere: added from the echoed "start",
        // as for a pin click's net, so the cone reaches the box.
        const json start = {{"found", true}, {"start", j.value("start", json())}};
        const bool fanIn = j.value("fan_in", true);
        for (const auto& e : j["equipotentials"]) {
          auto* eq = new Equipotential(e.get<Equipotential>());
          if (e.contains("start_bits") && e["start_bits"].is_array()) {
            json seed = start;
            for (const auto& bit : e["start_bits"]) {
              seed["start"]["bit"] = bit;
              if (fanIn || !EquipotentialView::noteUnconnectedReply(seed, *eq))
                EquipotentialView::addStartPin(seed, *eq);
            }
          } else if (n == 0) {
            EquipotentialView::addStartPin(start, *eq);
          }
          ++n;
          if (state.guiData->addEquipotential(eq, traceId)) ++added;
        }
      }
      state.tableEquipotentialCount = std::max<size_t>(added, 1);
      Console::Log("Driver trace received: " + std::to_string(n) + " net(s), " +
                   std::to_string(added) + " new" +
                   (j.value("truncated", false) ? " (truncated)" : ""));
      hostNetSettled(state);
    } else if (resp == "trace_path_response") {
      // The nets of the timing path showTimingPath() asked for, endpoint
      // first, as a driver trace's.
      const int traceId = TimingStore::takeReply(j);
      if (traceId < 0) return;  // another path, or a cleared view, meanwhile
      size_t added = 0;
      for (const auto& e : j.value("equipotentials", json::array()))
        if (state.guiData->addEquipotential(new Equipotential(e.get<Equipotential>()), traceId)) ++added;
      if (added == 0) TraceStore::remove(traceId);  // no row for nothing
      state.tableEquipotentialCount = std::max<size_t>(added, 1);
      Console::Log("Timing path received: " + std::to_string(added) + " net(s)");
      for (const auto& problem : TimingStore::problems()) Console::Warn("Timing path: " + problem);
      hostNetSettled(state);
    } else if (resp == "timing_paths_response") {
      // Host push (timing_paths()): a timing engine's paths, the "show" one drawn.
      std::vector<std::string> errors;
      const auto show = TimingStore::setPaths(j, &errors);
      for (const auto& e : errors) Console::Error("Timing paths: " + e);
      Console::Log("Timing paths received: " + std::to_string(TimingStore::paths().size()));
      state.focusTimingTab = !TimingStore::paths().empty();
      if (show) showTimingPath(state, *show);
    } else if (resp == "expanded_instance_terms") {
      auto path = readPath(j, "instance_path", "instance_id_path");
      if (!path) {
        Console::Error("expanded_instance_terms without a valid instance_id_path");
        return;
      }
      EquipotentialView::applyInstanceExpansion(
          *path, EquipotentialView::portsFromJson(j.value("terms", json::array())));
    } else if (resp == "instance_view_response") {
      // A hierarchical instance's contents, to draw it opened (its "+").
      EquipotentialView::applyInstanceView(j);
    } else if (resp == "source_ranges_response") {
      // Operators' origins, for grouping RTL expressions (ExpressionGroups.h).
      EquipotentialView::applySourceRanges(j);
    } else if (SourceStore::hostEditor() &&
               (resp == "sources_response" || resp == "source_response")) {
      // The host's to show, in its own editor.
    } else if (resp == "sources_response") {
      // The source references of the object a "Show Sources" asked about;
      // the first one's file is opened right away.
      std::vector<SourceRef> refs;
      for (const auto& entry : j.value("sources", json::array()))
        refs.push_back(parseSourceRef(entry));
      json address = json::object();
      for (const char* key : {"kind", "id_path", "path", "terminal", "net", "term_id", "net_id", "bit"})
        if (j.contains(key)) address[key] = j[key];
      const bool any = !refs.empty();
      SourceStore::setReferences(j.value("subject", std::string("")), address, std::move(refs));
      state.focusSourceTab  = true;
      state.growSourcePanel = true;
      if (any && state.provider) state.provider->send(SourceStore::loadRequest(0).dump());
    } else if (resp == "source_response") {
      SourceRef ref = parseSourceRef(j);
      if (j.value("found", false)) {
        SourceStore::setSource(ref, j.value("text", std::string("")),
                               j.value("first_line", std::uint64_t(1)), j.value("truncated", false),
                               j.value("path", std::string("")), j.value("stale", false));
        Console::Log("Loaded source: " + ref.file);
      } else {
        SourceStore::setMissing(ref);
        Console::Error("Failed to load source: " + (ref.file.empty() ? "no such reference" : ref.file));
      }
      state.focusSourceTab = true;
    } else if (resp == "properties_response") {
      PropertiesResponseJson data = j.get<PropertiesResponseJson>();
      std::string subject = j.value("subject", std::string(""));
      Console::Log("Properties received: " + std::to_string(data.properties.size()) + " item(s)");
      PropertiesStore::setProperties(subject, std::move(data.properties));
      const bool quiet = state.quietProperties > 0;
      if (quiet) --state.quietProperties;
      state.focusPropertiesTab = !quiet && !state.reviewTabShown;
    } else if (resp == "diagnosis_response") {
      std::vector<DiagnosisItem> items;
      if (j.contains("items") && j["items"].is_array()) {
        for (const auto& raw : j["items"]) {
          items.push_back(raw.get<DiagnosisItem>());
        }
      }
      Console::Log("Diagnosis received: " + std::to_string(items.size()) + " item(s)");
      DiagnosisStore::setDiagnostics(std::move(items));
      state.focusDiagnosisTab = true;
    } else if (resp == "signal_values_response") {
      std::string error;
      if (!SignalValueStore::setResponse(j, &error)) Console::Error("Signal values: " + error);
    } else if (resp == "style_response") {
      // Host push (style()): colors, widths, labels on nets, instances, pins.
      std::vector<std::string> errors;
      auto items = StyleStore::parse(j, &errors);
      for (const auto& e : errors) Console::Error(e);
      Console::Log("Styles received: " + std::to_string(items.size()) + " item(s)");
      StyleStore::setStyles(std::move(items));
    } else if (resp == "review_response") {
      ReviewStore::setResponse(j);
    } else if (resp == "export_svg") {
      state.svgExportRequested = true;
    } else if (resp == "export_png") {
      // The same drawing as PNG, "scale" pixels per SVG pixel (default 1).
      const json& scale = j.contains("scale") ? j["scale"] : json(1.0);
      if (!scale.is_number() || !(scale.get<double>() > 0.0) || scale.get<double>() > 64.0) {
        Console::Error("export_png: \"scale\" must be a number in (0, 64], got " + scale.dump());
        state.pngScale = 1.0f;
      } else {
        state.pngScale = scale.get<float>();
      }
      state.pngExportRequested = true;
    } else if (resp == "view_options") {
      // Host push: how the schematic is drawn (ViewOptions): the text on
      // an instance, the fanout grid and summaries. Keys absent are kept.
      std::string error;
      if (!ViewOptions::current().apply(j, error)) Console::Error("view_options: " + error);
    } else if (resp == "show_net") {
      // Host push (show_net()): the net on one pin, as a one-net trace --
      // a tree "Show Equipotential" the host asked for (see ShowNetStore).
      auto req = ShowNetStore::request(j, [&state]() {
        state.guiData->clearEquipotentials();
        EquipotentialView::resetLayout();
      });
      if (req) state.provider->send(req->dump());
    } else if (resp == "focus_instance") {
      // Host push (notebook show_instance()): resolve the path, then
      // instance_resolved below reveals and draws it. The host names the
      // instance by id_path (preferred: it reaches anonymous instances)
      // and/or by names; both are passed on for the provider to pick.
      // The host nets shown so far go with the view it clears -- unless
      // the push has "add": true (the headless renderer drawing several
      // instances): the instance's box is then added to what's shown, as
      // a review "go to" adds one, and the selection isn't moved.
      const bool add = j.value("add", false);
      json req;
      req["request"] = "resolve_instance";
      for (const char* key : {"path", "id_path"})
        if (j.contains(key) && j[key].is_array()) req[key] = j[key];
      if (!req.contains("path") && !req.contains("id_path")) req["path"] = json::array();
      if (add) {
        if (auto path = readPath(req)) EquipotentialView::addOnResolve(*path);
      } else {
        ShowNetStore::forget();
      }
      state.provider->send(req.dump());
    } else if (resp == "instance_resolved") {
      auto path = j.value("found", false) ? readPath(j) : std::nullopt;
      if (!path) {
        std::string what = j.contains("id_path") ? j["id_path"].dump() : "";
        if (j.contains("path") && j["path"].is_array()) {
          std::string names;
          for (const auto& seg : j["path"])
            if (seg.is_string()) names += (names.empty() ? "" : "/") + seg.get<std::string>();
          what = what.empty() ? names : names + " " + what;
        }
        Console::Error("No instance '" + what + "' in the design");
        return;
      }
      // Start a fresh schematic from the instance alone, all pins open --
      // or, asked for by a review "go to", add it to what's shown.
      const bool add = EquipotentialView::takeAddOnResolve(*path);
      if (auto start = EquipotentialView::startInstanceFromResolved(j)) {
        if (!add) {
          state.guiData->clearEquipotentials();
          EquipotentialView::resetLayout();
        }
        EquipotentialView::showInstance(*start);
      }
      if (!add) SelectionStore::select(*path, SelectionStore::Origin::Host);
    } else if (resp == "find_source_response") {
      showFoundSource(state, j);
    } else if (resp == "search_response") {
      SearchStore::setResponse(j);
    } else if (resp == "top_view_response") {
      // The top design as a sheet: its ports as flags on the edges, open
      // until a net reaches them, and its contents -- every top-level net,
      // as equipotentials -- when the host sent them (the top was small
      // enough). Replaces the view, except for the request made on load,
      // which only draws into an empty one: whatever a host pushed
      // meanwhile (a focus, a net) is kept -- a net still on its way too,
      // since its reply comes after this one (see hostNetSettled()).
      if (!j.value("found", false)) return;
      if (j.value("auto", false)) {
        if (!viewIsEmpty(state)) return;
        if (ShowNetStore::pending() || TimingStore::pending()) {
          state.topSkippedForHostNet = true;
          return;
        }
      }
      ShowNetStore::forget();
      state.guiData->clearEquipotentials();
      EquipotentialView::resetLayout();
      EquipotentialView::showTopPorts(EquipotentialView::portsFromJson(j.value("ports", json::array())));
      size_t added = 0;
      if (j.contains("nets") && j["nets"].is_array())
        for (const auto& e : j["nets"])
          if (state.guiData->addEquipotential(new Equipotential(e.get<Equipotential>()))) ++added;
      state.tableEquipotentialCount = std::max<size_t>(added, 1);
      const std::string name = j.value("name", std::string("top"));
      const size_t count = j.value("instance_count", size_t(0));
      if (j.value("contents", false)) {
        Console::Log("Showing " + name + ": " + std::to_string(count) + " instance(s), " +
                     std::to_string(added) + " net(s)");
      } else if (count > EquipotentialView::kMaxTopViewInstances) {
        Console::Log(name + " has " + std::to_string(count) + " instances, more than " +
                     std::to_string(EquipotentialView::kMaxTopViewInstances) +
                     " can be drawn at once: showing its ports. Click a port to add its net, "
                     "or right-click it to trace its fan-in.");
      } else {
        Console::Log("Showing the ports of " + name);
      }
    } else if (resp == "error") {
      std::cerr << "Backend error: " << j["message"] << std::endl;
      // A refused review write: shown in the Review tab.
      const std::string request = j.value("request", std::string());
      if (request.rfind("review_", 0) == 0) {
        const std::string message = j.value("message", std::string("refused"));
        Console::Error(request + ": " + message);
        ReviewStore::setError(message);
      }
    }
  });

  state.provider->on_error([](const std::string& err) {
    Console::Error("Provider error: " + err);
  });

  state.provider->on_close([]() {
    Console::Error("Provider connection closed");
  });

  state.provider->start();
}

#ifndef __EMSCRIPTEN__
// ---------------------------------------------------------------------------
// Native diagnosis-file loading — shared by the menu action and by main()'s
// --diagnosis flag. See AppLogic.h for the calling contract.
// ---------------------------------------------------------------------------

bool loadDiagnosisFile(const std::string& path) {
  std::ifstream ifs(path);
  if (!ifs) {
    Console::Error("Failed to open diagnosis file: " + path);
    return false;
  }
  try {
    json j; ifs >> j;
    const auto& arr = j.contains("items") ? j["items"] : j;
    std::vector<DiagnosisItem> items;
    if (arr.is_array()) {
      for (const auto& raw : arr) items.push_back(raw.get<DiagnosisItem>());
    }
    Console::Log("Loaded " + std::to_string(items.size()) + " diagnosis item(s) from " + path);
    DiagnosisStore::setDiagnostics(std::move(items));
    return true;
  } catch (const std::exception& e) {
    Console::Error("Failed to parse diagnosis JSON: " + std::string(e.what()));
    return false;
  }
}

bool loadTimingFile(AppState& state, const std::string& path, std::optional<size_t> show) {
  std::ifstream ifs(path);
  if (!ifs) {
    Console::Error("Failed to open timing paths file: " + path);
    return false;
  }
  try {
    json j; ifs >> j;
    std::vector<std::string> errors;
    const auto wanted = TimingStore::setPaths(j, &errors);
    for (const auto& e : errors) Console::Error(path + ": " + e);
    Console::Log("Loaded " + std::to_string(TimingStore::paths().size()) + " timing path(s) from " + path);
    state.focusTimingTab = true;
    if (!show) show = wanted;
    if (show && !showTimingPath(state, *show)) {
      Console::Error(path + ": no timing path " + std::to_string(*show + 1));
      return false;
    }
    return errors.empty();
  } catch (const std::exception& e) {
    Console::Error("Failed to parse timing paths JSON: " + std::string(e.what()));
    return false;
  }
}

bool loadStyleFile(const std::string& path) {
  std::ifstream ifs(path);
  if (!ifs) {
    Console::Error("Failed to open style file: " + path);
    return false;
  }
  try {
    json j; ifs >> j;
    std::vector<std::string> errors;
    auto items = StyleStore::parse(j, &errors);
    for (const auto& e : errors) Console::Error(path + ": " + e);
    Console::Log("Loaded " + std::to_string(items.size()) + " style item(s) from " + path);
    StyleStore::setStyles(std::move(items));
    return errors.empty();
  } catch (const std::exception& e) {
    Console::Error("Failed to parse style JSON: " + std::string(e.what()));
    return false;
  }
}
#endif // __EMSCRIPTEN__
