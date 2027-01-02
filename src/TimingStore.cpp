#include "TimingStore.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "StyleStore.h"
#include "TraceStore.h"

using json = nlohmann::json;

namespace {

std::vector<TimingPath> g_paths;
std::string             g_unit, g_source, g_separator;
std::optional<size_t>   g_current;
int                     g_traceId = 0;   // the current path's, 0: none
bool                    g_pending = false;
int                     g_styledTrace = 0;  // the trace the styling is for

std::optional<double> number(const json& j, const char* key) {
  auto it = j.find(key);
  if (it == j.end() || !it->is_number() || !std::isfinite(it->get<double>())) return std::nullopt;
  return it->get<double>();
}

std::string text(const json& j, const char* key) {
  auto it = j.find(key);
  return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

// The pin as the engine names it, for the table: the host's reply says which
// one it is.
std::string addressLabel(const json& a) {
  if (std::string pin = text(a, "pin"); !pin.empty()) return pin;
  std::string out;
  const json path = a.contains("path") ? a["path"] : a.value("id_path", json::array());
  if (path.is_array())
    for (const auto& seg : path) {
      const std::string name = seg.is_string() ? seg.get<std::string>() : "";
      out += (name.empty() ? (seg.is_string() ? "<anonymous>" : "<#" + seg.dump() + ">") : name) + "/";
    }
  const std::string terminal = text(a, "terminal");
  if (!terminal.empty())          out += terminal;
  else if (a.contains("term_id")) out += "<pin #" + a["term_id"].dump() + ">";
  if (a.contains("bit") && a["bit"].is_number_integer()) out += "[" + a["bit"].dump() + "]";
  return out;
}

std::optional<TimingPoint> parsePoint(const json& raw) {
  TimingPoint p;
  if (raw.is_string()) {
    p.address = {{"pin", raw}};
  } else if (raw.is_object()) {
    p.address = json::object();
    for (const char* key : {"pin", "id_path", "path", "term_id", "terminal", "bit"})
      if (raw.contains(key) && !raw[key].is_null()) p.address[key] = raw[key];
    p.arrival = number(raw, "arrival");
    p.delay   = number(raw, "delay");
    p.slew    = number(raw, "slew");
    p.load    = number(raw, "load");
    p.edge    = text(raw, "edge");
  } else {
    return std::nullopt;
  }
  p.label = addressLabel(p.address);
  return p;
}

bool isId(const json& v) { return v.is_number_integer() && v.get<long long>() >= 0; }

// The cells' shading and the nets' labels for the current path.
std::vector<StyleItem> delayStyles() {
  std::vector<StyleItem> items;
  if (!g_current) return items;
  const auto& points = g_paths[*g_current].points;
  // A cell's delay is the one reported at its output; with the input left
  // out by the engine, it includes the wire into it.
  double worst = 0;
  for (const auto& p : points)
    if (p.driver && !p.path.empty() && p.delay) worst = std::max(worst, *p.delay);
  for (const auto& p : points) {
    if (!p.driver || !p.delay) continue;
    if (!p.path.empty() && worst > 0) {
      StyleItem cell;
      cell.kind       = StyleKind::Instance;
      cell.idPath     = pathIds(p.path);
      const double share = std::clamp(*p.delay / worst, 0.0, 1.0);
      cell.attrs.fill = IM_COL32(255, 140, 0, 24 + int(std::lround(share * 156)));
      items.push_back(std::move(cell));
    }
    StyleItem net;
    net.kind             = StyleKind::Net;
    net.idPath           = pathIds(p.path);
    net.termId           = p.termId;
    net.bit              = p.bit;
    net.attrs.label      = TimingStore::delayText(*p.delay);
    net.attrs.annotation = true;
    items.push_back(std::move(net));
  }
  return items;
}

} // namespace

std::string TimingPath::label() const {
  return name.empty() ? startpoint + " -> " + endpoint : name;
}

std::optional<size_t> TimingStore::setPaths(const json& j, std::vector<std::string>* errors) {
  clear();
  auto fail = [&](const std::string& why) { if (errors) errors->push_back(why); };
  const json* list = &j;
  if (j.is_object()) {
    g_unit      = text(j, "unit");
    g_source    = text(j, "source");
    g_separator = text(j, "separator");
    if (!j.contains("paths")) { fail("no \"paths\""); return std::nullopt; }
    list = &j["paths"];
  }
  if (!list->is_array()) { fail("expected a list of paths"); return std::nullopt; }
  // Indices stay the file's, so "show" and --timing-path mean what they say:
  // a malformed path is kept, empty.
  for (const auto& raw : *list) {
    const std::string where = "path " + std::to_string(g_paths.size() + 1);
    TimingPath& path = g_paths.emplace_back();
    if (!raw.is_object() || !raw.contains("points") || !raw["points"].is_array() || raw["points"].empty()) {
      fail(where + ": no points");
      if (!raw.is_object()) continue;
    }
    path.name       = text(raw, "name");
    path.group      = text(raw, "group");
    path.check      = text(raw, "check");
    path.slack      = number(raw, "slack");
    path.startpoint = text(raw, "startpoint");
    path.endpoint   = text(raw, "endpoint");
    if (raw.contains("points") && raw["points"].is_array())
      for (const auto& rawPoint : raw["points"]) {
        auto point = parsePoint(rawPoint);
        if (!point) { fail(where + ": a point that is no pin"); continue; }
        if (!point->delay && point->arrival && !path.points.empty() && path.points.back().arrival)
          point->delay = *point->arrival - *path.points.back().arrival;
        path.points.push_back(std::move(*point));
      }
    if (path.points.empty()) continue;
    if (path.startpoint.empty()) path.startpoint = path.points.front().label;
    if (path.endpoint.empty())   path.endpoint   = path.points.back().label;
  }
  if (!j.is_object() || !j.contains("show"))
    return g_paths.empty() ? std::nullopt : std::optional<size_t>(0);
  if (j["show"].is_null()) return std::nullopt;
  if (!isId(j["show"]) || j["show"].get<size_t>() >= g_paths.size()) {
    fail("\"show\": no path " + j["show"].dump());
    return std::nullopt;
  }
  return j["show"].get<size_t>();
}

void TimingStore::clear() {
  forget();
  g_paths.clear();
  g_unit.clear();
  g_source.clear();
  g_separator.clear();
  g_current.reset();
  g_traceId = 0;
  syncStyles();
}

const std::vector<TimingPath>& TimingStore::paths() { return g_paths; }
const std::string& TimingStore::unit() { return g_unit; }
const std::string& TimingStore::source() { return g_source; }
std::optional<size_t> TimingStore::current() { return g_current; }

std::optional<json> TimingStore::request(size_t index) {
  if (index >= g_paths.size() || g_paths[index].points.empty()) return std::nullopt;
  forget();
  g_current = index;
  g_traceId = TraceStore::begin(g_paths[index].label());
  g_pending = true;
  json points = json::array();
  for (const auto& p : g_paths[index].points) points.push_back(p.address);
  json req = {{"request", "trace_path"}, {"points", std::move(points)}, {"trace_id", g_traceId}};
  if (!g_separator.empty()) req["separator"] = g_separator;
  return req;
}

int TimingStore::takeReply(const json& reply) {
  if (!g_pending || !g_current || reply.value("trace_id", 0) != g_traceId) return -1;
  g_pending = false;
  auto& path = g_paths[*g_current];
  // A focus asked for before the path may have cleared the view meanwhile.
  if (!TraceStore::find(g_traceId)) g_traceId = TraceStore::begin(path.label());
  const json answers = reply.value("points", json::array());
  for (size_t i = 0; i < path.points.size(); ++i) {
    auto& p = path.points[i];
    p.resolved = p.driver = p.gapAfter = false;
    p.problem  = "not answered";
    if (i >= answers.size() || !answers[i].is_object()) continue;
    const json& a = answers[i];
    auto resolved = a.value("found", false) ? readPath(a) : std::nullopt;
    if (!resolved || !a.contains("term_id") || !isId(a["term_id"])) {
      p.problem = text(a, "message");
      continue;
    }
    p.resolved = true;
    p.problem.clear();
    p.path   = *resolved;
    p.termId = a["term_id"].get<unsigned>();
    p.bit    = a.contains("bit") && a["bit"].is_number_integer() ? std::optional<int>(a["bit"].get<int>())
                                                               : std::nullopt;
    p.model  = text(a, "model");
    p.driver = a.value("driver", false);
  }
  for (const auto& gap : reply.value("gaps", json::array()))
    if (isId(gap) && gap.get<size_t>() < path.points.size()) path.points[gap.get<size_t>()].gapAfter = true;
  g_styledTrace = 0;  // the points changed: style them again
  return g_traceId;
}

bool TimingStore::pending() { return g_pending; }

void TimingStore::forget() {
  if (!g_pending) return;
  g_pending = false;
  TraceStore::remove(g_traceId);  // no row left for a path never drawn
  g_traceId = 0;
}

std::vector<std::string> TimingStore::problems() {
  std::vector<std::string> out;
  if (!g_current || g_pending) return out;
  for (const auto& p : g_paths[*g_current].points) {
    if (!p.resolved) out.push_back(p.label + ": " + (p.problem.empty() ? "not in the design" : p.problem));
    if (p.gapAfter)  out.push_back(p.label + ": the design has no connection to the path's next cell");
  }
  return out;
}

void TimingStore::syncStyles() {
  const bool shown = g_traceId != 0 && !g_pending && TraceStore::find(g_traceId) &&
                     TraceStore::isVisible(g_traceId);
  const int wanted = shown ? g_traceId : -1;
  if (wanted == g_styledTrace) return;
  g_styledTrace = wanted;
  StyleStore::setUnderlay(shown ? delayStyles() : std::vector<StyleItem>{});
}

std::string TimingStore::delayText(double delay) {
  char buf[64];
  std::snprintf(buf, sizeof buf, "%+.3f", delay);
  return g_unit.empty() ? std::string(buf) : std::string(buf) + " " + g_unit;
}
