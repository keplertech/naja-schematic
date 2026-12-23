#include "SearchStore.h"

#include "Console.h"

using json = nlohmann::json;

namespace {
SearchStore::Query               g_query;
std::vector<SearchStore::Result> g_results;
size_t                           g_total    = 0;
unsigned                         g_revision = 0;
// The query changed since the last request, at g_changedAt.
bool                             g_changed   = false;
double                           g_changedAt = 0.0;
// The last request: its search_id, whether it's unanswered, and since when.
int                              g_lastId    = 0;
bool                             g_waiting   = false;
double                           g_sentAt    = 0.0;

void dropResults() {
  g_results.clear();
  g_total = 0;
  ++g_revision;
}
}  // namespace

void SearchStore::setQuery(const Query& query, double now) {
  if (query == g_query) return;
  g_query     = query;
  g_changed   = !query.pattern.empty();
  g_changedAt = now;
  if (query.pattern.empty()) {
    g_waiting = false;
    dropResults();
  }
}

const SearchStore::Query& SearchStore::query() { return g_query; }

std::optional<json> SearchStore::nextRequest(double now) {
  if (g_waiting && now - g_sentAt > kReplyTimeout) {
    Console::Warn("Search: no answer from the netlist provider");
    g_waiting = false;
  }
  if (!g_changed || g_waiting || now - g_changedAt < kDelay) return std::nullopt;
  g_changed = false;
  g_waiting = true;
  g_sentAt  = now;
  return json{{"request", "search_instances"},
              {"search_id", ++g_lastId},
              {"pattern", g_query.pattern},
              {"match", g_query.byModel ? "model" : "name"},
              {"case_sensitive", g_query.caseSensitive},
              {"primitives", g_query.primitives}};
}

void SearchStore::setResponse(const json& reply) {
  if (!g_waiting || reply.value("search_id", 0) != g_lastId) return;
  g_waiting = false;
  dropResults();
  for (const auto& entry : reply.value("results", json::array()))
    if (auto path = readPath(entry); path && !path->empty())
      g_results.push_back({std::move(*path), entry.value("model_name", std::string())});
  g_total = reply.value("total", g_results.size());
}

void SearchStore::clear() {
  dropResults();
  g_waiting   = false;
  g_changed   = !g_query.pattern.empty();
  g_changedAt = 0.0;
}

const std::vector<SearchStore::Result>& SearchStore::results() { return g_results; }
size_t SearchStore::total() { return g_total; }
bool SearchStore::upToDate() { return !g_changed && !g_waiting; }
unsigned SearchStore::revision() { return g_revision; }
