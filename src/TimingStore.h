#pragma once

#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "Types.h"

// Timing paths a host pushed (timing_paths_response) or a file holds (native
// --timing, File > Load Timing Paths JSON...), whatever timing engine
// reported them: see docs/timing_paths.md. Same static/global state pattern
// as DiagnosisStore: replaced by each push, cleared on every fresh root load
// (the host pushes them again after it).
//
// One path at a time is drawn, as a trace (TraceStore) in place of the view:
// request() builds the trace_path for it, takeReply() resolves its points.
// While that trace is drawn, its cells are shaded and its nets labeled by
// delay (syncStyles(), a layer of StyleStore under the host's own styling).
struct TimingPoint {
  // The pin as the engine named it ("pin", a flat name, or ids/names),
  // passed on to the host, which alone can match it against the design.
  nlohmann::json        address;
  std::string           label;      // for display
  std::optional<double> arrival;    // at this pin
  std::optional<double> delay;      // from the point before; else the arrivals' difference
  std::optional<double> slew, load;
  std::string           edge;       // "rise", "fall", or as the engine says

  // From the host's reply.
  bool                  resolved = false;
  std::string           problem;    // why it isn't
  InstancePath          path;       // {} for a port of the top design
  std::string           model;
  unsigned              termId = 0;
  std::optional<int>    bit;
  bool                  driver   = false;  // drives its net
  bool                  gapAfter = false;  // nothing in the design leads on from here
};

struct TimingPath {
  std::string              name, group, check;
  std::string              startpoint, endpoint;  // default: the first and last points
  std::optional<double>    slack;
  std::vector<TimingPoint> points;  // from start to end

  std::string label() const;  // its trace's: the name, else "start -> end"
};

class TimingStore {
  public:
    // A timing_paths_response or a file of that shape ({"paths": [...]}, or
    // a bare array). Entries that aren't paths are skipped and reported.
    // Returns the index of the path to draw ("show", default 0), or nullopt:
    // none asked for ("show": null) or no such path.
    static std::optional<size_t> setPaths(const nlohmann::json& j,
                                          std::vector<std::string>* errors = nullptr);
    static void clear();

    static const std::vector<TimingPath>& paths();
    static const std::string& unit();
    static const std::string& source();  // the engine, free text
    // The path last asked for, listed in the Timing tab even once the view
    // moved on to something else.
    static std::optional<size_t> current();

    // Registers the path's trace and returns the trace_path to send. The
    // caller clears the view first. nullopt: no such path.
    static std::optional<nlohmann::json> request(size_t index);
    // A trace_path_response: resolves the points of the path it's for and
    // returns the trace to draw its nets under, or -1 for one not wanted any
    // more (the view was cleared, or another path asked for, meanwhile).
    static int takeReply(const nlohmann::json& reply);
    // A path is on its way: the view may look empty, but it's the host's.
    static bool pending();
    // The view is cleared, or about to be: the reply in flight is dropped.
    static void forget();

    // What didn't resolve or connect on the current path, one line each.
    static std::vector<std::string> problems();

    // Called before the schematic is drawn: the delay styling follows the
    // path's trace (shown, hidden, removed).
    static void syncStyles();

    // "+0.123 ns", for a label.
    static std::string delayText(double delay);
};
