#pragma once

#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "Types.h"

// The instance search (SearchView's window) -- same static/global state
// pattern as PropertiesStore: what is asked, and the last search_response.
// The host does the searching: the tree only holds the levels opened so far.
class SearchStore {
  public:
    struct Query {
      std::string pattern;                // see NamePattern
      bool        byModel       = false;  // match the model's name, not the instance's
      bool        caseSensitive = false;
      bool        primitives    = true;   // primitive instances too
      bool operator==(const Query&) const = default;
    };
    struct Result {
      InstancePath path;
      std::string  modelName;
    };

    // Changing the query asks for a new search, sent by nextRequest(); the
    // results shown are kept until its reply. An empty pattern has none.
    static void setQuery(const Query& query, double now);
    static const Query& query();

    // The search_instances request to send now, if any: once the query has
    // rested for kDelay seconds (typing sends one search, not one per
    // letter), one at a time (a slow host isn't sent searches it will only
    // answer after they're stale).
    static std::optional<nlohmann::json> nextRequest(double now);
    static constexpr double kDelay = 0.12;
    // An unanswered search is given up after this long.
    static constexpr double kReplyTimeout = 30.0;

    // A search_response; one that doesn't answer the last request sent is
    // ignored.
    static void setResponse(const nlohmann::json& reply);

    // A new design: its ids aren't the old one's. The results are dropped
    // and the query, kept, is searched again.
    static void clear();

    static const std::vector<Result>& results();
    // How many instances match, `results()` being the first of them.
    static size_t total();
    // The results answer the current query.
    static bool upToDate();
    // Bumped with every new list of results.
    static unsigned revision();
};
